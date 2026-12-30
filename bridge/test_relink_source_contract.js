'use strict';
//
// bridge/test_relink_source_contract.js
//
// project_relinkSource points a source at another file outside the undo stack
// (an edited text image, a relinked missing file). It has to mark the project
// changed until a save / load / new project, and show the new file in the
// preview by itself: paused, playing, held after a clip, and over the proxies
// made from the old file. The stills carry data after their last pixel, as
// XLETH's text images do.
//
// The preview half SKIPs without ffmpeg or a D3D11 GPU.
//

const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawnSync } = require('child_process');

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

const isRed = ([r, g, b]) => r > 140 && g < 90 && b < 90;
const isGreen = ([r, g, b]) => g > 140 && r < 90 && b < 90;
const isBlue = ([r, g, b]) => b > 140 && r < 90 && g < 90;

// Top-down 32-bit BMP of one opaque colour, with a tail after the pixels.
function writeStill(file, [r, g, b]) {
  const w = 320, h = 180, px = Buffer.alloc(w * h * 4);
  for (let i = 0; i < px.length; i += 4) { px[i] = b; px[i + 1] = g; px[i + 2] = r; px[i + 3] = 255; }
  const hd = Buffer.alloc(54);
  hd.write('BM', 0, 'ascii'); hd.writeUInt32LE(54 + px.length, 2); hd.writeUInt32LE(54, 10); hd.writeUInt32LE(40, 14);
  hd.writeInt32LE(w, 18); hd.writeInt32LE(-h, 22); hd.writeUInt16LE(1, 26); hd.writeUInt16LE(32, 28); hd.writeUInt32LE(px.length, 34);
  const tail = Buffer.from('XLETHTEXT1\n' + JSON.stringify({ text: 'Привет 日本 😀' }), 'utf8');
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, Buffer.concat([hd, px, tail]));
  return file;
}

function findFfmpeg() {
  const vendored = path.resolve(__dirname, '../vendor/ffmpeg/bin/ffmpeg.exe');
  if (fs.existsSync(vendored)) return vendored;
  const r = spawnSync('ffmpeg', ['-version'], { stdio: 'ignore' });
  return !r.error && r.status === 0 ? 'ffmpeg' : null;
}

async function main() {
  const work = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth-relink-test-'));
  // Same source name in three folders, as saves of one text are. Text in any
  // script becomes the file name.
  const NAME = 'Text - Привет 日本 😀.bmp';
  const RED = writeStill(path.join(work, 'a', NAME), [220, 0, 0]);
  const BLUE = writeStill(path.join(work, 'b', NAME), [0, 0, 220]);
  const GREEN = writeStill(path.join(work, 'c', NAME), [0, 220, 0]);
  process.chdir(work);

  const addon = require(addonPath);
  ok(addon.initialize({}) === true, 'initialize() returns true');

  console.log('\n[ a relink marks the project changed ]');
  addon.project_newBlank();
  const sid = addon.project_importSource(RED);
  addon.timeline_addTrack({ name: 'Before the save', volume: 1, order: 0 });
  const project = path.join(work, 'Проект 日本');
  ok(addon.project_saveAs(project, 'P') === true && !addon.project_isDirty(), 'a saved project is clean');

  ok(addon.project_relinkSource(sid, path.join(work, 'missing.bmp')) === false && !addon.project_isDirty(),
     'a relink to a missing file changes nothing');
  const couldUndo = addon.undo_canUndo();
  ok(addon.project_relinkSource(sid, BLUE) === true && addon.project_isDirty(), 'a relink alone marks it changed');
  ok(addon.undo_canUndo() === couldUndo && !addon.undo_canRedo(), 'and leaves the undo history alone');
  ok(addon.project_save() === true && !addon.project_isDirty(), 'a save clears the mark');

  addon.project_relinkSource(sid, RED);
  addon.timeline_addTrack({ name: 'After the relink', volume: 1, order: 1 });
  addon.undo_undo();
  ok(addon.project_isDirty(), 'undoing a later edit does not clear it');
  addon.project_save();
  addon.project_relinkSource(sid, BLUE);
  while (addon.undo_canUndo()) addon.undo_undo();
  ok(addon.project_isDirty(), 'nor does undoing the whole history');
  while (addon.undo_canRedo()) addon.undo_redo();
  ok(addon.project_isDirty(), 'nor redoing it back to the last save');

  addon.project_load(project);
  ok(!addon.project_isDirty(), 'loading a project clears it');
  addon.project_relinkSource(addon.timeline_getSources()[0].id, GREEN);
  addon.project_newBlank();
  ok(!addon.project_isDirty(), 'a new project clears it');

  console.log('\n[ a still\'s clips are labelled after the new file ]');
  const named = addon.project_importSource(RED);
  const auto = addon.timeline_addRegion({ name: NAME, label: 'Custom', sourceId: named, startTime: 0, endTime: 0.04 });
  const mine = addon.timeline_addRegion({ name: 'My title', label: 'Custom', sourceId: named, startTime: 0, endTime: 0.04 });
  const RENAMED = writeStill(path.join(work, 'd', 'Text - bye.bmp'), [0, 220, 0]);
  addon.project_relinkSource(named, RENAMED);
  const nameOf = (id) => addon.timeline_getRegions().find((r) => r.id === id).name;
  ok(nameOf(auto) === 'Text - bye.bmp', `the automatic name follows (${nameOf(auto)})`);
  ok(nameOf(mine) === 'My title', 'a name the user gave stays');
  addon.project_newBlank();

  const ffmpeg = findFfmpeg();
  const gpu = addon.diag_getVisualPreviewDiagnostic().compositorReady;
  if (!ffmpeg || !gpu) {
    console.log(`\n  SKIP  preview half (${ffmpeg ? 'no D3D11 compositor' : 'ffmpeg not found'})`);
    addon.shutdown();
    process.exit(failed ? 1 : 0);
  }
  addon.timeline_setPreviewPosterMode(false);
  addon.setBPM(120);

  const centre = () => {
    const f = addon.getCurrentFrame();
    const o = ((f.height >> 1) * f.width + (f.width >> 1)) * 4;
    return [f.data[o], f.data[o + 1], f.data[o + 2]];
  };
  async function previewColor(ticks) {
    const r = addon.video_requestPreviewFrameAtTimelinePosition({ ticks });
    const deadline = Date.now() + 6000;
    while (Date.now() < deadline) {
      const d = addon.diag_getVisualPreviewDiagnostic();
      if (d.stoppedPreview && d.stoppedPreview.publishedSeq >= r.seq) break;
      await sleep(40);
    }
    return centre();
  }
  // What the preview turns into on its own: nothing here asks for a new frame.
  async function becomes(is) {
    const deadline = Date.now() + 8000;
    while (Date.now() < deadline) {
      if (is(centre())) return true;
      await sleep(40);
    }
    console.log(`        still (${centre()})`);
    return false;
  }
  async function playStop() {
    addon.play();
    await sleep(200);
    addon.stop();
    await sleep(120);
  }
  function addClip(file, positionTicks, durationTicks, endTime) {
    const sourceId = addon.project_importSource(file);
    const trackId = addon.timeline_addTrack({ name: 'V', volume: 1, order: 0 });
    const regionId = addon.timeline_addRegion({ name: 'R', label: 'R', sourceId, startTime: 0, endTime });
    addon.timeline_addClip({ trackId, regionId, positionTicks, durationTicks, velocity: 1 });
    addon.timeline_setGridLayout({
      columns: 1, rows: 1, previewFps: 30, gapScale: 0,
      fullscreenLayers: [{ trackId, opacity: 1, zOrder: 0, placement: 'behind', box: { x: 0, y: 0, w: 1, h: 1 } }],
    });
    return { sourceId, trackId };
  }
  const stillSeconds = 0.04;

  console.log('\n[ a still: paused, then playing ]');
  addon.project_newBlank();
  const still = addClip(RED, 0, 64 * PPQ, stillSeconds);
  await playStop();
  ok(isRed(await previewColor(0)), `paused on the old picture (${centre()})`);
  addon.project_relinkSource(still.sourceId, BLUE);
  ok(await becomes(isBlue), 'the paused preview redraws with the new file');
  addon.play();
  await sleep(400);
  ok(isBlue(centre()), `playing shows it too (${centre()})`);
  addon.project_relinkSource(still.sourceId, GREEN);
  ok(await becomes(isGreen), 'a relink while playing shows the new file');
  addon.stop();

  console.log('\n[ a frame held after the clip ]');
  addon.project_newBlank();
  const held = addClip(RED, PPQ, PPQ, stillSeconds);
  addon.timeline_setVideoHoldLastFrame(held.trackId, true);
  await playStop();
  await previewColor(PPQ + PPQ / 2);
  ok(isRed(await previewColor(3 * PPQ)), `the gap holds the old picture (${centre()})`);
  addon.project_relinkSource(held.sourceId, BLUE);
  const afterGap = await previewColor(3 * PPQ);
  ok(isBlue(afterGap), `the held picture is the new file (${afterGap})`);

  console.log('\n[ a video with proxies built from the old file ]');
  const video = (color) => {
    const file = path.join(work, `${color}.mp4`);
    spawnSync(ffmpeg, ['-y', '-loglevel', 'error', '-f', 'lavfi', '-i', `color=c=${color}:s=1280x720:d=3:r=30`,
      '-pix_fmt', 'yuv420p', '-c:v', 'libx264', '-preset', 'ultrafast', file]);
    return file;
  };
  const redVideo = video('red');
  const blueVideo = video('blue');
  addon.project_newBlank();
  const clip = addClip(redVideo, 0, 8 * PPQ, 2);
  // Every colour seen from now until `key` says each source is built, or [] on
  // timeout. Poster mode builds posters and no preview proxies.
  async function seenUntilBuilt(key = 'previewProxyReady') {
    await playStop();
    const seen = [];
    const deadline = Date.now() + 60000;
    while (Date.now() < deadline) {
      const done = addon.proxy_getStatus().pending === 0
        && addon.diag_getVisualPreviewDiagnostic().activeSources.every((s) => s[key]);
      seen.push(await previewColor(PPQ));
      if (done) return seen;
      await sleep(50);
    }
    return [];
  }
  const all = (seen, is) => seen.length > 0 && seen.every(is);
  ok(all(await seenUntilBuilt(), isRed), 'the old video with its proxies');
  addon.project_relinkSource(clip.sourceId, blueVideo);
  ok(await becomes(isBlue), 'the paused preview redraws with the new video');
  ok(all(await seenUntilBuilt(), isBlue), 'and never goes back to an old proxy');
  addon.timeline_setPreviewPosterMode(true);
  addon.project_relinkSource(clip.sourceId, redVideo);
  ok(all(await seenUntilBuilt('posterReady'), isRed), 'poster mode shows the new file too');
  // A poster job still running on the old file must not install its picture.
  const posterOf = () => path.basename(addon.diag_getVisualPreviewDiagnostic().activeSources[0].posterPath);
  ok(posterOf().startsWith('red.'), `and keeps the new file's poster (${posterOf()})`);
  addon.project_relinkSource(clip.sourceId, blueVideo);  // blue's poster exists: instant
  addon.project_relinkSource(clip.sourceId, redVideo);
  await seenUntilBuilt('posterReady');
  ok(posterOf().startsWith('red.'), `even after two quick relinks (${posterOf()})`);

  addon.shutdown();
}

main().then(() => {
  console.log(failed ? `\n${failed} FAILED` : '\nALL PASS');
  process.exit(failed ? 1 : 0);
}).catch((e) => { console.error(e); process.exit(1); });
