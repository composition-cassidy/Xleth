'use strict';
//
// bridge/test_shutdown_during_video_export.js
//
// Closing XLETH during a video export must stop the render thread before the
// engine it renders through is freed, and leave the same files as Cancel: no
// partial output, and a file already at the output path untouched.
//
// Each case is its own process, because what is under test is how it exits.
// Needs an audio device and a D3D11 device (XLETH_D3D11_WARP=1 is enough).
//

const fs = require('fs');
const path = require('path');
const { spawnSync } = require('child_process');
const { writeChordWav } = require('./testAudio');

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

async function child(mode, dir, wav) {
  const release = path.resolve(__dirname, 'build', process.env.XLETH_NATIVE_CONFIG || 'Release');
  process.env.PATH = `${release};${process.env.PATH}`;
  const addon = require(path.join(release, 'xleth_native.node'));
  process.chdir(dir);
  addon.initialize({});
  if (!addon.diag_getVisualPreviewDiagnostic().compositorReady) {
    console.log('[SKIP] no D3D11 device');
    addon.shutdown();
    return;
  }

  const sourceId = addon.project_importSource(wav);
  const trackId = addon.timeline_addTrack({ name: 'T' });
  const regionId = addon.timeline_addRegion({ name: 'R', label: 'R', sourceId, startTime: 0, endTime: 4 });
  addon.timeline_addClip({ trackId, regionId, positionTicks: 0, durationTicks: 960 * 8, velocity: 1 });

  // Hours of timeline: the export cannot finish before it is stopped.
  if (!addon.video_exportStart({
    outputPath: path.join(dir, 'out.mp4'), videoCodec: 'mpeg4', videoMode: 'software',
    width: 320, height: 180, fpsNum: 30, fpsDen: 1, startBeat: 0, endBeat: 40000,
  })) throw new Error('export did not start');

  const deadline = Date.now() + 30000;
  let p;
  do { await sleep(20); p = addon.video_exportGetProgress(); }
  while (p.running && p.currentFrame < 30 && Date.now() < deadline);
  if (!p.running || p.currentFrame < 30) throw new Error(`export is not rendering: ${JSON.stringify(p)}`);
  if (!fs.existsSync(path.join(dir, 'out.mp4.frag.mp4'))) throw new Error('no partial file while rendering');

  if (mode === 'cancel') {
    addon.video_exportCancel();
    while (addon.video_exportGetProgress().running) await sleep(20);
  }
  const t0 = Date.now();
  addon.shutdown();
  console.log(`[child] ${mode}: shutdown took ${Date.now() - t0} ms`);
  // No process.exit(): a normal exit runs the engine's static destructors.
}

function parent() {
  const wav = writeChordWav();
  let failed = 0;
  const ok = (cond, label) => { console.log(`  ${cond ? 'PASS' : 'FAIL'}  ${label}`); if (!cond) failed += 1; };
  const run = (mode, n) => {
    const dir = path.join(path.dirname(wav), `${mode}${n}`);
    fs.mkdirSync(dir);
    fs.writeFileSync(path.join(dir, 'out.mp4'), 'an earlier export');
    const r = spawnSync(process.execPath, [__filename, mode, dir, wav], { encoding: 'utf8', timeout: 60000 });
    const out = r.stdout + r.stderr;
    if (/^\[SKIP\]/m.test(out)) { console.log('[SKIP] no D3D11 device'); process.exit(0); }
    // Named in full so the runner can tell a computer with no audio device.
    if (/AudioEngine::initialize\(\) failed/.test(out)) { console.error('AudioEngine::initialize() failed'); process.exit(1); }
    console.log((out.match(/^\[child\].*$/m) || ['[child] never got past shutdown'])[0]);
    const how = r.error ? r.error.code : r.status === null ? r.signal : `0x${r.status.toString(16)}`;
    ok(r.status === 0, `${mode} ${n}: clean exit (${how})`);
    if (r.status !== 0) console.log(out.split('\n').slice(-12).join('\n'));
    ok(fs.readFileSync(path.join(dir, 'out.mp4'), 'utf8') === 'an earlier export', `${mode} ${n}: the file already there is untouched`);
    return fs.readdirSync(dir, { recursive: true }).sort().join(', ');
  };

  const afterCancel = run('cancel', 1);
  ok(!afterCancel.includes('.frag'), `cancel leaves no partial file (${afterCancel})`);
  for (let n = 1; n <= 3; n += 1) {
    const afterShutdown = run('shutdown', n);
    ok(afterShutdown === afterCancel, `shutdown ${n}: same files as after Cancel (${afterShutdown})`);
  }
  console.log(failed ? `\n${failed} FAILED` : '\nALL PASS');
  process.exit(failed ? 1 : 0);
}

if (process.argv[2]) child(...process.argv.slice(2)).catch((e) => { console.error(e); process.exit(1); });
else parent();
