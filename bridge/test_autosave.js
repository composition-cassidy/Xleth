'use strict';
//
// bridge/test_autosave.js — the engine saves by itself (XlethSvcAutosave.cpp), with no
// Electron anywhere: what it saves, what it waits for, and what happens when it cannot.
//
//   node bridge/test_autosave.js
//
const assert = require('assert');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawnSync } = require('child_process');
const { Engine, EXE, sleep } = require('./engineClient');

const FFMPEG = path.resolve(__dirname, '../vendor/ffmpeg/bin/ffmpeg.exe');
for (const file of [EXE, FFMPEG]) if (!fs.existsSync(file)) { console.log(`[SKIP] ${file} not found`); process.exit(0); }

const PPQ = 960;
const SOON = 4000;              // "a few seconds": a look every second, and two of them
const SHORT = 0.02, LONG = 0.1; // minutes: 1.2 s and 6 s
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth-autosave-'));
const tone = path.join(tmp, 'tone.wav');

async function open(name) {
  const e = await new Engine().start();
  await e.call('initialize');
  await e.call('events_subscribe', ['project:dirty', 'engine:error', 'video-export:progress']);
  const dir = path.join(tmp, name);
  assert.strictEqual(await e.call('project_create', dir, name), true);
  const sourceId = await e.call('project_importSource', tone);
  const regionId = await e.call('timeline_addRegion', { name: 'R', label: 'R', sourceId, startTime: 0, endTime: 4 });
  await e.call('audio_loadRegionAudio', regionId);
  const trackId = await e.call('timeline_addTrack', { name: 'T', volume: 0.1, order: 0 });
  const clipId = await e.call('timeline_addClip', { trackId, regionId, positionTicks: 0, durationTicks: 64 * PPQ, velocity: 1 });
  assert.strictEqual(await e.call('project_save'), true);
  const file = path.join(dir, 'project.json');
  let beat = 64;
  return Object.assign(e, {
    clipId, file,
    interval: async (minutes) => assert.deepStrictEqual(await e.call('engine_configure', { autosaveInterval: minutes }), { ok: true, errors: {} }),
    edit: () => e.call('timeline_addClip', { trackId, regionId, positionTicks: (beat += 1) * PPQ, durationTicks: PPQ, velocity: 1 }),
    saved: () => JSON.parse(fs.readFileSync(file, 'utf8')),
    stays: async (ms, why) => { const was = fs.readFileSync(file); await sleep(ms); assert.ok(was.equals(fs.readFileSync(file)), why); },
    // Until the file holds as many clips as the project: how long that took.
    saves: async (ms, why) => {
      const clips = (await e.call('timeline_getClips')).length, t0 = Date.now();
      while (e.saved().clips.length !== clips) { if (Date.now() - t0 > ms) throw new Error(`not saved within ${ms} ms: ${why}`); await sleep(50); }
      await sleep(150);
      assert.strictEqual(e.last('project:dirty').dirty, false, 'and the UI hears it is saved');
      return Date.now() - t0;
    },
  });
}

const tests = {
  'only changes are saved, at the interval': async () => {
    const e = await open('plain');
    const bad = await e.call('engine_configure', { autosaveInterval: '5' });
    assert.deepStrictEqual(bad.errors, { autosaveInterval: 'must be a number' });
    await e.interval(SHORT);
    await e.stays(4000, 'nothing changed, nothing is saved');
    await e.edit();
    await e.saves(SOON + 1200, 'a change');
    await e.interval(0);
    await e.edit();
    await e.stays(4000, '0 is off');
    await e.interval(LONG);
    await e.stays(5000, 'not before the interval is over');
    await e.saves(1000 + SOON, 'the interval is over');
    await e.close();
  },

  // Each names what keeps the save waiting, how to start it and how to end it.
  ...Object.fromEntries([
    ['playing', (e) => e.call('play'), (e) => e.call('stop')],
    ['dragging', (e) => e.call('undo_setGesture', true), (e) => e.call('undo_setGesture', false)],
    ['an edit in several steps', (e) => e.call('undo_beginGroup', 'several edits'), (e, token) => e.call('undo_endGroup', token)],
  ].map(([why, start, end]) => [`a due save waits for ${why}, then comes at once`, async () => {
    const e = await open(why);
    await e.edit();
    const started = await start(e);
    await e.interval(LONG);
    await e.stays(8500, `not while ${why}`);
    await end(e, started);
    console.log(`        saved ${await e.saves(SOON, `after ${why}`)} ms after ${why}`);   // the next interval would be 6 s away
    await e.close();
  }])),

  'a due save waits for an export, then comes at once': async () => {
    const e = await open('exporting');
    await e.edit();
    const was = fs.readFileSync(e.file);
    assert.strictEqual(await e.call('video_exportStart', { outputPath: path.join(tmp, 'v.mp4'), videoCodec: 'mpeg4',
      videoMode: 'software', width: 1280, height: 720, fpsNum: 60, fpsDen: 1, startBeat: 0, endBeat: 64 }), true);
    await e.interval(SHORT);
    const t0 = Date.now();
    await e.until('video-export:progress', (p) => p.running);
    e.events.length = 0;
    await e.until('video-export:progress', (p) => !p.running, 60_000);
    assert.ok(was.equals(fs.readFileSync(e.file)), 'not while exporting');
    assert.ok(Date.now() - t0 > 3500, `the export was too short to prove it: ${Date.now() - t0} ms`);
    await e.edit();   // and the UI hears it is saved
    await e.saves(SOON, 'after the export');
    await e.close();
  },

  'a window that freezes in the middle of a drag': async () => {
    const e = await open('frozen');
    await e.interval(SHORT);
    await e.call('undo_setGesture', true);
    const { sessionId } = await e.call('timeline_beginClipControlEdit', e.clipId);
    await e.edit();
    await e.call('timeline_previewClipControlEdit', sessionId, { velocity: 0.25 });
    // Reads nothing, answers nothing, and the log is not read either.
    e.socket.pause(); e.child.stdout.pause(); e.child.stderr.pause();
    const count = e.saved().clips.length;
    await e.stays(25_000, 'a drag can rest for a while');
    const t0 = Date.now();
    while (e.saved().clips.length === count) { assert.ok(Date.now() - t0 < 12_000, 'saved although the window is frozen'); await sleep(100); }
    assert.strictEqual(e.saved().clips.find((c) => c.id === e.clipId).velocity, 1, 'as it was before the drag');
    // The window comes back and the drag goes on.
    e.child.stdout.resume(); e.child.stderr.resume(); e.socket.resume();
    const clip = async () => (await e.call('timeline_getClips')).find((c) => c.id === e.clipId);
    assert.strictEqual((await clip()).velocity, 0.25);
    await e.call('timeline_commitClipControlEdit', sessionId, { velocity: 0.5 });
    await e.call('undo_setGesture', false);
    assert.strictEqual(await e.call('project_isDirty'), true);
    while (e.saved().clips.find((c) => c.id === e.clipId).velocity !== 0.5) { assert.ok(Date.now() - t0 < 30_000); await sleep(100); }
    await e.close();
  },

  'a save that fails leaves the old project and tells the UI': async () => {
    const e = await open('fails');
    await e.interval(SHORT);
    const block = path.join(path.dirname(e.file), 'project.json.tmp');   // the new file cannot be written
    fs.mkdirSync(path.join(block, 'x'), { recursive: true });
    await e.edit();
    const was = fs.readFileSync(e.file);
    const first = await e.until('engine:error', (x) => x.code === 'autosave');
    assert.match(first.message, /Autosave failed.*cannot write/);
    await e.until('engine:error', (x) => x.code === 'autosave' && x.count === 2);   // it tries again
    assert.ok(was.equals(fs.readFileSync(e.file)));
    assert.strictEqual(await e.call('project_isDirty'), true);
    fs.rmSync(block, { recursive: true });
    await e.saves(SOON + 1200, 'once it can');

    fs.chmodSync(e.file, 0o444);   // written, but cannot take the old one's place
    await e.edit();
    const before = fs.readFileSync(e.file);
    await e.until('engine:error', (x) => x.code === 'autosave' && /cannot replace/.test(x.message));
    assert.ok(before.equals(fs.readFileSync(e.file)));
    assert.deepStrictEqual(fs.readdirSync(path.dirname(e.file)).filter((f) => f.endsWith('.tmp')), []);
    fs.chmodSync(e.file, 0o666);
    await e.saves(SOON + 1200, 'once it can');
    await e.close();
  },

  'a project that was never saved is left alone': async () => {
    const e = await new Engine().start();
    await e.call('initialize');
    await e.call('events_subscribe', ['project:dirty', 'engine:error']);
    await e.call('project_newBlank');
    await e.call('engine_configure', { autosaveInterval: SHORT });
    await e.call('timeline_addTrack', { name: 'T', volume: 1, order: 0 });
    await sleep(4000);
    assert.strictEqual(await e.call('project_isDirty'), true);
    assert.strictEqual(await e.call('project_hasProjectDir'), false);
    assert.deepStrictEqual(e.of('engine:error'), []);
    await e.close();
  },
};

(async () => {
  assert.strictEqual(spawnSync(FFMPEG, ['-v', 'error', '-y', '-f', 'lavfi', '-i', 'sine=frequency=330:duration=4:sample_rate=48000', tone]).status, 0);
  // All at once, each with an engine of its own: they mostly wait.
  const results = await Promise.all(Object.entries(tests).map(async ([name, run]) => {
    const t0 = Date.now();
    try { await run(); console.log(`  PASS  ${name} (${Date.now() - t0} ms)`); return true; }
    catch (err) { console.error(`  FAIL  ${name}\n${err.stack}`); return false; }
  }));
  try { fs.rmSync(tmp, { recursive: true, force: true }); } catch (_) { /* an engine that failed a test may hold it */ }
  const failed = results.filter((ok) => !ok).length;
  console.log(failed ? `\n${failed} failed` : '\nall passed');
  process.exit(failed ? 1 : 0);
})();
