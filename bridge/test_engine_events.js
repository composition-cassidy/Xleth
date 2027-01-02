'use strict';
//
// bridge/test_engine_events.js — a UI that is not Electron. It follows ENGINE_API.md
// and nothing else: starts xleth-engine.exe, opens a project, plays, seeks, exports,
// and watches every event arrive. Then it does the same badly: it stops reading, never
// acknowledges, and hangs up in the middle.
//
//   node bridge/test_engine_events.js
//
// A third-party plugin is needed for plugin:loading and plugin:editors. Name one the
// user has scanned, or those two are skipped:  set XLETH_TEST_PLUGIN=TAL-Chorus-LX
//
const assert = require('assert');
const crypto = require('crypto');
const fs = require('fs');
const net = require('net');
const os = require('os');
const path = require('path');
const { spawn, spawnSync } = require('child_process');
const { once } = require('events');
const { encode, MessageReader, PROTOCOL_VERSION } = require('../ui/electron-main/engineWire');

const DIR = path.resolve(__dirname, 'build', 'Release');
const EXE = path.join(DIR, 'xleth-engine.exe');
const FFMPEG = path.resolve(__dirname, '../vendor/ffmpeg/bin/ffmpeg.exe');
for (const file of [EXE, FFMPEG]) if (!fs.existsSync(file)) { console.log(`[SKIP] ${file} not found`); process.exit(0); }

const SHM = path.resolve(__dirname, '../shm_helper/build/Release/shm_helper.node');
const shm = fs.existsSync(SHM) ? require(SHM) : null;

const PPQ = 960;
const ALL = ['transport', 'export:progress', 'video-export:progress', 'proxy:progress', 'clips:rendering',
  'project:dirty', 'plugin:editors', 'plugin:loading', 'preview:memory', 'engine:error'];
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth-events-'));

class Engine {
  constructor() {
    this.events = [];        // { ev, data, at }
    this.acknowledge = true;
    this.calls = new Map();
    this.lastId = 0;
  }

  async start() {
    const pipe = `\\\\.\\pipe\\xleth-events-test-${crypto.randomUUID()}`;
    const token = crypto.randomBytes(32).toString('hex');
    this.child = spawn(EXE, [], {
      env: { ...process.env, XLETH_ENGINE_PIPE: pipe, XLETH_ENGINE_TOKEN: token,
        PATH: [DIR, path.resolve(__dirname, '../build/vcpkg_installed/x64-windows/bin'), process.env.PATH].join(';') },
      stdio: ['ignore', 'pipe', 'pipe'], windowsHide: true,
    });
    this.log = '';
    for (const s of [this.child.stdout, this.child.stderr]) s.on('data', (d) => { this.log = (this.log + d).slice(-20_000); });
    this.exited = once(this.child, 'exit').then(([code]) => code);
    for (let tries = 0; ; tries += 1) {
      this.socket = net.connect(pipe);
      try { await once(this.socket, 'connect'); break; } catch (err) { if (tries > 500) throw err; }
      await sleep(10);
    }
    this.socket.on('error', () => {});
    const reader = new MessageReader((m) => this.onMessage(m));
    this.socket.on('data', (d) => reader.push(d));
    const ready = new Promise((r) => { this.onReady = r; });
    this.socket.write(encode({ token, v: PROTOCOL_VERSION }));
    await ready;
    return this;
  }

  onMessage(m) {
    if (m.ev === 'ready') { this.onReady(); return; }
    if (m.ev) {
      this.events.push({ ev: m.ev, n: m.n, data: m.d, at: performance.now() });
      if (this.acknowledge) this.socket.write(encode({ ack: m.n }));
      return;
    }
    const { resolve, reject } = this.calls.get(m.id);
    this.calls.delete(m.id);
    if (m.e !== undefined) reject(new Error(m.e)); else resolve(m.r);
  }

  call(method, ...args) {
    this.lastId += 1;
    const id = this.lastId;
    const reply = new Promise((resolve, reject) => this.calls.set(id, { resolve, reject }));
    this.socket.write(encode({ id, m: method, a: args }));
    return reply;
  }

  of(name) { return this.events.filter((e) => e.ev === name).map((e) => e.data); }
  last(name) { return this.of(name).at(-1); }

  // Waits for an event that is already here or still to come.
  async until(name, is, ms = 10_000) {
    for (const end = Date.now() + ms; Date.now() < end; await sleep(5)) {
      const hit = this.of(name).find(is);
      if (hit) return hit;
    }
    throw new Error(`no such ${name} within ${ms} ms; the last one was ${JSON.stringify(this.last(name))}`);
  }

  async close() {
    await this.call('shutdown');
    this.socket.destroy();
    assert.strictEqual(await Promise.race([this.exited, sleep(8000).then(() => 'still running')]), 0, 'the engine ends with its UI');
  }
}

// PreviewMemory.h's recipe in JavaScript. A C++ UI uses that header's read().
class Preview {
  constructor({ name, bytes }) {
    this.handle = shm.openSharedMemory(name, bytes);
    this.header = new Uint8Array(160);
    this.shown = 0n;
  }

  look() {
    shm.readBytes(this.handle, this.header, 0, 160);
    const h = new DataView(this.header.buffer);
    assert.deepStrictEqual([h.getUint32(0, true), h.getUint32(4, true)], [0x564C5058, 1]);
    const newest = h.getBigUint64(16, true);
    if (newest === 0n || newest === this.shown) return null;
    const at = 32 + Number(newest % 2n) * 64;
    const sequence = h.getUint32(at, true);
    if (sequence & 1) return null;
    const stride = h.getUint32(at + 12, true), height = h.getUint32(at + 8, true);
    const pixels = Buffer.alloc(stride * height);
    shm.readBytes(this.handle, pixels, Number(h.getBigUint64(at + 24, true)), pixels.length);
    if (shm.readInt32(this.handle, at) >>> 0 !== sequence) return null;   // torn
    this.shown = newest;
    return { frame: newest, width: h.getUint32(at + 4, true), height, format: h.getUint32(at + 16, true), pixels,
      publishedNs: h.getBigInt64(at + 40, true), seconds: h.getFloat64(at + 48, true) };
  }

  async until(is, ms = 5000) {
    let last = null;
    for (const end = Date.now() + ms; Date.now() < end; await sleep(4)) {
      const picture = this.look();
      if (!picture) continue;
      last = picture;
      if (is(picture)) return picture;
    }
    throw new Error(`no such picture; the last one showed ${last?.seconds} s, ${last?.width}x${last?.height}`);
  }
}

function makeVideo() {
  const file = path.join(tmp, 'clip.mp4');
  const r = spawnSync(FFMPEG, ['-v', 'error', '-y', '-f', 'lavfi', '-i', 'testsrc2=size=640x360:rate=30:duration=6',
    '-f', 'lavfi', '-i', 'sine=frequency=330:duration=6:sample_rate=48000', '-c:v', 'libx264', '-preset', 'veryfast',
    '-pix_fmt', 'yuv420p', '-c:a', 'aac', '-shortest', file]);
  assert.strictEqual(r.status, 0, String(r.stderr));
  return file;
}

// A saved project with one video clip on it.
async function makeProject(engine, video, dir) {
  await engine.call('project_create', dir, 'Events');
  const sourceId = await engine.call('project_importSource', video);
  const regionId = await engine.call('timeline_addRegion', { name: 'R', label: 'R', sourceId, startTime: 0, endTime: 6 });
  await engine.call('audio_loadRegionAudio', regionId);
  const trackId = await engine.call('timeline_addTrack', { name: 'T', volume: 0.1, order: 0 });
  await engine.call('timeline_addClip', { trackId, regionId, positionTicks: 0, durationTicks: 8 * PPQ, velocity: 1 });
  await engine.call('timeline_setGridLayout', { columns: 1, rows: 1, previewFps: 30, gapScale: 0, canvasWidth: 1920, canvasHeight: 1080,
    fullscreenLayers: [{ trackId, opacity: 1, zOrder: 0, placement: 'behind', box: { x: 0, y: 0, w: 1, h: 1 } }] });
  assert.strictEqual(await engine.call('project_save'), true);
  return { trackId, regionId };
}

const videoExport = (name, more = {}) => ({ outputPath: path.join(tmp, name), videoCodec: 'mpeg4', videoMode: 'software',
  width: 320, height: 180, fpsNum: 30, fpsDen: 1, startBeat: 0, endBeat: 8, ...more });
const audioExport = (name) => ({ outputPath: path.join(tmp, name), format: 'wav', sampleRate: 48000, bitDepth: 24, startBeat: 0, endBeat: 8 });

const tests = {
  'every event, for a UI that keeps up': async ({ video, project }) => {
    const e = await new Engine().start();
    await assert.rejects(e.call('events_subscribe', ['transport', 'meters']), /no such event "meters"/);
    assert.deepStrictEqual(await e.call('events_subscribe', ALL), [...ALL].sort());
    assert.strictEqual(await e.call('initialize'), true);
    const { trackId, regionId } = await makeProject(e, video, project);
    await e.until('proxy:progress', (p) => p.pending > 0 || p.running > 0 || p.total > 0);

    // The state as it is now, without anything having to change first.
    await e.until('transport', (t) => t.isPlaying === false);
    await e.until('project:dirty', (p) => p.dirty === false);

    await e.call('project_load', project);
    e.events.length = 0;

    await e.call('play');
    await e.until('transport', (t) => t.isPlaying && t.positionBeats > 1);
    const moving = e.of('transport').filter((t) => t.isPlaying);
    assert.ok(moving.length >= 8, `${moving.length} positions in half a second`);
    assert.ok(moving.every((t, i) => i === 0 || t.timeNs > moving[i - 1].timeNs), 'each says when it was true');
    await e.call('stop');
    await e.until('transport', (t) => t.isPlaying === false);

    await e.call('transport_seek', 3);
    await e.until('transport', (t) => Math.abs(t.rawPositionBeats - 3) < 0.01);
    await sleep(200);
    e.events.length = 0;
    await sleep(500);
    assert.deepStrictEqual(e.events.filter((x) => x.ev === 'transport'), [], 'nothing is sent while nothing changes');

    await e.call('timeline_addClip', { trackId, regionId, positionTicks: 8 * PPQ, durationTicks: 4 * PPQ,
      velocity: 1, stretchRatio: 1.5, stretchMethod: 5 });   // WORLD: has to be rendered
    await e.until('project:dirty', (p) => p.dirty === true);
    await e.until('clips:rendering', (c) => c.clipIds.length > 0);
    await e.until('clips:rendering', (c) => c.clipIds.length === 0);
    await e.call('project_save');
    await e.until('project:dirty', (p) => p.dirty === false);

    for (const [method, name, config, done] of [
      ['audio_exportStart', 'export:progress', audioExport('a.wav'), (p) => p.phase === 'done'],
      ['video_exportStart', 'video-export:progress', videoExport('v.mp4'), (p) => p.complete],
    ]) {
      for (let round = 1; round <= 2; round += 1) {   // the second ends in the same state as the first
        e.events.length = 0;
        assert.strictEqual(await e.call(method, config), true);
        const from = e.events.length;
        const end = await e.until(name, (p) => !p.running, 60_000);
        assert.ok(done(end), `${name}: ${JSON.stringify(end)}`);
        const since = e.events.slice(from).filter((x) => x.ev === name);
        assert.ok(since.slice(0, -1).every((x) => x.data.running), `${name}: nothing old after the start's reply`);
        assert.ok(fs.statSync(config.outputPath).size > 1000);
      }
    }

    await e.call('diag_stallAudioDevice');
    const error = await e.until('engine:error', (x) => x.code === 'audio-device');
    assert.match(error.message, /stopped/);

    const wantedPlugin = process.env.XLETH_TEST_PLUGIN;
    if (wantedPlugin) {
      const { entries } = await e.call('audio_getPluginLibrary');
      const { stableId } = entries.find((p) => p.name === wantedPlugin);
      const { nodeId } = await e.call('audio_addEffect', trackId, stableId, 0);
      const loading = await e.until('plugin:loading', (p) => p.loading);
      assert.strictEqual(loading.name, wantedPlugin);
      await e.until('plugin:loading', (p) => !p.loading);
      await e.call('audio_openPluginEditor', trackId, nodeId);
      await e.until('plugin:editors', (p) => p.editors.some((x) => x.nodeId === nodeId && x.status === 'open'), 60_000);
      await e.call('audio_closePluginEditor', trackId, nodeId);
      await e.until('plugin:editors', (p) => p.editors.length === 0);
    } else console.log('        plugin:loading and plugin:editors not checked: XLETH_TEST_PLUGIN is not set');
    await e.close();
  },

  'the preview memory': async ({ project }) => {
    if (!shm) { console.log('        not checked: shm_helper.node is not built'); return; }
    const e = await new Engine().start();
    await e.call('events_subscribe', ALL);
    await e.call('initialize');
    if (!(await e.call('diag_getVisualPreviewDiagnostic')).compositorReady) { await e.close(); return; }
    const memory = await e.call('preview_openMemory');
    assert.deepStrictEqual(e.last('preview:memory'), memory);
    assert.deepStrictEqual(await e.call('preview_openMemory'), memory, 'a second call changes nothing');
    const preview = new Preview(memory);
    await e.call('project_load', project);

    const drawn = (p) => p.pixels.some((b) => b !== 0 && b !== 255);

    await e.call('play');
    await preview.until(drawn);   // black until the video file is open
    const seen = [];
    for (let i = 0; i < 12; i += 1) seen.push(await preview.until((p) => p.seconds >= 0));
    const t = await e.call('getTransportState');
    await e.call('stop');
    assert.ok(seen.every((p, i) => i === 0 || (p.frame > seen[i - 1].frame && p.seconds > seen[i - 1].seconds
      && p.publishedNs > seen[i - 1].publishedNs)), 'numbers and times rise');
    assert.ok(Math.abs(seen.at(-1).seconds - t.positionMs / 1000) < 0.25, `${seen.at(-1).seconds} s, playhead ${t.positionMs} ms`);
    assert.ok(seen.every((p) => p.width === 960 && p.height === 540 && p.format === 1));

    // A new size by itself: the engine says so, and draws again without being asked.
    await e.call('timeline_setPreviewResolutionScale', 0.5);
    const now = await e.until('preview:memory', (m) => m.width === 480);
    assert.deepStrictEqual(now, { ...memory, width: 480, height: 270 });
    const small = await preview.until((p) => p.width === 480 && drawn(p));
    assert.ok(small.height === 270 && small.pixels.length === 480 * 270 * 4);
    await e.close();
  },

  'settings in one call, seeks that draw, exports nobody watches': async ({ project }) => {
    const e = await new Engine().start();
    await assert.rejects(e.call('engine_configure', {}), /not initialised/);
    await e.call('initialize');
    const device = await e.call('audio_getDeviceInfo');
    const size = device.bufferSizes.includes(1024) ? 1024 : device.bufferSize;
    // The worst order: the mode before the scale that would switch it off, the device last.
    const { ok, errors } = await e.call('engine_configure', { previewResolutionAutoMode: true, previewResolutionScale: 0.5,
      audioBufferSize: size, audioSampleRate: device.sampleRate, previewEffectsBypass: false, previewPosterMode: null,
      proxyCodec: 'h264', previewProxyHeight: 480, globalFormantPreserve: true, audioOutputDevice: device.outputDevice });
    assert.deepStrictEqual({ ok, errors }, { ok: true, errors: {} });
    assert.strictEqual(await e.call('timeline_getPreviewResolutionScale'), 0.5);
    assert.strictEqual(await e.call('timeline_getPreviewProxyHeight'), 480);
    assert.strictEqual(await e.call('engine_getGlobalFormantPreserve'), true);
    const set = await e.call('audio_getDeviceInfo');
    assert.deepStrictEqual([set.outputDevice, set.bufferSize, set.sampleRate], [device.outputDevice, size, device.sampleRate]);

    const bad = await e.call('engine_configure', { audioBufferSize: 'big', proxyCodec: 'av1', theme: 'dark',
      audioOutputDevice: 'No such device', previewResolutionScale: 1 });
    assert.strictEqual(bad.ok, false);
    assert.deepStrictEqual(Object.keys(bad.errors).sort(), ['audioBufferSize', 'audioOutputDevice', 'proxyCodec', 'theme']);
    assert.strictEqual(await e.call('timeline_getPreviewResolutionScale'), 1, 'the good ones still count');
    assert.strictEqual((await e.call('audio_getDeviceInfo')).outputDevice, device.outputDevice);

    if (!shm || !(await e.call('diag_getVisualPreviewDiagnostic')).compositorReady) { await e.close(); return; }
    const preview = new Preview(await e.call('preview_openMemory'));
    await e.call('project_load', project);
    const bpm = await e.call('timeline_getBPM');
    const drawn = (p) => p.pixels.some((b) => b !== 0 && b !== 255);
    for (const beat of [1, 5, 2.5]) {
      await e.call('transport_seek', beat);
      const p = await preview.until((x) => Math.abs(x.seconds - beat * 60 / bpm) < 0.001 && drawn(x));
      assert.ok(p, `beat ${beat}`);
    }
    // As Electron does: ask for the picture, then seek. One picture, not two.
    const before = (await e.call('diag_getVisualPreviewDiagnostic')).stoppedPreview.latestSeq;
    await e.call('video_requestPreviewFrameAtTimelinePosition', { beat: 4 });
    await e.call('transport_seek', 4);
    assert.strictEqual((await e.call('diag_getVisualPreviewDiagnostic')).stoppedPreview.latestSeq, before + 1);
    await assert.rejects(e.call('transport_seek', NaN), /finite/);
    await preview.until((x) => Math.abs(x.seconds - 4 * 60 / bpm) < 0.001 && drawn(x));

    // Nobody subscribed, nobody asks. A seek during the export draws nothing; its picture comes after.
    assert.strictEqual(await e.call('video_exportStart', videoExport('unwatched.mp4')), true);
    await e.call('transport_seek', 2);
    await preview.until((x) => Math.abs(x.seconds - 2 * 60 / bpm) < 0.001 && drawn(x), 20_000);
    assert.ok(fs.statSync(path.join(tmp, 'unwatched.mp4')).size > 1000);
    await e.close();
  },

  'a UI that stops reading gets one old value, then only the newest': async ({ project }) => {
    const e = await new Engine().start();
    await e.call('initialize');
    await e.call('project_load', project);
    await e.call('events_subscribe', ALL);
    await e.call('play');
    await e.until('transport', (t) => t.isPlaying);
    e.socket.pause();
    await sleep(2500);
    const from = e.events.length;
    e.socket.resume();
    const state = e.call('getTransportState');
    const now = await state;
    await sleep(100);
    // What was on its way when the UI stopped, and then the present.
    const late = e.events.slice(from).filter((x) => x.ev === 'transport').map((x) => x.data.positionBeats);
    const old = late.filter((beat) => beat < now.positionBeats - 1);
    assert.ok(old.length <= 1, `old positions: ${old}`);
    assert.ok(late.some((beat) => Math.abs(beat - now.positionBeats) < 0.5), `${late} but the playhead is at ${now.positionBeats}`);
    await e.close();
  },

  'a UI that never acknowledges costs the engine nothing': async ({ project }) => {
    const e = await new Engine().start();
    e.acknowledge = false;
    await e.call('initialize');
    await e.call('project_load', project);
    await e.call('events_subscribe', ALL);
    await e.call('play');
    let slowest = 0;
    for (const end = Date.now() + 2000; Date.now() < end;) {
      const t0 = performance.now();
      await e.call('getTransportState');
      slowest = Math.max(slowest, performance.now() - t0);
    }
    assert.ok(slowest < 250, `the slowest answer took ${slowest.toFixed()} ms`);
    assert.strictEqual(e.of('transport').length, 1, 'one value, and no more until it is acknowledged');
    // Nonsense is ignored.
    for (const ack of [0, -1, 1.5, 'x', null, [], 99999]) e.socket.write(encode({ ack }));
    await e.call('getTransportState');
    assert.strictEqual(e.of('transport').length, 1);
    e.acknowledge = true;
    e.socket.write(encode({ ack: e.events.find((x) => x.ev === 'transport').n }));
    await e.until('transport', (t) => t.positionBeats > 2);
    await e.close();
  },

  'a UI that hangs up in the middle of everything': async ({ project }) => {
    for (const whenReading of [true, false]) {
      const e = await new Engine().start();
      await e.call('initialize');
      await e.call('project_load', project);
      await e.call('events_subscribe', ALL);
      await e.call('play');
      assert.strictEqual(await e.call('video_exportStart', videoExport(`cut${whenReading}.mp4`, { endBeat: 40_000 })), true);
      await e.until('video-export:progress', (p) => p.running);
      if (!whenReading) { e.socket.pause(); await sleep(500); }
      e.socket.destroy();
      assert.strictEqual(await Promise.race([e.exited, sleep(8000).then(() => 'still running')]), 0);
    }
  },
};

(async () => {
  let failed = 0;
  const context = { video: makeVideo(), project: path.join(tmp, 'project') };
  for (const [name, run] of Object.entries(tests)) {
    const t0 = Date.now();
    try { await run(context); console.log(`  PASS  ${name} (${Date.now() - t0} ms)`); }
    catch (err) { failed += 1; console.error(`  FAIL  ${name}\n${err.stack}`); }
  }
  try { fs.rmSync(tmp, { recursive: true, force: true }); } catch (_) { /* an engine that failed a test may hold it */ }
  console.log(failed ? `\n${failed} failed` : '\nall passed');
  process.exit(failed ? 1 : 0);
})();
