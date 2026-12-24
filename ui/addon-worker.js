'use strict';

// ── Diagnostic A: worker exit reason ─────────────────────────────────────────
// These handlers must be registered before require(addonPath) so they catch
// failures during module load as well as runtime exits.
//   beforeExit fires   → event loop drained naturally (IPC handle unref'd)
//   exit fires only    → process.exit() or C++ exit() bypassed event loop
//   disconnect fires   → parent closed IPC pipe unexpectedly
process.on('beforeExit', (code) => {
    console.error('[Worker] beforeExit code=' + code);
    console.error('[Worker] beforeExit stack:', new Error().stack);
});
process.on('exit', (code) => {
    console.error('[Worker] exit code=' + code);
});
// Flipped right before process.send({ ready: true }) at the bottom of this
// file. Until then, ANY uncaughtException means module load never finished:
// process.on('message', ...) is unwired and the ready signal will never be
// sent, yet the open IPC channel keeps this process's event loop alive
// forever. The parent would then see neither 'ready' nor 'exit' and sit on
// the splash screen indefinitely (this is exactly what a missing
// ./worker-dispatch-priority.js did to the 1.2.1 packaged build). Exit
// instead, so the parent's 'exit' handler rejects startWorker() and the app
// surfaces a real error.
let readySignalled = false;

process.on('uncaughtException', (err) => {
    console.error('[Worker] uncaughtException:', err.message);
    console.error('[Worker] stack:', err.stack);
    if (!readySignalled) {
        console.error('[Worker] fatal during startup — exiting so the parent stops waiting');
        // Small delay: stderr is a pipe here, and piped writes on Windows are
        // async — exiting synchronously would truncate the stack above.
        setTimeout(() => process.exit(1), 100);
    }
});
process.on('unhandledRejection', (reason) => {
    console.error('[Worker] unhandledRejection:', reason);
});
process.on('disconnect', () => {
    console.error('[Worker] disconnect event fired — parent closed IPC pipe');
    // The app is gone (killed or crashed): without this the engine keeps running, and
    // playing, with nobody to stop it. The delay lets a normal shutdown finish first.
    setTimeout(() => process.exit(0), 3000).unref();
});

// This script runs as a standalone Node.js child process (child_process.fork)
// for DLL/ABI isolation from Electron's Chromium runtime. The native addon
// links JUCE/FFmpeg/GLEW which crash in-process under Electron.
//
// The zero-copy video path is built on a Windows named file mapping:
// the addon creates it via FrameOutput::initSharedMemory(); the Electron
// main process / preload opens the same name via shm_helper.node.

const path = require('path');
const fs = require('fs');

// Prepend DLL directories so FFmpeg/GLEW/etc DLLs are found.
const dllDir = process.env.XLETH_BRIDGE_DIR;
if (!dllDir) {
  throw new Error('XLETH_BRIDGE_DIR is required; launch addon-worker.js through ui/main.js');
}
const ffmpegDir = process.env.XLETH_FFMPEG_DIR;
const pathEntries = [dllDir];
if (ffmpegDir && fs.existsSync(ffmpegDir)) pathEntries.push(ffmpegDir);
// Dev builds: the addon's FFmpeg/GLEW/GLFW runtime DLLs live in the vcpkg install
// tree, not next to the .node — a bridge rebuild wipes any copies out of Release.
// Add that dir so the addon loads without a manual DLL copy. No-op when packaged
// (the dir doesn't exist; the DLLs are bundled alongside the .node instead).
const vcpkgBinDir = path.join(__dirname, '..', 'build', 'vcpkg_installed', 'x64-windows', 'bin');
if (fs.existsSync(vcpkgBinDir)) pathEntries.push(vcpkgBinDir);
if (process.env.PATH) pathEntries.push(process.env.PATH);
process.env.PATH = pathEntries.join(path.delimiter);

const addonPath = path.join(dllDir, 'xleth_native.node');
const xleth = require(addonPath);

// Strict-IPC opt-in: when set, an unimplemented method is a hard error instead
// of a tolerated null. CI/tests turn this on so a broken RPC wiring (stale
// binary, typo in any of the five name registries) fails loudly; local dev
// leaves it off so an un-rebuilt addon keeps limping along. See AUDIT.md Q11.
const STRICT_IPC = process.env.XLETH_STRICT_IPC === '1';

// Log each unimplemented method name at most once per process lifetime so a
// wiring mistake is visible without flooding the log on every poll/call.
const warnedMissingMethods = new Set();

// ── Waveform methods: deferred, never parallelised ──────────────────────────
// The four waveform_* RPCs (getRegionPeaks/getRawSamples/getFilePeaks/
// getClipPeaks) read g_timeline/sampleBank/audioEngine — globals nearly every
// other RPC in XlethEngineService.cpp also touches. Only the mipmap cache
// itself (WaveformMipmap.cpp) has its own internal mutex; those three globals
// have no general-purpose lock anywhere in the engine. The engine's whole
// correctness model currently rests on this process handling exactly one
// dispatch() call at a time — moving waveform work to a real background
// thread (Napi::AsyncWorker) would run its native execution CONCURRENTLY with
// whatever other RPC this process's JS thread is handling, an unguarded data
// race against every other RPC touching those globals. That is a correctness
// risk, not a performance one, and properly auditing/locking those globals
// for cross-thread access is a much larger undertaking than this fix — see
// project_timeline_viewport_perf memory.
//
// What this DOES fix, staying single-threaded: the Timeline's Phase 5 hi-res
// fetch coalescing can still land up to ~6 waveform requests in this
// process's IPC mailbox back-to-back after one pan/zoom settle. Handling
// them with a single synchronous `process.on('message', ...)` callback (as
// every other RPC still does, unchanged below) means a transport-position or
// meter poll that happens to arrive interleaved among them would sit behind
// however many of the six were queued ahead of it before its own handler
// even runs — the child process can't act on a later message while an
// earlier one's handler is still synchronously executing.
//
// Deferring JUST these four methods' actual native call via setImmediate
// fixes that without introducing concurrency: receiving the IPC message
// stays synchronous and immediate (so the next already-buffered message —
// e.g. a transport poll — gets its own handler invoked promptly, unaffected),
// and only the native call itself is pushed to the next check-phase tick.
// The four calls are still executed one at a time, in the order their
// setImmediate callbacks were scheduled — never two running at once.
//
// The method list lives in worker-dispatch-priority.js, not here, so the
// DECISION ("which methods get deferred") is unit-testable without forking a
// real child process — this file can't be imported directly (see that
// module's own comment).
const { shouldDeferMethod } = require('./worker-dispatch-priority.js');

function dispatchOne(id, method, args) {
  try {
    // Guard: if the native addon doesn't export this method yet (e.g. Phase 1
    // functions before cmake-js rebuild), it used to fail silently — which made
    // a wiring mistake look identical to "feature does nothing". Now it always
    // logs (once per method), and throws when XLETH_STRICT_IPC=1 so CI catches
    // it, while dev keeps tolerating un-rebuilt addons by returning null.
    if (typeof xleth[method] !== 'function') {
      if (!warnedMissingMethods.has(method)) {
        warnedMissingMethods.add(method);
        console.error(
          `[Worker] UNIMPLEMENTED method '${method}' — not exported by ` +
          `xleth_native.node (stale binary or name-registry mismatch). ` +
          (STRICT_IPC
            ? 'XLETH_STRICT_IPC=1 → throwing.'
            : 'Returning null (dev tolerance; set XLETH_STRICT_IPC=1 to fail hard).')
        );
      }
      if (STRICT_IPC) {
        throw new Error(`Unimplemented addon method '${method}' (XLETH_STRICT_IPC=1)`);
      }
      process.send({ id, result: null, notImplemented: true });
      return;
    }

    let result = xleth[method](...(args || []));

    // getFrameRGBA / getCurrentFrame returns { width, height, data: Buffer }.
    // Send pixel data directly — Node.js v8 serialization handles Buffer
    // natively without JSON inflation. No base64 needed.
    if ((method === 'getCurrentFrame' || method === 'getFrameRGBA') && result && result.data) {
      const buf = result.data;
      if (Buffer.isBuffer(buf) && buf.length > 0) {
        process.send({ id, frame: { w: result.width, h: result.height, data: buf } });
        return;
      }
      process.send({ id, result: { width: 0, height: 0 } });
      return;
    }

    // midi_importFull returns { metadata: string, noteData: ArrayBuffer }.
    // ArrayBuffer can't cross the process IPC boundary — convert to Buffer.
    if (method === 'midi_importFull' && result && result.noteData instanceof ArrayBuffer) {
      process.send({ id, result: { metadata: result.metadata, noteData: Buffer.from(result.noteData) } });
      return;
    }

    // midi_executeImport: noteData arrives as a real Buffer because preload.js
    // converts ArrayBuffer/TypedArray to Buffer and the fork uses
    // serialization:'advanced' which preserves Buffer identity across IPC.
    // The addon's IsBuffer check (XlethAddon.cpp) accepts it directly.
    // Return value is undefined → becomes null on the wire below.

    // getFrameBuffer returns ArrayBuffer which can't cross process boundary.
    // Convert to a Buffer copy + metadata for IPC.
    if (method === 'getFrameBuffer' && result && result.buffer) {
      const ab = result.buffer;
      const idxOffset = result.indexOffset;
      const bufSize = result.bufferSize;
      const idxView = new Int32Array(ab, idxOffset, 1);
      const currentIdx = idxView[0];
      const frameData = Buffer.from(new Uint8Array(ab, currentIdx * bufSize, bufSize));
      process.send({ id, frame: { w: result.width, h: result.height, data: frameData } });
      return;
    }

    // Float32Array / TypedArrays lose their type through IPC serialization.
    // Convert to plain Array so .length and indexing work in the renderer.
    if (ArrayBuffer.isView(result) && !Buffer.isBuffer(result)) {
      process.send({ id, result: Array.from(result) });
      return;
    }

    // Plain objects whose fields are TypedArrays (e.g. { post: Float32Array, pre: null })
    // also lose the typed-array type through JSON IPC serialization — numeric-keyed plain
    // objects with no .length arrive on the other side.  Convert each TypedArray field to
    // a plain Array so the renderer can iterate with .length / integer indexing.
    if (result && typeof result === 'object' && !Buffer.isBuffer(result)) {
      let hadTypedArray = false;
      const out = {};
      for (const [k, v] of Object.entries(result)) {
        if (ArrayBuffer.isView(v) && !Buffer.isBuffer(v)) {
          out[k] = Array.from(v);
          hadTypedArray = true;
        } else {
          out[k] = v;
        }
      }
      if (hadTypedArray) {
        process.send({ id, result: out });
        return;
      }
    }

    process.send({ id, result: result === undefined ? null : result });
  } catch (e) {
    process.send({ id, error: e.message });
  }
}

// Listen for messages from the main process via IPC (child_process.fork)
function onRequest({ id, method, args }) {
  if (shouldDeferMethod(method)) {
    // See the WAVEFORM_METHODS comment above: deferred so a burst of these
    // (Phase 5 coalesces a settle-pass down to ~6) can't hold a transport/
    // meter poll's own message hostage behind them — receiving stays
    // immediate, only the native call itself is pushed a tick later.
    setImmediate(() => dispatchOne(id, method, args));
    return;
  }
  dispatchOne(id, method, args);
}
process.on('message', onRequest);
if (process.env.XLETH_REQUEST_PIPE === '1') {
  const { REQUEST_FD, readRequests } = require('./worker-request-pipe.js');
  readRequests(new (require('net').Socket)({ fd: REQUEST_FD, readable: true, writable: false }), onRequest);
}

// Signal ready
readySignalled = true;
process.send({ ready: true });
