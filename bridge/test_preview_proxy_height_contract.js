'use strict';
//
// bridge/test_preview_proxy_height_contract.js
//
// The "Proxy size" setting (Settings > Graphics), through the real addon:
//   1. timeline_setPreviewProxyHeight reaches the engine and accepts only 480 / 720.
//   2. A change makes each source get a proxy of the new height, and the old one
//      stays in use until the new one is ready.
//   3. A change made while a proxy is still being built ends at the new height.
//   4. Switching back reuses the file on disk.
//   5. Opening a project last used at the other height builds the right one.
//
// Needs a D3D11 GPU and vendor/ffmpeg; SKIPs (exit 0) without them.

const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawnSync } = require('child_process');

const addonPath = ['Release', 'Debug']
  .map((c) => path.resolve(__dirname, 'build', process.env.XLETH_NATIVE_CONFIG || c, 'xleth_native.node'))
  .find((p) => fs.existsSync(p));
if (!addonPath) throw new Error('xleth_native.node not found');
process.env.PATH = [
  path.dirname(addonPath),
  path.resolve(__dirname, 'build/vcpkg_installed/x64-windows/bin'),
  path.resolve(__dirname, '../build/vcpkg_installed/x64-windows/bin'),
  process.env.PATH,
].join(';');
const FFMPEG = path.resolve(__dirname, '../vendor/ffmpeg/bin/ffmpeg.exe');

let failed = 0;
function ok(cond, label) {
  if (!cond) failed += 1;
  console.log(`  ${cond ? 'PASS' : 'FAIL'}  ${label}`);
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

async function main() {
  if (!fs.existsSync(FFMPEG)) { console.log('SKIP: vendor/ffmpeg/bin/ffmpeg.exe not found'); return; }
  const work = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth_proxyheight_'));
  const media = path.join(work, 'clip.mp4');
  const made = spawnSync(FFMPEG, ['-v', 'error', '-y', '-f', 'lavfi', '-i',
    'testsrc2=size=1920x1080:rate=24:duration=12', '-c:v', 'libx264', '-preset', 'veryfast',
    '-pix_fmt', 'yuv420p', media]);
  if (made.status !== 0) { console.log('SKIP: could not synthesize test media'); return; }

  const addon = require(addonPath);
  ok(addon.initialize({}) === true, 'initialize() returns true');
  const diag = () => addon.diag_getVisualPreviewDiagnostic();
  if (diag()?.gpuInitialized === false) { console.log('SKIP: no D3D11 GPU'); addon.shutdown(); return; }

  // ── 1. round trip ─────────────────────────────────────────────────────────
  ok(addon.timeline_getPreviewProxyHeight() === 720, 'default height is 720');
  addon.timeline_setPreviewProxyHeight(480);
  ok(addon.timeline_getPreviewProxyHeight() === 480, '480 is accepted');
  addon.timeline_setPreviewProxyHeight(333);
  ok(addon.timeline_getPreviewProxyHeight() === 720, 'any other value means 720');

  const proj = path.join(work, 'project');
  const proxies = path.join(proj, 'proxies');
  addon.timeline_setPreviewPosterMode(false);
  addon.project_create(proj, 'ProxyHeight');
  const sourceId = addon.project_importSource(media);
  const trackId = addon.timeline_addTrack({ name: 'A', volume: 1.0, order: 0 });
  const regionId = addon.timeline_addRegion({ name: 'A', label: 'A', sourceId, startTime: 0, endTime: 12 });
  addon.timeline_addClip({ trackId, regionId, positionTicks: 0, durationTicks: 960 * 24, velocity: 1.0 });

  const source = () => (diag().activeSources || diag().sources || []).find((s) => s.sourceId === sourceId || s.id === sourceId) || {};
  // Every height seen in use on the way there, and whether it was ever without a proxy.
  async function until(height, timeoutMs = 20000) {
    let gap = false;
    for (const end = Date.now() + timeoutMs; Date.now() < end; await sleep(20)) {
      const s = source();
      if (!s.previewProxyReady) gap = true;
      else if (s.previewProxyHeight === height) return { reached: true, gap };
    }
    console.log('  last state:', JSON.stringify(source()));
    return { reached: false, gap };
  }
  const file = (h) => fs.readdirSync(proxies).filter((n) => n.includes(`.preview.${h}p`) && n.endsWith('.mov'));

  addon.play(); await sleep(400); addon.stop();
  ok((await until(720)).reached, 'the source gets a 720p proxy');

  // ── 2. change ─────────────────────────────────────────────────────────────
  addon.timeline_setPreviewProxyHeight(480);
  let r = await until(480);
  ok(r.reached, 'after switching to 480p it gets a 480p proxy');
  ok(!r.gap, 'the 720p proxy stayed in use until then');
  ok(file(480).length === 1 && file(720).length === 1, `both files are on disk (${fs.readdirSync(proxies)})`);

  // ── 4. back ───────────────────────────────────────────────────────────────
  const stamp = () => fs.statSync(path.join(proxies, file(720)[0])).mtimeMs;
  const before = stamp();
  addon.timeline_setPreviewProxyHeight(720);
  r = await until(720);
  ok(r.reached && stamp() === before, 'switching back reuses the 720p file');

  // ── 5. project saved at 720p, opened with the setting at 480p ─────────────
  addon.project_save();
  for (const n of file(480)) fs.rmSync(path.join(proxies, n));
  addon.timeline_setPreviewProxyHeight(480);
  ok(addon.project_load(proj) === true, 'project_load');
  ok(source().previewProxyReady === true, 'the 720p proxy is in use right after opening');
  ok((await until(480)).reached, 'and the 480p one is built and takes over');

  // ── 3. change while a build is running ────────────────────────────────────
  addon.timeline_setPreviewProxyHeight(720);
  await until(720);
  addon.project_save();
  addon.project_create(path.join(work, 'other'), 'Other');
  for (const n of fs.readdirSync(proxies).filter((f) => f.includes('.preview.'))) fs.rmSync(path.join(proxies, n));
  addon.project_load(proj);                       // starts the 720p build
  addon.timeline_setPreviewProxyHeight(480);
  ok((await until(480)).reached, 'a change during a build still ends at 480p');

  addon.shutdown();
  fs.rmSync(work, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 });
}

main().then(() => process.exit(failed ? 1 : 0), (e) => { console.error(e); process.exit(1); });
