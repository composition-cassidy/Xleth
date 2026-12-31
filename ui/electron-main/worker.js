'use strict';

// ── Engine backend — fork addon-worker.js under system Node ──────────────────
// The addon links JUCE + FFmpeg + GLEW/GLFW and must run under system Node to
// avoid 0xFFFD0003 / 0xC0000005 crashes inside Electron's runtime. Zero-copy
// video via Windows named file mapping (shm_helper).
//
// Extracted verbatim from ui/main.js (S5 Stage 1 decomposition). This module
// owns the engine-worker lifecycle: forking addon-worker.js, the workerReady /
// addonError state, resolveSystemNodeExe, callWorker dispatch (with its 30s
// timeout), and the SILENT_METHODS log-suppression set. main.js wires it in
// via init({ log }) so all logging still lands in the shared startup.log.

const { app } = require('electron');
const path = require('path');
const fs = require('fs');
const os = require('os');
const { fork } = require('child_process');
const { runtimeResource } = require('../runtimePaths');
const { isLoadCrash, loadAgeMs } = require('./engineRecovery');
const nativeEngine = require('./nativeEngine');

// XLETH_ENGINE_HOST=native runs the engine in xleth-engine.exe instead of under
// Node (docs/ENGINE_HOST_PLAN.md, Stage 2). Anything else is the Node host.
const NATIVE_HOST = process.env.XLETH_ENGINE_HOST === 'native';

// Injected by main.js (init) — the shared startup.log logger.
let log = (msg) => { process.stdout.write(String(msg) + '\n'); };

// Injected by main.js (init): called when a worker that had been ready dies
// without XLETH having asked it to stop.
let onUnexpectedExit = null;
// Injected by main.js (init): told about every call the engine answered.
let onReply = null;
let stopping = false; // killWorker() was called: the next exit is ours

function init(deps) {
  if (deps && typeof deps.log === 'function') log = deps.log;
  if (deps && typeof deps.onUnexpectedExit === 'function') onUnexpectedExit = deps.onUnexpectedExit;
  if (deps && typeof deps.onReply === 'function') onReply = deps.onReply;
}

function workerPathEnv(entries) {
  const pathEntries = entries.filter(Boolean);
  if (app.isPackaged) {
    const systemRoot = process.env.SystemRoot || 'C:\\Windows';
    pathEntries.push(path.join(systemRoot, 'System32'), systemRoot);
  } else if (process.env.PATH) {
    pathEntries.push(process.env.PATH);
  }
  return pathEntries.join(path.delimiter);
}

let workerReady = false;
let addonError = null;

let worker = null;
let nextMsgId = 1;
const pending = new Map();

// P2 (docs/PLUGIN_HOSTING_LOG.md): the engine keeps
// %APPDATA%\Xleth\plugin-load-inflight.json on disk around every third-party
// plugin load. If the worker dies while that file names its pid, the plugin it
// was loading is what killed it.
let lastExitPlugin = null; // { plugin, vendor, phase } of the last engine death, or null

function pluginLoadInflightFile() {
  return path.join(app.getPath('appData'), 'Xleth', 'plugin-load-inflight.json');
}

function readPluginLoadInflight(workerPid) {
  try {
    const file = pluginLoadInflightFile();
    if (!fs.existsSync(file)) return null;
    const crumb = JSON.parse(fs.readFileSync(file, 'utf8'));
    if (!crumb || typeof crumb.name !== 'string') return null;
    if (workerPid && crumb.pid && crumb.pid !== workerPid) {
      log(`[PluginHost] load breadcrumb belongs to pid ${crumb.pid}, not the worker (${workerPid}) - ignored`);
      return null;
    }
    return crumb;
  } catch (err) {
    log(`[PluginHost] could not read plugin-load-inflight.json: ${err.message}`);
    return null;
  }
}

// node/xleth-host/node.exe is node.exe re-stamped with the XLETH icon and name
// (ui/scripts/brand-engine-host.cjs). The worker owns the audio device, so the
// exe it runs under is what Volume Mixer / Task Manager show. Prefer it over a
// plain node.exe in both packaged and dev runs. It must keep the node.exe
// filename: the addon's N-API imports name "node.exe", and a renamed host
// binds them to a second Node loaded from disk and crashes on require().
function brandedEngineHost() {
  if (process.platform !== 'win32') return null;
  const p = runtimeResource('node', 'xleth-host', 'node.exe');
  return fs.existsSync(p) ? p : null;
}

function resolveSystemNodeExe() {
  if (process.env.XLETH_NODE_EXE) return process.env.XLETH_NODE_EXE;
  const branded = brandedEngineHost();
  if (branded) return branded;
  if (app.isPackaged) {
    // The branded copy is the only Node that ships; return its path even when
    // missing so the fork error names the real file.
    return runtimeResource('node', 'xleth-host', 'node.exe');
  }
  try {
    const { execFileSync } = require('child_process');
    const lookup = process.platform === 'win32' ? 'where' : 'which';
    const out = execFileSync(lookup, ['node'], { encoding: 'utf8', stdio: ['ignore', 'pipe', 'ignore'] });
    const first = out.split(/\r?\n/).map(s => s.trim()).find(Boolean);
    if (first && fs.existsSync(first)) return first;
  } catch (_) { /* fall through */ }
  if (process.platform === 'win32') {
    const candidates = [
      'C:\\Program Files\\nodejs\\node.exe',
      'C:\\Program Files (x86)\\nodejs\\node.exe',
      path.join(os.homedir(), 'AppData', 'Roaming', 'nvm', 'nodejs', 'node.exe'),
      path.join(os.homedir(), 'scoop', 'apps', 'nodejs', 'current', 'node.exe'),
    ];
    for (const c of candidates) {
      if (fs.existsSync(c)) return c;
    }
  }
  return process.platform === 'win32' ? 'node.exe' : 'node';
}

// High-frequency polling methods — suppress routine logs for these
// Timeline mutation/query methods fired at interactive/drag rates (clip
// moves, resizes, note edits, viewport clip/track/pattern fetches). Logging
// every one of these used to serialize the full result payload — multiple
// megabytes for timeline_getClips on a large project — on every call.
const SILENT_TIMELINE_METHODS = [
  'timeline_getClips', 'timeline_getClipsOnTrack', 'timeline_getClipsInRange',
  'timeline_getTracks', 'timeline_getTrackLayout', 'timeline_getPatternBlocks',
  'timeline_addClipsBatch', 'timeline_moveClipsBatch', 'timeline_removeClipsBatch', 'timeline_pasteClipsBatch',
  'timeline_moveClip', 'timeline_resizeClip', 'timeline_resizeClipLeft', 'timeline_stretchClip', 'timeline_stretchClipLeft',
  'timeline_movePatternBlock', 'timeline_resizePatternBlock', 'timeline_resizePatternBlockLeft',
  'timeline_beginClipControlEdit', 'timeline_previewClipControlEdit', 'timeline_commitClipControlEdit', 'timeline_cancelClipControlEdit',
  'timeline_moveNote', 'timeline_resizeNote', 'timeline_moveNotesBatch', 'timeline_resizeNotesBatch', 'timeline_addNotesBatch', 'timeline_editPatternNotes', 'timeline_quantizeClipsBatch',
  'timeline_previewNote', 'timeline_previewNoteOff', 'timeline_previewAllNotesOff', 'timeline_getPatternAuditionState',
];
const SILENT_METHODS = new Set([
  'getFrameRGBA', 'getCurrentFrame', 'getFrameBuffer', 'getTransportState', 'audio_getAllPeaks', 'audio_getRealtimeDiagnostics', 'audio_getAudioPerformanceTelemetry', 'getAudioPerformanceTelemetry', 'audio_setTrackVolume', 'audio_setTrackPan', 'audio_setTrackSpread', 'audio_setMasterVolume', 'audio_getMasterLoudness', 'cache_getWorldActiveJobs',
  ...SILENT_TIMELINE_METHODS,
  // Polled every few seconds by the video panel's proxy-migration badge.
  'proxy_getStatus',
  // Polled while the plugin loading screen waits for an editor window.
  'audio_getPluginEditorStatus',
]);

// Summarizes an IPC value for logging WITHOUT serializing a large payload —
// JSON.stringify(result).slice(0, 80) used to walk a multi-MB clips array
// just to throw 99.99% of it away. Size is checked (array length / key
// count) BEFORE stringifying, so a small object still gets its familiar
// truncated-JSON preview while a large one is reported as shape only.
function summarizeResult(value, maxLen = 80) {
  if (value === null || value === undefined) return String(value);
  if (Array.isArray(value)) {
    if (value.length > 8) return `array(${value.length})`;
    try {
      const s = JSON.stringify(value);
      return s.length > maxLen ? s.slice(0, maxLen) + '…' : s;
    } catch { return `array(${value.length})`; }
  }
  if (typeof value === 'object') {
    const keys = Object.keys(value);
    if (keys.length > 8) return `object(${keys.length} keys)`;
    try {
      const s = JSON.stringify(value);
      return s.length > maxLen ? s.slice(0, maxLen) + '…' : s;
    } catch { return `object(${keys.length} keys)`; }
  }
  const s = String(value);
  return s.length > maxLen ? s.slice(0, maxLen) + '…' : s;
}
// Last known transport state — only log when it actually changes
let lastTransportStateStr = null;

// Per-frame / per-voice / per-sample debug prints the engine emits to stderr.
// They are pure diagnostics (some gated behind XLETH_DEBUG, some unconditional)
// and, at playback rates, drown out everything useful. Drop them at the
// forwarding boundary so the console/startup.log stay readable. Real engine
// errors carry other tags and pass through untouched. To see them again,
// remove a tag from this list (or clear it).
const NOISY_ENGINE_TAGS = [
  '[VoiceExit]', '[VoiceWrite]', '[ProcVoice]', '[PatternTrig]', '[NoteOffDiag]',
  '[RenderClock]', '[FrameCollector]', '[RenderFrameCache]', '[Compositor]',
  '[VisualFX]', '[RenderDecoder]',
];
function isNoisyEngineLine(line) {
  return NOISY_ENGINE_TAGS.some((tag) => line.includes(tag));
}

async function startWorker() {
  const bridgeDir = runtimeResource('bridge');
  const ffmpegDir = runtimeResource('ffmpeg');

  const workerPath = runtimeResource('worker', 'addon-worker.js');
  const nativeExe = path.join(bridgeDir, 'xleth-engine.exe');
  const nodeExe = NATIVE_HOST ? null : resolveSystemNodeExe();
  log(NATIVE_HOST ? `[Engine] native host — ${nativeExe}` : `[Engine] fork mode — ${nodeExe} ${workerPath}`);
  log(`[Runtime] app.isPackaged=${app.isPackaged}`);
  log(`[Runtime] process.resourcesPath=${process.resourcesPath}`);
  log(`[Runtime] bridgeDir=${bridgeDir}`);
  log(`[Runtime] ffmpegDir=${ffmpegDir}`);

  if (!NATIVE_HOST && !fs.existsSync(nodeExe)) {
    addonError = `Node.js executable not found: ${nodeExe}. Set XLETH_NODE_EXE or install Node to a standard location.`;
    log(`[startWorker] ${addonError}`);
    workerReady = false;
    throw new Error(addonError);
  }
  if (!fs.existsSync(bridgeDir)) {
    addonError = `Bridge addon not built — ${bridgeDir} is missing. Run: build bridge-clean`;
    log(`[startWorker] ${addonError}`);
    workerReady = false;
    throw new Error(addonError);
  }
  const engineFile = NATIVE_HOST ? nativeExe : path.join(bridgeDir, 'xleth_native.node');
  if (!fs.existsSync(engineFile)) {
    addonError = NATIVE_HOST
      ? `XLETH_ENGINE_HOST=native is set, but ${engineFile} is missing. Run: build bridge`
      : `Bridge addon binary missing: ${engineFile}. Run: build bridge-clean`;
    log(`[startWorker] ${addonError}`);
    workerReady = false;
    throw new Error(addonError);
  }

  return new Promise((resolve, reject) => {
    worker = NATIVE_HOST ? nativeEngine.startNativeEngine(nativeExe, {
      cwd: bridgeDir,
      env: {
        ...process.env,
        XLETH_BRIDGE_DIR: bridgeDir,
        XLETH_FFMPEG_DIR: ffmpegDir,
        // Dev builds keep the FFmpeg DLLs in the vcpkg tree, see addon-worker.js.
        PATH: workerPathEnv([bridgeDir, ffmpegDir,
          !app.isPackaged && path.join(bridgeDir, '..', '..', '..', 'build', 'vcpkg_installed', 'x64-windows', 'bin')]),
      },
    }) : fork(workerPath, [], {
      stdio: ['ignore', 'pipe', 'pipe', 'ipc'],
      execPath: nodeExe,
      cwd: bridgeDir,
      env: {
        ...process.env,
        ELECTRON_RUN_AS_NODE: undefined,
        XLETH_BRIDGE_DIR: bridgeDir,
        XLETH_FFMPEG_DIR: ffmpegDir,
        PATH: workerPathEnv([bridgeDir, ffmpegDir]),
      },
      serialization: 'advanced',
    });
    // Forward C++ stdout/stderr into startup.log so proxy/engine logs are visible
    worker.stdout.on('data', (chunk) => {
      const lines = chunk.toString().split(/\r?\n/);
      for (const line of lines) { if (line && !isNoisyEngineLine(line)) log(`[engine] ${line}`); }
    });
    worker.stderr.on('data', (chunk) => {
      const lines = chunk.toString().split(/\r?\n/);
      for (const line of lines) { if (line && !isNoisyEngineLine(line)) log(`[engine:err] ${line}`); }
    });
    let resolved = false;
    let wasReady = false; // not workerReady: a call sent to a dying engine clears that before 'exit'

    // Belt-and-braces against a worker that starts but never reports in.
    // startWorker() only settles on 'ready' / 'exit' / 'error'; a child whose
    // module load dies without exiting (its uncaughtException handler swallows
    // the error, and the open IPC channel keeps its event loop alive) produces
    // none of the three, so this Promise would stay pending forever and the
    // splash screen would hang with no error anywhere on screen. Bound the
    // wait, and let the boot path's catch close the splash and report it.
    const READY_TIMEOUT_MS =
      Number(process.env.XLETH_WORKER_READY_TIMEOUT_MS) || 90_000;
    const readyTimer = setTimeout(() => {
      if (resolved) return;
      resolved = true;
      workerReady = false;
      addonError =
        `Engine worker did not signal ready within ${Math.round(READY_TIMEOUT_MS / 1000)}s ` +
        `— see startup.log for the worker's own [engine:err] output.`;
      log(`[Worker] ${addonError}`);
      try { worker?.kill(); } catch { /* already gone */ }
      reject(new Error(addonError));
    }, READY_TIMEOUT_MS);

    worker.on('message', (msg) => {
      if (msg && msg.ready) {
        workerReady = true;
        wasReady = true;
        addonError = null;
        log('[Worker] ready');
        if (!resolved) { resolved = true; clearTimeout(readyTimer); resolve(); }
        return;
      }
      if (msg && typeof msg.id === 'number') {
        const p = pending.get(msg.id);
        if (!p) return;
        pending.delete(msg.id);
        if (msg.error) { p.reject(new Error(msg.error)); return; }
        if (msg.notImplemented) { p.reject(new Error('notImplemented')); return; }
        if (msg.frame) { p.resolve({ width: msg.frame.w, height: msg.frame.h, pixels: msg.frame.data }); return; }
        p.resolve(msg.result === undefined ? null : msg.result);
      }
    });
    worker.on('exit', (code) => {
      log(`[Worker] exited code=${code}`);
      workerReady = false;
      const crumb = readPluginLoadInflight(worker?.pid);
      // The engine quarantines whatever plugin a leftover breadcrumb names at its
      // next start. Remove it when this exit was not that plugin's doing.
      const blamed = !!crumb && isLoadCrash({ code, stopping, ageMs: loadAgeMs(crumb) });
      if (crumb && !blamed) {
        log(`[PluginHost] engine was stopped ${Math.round(loadAgeMs(crumb))} ms into loading ${crumb.name} - not blamed, no quarantine`);
        try { fs.unlinkSync(pluginLoadInflightFile()); } catch (e) { log(`[PluginHost] could not clear the load breadcrumb: ${e.message}`); }
      }
      if (crumb) {
        lastExitPlugin = { plugin: crumb.name, vendor: crumb.vendor || '', phase: crumb.phase || '' };
        const by = lastExitPlugin.vendor ? ` by ${lastExitPlugin.vendor}` : '';
        addonError = `XLETH's engine stopped while loading ${crumb.name}${by} ` +
          `(${lastExitPlugin.phase || 'load'}, exit code ${code})`;
        log(`[PluginHost] ${addonError}`);
      } else {
        lastExitPlugin = null;
        addonError = `worker exited (code ${code})`;
      }
      const makeExitError = () => {
        const err = new Error(addonError);
        if (lastExitPlugin) Object.assign(err, lastExitPlugin);
        return err;
      };
      for (const p of pending.values()) p.reject(makeExitError());
      pending.clear();
      if (!resolved) { resolved = true; clearTimeout(readyTimer); reject(makeExitError()); }
      if (wasReady && !stopping && onUnexpectedExit) {
        try { onUnexpectedExit({ code, plugin: lastExitPlugin, blamed }); }
        catch (e) { log(`[Worker] onUnexpectedExit failed: ${e.message}`); }
      }
    });
    worker.on('error', (err) => {
      log(`[Worker] spawn error: ${err.message}`);
      workerReady = false;
      addonError = err.message;
      if (!resolved) { resolved = true; clearTimeout(readyTimer); reject(err); }
    });
  });
}

// XLETH_PERF only (perf.js): told about every engine call.
let onCall = null;
function observeCalls(fn) { onCall = fn; }

// Dispatches to the engine worker. Returns a Promise.
function callWorker(method, args = []) {
  if (!workerReady) {
    return Promise.reject(new Error('Engine not ready: ' + (addonError || 'starting')));
  }
  if (!SILENT_METHODS.has(method)) {
    log(`[IPC] → ${method}(${args.map(a => typeof a === 'object' ? summarizeResult(a) : a).join(', ')})`);
  }
  const id = nextMsgId++;
  const reply = new Promise((resolve, reject) => {
    const timer = setTimeout(() => {
      pending.delete(id);
      reject(new Error(`Engine command timed out: ${method}`));
    }, 30_000);
    pending.set(id, {
      resolve: (result) => {
        clearTimeout(timer);
        if (method === 'getTransportState') {
          const str = JSON.stringify(result);
          if (str !== lastTransportStateStr) {
            log(`[IPC] transport changed: ${str}`);
            lastTransportStateStr = str;
          }
        } else if (!SILENT_METHODS.has(method)) {
          log(`[IPC] ← result (${method}): ${summarizeResult(result)}`);
        }
        if (onReply) {
          try { onReply(method, args, result); }
          catch (e) { log(`[Worker] onReply failed: ${e.message}`); }
        }
        resolve(result);
      },
      reject: (err) => {
        clearTimeout(timer);
        log(`[IPC] ← error (${method}): ${err.message}`);
        reject(err);
      },
    });
    worker.send({ id, method, args });
  });
  if (onCall) onCall(method, reply, worker);
  return reply;
}

// ── State accessors for main.js ───────────────────────────────────────────────
// main.js used to read/write these as module-level variables; after the
// extraction they live here and main.js goes through these accessors.

function isWorkerReady() { return workerReady; }
function getAddonError() { return addonError; }
function setAddonError(msg) { addonError = msg; }
function killWorker() { stopping = true; worker?.kill(); }
// The Windows file mapping the preview frames go through. The Node host keeps the
// fixed name it always had, which two open copies of XLETH share.
function getFrameShmName() { return NATIVE_HOST ? `XlethFrameBuffer-${worker.pid}` : 'XlethFrameBuffer'; }
// Engine calls sent and not yet answered. main.js reads this to tell when a
// freshly mounted workspace has finished its start-up burst of queries.
function getPendingCount() { return pending.size; }
// { plugin, vendor, phase } when the last worker exit happened mid plugin load.
function getLastExitPlugin() { return lastExitPlugin; }

module.exports = {
  init,
  startWorker,
  callWorker,
  observeCalls,
  isWorkerReady,
  getAddonError,
  setAddonError,
  killWorker,
  getFrameShmName,
  getPendingCount,
  getLastExitPlugin,
};
