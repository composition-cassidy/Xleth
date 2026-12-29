'use strict';
//
// bridge/test_remove_source_undo.js: project_getSourceUsage / project_removeSource
// (sourceId, cascade) across the bridge, and picture + sound after undo and redo
// WITHOUT a project reload, stopped and while playing.
//
// Two generated videos: red with a tone, and blue without sound.
//
//   node bridge/test_remove_source_undo.js

const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawnSync } = require('child_process');
const { isDeepStrictEqual } = require('util');

const addonPath = ['Release', 'Debug']
  .map((c) => path.resolve(__dirname, 'build', c, 'xleth_native.node'))
  .find((p) => fs.existsSync(p));
if (!addonPath) throw new Error('xleth_native.node not found in bridge/build/{Release,Debug}');
process.env.PATH = [
  path.dirname(addonPath),
  path.resolve(__dirname, '../build/vcpkg_installed/x64-windows/bin'),
  path.resolve(__dirname, 'build/vcpkg_installed/x64-windows/bin'),
].filter((d) => fs.existsSync(d)).join(';') + ';' + process.env.PATH;

const PPQ = 960;
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
let failed = 0;
const ok = (cond, label) => { console.log(`  ${cond ? 'PASS' : 'FAIL'}  ${label}`); if (!cond) failed += 1; };
const same = (a, b, label) => ok(isDeepStrictEqual(a, b), `${label} (${JSON.stringify(a)})`);
const skip = (msg) => { console.log(`[SKIP] ${msg}`); process.exit(0); };
const throws = (fn) => { try { fn(); return false; } catch { return true; } };

function findFfmpeg() {
  for (const c of ['ffmpeg', path.resolve(__dirname, '../vendor/ffmpeg/bin/ffmpeg.exe')]) {
    const r = spawnSync(c, ['-version'], { stdio: 'ignore' });
    if (!r.error && r.status === 0) return c;
  }
  return null;
}

async function main() {
  const ffmpeg = findFfmpeg();
  if (!ffmpeg) skip('ffmpeg not found');
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth-remove-source-'));
  process.on('exit', () => { try { fs.rmSync(dir, { recursive: true, force: true }); } catch { /* still open */ } });
  const RED = path.join(dir, 'red.avi');
  const BLUE = path.join(dir, 'blue.avi');
  const make = (color, audio, out) => spawnSync(ffmpeg, ['-y', '-loglevel', 'error',
    '-f', 'lavfi', '-i', `color=c=${color}:s=320x180:r=30:d=4`, ...audio, '-c:v', 'mjpeg', '-q:v', '2', out]);
  make('red', ['-f', 'lavfi', '-i', 'sine=frequency=330:duration=4:sample_rate=48000', '-c:a', 'pcm_s16le', '-ac', '2'], RED);
  make('blue', [], BLUE);
  if (!fs.existsSync(RED) || !fs.existsSync(BLUE)) skip('ffmpeg could not make the test videos');

  const addon = require(addonPath);
  addon.initialize({});
  ok(addon.project_create(path.join(dir, 'project'), 'RemoveSource') === true, 'project created');
  addon.timeline_setPreviewPosterMode(false);
  addon.setBPM(120);

  const red = addon.project_importSource(RED);
  const blue = addon.project_importSource(BLUE);
  ok(red >= 0 && blue >= 0 && red !== blue, 'both videos import');
  same(addon.project_getSourceUsage(red), { samples: 0, clips: 0, patterns: 0 }, 'a fresh import is unused');

  const track = addon.timeline_addTrack({ name: 'Red', volume: 1, order: 0 });
  const sample = (name, sourceId) => addon.timeline_addRegion({ name, label: name, sourceId, startTime: 0, endTime: 4 });
  const redA = sample('RedA', red);
  const redB = sample('RedB', red);
  const blueA = sample('BlueA', blue);
  addon.audio_mapRegionToSample(redA, addon.audio_loadSourceRegion(RED, 0, 4));
  const clip = (regionId, beat, beats) => addon.timeline_addClip({
    trackId: track, regionId, positionTicks: beat * PPQ, durationTicks: beats * PPQ, velocity: 1 });
  clip(redA, 0, 8);
  clip(redB, 8, 1);
  clip(blueA, 10, 1);
  const pattern = addon.timeline_addPattern({ name: 'P', regionId: redA, lengthTicks: 4 * PPQ });
  addon.timeline_setGridLayout({
    columns: 1, rows: 1, previewFps: 30,
    fullscreenLayers: [{ trackId: track, opacity: 1, placement: 'behind', zOrder: 0, box: { x: 0, y: 0, w: 1, h: 1 } }],
  });

  const state = () => JSON.stringify({
    sources: addon.timeline_getSources().map((s) => [s.id, s.filePath, s.hasVideo, s.duration]),
    regions: addon.timeline_getRegions(),
    clips: addon.timeline_getClips(),
    patterns: addon.timeline_getAllPatterns(),
  });

  // ── Arguments and counts ────────────────────────────────────────────────────
  const all = { samples: 2, clips: 2, patterns: 1 };
  const none = { samples: 0, clips: 0, patterns: 0 };
  same(addon.project_getSourceUsage(red), all, 'usage of the red video');
  same(addon.project_getSourceUsage(blue), { samples: 1, clips: 1, patterns: 0 }, 'usage of the blue video');
  ok(throws(() => addon.project_removeSource('x')) && throws(() => addon.project_removeSource(red, 'yes')),
    'wrong argument types are refused');
  ok(addon.project_removeSource(9999, true) === false, 'unknown media returns false');
  ok(addon.timeline_getSources().length === 2, 'and removes nothing');

  // ── Picture and sound ───────────────────────────────────────────────────────
  const picture = addon.diag_getVisualPreviewDiagnostic().compositorReady;
  if (!picture) console.log('  note  no D3D11 compositor: picture checks left out');
  const isRed = (fr) => {
    const o = ((fr.height >> 1) * fr.width + (fr.width >> 1)) * 4;
    return fr.data[o] > 150 && fr.data[o + 1] < 80 && fr.data[o + 2] < 80;
  };
  // True once the picture at beat 1 is red (want) or is not (!want).
  async function redIs(want) {
    if (!picture) return true;
    // The first request after a change also starts proxy work: give it a few tries.
    for (let i = 0; i < 10; i += 1) {
      const r = addon.video_requestPreviewFrameAtTimelinePosition({ ticks: PPQ });
      const deadline = Date.now() + 1500;
      while (Date.now() < deadline) {
        const d = addon.diag_getVisualPreviewDiagnostic();
        if (d.stoppedPreview && d.stoppedPreview.publishedSeq >= r.seq) break;
        await sleep(30);
      }
      const fr = addon.getCurrentFrame();
      if (fr && isRed(fr) === want) return true;
      await sleep(100);
    }
    return false;
  }
  // Loudest track peak over `ms`, after letting the meter's fall-off pass.
  async function peak(ms = 400) {
    await sleep(700);
    let top = 0;
    for (let t = 0; t < ms; t += 25) {
      const p = addon.audio_getTrackPeak(track);
      top = Math.max(top, p?.peakL ?? 0, p?.peakR ?? 0);
      await sleep(25);
    }
    return top;
  }

  // A still from the frame server, as the sample picker asks for one.
  const still = (id) => { try { return (addon.video_getFrame(id, 1, 160, 90)?.length ?? 0) > 0; } catch { return false; } };

  const before = state();
  ok(still(red) && still(blue), 'the frame server gives stills of both videos');
  ok(await redIs(true), 'the red video is on screen');

  // ── Remove everything, stopped ──────────────────────────────────────────────
  same(addon.project_removeSource(red, true), all, 'remove everything returns what it removed');
  same(addon.timeline_getSources().map((s) => s.id), [blue], 'only the blue video is left');
  same(addon.timeline_getRegions().map((r) => r.id), [blueA], 'with its sample');
  same(addon.timeline_getClips().map((c) => c.regionId), [blueA], 'and its clip');
  const unlinked = addon.timeline_getAllPatterns();
  ok(unlinked.length === 1 && unlinked[0].id === pattern && unlinked[0].regionId === -1, 'the pattern stays without a sample');
  ok(await redIs(false), 'the red picture is gone');
  ok(!still(red) && still(blue), 'the frame server closed only the red one');
  ok(fs.existsSync(RED), 'the file is still on disk');

  addon.undo_undo();
  ok(state() === before, 'one undo brings everything back with the same ids');
  ok(await redIs(true), 'and the picture, without a reload');
  ok(still(red), 'and its stills');
  addon.undo_redo();
  same(addon.project_getSourceUsage(red), none, 'redo removes it again');
  ok(await redIs(false) && !still(red), 'picture and stills gone again');
  addon.undo_undo();
  ok(state() === before && await redIs(true), 'undo after redo brings it back again');

  // ── Media only ──────────────────────────────────────────────────────────────
  same(addon.project_removeSource(red, false), none, 'media only removes nothing else');
  ok(addon.timeline_getRegions().length === 3 && addon.timeline_getClips().length === 3, 'samples and clips stay');
  addon.undo_undo();
  ok(state() === before, 'undo brings the media back');
  same(addon.project_removeSource(red), none, 'cascade defaults to off');
  addon.undo_undo();

  // ── During playback ─────────────────────────────────────────────────────────
  addon.setBPM(30);   // the 8-beat clip now covers every check below (its sound is 4 s: seek back)
  addon.transport_seek(0);
  addon.play();
  const loud = await peak();
  ok(loud > 0.01, `it is heard (peak ${loud.toFixed(4)})`);
  addon.project_removeSource(red, true);
  const quiet = await peak();
  ok(quiet < 0.001, `removed while playing: silent (peak ${quiet.toFixed(5)})`);
  addon.undo_undo();
  addon.transport_seek(0);
  const back = await peak();
  ok(back > loud * 0.5, `undone while playing: heard again (peak ${back.toFixed(4)})`);
  for (let i = 0; i < 20; i += 1) { addon.undo_redo(); await sleep(15); addon.undo_undo(); await sleep(15); }
  ok(addon.timeline_getSources().length === 2, 'survives twenty quick redo/undo pairs while playing');
  addon.stop();
  ok(await redIs(true), 'and the picture is there after stopping');

  addon.shutdown();
  console.log(failed ? `\n${failed} FAILED` : '\nALL PASS');
  process.exit(failed ? 1 : 0);
}

main().catch((e) => { console.error(e); process.exit(1); });
