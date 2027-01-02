'use strict';
//
// bridge/test_stopped_preview_still_contract.js
//
// Poster mode shows each clip's own still. Until the engine has it, the clip shows
// the source's general still as a stand-in. After a project is opened the clips'
// stills are found on disk while the first picture is drawn, so a stopped preview
// has to draw once more, by itself, and then rest.
//
// The preview runs at 1 fps, so its thread sleeps while the project loads and the
// seek arrives: both end up in one draw, which used to be the last one.
//
// The general still is red, the clip's own is blue.
// SKIPs without ffmpeg or a D3D11 GPU.
//

const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawnSync } = require('child_process');

function pickNativeConfig() {
  const requested = process.env.XLETH_NATIVE_CONFIG;
  for (const config of requested ? [requested] : ['Release', 'Debug']) {
    const addonPath = path.resolve(__dirname, 'build', config, 'xleth_native.node');
    if (fs.existsSync(addonPath)) return { config, addonPath };
  }
  throw new Error('xleth_native.node not found in bridge/build/Debug or bridge/build/Release');
}

const native = pickNativeConfig();
const dllDirs = [
  path.dirname(native.addonPath),
  path.resolve(__dirname, 'build/vcpkg_installed/x64-windows/bin'),
  path.resolve(__dirname, '..', 'build', 'vcpkg_installed', 'x64-windows', 'bin'),
].filter((dir) => fs.existsSync(dir));
process.env.PATH = `${dllDirs.join(';')};${process.env.PATH}`;

const PPQ = 960;
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

let passed = 0;
let failed = 0;
function ok(cond, label) {
  if (cond) { passed += 1; console.log(`  PASS  ${label}`); }
  else { failed += 1; console.error(`  FAIL  ${label}`); }
}
function skip(msg) {
  console.log(`\n[SKIP] ${msg}`);
  process.exit(0);
}

function findFfmpeg() {
  const vendored = path.resolve(__dirname, '..', 'vendor', 'ffmpeg', 'bin', 'ffmpeg.exe');
  if (fs.existsSync(vendored)) return vendored;
  const r = spawnSync('ffmpeg', ['-version'], { stdio: 'ignore' });
  return !r.error && r.status === 0 ? 'ffmpeg' : null;
}

const isBlue = (c) => c.b > 140 && c.r < 90;
const str = (c) => `(${c.r},${c.g},${c.b})`;

async function main() {
  console.log(`=== xleth stopped preview still contract (${native.config}) ===\n`);
  const ffmpeg = findFfmpeg();
  if (!ffmpeg) skip('ffmpeg not found');
  const work = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth-still-test-'));
  const file = path.join(work, 'red-blue.mp4');
  // A keyframe every second: a still is the keyframe at or before its time.
  const made = spawnSync(ffmpeg, ['-y',
    '-f', 'lavfi', '-i', 'color=c=red:s=640x360:d=6:r=30', '-f', 'lavfi', '-i', 'color=c=blue:s=640x360:d=6:r=30',
    '-filter_complex', '[0][1]concat=n=2', '-pix_fmt', 'yuv420p', '-c:v', 'libx264', '-preset', 'ultrafast', '-g', '30', file],
  { stdio: 'ignore' });
  if (made.status !== 0) skip(`ffmpeg could not make ${file}`);

  const addon = require(native.addonPath);
  ok(addon.initialize({}) === true, 'initialize() returns true');
  if (!addon.diag_getVisualPreviewDiagnostic().compositorReady) {
    addon.shutdown();
    skip('GPU preview compositor did not initialise (no usable D3D11 device).');
  }
  addon.timeline_setPreviewPosterMode(true);
  addon.project_newBlank();
  addon.timeline_setBPM(120);
  const trackId = addon.timeline_addTrack({ name: 'V', volume: 1.0, order: 0 });
  const sourceId = addon.project_importSource(file);
  const regionId = addon.timeline_addRegion({ name: 'R', label: 'R', sourceId, startTime: 8, endTime: 10 });
  addon.timeline_addClip({ trackId, regionId, positionTicks: 0, durationTicks: 4 * PPQ, velocity: 1.0 });
  addon.timeline_setGridLayout({
    columns: 1, rows: 1, previewFps: 1, gapScale: 0,
    fullscreenLayers: [{ trackId, opacity: 1.0, zOrder: 0, placement: 'behind', box: { x: 0, y: 0, w: 1, h: 1 } }],
  });
  ok(addon.project_saveAs(work, 'P') === true, 'the project is saved');

  const counter = (name) => addon.diag_getVisualPreviewDiagnostic().counters[name];
  const look = () => {
    const f = addon.getCurrentFrame();
    const o = (Math.floor(f.height / 2) * f.width + Math.floor(f.width / 2)) * 4;
    return { r: f.data[o], g: f.data[o + 1], b: f.data[o + 2] };
  };
  async function until(is, ms) {
    for (const end = Date.now() + ms; !is() && Date.now() < end;) await sleep(20);
    return is();
  }
  const proxies = path.join(work, 'proxies');
  const stills = () => (fs.existsSync(proxies) ? fs.readdirSync(proxies) : []).filter((f) => f.endsWith('.xlposter.jpg'));
  ok(await until(() => stills().length === 2 && addon.proxy_getStatus().pending === 0, 20000), `both stills are on disk (${stills().join(', ')})`);

  // Opens the project and seeks while the preview's thread sleeps.
  async function openAsleep() {
    for (let i = 0; i < 5; ++i) {
      const before = counter('videoTickCount');
      await until(() => counter('videoTickCount') !== before, 3000);
      await sleep(100);   // that tick has drawn what it had to and sleeps now
      const tick = counter('videoTickCount');
      const draws = counter('compositeFrameCount');
      if (addon.project_load(work) !== true) return null;
      addon.transport_seek(1);
      if (counter('videoTickCount') === tick) return draws;
    }
    return null;
  }
  for (let i = 1; i <= 3; ++i) {
    const draws = await openAsleep();
    ok(draws !== null, `opening ${i}: the project and the seek arrive between two pictures`);
    await until(() => counter('compositeFrameCount') > draws, 1500);
    await until(() => isBlue(look()), 3000);
    ok(isBlue(look()), `opening ${i}: the clip's own still is shown ${str(look())}`);
    await sleep(2200);
    const drawn = counter('compositeFrameCount') - draws;
    ok(drawn === 2, `opening ${i}: two pictures were drawn and then no more (${drawn})`);
  }
  ok(addon.timeline_getPreviewPosterMode() === true, 'poster mode is still on');

  addon.shutdown();
  fs.rmSync(work, { recursive: true, force: true });
  console.log(`\n=== ${passed} passed, ${failed} failed ===`);
  process.exit(failed ? 1 : 0);
}

main().catch((e) => { console.error(e); process.exit(1); });
