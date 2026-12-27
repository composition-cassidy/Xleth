'use strict';
//
// bridge/test_stop_preview_contract.js
//
// Stop moves the playhead to the start, so the preview has to show the start. It
// used to keep the last played frame until something else asked for a redraw.
// Pause keeps its frame, also when a redraw is asked for while paused.
//
// 120 BPM: red on beats 0-2, nothing on 2-4, blue on 4-8.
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

function makeVideo(ffmpeg, color, seconds, file) {
  const r = spawnSync(ffmpeg, ['-y', '-f', 'lavfi', '-i', `color=c=${color}:s=1280x720:d=${seconds}:r=30`,
    '-pix_fmt', 'yuv420p', '-c:v', 'libx264', '-preset', 'ultrafast', file], { stdio: 'ignore' });
  if (r.status !== 0 || !fs.existsSync(file)) skip(`ffmpeg could not make ${file}`);
}

const isRed = (c) => c.r > 140 && c.g < 90 && c.b < 90;
const isBlue = (c) => c.b > 140 && c.r < 90 && c.g < 90;
const str = (c) => `(${c.r},${c.g},${c.b})`;

const isBlack = (c) => c.r < 30 && c.g < 30 && c.b < 30;

async function main() {
  console.log(`=== xleth stop preview contract (${native.config}) ===\n`);
  const ffmpeg = findFfmpeg();
  if (!ffmpeg) skip('ffmpeg not found');
  const work = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth-stop-test-'));
  const RED = path.join(work, 'red.mp4');
  const BLUE = path.join(work, 'blue.mp4');
  makeVideo(ffmpeg, 'red', 3, RED);
  makeVideo(ffmpeg, 'blue', 3, BLUE);

  const addon = require(native.addonPath);
  ok(addon.initialize({}) === true, 'initialize() returns true');
  if (!addon.diag_getVisualPreviewDiagnostic().compositorReady) {
    addon.shutdown();
    skip('GPU preview compositor did not initialise (no usable D3D11 device).');
  }
  addon.timeline_setPreviewPosterMode(false);
  addon.project_newBlank();
  addon.timeline_setBPM(120);
  const trackId = addon.timeline_addTrack({ name: 'V', volume: 1.0, order: 0 });
  const addClip = (file, positionTicks, durationTicks) => {
    const sourceId = addon.project_importSource(file);
    const regionId = addon.timeline_addRegion({ name: 'R', label: 'R', sourceId, startTime: 0, endTime: 2 });
    return addon.timeline_addClip({ trackId, regionId, positionTicks, durationTicks, velocity: 1.0 });
  };
  const layout = {
    columns: 1, rows: 1, previewFps: 30, gapScale: 0,
    slots: [{ trackId, gridX: 0, gridY: 0, spanX: 8, spanY: 8, opacity: 1.0, zOrder: 0 }],
    fullscreenLayers: [],
  };
  const redClip = addClip(RED, 0, 2 * PPQ);
  addClip(BLUE, 4 * PPQ, 4 * PPQ);
  addon.timeline_setGridLayout(layout);

  // What the preview shows now. Nothing here asks for a frame.
  const look = () => {
    const f = addon.getCurrentFrame();
    const o = (Math.floor(f.height / 2) * f.width + Math.floor(f.width / 2)) * 4;
    return { r: f.data[o], g: f.data[o + 1], b: f.data[o + 2] };
  };
  // Waits for a colour, for up to 3 s, and checks that it then stays.
  async function shows(is, label) {
    const deadline = Date.now() + 3000;
    while (!is(look()) && Date.now() < deadline) await sleep(30);
    await sleep(150);
    ok(is(look()), `${label} ${str(look())}`);
  }
  async function click(beat) {   // on the ruler, as TimelineView does it
    addon.video_requestPreviewFrameAtTimelinePosition({ beat });
    addon.transport_seek(beat);
  }

  for (const t = Date.now(); addon.proxy_getStatus().pending > 0 && Date.now() - t < 20000;) await sleep(50);

  console.log('[ Stop ]');
  addon.play();
  await shows(isRed, 'playing shows the clip');
  await sleep(1100);
  await shows(isBlack, 'playing past its end shows black');
  addon.stop();
  await shows(isRed, 'Stop brings the first frame back');

  await click(5);
  await shows(isBlue, 'a click on beat 5 shows blue');
  addon.stop();
  await shows(isRed, 'Stop while stopped shows the start, not the last click');

  await click(5);
  await shows(isBlue, 'clicked on beat 5 again');
  addon.play();
  await sleep(300);
  addon.stop();
  await shows(isRed, 'Stop after playing from beat 5 shows the start');

  console.log('[ Space in play / stop mode: stop, then a seek back ]');
  addon.play();
  await sleep(300);
  addon.stop();
  await click(5);
  await shows(isBlue, 'the place it returns to is shown');

  console.log('[ Pause ]');
  addon.stop();
  await shows(isRed, 'at the start');
  addon.transport_seek(4);
  addon.play();
  await shows(isBlue, 'playing the second clip');
  addon.pause();
  await shows(isBlue, 'Pause keeps the frame');
  addon.timeline_setGridLayout(layout);
  await sleep(300);
  await shows(isBlue, 'an edit while paused keeps the position');

  console.log('[ an empty start ]');
  addon.stop();
  addon.timeline_removeClip(redClip);
  await click(5);
  await shows(isBlue, 'beat 5 is blue');
  addon.stop();
  await shows(isBlack, 'Stop shows black when nothing is at the start');

  addon.shutdown();
  fs.rmSync(work, { recursive: true, force: true });
  console.log(`\n=== ${passed} passed, ${failed} failed ===`);
  process.exit(failed ? 1 : 0);
}

main().catch((e) => { console.error(e); process.exit(1); });
