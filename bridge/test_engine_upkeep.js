'use strict';
//
// bridge/test_engine_upkeep.js — the engine looks after itself.
//
// These jobs used to run only because the UI polled getTransportState,
// cache_getWorldActiveJobs and the two export progress calls. They now run from the engine's own tick. Each case
// sets the job up, makes NO engine call while it waits, then reads the result.
// The calls it reads with do no upkeep themselves.
//
//   1. a clip that lost its cached render is rendered again
//   2. a Clip-mode pitch change is rendered
//   3. a finished PREP bake is published
//   4. sampler sets, sample tables and timeline snapshots replaced mid-block are freed
//   5. live audio comes back after an audio and after a video export
//   6. a dead audio device is reopened (what a sleep/resume needs)
//
// Run after rebuilding the native addon:
//   node bridge/test_engine_upkeep.js

const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawnSync } = require('child_process');

const addonPath = path.resolve(__dirname, 'build/Release/xleth_native.node');
process.env.PATH = [path.dirname(addonPath), path.resolve(__dirname, '../build/vcpkg_installed/x64-windows/bin'),
  process.env.PATH].join(';');

let passed = 0, failed = 0;
function ok(cond, label) {
  if (cond) { console.log(`  PASS  ${label}`); passed += 1; }
  else      { console.error(`  FAIL  ${label}`); failed += 1; }
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

const PPQ = 960;
const ffmpeg = path.resolve(__dirname, '../vendor/ffmpeg/bin/ffmpeg.exe');
const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth-upkeep-'));
const wav = path.join(tmpDir, 'tone.wav');
let addon = null;

async function main() {
  if (!fs.existsSync(ffmpeg)) { console.log('SKIP: vendored FFmpeg not present'); return; }
  spawnSync(ffmpeg, ['-hide_banner', '-loglevel', 'error', '-y',
    '-f', 'lavfi', '-i', 'sine=frequency=220:duration=4:sample_rate=48000', '-ac', '2', wav]);

  addon = require(addonPath);
  ok(addon.initialize({}) === true, 'engine initializes');
  ok(addon.project_create(path.join(tmpDir, 'project'), 'Upkeep') === true, 'project created');

  const sourceId = addon.project_importSource(wav);
  const region = (name) => {
    const id = addon.timeline_addRegion({ name, label: 'Tone', sourceId, startTime: 0, endTime: 4 });
    ok(addon.audio_loadRegionAudio(id) >= 0, `region ${name} decodes`);
    return id;
  };
  const clipRegion = region('clip');
  const trackId = addon.timeline_addTrack({ name: 'T', volume: 0.1, order: 0 });
  const addClip = (extra) => addon.timeline_addClip({ trackId, regionId: clipRegion,
    positionTicks: 0, durationTicks: 64 * PPQ, regionOffsetTicks: 0, ...extra });
  const rendering = () => addon.cache_getWorldActiveJobs();

  console.log('\n[ a clip that lost its render ]');
  const clipId = addClip({ stretchRatio: 1.5, stretchMethod: 5 /* WORLD */ });
  for (let i = 0; i < 100 && rendering().length; i += 1) await sleep(100);
  ok(rendering().length === 0, 'the first render finished');
  addon.setBPM(100);   // moves the clip's cache key without submitting a render
  await sleep(1500);
  ok(rendering().length === 0, 'the tempo change alone renders nothing');
  addon.play();
  await sleep(2000);
  ok(rendering().includes(clipId), 'the engine rendered the clip it could not find');
  addon.stop();
  for (let i = 0; i < 100 && rendering().length; i += 1) await sleep(100);

  console.log('\n[ a Clip-mode pitch change ]');
  addon.timeline_removeClip(clipId);
  const plainId = addClip({});
  addon.audio_addEffect(trackId, 'pitchshifter', 0);
  const chain = addon.audio_getEffectChain(trackId);
  const { nodeId } = (typeof chain === 'string' ? JSON.parse(chain) : chain)[0];
  await sleep(1500);
  ok(rendering().length === 0, 'an unprocessed clip needs no render');
  addon.audio_setEffectParameter(trackId, nodeId, 'mode', 3);   // Clip
  addon.audio_setEffectParameter(trackId, nodeId, 'clip_semitones', 5);
  await sleep(3000);
  ok(rendering().includes(plainId), 'the engine rendered the shifted clip');

  console.log('\n[ a finished PREP bake ]');
  const padRegion = region('pad');
  const padTrack = addon.timeline_addTrack({ name: 'P', volume: 0.1, order: 1 });
  addon.timeline_convertToPatternTrack(padTrack);
  const patternId = addon.timeline_addPattern({ name: 'P', regionId: padRegion, lengthTicks: 4 * PPQ });
  const blockId = addon.timeline_addPatternBlock({ trackId: padTrack, patternId, positionTicks: 0, durationTicks: 4 * PPQ, offsetTicks: 0 });
  addon.timeline_updateSamplerSettings(padRegion, { slotIndex: 0, prepAlgorithm: 2, prepStretch: 1.5 });
  ok(addon.timeline_getSlotBakeStatus(padRegion).pending.length === 1, 'the bake is queued');
  await sleep(4000);
  const bake = addon.timeline_getSlotBakeStatus(padRegion);
  ok(bake.pending.length === 0 && bake.changed === true, 'the engine published the bake');

  console.log('\n[ memory a block was still using ]');
  addon.play();
  const retired = () => addon.diag_getBankStats().retired;
  let edits = 0;
  for (const end = Date.now() + 30000; retired() === 0 && Date.now() < end; edits += 1)
    addon.timeline_moveClip(plainId, trackId, (edits % 2) * PPQ);
  ok(retired() > 0, `an edit landed mid-block and parked the old copy (after ${edits} edits)`);
  await sleep(1500);
  ok(retired() === 0, 'the engine freed it');

  const at = () => addon.getTransportState().rawPositionSamples;
  addon.stop();
  console.log('\n[ an export nobody asks about ]');
  const loudest = async () => {   // of half a second of live playback
    let peak = 0;
    addon.transport_seek(0);
    const from = at();
    addon.play();
    for (const end = Date.now() + 500; Date.now() < end; await sleep(20)) peak = Math.max(peak, addon.audio_getMasterPeak().peakL);
    const moved = at() > from;
    addon.stop();
    return moved ? peak : -1;
  };
  addon.timeline_removePatternBlock(blockId);
  addon.timeline_moveClip(plainId, trackId, 0);   // the edits above left it at 0 or a beat later
  await loudest();   // the meter still holds what played before
  const live = await loudest();
  ok(live > 0.001, `the track with an effect is heard (${live.toFixed(3)})`);
  const out = (name) => path.join(tmpDir, name);
  ok(addon.audio_exportStart({ outputPath: out('a.wav'), format: 'wav', sampleRate: 48000, bitDepth: 24, startBeat: 0, endBeat: 4 }) === true,
    'audio export starts');
  await sleep(2500);
  ok(fs.existsSync(out('a.wav')), 'the file is there');
  const afterAudio = await loudest();
  ok(afterAudio > live / 2, `and live playback sounds as before (${afterAudio.toFixed(3)})`);
  if (addon.diag_getVisualPreviewDiagnostic().compositorReady) {
    ok(addon.video_exportStart({ outputPath: out('v.mp4'), videoCodec: 'mpeg4', videoMode: 'software', width: 320, height: 180,
      fpsNum: 30, fpsDen: 1, startBeat: 0, endBeat: 4 }) === true, 'video export starts');
    await sleep(4000);
    ok(fs.existsSync(out('v.mp4')), 'the file is there');
    const afterVideo = await loudest();
    ok(afterVideo > live / 2, `and live playback sounds as before (${afterVideo.toFixed(3)})`);
  } else console.log('  (no GPU: video export not checked)');
  addon.play();

  console.log('\n[ a dead audio device ]');
  addon.diag_stallAudioDevice();
  const frozen = at();
  await sleep(500);
  ok(at() === frozen, 'playback stands still');
  await sleep(9000);   // 1.5 s before the watchdog acts, then a reopen of up to 6 s
  const back = at();
  await sleep(500);
  ok(back > frozen && at() > back, 'the engine reopened the device and playback moves again');
  addon.stop();
}

main().catch((err) => {
  console.error(err && err.stack ? err.stack : err);
  failed += 1;
}).finally(() => {
  try { if (addon) addon.shutdown(); } catch (_) { /* best effort */ }
  try { fs.rmSync(tmpDir, { recursive: true, force: true }); } catch (_) { /* best effort */ }
  console.log(`\n${passed} passed, ${failed} failed`);
  process.exit(failed === 0 ? 0 : 1);
});
