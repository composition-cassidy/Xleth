'use strict';
//
// bridge/test_unsaved_project_folder_contract.js
//
// Every unsaved project has a folder of its own. They used to share one relative
// "proxies" folder in the engine's working folder, and region proxies are named by
// region id alone, so a second blank project showed the first one's video.
//
// Driven through the real addon with real proxies. TEMP and the project folders
// have non-English names on purpose. SKIPs without ffmpeg or a D3D11 GPU.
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

async function main() {
  console.log(`=== xleth unsaved project folder contract (${native.config}) ===\n`);
  const ffmpeg = findFfmpeg();
  if (!ffmpeg) skip('ffmpeg not found');

  const work = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth-folder-test-'));
  const temp = path.join(work, 'Žofie é日本');
  const cwd = path.join(work, 'cwd');
  fs.mkdirSync(temp);
  fs.mkdirSync(cwd);
  const RED = path.join(work, 'red.mp4');
  const BLUE = path.join(work, 'blue.mp4');
  makeVideo(ffmpeg, 'red', 3, RED);
  // Long, so its whole-source proxy takes a while: until that is ready the
  // preview draws from the region proxy, the file two projects could share.
  makeVideo(ffmpeg, 'blue', 120, BLUE);
  process.env.TEMP = temp;
  process.env.TMP = temp;
  process.chdir(cwd);

  const unsavedDirs = () => fs.readdirSync(temp).filter((n) => n.startsWith('xleth-unsaved-'));

  // What two crashed sessions left behind, one of them long ago.
  const daysAgo = (n) => new Date(Date.now() - n * 24 * 3600 * 1000);
  const leftover = (c, days) => {
    const dir = path.join(temp, `xleth-unsaved-${c.repeat(32)}`);
    fs.mkdirSync(dir);
    fs.utimesSync(dir, daysAgo(days), daysAgo(days));
    return dir;
  };
  const old = leftover('a', 8);
  const recent = leftover('b', 6);

  const addon = require(native.addonPath);
  ok(addon.initialize({}) === true, 'initialize() returns true');
  ok(!fs.existsSync(old), 'starting up deletes an old leftover folder');
  ok(fs.existsSync(recent), 'and keeps a recent one');
  fs.rmdirSync(recent);
  if (!addon.diag_getVisualPreviewDiagnostic().compositorReady) {
    addon.shutdown();
    skip('GPU preview compositor did not initialise (no usable D3D11 device).');
  }
  addon.timeline_setPreviewPosterMode(false);

  // Clips become video events on play, and stay after stop.
  async function playStop() {
    addon.play();
    await sleep(200);
    addon.stop();
    await sleep(120);
  }

  // Colour in the middle of the stopped preview.
  async function previewColor() {
    const r = addon.video_requestPreviewFrameAtTimelinePosition({ ticks: PPQ });
    const deadline = Date.now() + 6000;
    while (Date.now() < deadline) {
      const d = addon.diag_getVisualPreviewDiagnostic();
      if (d.stoppedPreview && d.stoppedPreview.publishedSeq >= r.seq) break;
      await sleep(40);
    }
    const f = addon.getCurrentFrame();
    const o = (Math.floor(f.height / 2) * f.width + Math.floor(f.width / 2)) * 4;
    return { r: f.data[o], g: f.data[o + 1], b: f.data[o + 2] };
  }

  const sourceProxyReady = () => addon.diag_getVisualPreviewDiagnostic()
    .activeSources.every((s) => s.previewProxyReady);

  // Look at the preview from now until every proxy is built. Returns the colours
  // seen, or [] if the proxies never finished.
  async function colorsUntilBuilt() {
    await playStop();
    const seen = [];
    const deadline = Date.now() + 60000;
    while (Date.now() < deadline) {
      const s = addon.proxy_getStatus();
      const done = s.pending === 0 && sourceProxyReady();
      seen.push(await previewColor());
      if (done) return seen;
      await sleep(50);
    }
    return [];
  }
  const all = (seen, is) => seen.length > 0 && seen.every(is);
  const show = (seen) => `${seen.length} looks: ${[...new Set(seen.map(str))].join(' ')}`;

  // One full-canvas clip of `video`. Ids restart per project, so every call
  // makes the same region id.
  function addVideo(video) {
    const sourceId = addon.project_importSource(video);
    const trackId = addon.timeline_addTrack({ name: 'V', volume: 1.0, order: 0 });
    const regionId = addon.timeline_addRegion({ name: 'R', label: 'R', sourceId, startTime: 0, endTime: 2 });
    addon.timeline_addClip({ trackId, regionId, positionTicks: 0, durationTicks: 8 * PPQ, velocity: 1.0 });
    addon.timeline_setGridLayout({
      columns: 1, rows: 1, previewFps: 30, gapScale: 0,
      fullscreenLayers: [{ trackId, opacity: 1.0, zOrder: 0, placement: 'behind', box: { x: 0, y: 0, w: 1, h: 1 } }],
    });
    return { sourceId, regionId };
  }

  console.log('\n[ two unsaved projects in a row ]');
  addon.project_newBlank();
  const a = addVideo(RED);
  let seen = await colorsUntilBuilt();
  ok(all(seen, isRed), `project A shows video A (${show(seen)})`);
  const dirsA = unsavedDirs();
  ok(dirsA.length === 1, `project A has one folder of its own (${dirsA.length})`);

  ok(addon.project_newBlank().ok === true, 'project_newBlank closes project A');
  ok(unsavedDirs().length === 0, 'closing project A deletes its folder');
  const b = addVideo(BLUE);
  ok(b.regionId === a.regionId, `both projects use region id ${b.regionId}`);
  seen = await colorsUntilBuilt();
  ok(all(seen, isBlue), `project B shows video B and never video A (${show(seen)})`);
  ok(fs.readdirSync(cwd).length === 0, `nothing is written to the working folder (${fs.readdirSync(cwd)})`);

  const info = addon.project_getInfo();
  ok(!info.projectDir && !info.exportsDir && !info.swappedDir && !info.proxiesDir,
     'the UI is offered no folder for an unsaved project (it would export into it)');

  console.log('\n[ a first save that fails ]');
  const blocked = path.join(work, 'a file');
  fs.writeFileSync(blocked, 'x');
  ok(addon.project_saveAs(path.join(blocked, 'P'), 'P') === false, 'saving under a file fails');
  ok(addon.project_hasProjectDir() === false, 'the project is still unsaved');
  ok(unsavedDirs().length === 1, 'its folder is still there');
  seen = await colorsUntilBuilt();
  ok(all(seen, isBlue), `the preview still shows video B (${show(seen)})`);

  console.log('\n[ first save, close, reopen ]');
  // The chosen folder held another project once: its region proxies carry the
  // same kind of names and must not be picked up.
  const project = path.join(work, 'Проект 日本');
  const proxies = path.join(project, 'proxies');
  fs.mkdirSync(proxies, { recursive: true });
  const foreign = path.join(proxies, '9001.v2.h264.mov');
  fs.copyFileSync(RED, foreign);
  ok(addon.project_saveAs(project, 'Saved') === true, 'project_saveAs succeeded');
  ok(!fs.existsSync(foreign), 'a region proxy of the project that was in that folder is gone');
  ok(unsavedDirs().length === 1, 'the temp folder stays while the project is open');
  seen = await colorsUntilBuilt();
  ok(all(seen, isBlue), `the preview is right after saving (${show(seen)})`);
  ok(fs.readdirSync(proxies).some((n) => n.startsWith(`${b.regionId}.`)),
     `the region proxy is in the project folder (${fs.readdirSync(proxies)})`);
  ok(!fs.readFileSync(path.join(project, 'project.json'), 'utf8').includes('xleth-unsaved-'),
     'project.json does not mention the temp folder');
  ok(!JSON.stringify(addon.diag_getVisualPreviewDiagnostic()).includes('xleth-unsaved-'),
     'the open project no longer points at the temp folder');

  addon.project_newBlank();
  ok(unsavedDirs().length === 0, 'closing the saved project deletes the temp folder it came from');
  ok(addon.project_load(project) === true, 'the saved project opens');
  seen = await colorsUntilBuilt();
  ok(all(seen, isBlue), `the reopened project shows video B (${show(seen)})`);
  ok(!JSON.stringify(addon.diag_getVisualPreviewDiagnostic()).includes('xleth-unsaved-'),
     'the reopened project does not point at a temp folder');

  console.log('\n[ first save while the proxies are still being built ]');
  addon.project_newBlank();
  addVideo(BLUE);
  await playStop();
  ok(!sourceProxyReady(), 'the source proxy is still being built');
  const early = path.join(work, 'early');
  ok(addon.project_saveAs(early, 'Early') === true, 'project_saveAs succeeded');
  seen = await colorsUntilBuilt();
  ok(all(seen, isBlue), `the preview shows its video throughout (${show(seen)})`);
  const built = fs.readdirSync(path.join(early, 'proxies'));
  ok(built.includes(`${b.regionId}.v2.h264.mov`) && built.some((n) => n.includes('.preview.')),
     `both proxies end up in the project folder (${built})`);
  ok(!JSON.stringify(addon.diag_getVisualPreviewDiagnostic()).includes('xleth-unsaved-'),
     'and the preview uses those');

  console.log('\n[ opening a project, and quitting, from an unsaved one ]');
  addon.project_newBlank();
  addVideo(RED);
  seen = await colorsUntilBuilt();
  ok(all(seen, isRed), `a third unsaved project shows its own video (${show(seen)})`);
  ok(unsavedDirs().length === 1, 'and has its own folder');
  ok(addon.project_load(path.join(work, 'nowhere')) === false && unsavedDirs().length === 1,
     'a failed open keeps its folder');
  ok(addon.project_load(project) === true && unsavedDirs().length === 0, 'opening a project deletes it');
  addon.project_newBlank();
  addVideo(RED);
  await colorsUntilBuilt();
  ok(unsavedDirs().length === 1, 'a fourth unsaved project has its own folder');
  addon.shutdown();
  ok(unsavedDirs().length === 0, 'quitting deletes it');

  process.chdir(__dirname);
  try { fs.rmSync(work, { recursive: true, force: true }); } catch (_) { /* left for the OS */ }
  console.log(`\n=== ${passed} passed, ${failed} failed ===`);
  process.exit(failed ? 1 : 0);
}

main().catch((e) => { console.error(e); process.exit(1); });
