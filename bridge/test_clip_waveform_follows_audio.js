'use strict';
//
// bridge/test_clip_waveform_follows_audio.js — a clip's peaks are those of the
// audio it plays now.
//
// Regressions: a pitched clip's render was keyed by its sample's LENGTH, so
// swapping in a processed file of the same length kept the old sound and the old
// waveform; moving a syllable left its clips' renders missing until playback; and
// region peaks carried sampler flags (Normalize) that clips do not play.
//
// Skips (exit 0) when the vendored FFmpeg needed to synthesise audio is absent.
//
// Run after rebuilding the native addon:
//   node bridge/test_clip_waveform_follows_audio.js

const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawnSync } = require('child_process');

const addonPath = path.resolve(__dirname, 'build', process.env.XLETH_NATIVE_CONFIG || 'Release', 'xleth_native.node');
const dllDirs = [path.dirname(addonPath), path.resolve(__dirname, 'build/vcpkg_installed/x64-windows/bin')];
process.env.PATH = `${dllDirs.join(';')};${process.env.PATH}`;

let passed = 0, failed = 0;
function ok(cond, label) {
  if (cond) { console.log(`  PASS  ${label}`); passed += 1; }
  else      { console.error(`  FAIL  ${label}`); failed += 1; }
}

const ffmpeg = path.resolve(__dirname, '../vendor/ffmpeg/bin/ffmpeg.exe');
if (!fs.existsSync(ffmpeg)) {
  console.log('SKIP: vendored FFmpeg not present');
  process.exit(0);
}
const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth-clip-waveform-'));

// A tone at `gain` for the first second, silence for the second one.
function synth(name, gain) {
  const out = path.join(tmpDir, name);
  const r = spawnSync(ffmpeg, ['-hide_banner', '-loglevel', 'error', '-y', '-f', 'lavfi',
    '-i', `aevalsrc=${gain}*sin(2*PI*220*t)*lt(t\\,1):d=2:s=48000`, '-c:a', 'pcm_s16le', out], { encoding: 'utf8' });
  if (r.status !== 0) throw new Error(`ffmpeg: ${r.stderr}`);
  return out;
}

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
async function peakOf(fetch) {
  for (let i = 0; i < 400; i++) {
    const d = fetch();
    if (d.ready) return d.peaks.reduce((m, v) => Math.max(m, Math.abs(v)), 0);
    await sleep(25);
  }
  return NaN;
}

(async () => {
  let addon = null;
  try {
    const loud = synth('loud.wav', 0.8);
    const quiet = synth('quiet.wav', 0.1);
    addon = require(addonPath);
    ok(addon.initialize({}) === true, 'engine initializes');
    addon.project_create(path.join(tmpDir, 'project'), 'ClipWaveform');
    addon.timeline_setBPM(120);
    const sourceId = addon.project_importSource(loud);
    const regionId = addon.timeline_addRegion({ name: 'Tone', label: 'Tone', sourceId, startTime: 0, endTime: 2 });
    addon.timeline_setSyllables(regionId, [{ startTime: 0, endTime: 2, text: 'a' }]);
    addon.audio_loadRegionAudio(regionId);
    const trackId = addon.timeline_addTrack({ name: 'T' });
    const added = addon.timeline_addClip({
      trackId, regionId, positionTicks: 0, durationTicks: 960, pitchOffset: 3, syllableIndex: 0,
    });
    const clipId = typeof added === 'object' ? added.id : added;

    const clipPeak = () => peakOf(() => addon.waveform_getClipPeaks(clipId, 0, 0, 200));
    const regionPeak = (slot) => peakOf(() => addon.waveform_getRegionPeaks(regionId, 0, 2, 200, -1, slot));

    ok(await clipPeak() > 0.5, 'pitched clip draws the loud original');

    ok(addon.audio_swapRegionAudio(regionId, quiet).success === true, 'same-length audio swapped in');
    addon.audio_loadRegionAudio(regionId);   // what the timeline does next
    const p = await clipPeak();
    ok(p > 0.02 && p < 0.3, `pitched clip draws the quiet swap (peak ${p.toFixed(3)})`);

    addon.timeline_updateSamplerSettings(regionId, { normalized: true });
    ok(await regionPeak(0) > 0.8, 'sampler slot peaks are normalized');
    ok(await regionPeak(-1) < 0.3, 'clip audio peaks are not');

    addon.timeline_setSyllables(regionId, [{ startTime: 1.2, endTime: 2, text: 'a' }]);
    ok(await clipPeak() < 0.01, 'clip follows its syllable into the silent half without playback');
  } catch (err) {
    failed += 1;
    console.error('  FAIL  unexpected exception:', err && err.stack ? err.stack : err);
  } finally {
    try { addon?.shutdown(); } catch { /* engine may already be down */ }
    fs.rmSync(tmpDir, { recursive: true, force: true });
  }
  console.log(`\n${passed} passed, ${failed} failed`);
  process.exit(failed === 0 ? 0 : 1);
})();
