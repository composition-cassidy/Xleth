'use strict';
//
// bridge/test_video_rotation_contract.js
//
// A phone video filmed on its side is upright in the preview, the export, the
// stills, a swapped video and an exported sample, and its saved size is the upright
// one. A project saved before rotation was supported keeps showing the same video as
// filmed. All of it runs once with GPU decoding and once without.
//
// SKIPs without ffmpeg or a D3D11 GPU.
//

const assert = require('assert');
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
const W = 360, H = 360;   // a square canvas: a picture stretched over it keeps its corners
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const vendored = path.resolve(__dirname, '../vendor/ffmpeg/bin/ffmpeg.exe');
const FFMPEG = fs.existsSync(vendored) ? vendored : 'ffmpeg';
const ffmpeg = (...args) => {
  const r = spawnSync(FFMPEG, ['-y', '-loglevel', 'error', ...args], { maxBuffer: 1 << 28 });
  if (r.error || r.status !== 0) throw new Error(`ffmpeg: ${r.error || r.stderr}`);
  return r.stdout;
};
const skip = (msg) => { console.log(`[SKIP] ${msg}`); process.exit(0); };

// Corners clockwise from the top left. As filmed: red, green, white, blue.
// Turning clockwise moves each one on.
const FILMED = 'RGWB';
const upright = (rotation) => {
  let s = FILMED;
  for (let i = 0; i < rotation; i += 90) s = s[3] + s.slice(0, 3);
  return s;
};
function corners({ width, height, data }, channels = 4) {
  const at = (x, y) => {
    const o = (Math.floor((height * y) / 4) * width + Math.floor((width * x) / 4)) * channels;
    const [r, g, b] = [data[o] > 150, data[o + 1] > 150, data[o + 2] > 150];
    return r && g && b ? 'W' : r && !g && !b ? 'R' : g && !r && !b ? 'G' : b && !r && !g ? 'B' : '?';
  };
  return at(1, 1) + at(3, 1) + at(3, 3) + at(1, 3);
}
function decodeFile(file, seconds, w, h) {
  const data = ffmpeg('-noautorotate', ...(seconds ? ['-ss', String(seconds)] : []), '-i', file, '-frames:v', '1', '-vf', `scale=${w}:${h}`,
    '-f', 'rawvideo', '-pix_fmt', 'rgba', '-');
  return { width: w, height: h, data };
}

let checks = 0;
const equal = (got, want, label) => { checks += 1; assert.deepStrictEqual(got, want, label); console.log(`  PASS  ${label}`); };

async function main() {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth-rotation-'));
  const file = (n) => path.join(dir, n);
  try {
    ffmpeg('-f', 'lavfi', '-i', 'color=red:size=1280x720:rate=30:duration=2,format=rgb24,'
      + 'drawbox=640:0:640:360:lime:fill,drawbox=640:360:640:360:white:fill,drawbox=0:360:640:360:blue:fill',
      '-f', 'lavfi', '-i', 'sine=duration=2', '-pix_fmt', 'yuv420p', '-c:v', 'libx264', '-crf', '14', '-c:a', 'aac', file('plain.mp4'));
    for (const r of [90, 180, 270])
      ffmpeg('-display_rotation', String(360 - r), '-i', file('plain.mp4'), '-c', 'copy', file(`phone${r}.mov`));
  } catch (e) { skip(e.message); }

  const addon = require(addonPath);
  addon.initialize({});
  if (!addon.diag_getVisualPreviewDiagnostic().compositorReady) { addon.shutdown(); skip('no D3D11 compositor'); }

  const source = () => addon.timeline_getSources()[0];
  async function scene(rotation) {
    addon.project_newBlank();
    addon.timeline_setPreviewPosterMode(false);
    addon.timeline_setBPM(120);
    const sourceId = addon.project_importSource(rotation ? file(`phone${rotation}.mov`) : file('plain.mp4'));
    const trackId = addon.timeline_addTrack({ name: 'V', volume: 1, order: 0 });
    const regionId = addon.timeline_addRegion({ name: 'R', label: 'R', sourceId, startTime: 0, endTime: 1.5 });
    // Twice, because an export makes no proxy of a source it reads once.
    for (const at of [0, 1.5]) addon.timeline_addClip({ trackId, regionId, positionTicks: at * PPQ, durationTicks: 1.5 * PPQ, velocity: 1 });
    addon.timeline_setGridLayout({
      columns: 1, rows: 1, previewFps: 30, gapScale: 0, canvasWidth: W, canvasHeight: H,
      fullscreenLayers: [{ trackId, opacity: 1, zOrder: 0, placement: 'behind', box: { x: 0, y: 0, w: 1, h: 1 } }],
    });
    return { sourceId, regionId };
  }

  // What the preview shows from now until the proxy has been in use for a while:
  // every picture on the way, so the original, the proxy and the change between them.
  async function previews() {
    const seen = new Set();
    let engaged = false;
    for (let after = 0, n = 0; after < 5 && n < 200; n += 1) {
      const { seq } = addon.video_requestPreviewFrameAtTimelinePosition({ ticks: 200 + (n % 20) * 60 });
      for (const t = Date.now(); addon.diag_getVisualPreviewDiagnostic().stoppedPreview.publishedSeq < seq && Date.now() - t < 5000;) await sleep(5);
      const f = addon.getCurrentFrame();
      // The square canvas sits in the middle of the preview picture.
      const side = Math.min(f.width, f.height), left = (f.width - side) >> 1, top = (f.height - side) >> 1;
      const data = Buffer.alloc(side * side * 4);
      for (let y = 0; y < side; y += 1)
        Buffer.from(f.data.buffer, f.data.byteOffset + ((top + y) * f.width + left) * 4, side * 4).copy(data, y * side * 4);
      seen.add(corners({ width: side, height: side, data }));
      const shown = addon.diag_getVisualPreviewDiagnostic().activeSources.at(0);
      if (addon.proxy_getStatus().pending === 0 && shown.previewProxyReady) after += 1;
      engaged = shown.previewProxyReady;
    }
    assert(engaged, 'the preview proxy came into use');
    return [...seen];
  }
  async function exported(useSourceMedia) {
    const out = file('out.mp4');
    fs.rmSync(out, { force: true });
    assert(addon.video_exportStart({ outputPath: out, videoCodec: 'h264', rateControl: 'crf', crf: 18, useSourceMedia,
      width: W, height: H, fpsNum: 30, fpsDen: 1, startBeat: 0, endBeat: 2 }), 'export starts');
    let p = null;
    for (const t = Date.now(); Date.now() - t < 60000; await sleep(50)) {
      p = addon.video_exportGetProgress();
      if (p && !p.running) break;   // the preview is held until this answer
    }
    assert(p && p.complete && !p.failed, `export completes: ${p && p.error}`);
    if (!useSourceMedia) {
      const dir = path.dirname(addon.diag_getVisualPreviewDiagnostic().activeSources[0].previewProxyPath);
      assert(fs.readdirSync(dir).some((f) => f.includes('.360p.')), 'the export made its own proxy');
    }
    return corners(decodeFile(out, 0.5, W, H));
  }
  function still(sourceId) {
    const jpg = file('still.jpg');
    let bytes = addon.video_getFrame(sourceId, 0.5, 320, 320, 95);
    if (!bytes) { addon.video_openSource(sourceId); bytes = addon.video_getFrame(sourceId, 0.5, 320, 320, 95); }
    fs.writeFileSync(jpg, bytes);
    return corners(decodeFile(jpg, 0, 320, 320));
  }

  for (const rotation of [0, 90, 180, 270]) {
    console.log(`\n[ turned ${rotation} ]`);
    const want = upright(rotation);
    const { sourceId, regionId } = await scene(rotation);
    const s = source();
    equal([s.width, s.height, s.rotation], rotation % 180 ? [720, 1280, rotation] : [1280, 720, rotation], 'import saves the turn and the upright size');
    equal(await previews(), [want], `preview is ${want} from the original and the proxy`);
    equal(await exported(true), want, 'export from the original');
    equal(await exported(false), want, 'export with proxies');
    equal(still(sourceId), want, 'still');
    if (rotation % 180 === 0) continue;

    const project = file(`p${rotation}`);
    equal(addon.project_saveAs(project, 'P'), true, 'the project saves');
    addon.project_load(project);
    equal([source().width, source().rotation], [720, rotation], 'the turn survives save and load');
    equal(await previews(), [want], 'and the preview is the same');

    const section = addon.video_exportRegion(regionId);
    equal(section.success, true, `a sample exports ${section.error || ''}`);
    equal(corners(decodeFile(section.path, 0.5, 320, 320)), want, 'an exported sample is upright in any program');
    equal(addon.video_swapRegionVideo(regionId, section.path).success, true, 'and can be swapped in');
    await sleep(300);
    equal(await previews(), [want], 'where it is not turned again');
    equal(addon.video_swapRegionVideo(regionId, file('phone180.mov')).success, true, 'another phone video can be swapped in');
    await sleep(300);
    equal(await previews(), [upright(180)], 'with its own turn');
    equal(await exported(true), upright(180), 'in the export too');

    // The same project as a version without rotation would have saved it.
    const json = path.join(project, 'project.json');
    const saved = JSON.parse(fs.readFileSync(json, 'utf8'));
    const list = (saved.timeline || saved).sources;
    delete list[0].rotation;
    Object.assign(list[0], { width: 1280, height: 720 });
    fs.writeFileSync(json, JSON.stringify(saved));
    addon.project_load(project);
    equal([source().width, source().height, source().rotation], [1280, 720, 0], 'an old project keeps the size as filmed');
    equal(await previews(), [FILMED], 'and shows the video as filmed');
    equal([await exported(true), await exported(false), still(source().id)], [FILMED, FILMED, FILMED], 'in the exports and the still too');
    assert(addon.project_save());
    addon.project_load(project);
    addon.project_relinkSource(source().id, file(`phone${rotation}.mov`));
    equal([source().width, source().rotation], [1280, 0], 'saving and relinking it changes nothing');

    addon.project_importSource(file(`phone${rotation}.mov`));
    const again = addon.timeline_getSources().at(-1);
    equal([again.width, again.rotation], [720, rotation], 'importing the video again gives the upright one');
    equal([still(source().id), still(again.id)], [FILMED, want], 'beside the old one');
  }

  const { sourceId } = await scene(90);
  addon.project_relinkSource(sourceId, file('plain.mp4'));
  equal([source().width, source().rotation], [1280, 0], 'a new source takes the turn of the file it is relinked to');
  equal(await previews(), [FILMED], 'and shows it');

  addon.shutdown();
  fs.rmSync(dir, { recursive: true, force: true });
  console.log(`\nALL PASS (${checks} checks)`);
  process.exit(0);
}

if (process.argv[2] === 'run') {
  main().catch((e) => { console.error(e); process.exit(1); });
} else {
  let status = 0;
  for (const [label, env] of [['GPU decoding on', {}], ['GPU decoding off', { XLETH_HW_D3D11VA: '0' }]]) {
    console.log(`\n=== ${label} ===`);
    const r = spawnSync(process.execPath, [__filename, 'run'], { stdio: 'inherit', env: { ...process.env, ...env } });
    if (r.status !== 0) status = 1;
  }
  process.exit(status);
}
