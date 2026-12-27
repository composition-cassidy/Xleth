'use strict';
//
// bridge/test_auto_loop_smoke.js — end-to-end smoke for the sampler AUTO loop
// (timeline_autoLoopForSelection). Loads the real native addon, imports three
// generated vowel-like WAVs as track-independent regions, runs AUTO on each,
// and verifies:
//   • the addon actually EXPORTS the method (catches a call swallowed as
//     undefined somewhere in the four bridge layers, at the deepest layer),
//   • the engine returns a valid, period-aligned loop,
//   • the loop was WRITTEN to the region (undoable sampler-settings path), and
//     undo reverts it,
//   • the instant-preview note path does not throw,
//   • timing is within the interactive budget (logged per sample).
//
// Run after `build.bat bridge-clean`:
//   cd bridge && node test_auto_loop_smoke.js
//

const path = require('path');
const fs   = require('fs');
const os   = require('os');

const dllDir = path.resolve(__dirname, 'build/Release');
process.env.PATH = dllDir + ';' + process.env.PATH;

let passed = 0, failed = 0;
function assert(cond, label) {
  if (cond) { console.log(`  PASS  ${label}`); passed++; }
  else      { console.error(`  FAIL  ${label}`); failed++; }
}

// A held vowel: harmonics of f0 weighted by three formant peaks, 16-bit mono,
// with short fades at both ends. `vibratoCents` swings the pitch at 5.5 Hz.
function writeVowel(file, { sampleRate, seconds, f0, vibratoCents = 0 }) {
  const formants = [[700, 110], [1220, 130], [2600, 180]]; // [Hz, bandwidth]
  const n = Math.round(sampleRate * seconds);
  const mix = new Float64Array(n);
  for (let h = 1; h * f0 < 5000; h++) {
    const gain = formants.reduce((g, [hz, bw]) => g + 1 / (1 + ((h * f0 - hz) / bw) ** 2), 0.02) / Math.sqrt(h);
    let phase = 0;
    for (let i = 0; i < n; i++) {
      const cents = vibratoCents * Math.sin(2 * Math.PI * 5.5 * i / sampleRate);
      phase += 2 * Math.PI * h * f0 * 2 ** (cents / 1200) / sampleRate;
      mix[i] += gain * Math.sin(phase);
    }
  }
  const peak = mix.reduce((m, v) => Math.max(m, Math.abs(v)), 0);
  const fade = Math.round(sampleRate * 0.03);
  const buf = Buffer.alloc(44 + n * 2);
  buf.write('RIFF', 0); buf.writeUInt32LE(36 + n * 2, 4); buf.write('WAVEfmt ', 8);
  buf.writeUInt32LE(16, 16); buf.writeUInt16LE(1, 20); buf.writeUInt16LE(1, 22);
  buf.writeUInt32LE(sampleRate, 24); buf.writeUInt32LE(sampleRate * 2, 28);
  buf.writeUInt16LE(2, 32); buf.writeUInt16LE(16, 34);
  buf.write('data', 36); buf.writeUInt32LE(n * 2, 40);
  for (let i = 0; i < n; i++) {
    const env = Math.min(1, i / fade, (n - 1 - i) / fade);
    buf.writeInt16LE(Math.round(26000 * env * mix[i] / peak), 44 + i * 2);
  }
  fs.writeFileSync(file, buf);
}

// Two hard-tuned holds and one natural vibrato, at both common file rates.
const SAMPLES = [
  { id: 'tuned_a3', sampleRate: 44100, seconds: 1.6, f0: 220.0, note: 57 },
  { id: 'tuned_e4', sampleRate: 48000, seconds: 1.2, f0: 329.63, note: 64 },
  { id: 'vibrato_c4', sampleRate: 44100, seconds: 2.0, f0: 261.63, vibratoCents: 35, note: 60 },
];

function main() {
  console.log('=== sampler AUTO loop smoke ===\n');

  const addon = require('./build/Release/xleth_native.node');
  assert(typeof addon.timeline_autoLoopForSelection === 'function',
    "addon exports 'timeline_autoLoopForSelection' (four-layer bridge, addon layer)");

  assert(addon.initialize() === true, 'initialize()');
  const PROJECT_DIR = path.resolve(__dirname, '_test_auto_loop');
  if (fs.existsSync(PROJECT_DIR)) fs.rmSync(PROJECT_DIR, { recursive: true, force: true });
  assert(addon.project_create(PROJECT_DIR, 'AutoLoopSmoke') === true, 'project_create()');

  const WAV_DIR = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth-auto-loop-'));
  for (const entry of SAMPLES) {
    const wav = path.join(WAV_DIR, `${entry.id}.wav`);
    console.log(`\n[ ${entry.id} ]  ${entry.f0} Hz @ ${entry.sampleRate}`);
    writeVowel(wav, entry);

    const durSec = entry.seconds;
    const sampleId = addon.audio_loadSourceRegion(wav, 0, durSec);
    assert(sampleId >= 0, `audio_loadSourceRegion -> sampleId ${sampleId}`);
    const regionId = addon.timeline_addRegion({ name: entry.id, audioFilePath: wav });
    assert(regionId >= 0, `timeline_addRegion -> regionId ${regionId}`);
    addon.audio_mapRegionToSample(regionId, sampleId);

    const info = addon.timeline_getRegionAudioInfo(regionId);
    assert(info && info.numSamples > 0, `getRegionAudioInfo numSamples=${info && info.numSamples} engineSR=${info && info.engineSampleRate}`);

    // A rough drag over the middle of the hold, in the engine buffer domain this
    // machine actually stored the sample at — never assume it is 48000.
    const selStart = Math.round(0.2 * durSec * info.engineSampleRate);
    const selEnd = Math.round(0.8 * durSec * info.engineSampleRate);
    const truePeriod = info.engineSampleRate / entry.f0;

    const t0 = process.hrtime.bigint();
    const res = addon.timeline_autoLoopForSelection(regionId, selStart, selEnd);
    const ms = Number(process.hrtime.bigint() - t0) / 1e6;

    assert(res && res.valid === true, `AUTO valid (reason='${res && res.reason}')`);
    if (res && res.valid) {
      const advance = res.loopEnd - res.loopStart - res.crossfadeSamples;
      const kFromAdvance = advance / res.period;
      console.log(`    loop=[${res.loopStart}..${res.loopEnd}] xfade=${res.crossfadeSamples} ` +
                  `period=${res.period.toFixed(2)} k=${res.periodMultiple} ` +
                  `advance/period=${kFromAdvance.toFixed(3)} gates=${JSON.stringify(res.gatesBound)}`);
      console.log(`    sampleDurationSec=${res.sampleDurationSec.toFixed(3)} AUTO time=${ms.toFixed(1)} ms`);
      assert(Math.abs(res.period / truePeriod - 1) < 0.02,
        `period matches the generated pitch (${res.period.toFixed(2)} vs ${truePeriod.toFixed(2)})`);
      assert(res.loopEnd > res.loopStart, 'loopEnd > loopStart');
      assert(res.crossfadeSamples >= 0 && res.crossfadeSamples <= (res.loopEnd - res.loopStart) / 2,
        'crossfade within half-loop clamp');
      assert(Math.abs(kFromAdvance - Math.round(kFromAdvance)) < 0.1,
        'audible advance is a whole period multiple');
      assert(ms <= 250, `AUTO time <= 250 ms (${ms.toFixed(1)} ms)`);

      // The loop was written to the region via the undoable command.
      const region = addon.timeline_getRegions().find((r) => r.id === regionId);
      assert(region && region.loopEnabled === true && Number(region.loopStart) === res.loopStart &&
             Number(region.loopEnd) === res.loopEnd && Number(region.crossfadeSamples) === res.crossfadeSamples,
        'region loop fields written to match AUTO result');

      addon.undo_undo();
      const afterUndo = addon.timeline_getRegions().find((r) => r.id === regionId);
      assert(afterUndo && (afterUndo.loopEnabled === false || Number(afterUndo.loopStart) !== res.loopStart),
        'undo reverts the AUTO loop (single undo step)');
      addon.undo_redo();

      // Instant-preview path must not throw.
      let previewOk = true;
      try {
        addon.timeline_previewNote(regionId, entry.note, 0.8);
        addon.timeline_previewNoteOff(regionId, entry.note);
      } catch (e) { previewOk = false; console.error('    preview error:', e.message); }
      assert(previewOk, 'preview note path does not throw');
    }
  }

  console.log(`\n=== ${failed === 0 ? 'PASSED' : 'FAILED'}  (${passed} pass / ${failed} fail) ===`);
  for (const dir of [PROJECT_DIR, WAV_DIR]) {
    try { fs.rmSync(dir, { recursive: true, force: true }); } catch {}
  }
  process.exit(failed === 0 ? 0 : 1);
}

main();
