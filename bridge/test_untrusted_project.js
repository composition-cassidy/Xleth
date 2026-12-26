'use strict';
//
// bridge/test_untrusted_project.js - opening someone else's project.json must not
// read raw memory or delete files. The parts that need no engine session are in
// engine/test/test_untrusted_project.cpp.
//
//   motionView / graphState with the bridge's own "$xlethType" marker: the addon
//     used to copy byteLength bytes from `address` (a crash, or a memory leak)
//   regions[].proxyPath: the next trim used to delete whatever file it named
//
// Run: cd bridge && node test_untrusted_project.js

const fs   = require('fs');
const os   = require('os');
const path = require('path');

const dllDir   = path.resolve(__dirname, 'build/Release');
const vcpkgBin = path.resolve(__dirname, '../build/vcpkg_installed/x64-windows/bin');
process.env.PATH = `${dllDir};${vcpkgBin};${process.env.PATH}`;
const addon = require('./build/Release/xleth_native.node');

let failed = 0;
function ok(cond, label) {
  console.log(`  ${cond ? 'PASS' : 'FAIL'}  ${label}`);
  if (!cond) failed += 1;
}

const tmp     = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth-untrusted-'));
const dir     = path.join(tmp, 'project');
const file    = path.join(dir, 'project.json');
const victim  = path.join(tmp, 'victim.txt');
fs.writeFileSync(victim, 'mine');

try {
  ok(addon.initialize({}) === true, 'engine initializes');
  ok(addon.project_create(dir, 'Untrusted') === true, 'project created');
  addon.timeline_addTrack({ name: 'T', type: 'Clip' });
  const regionId = addon.timeline_addRegion({ name: 'R', label: 'Quote', sourceId: 1, startTime: 0, endTime: 2 });
  ok(addon.project_save() === true, 'saved');

  const marker = () => ({ $xlethType: 'Buffer', address: 4096, byteLength: 4096, keep: 1 });
  const project = JSON.parse(fs.readFileSync(file, 'utf8'));
  project.motionView = { ...marker(), nested: [marker()] };
  project.tracks[0].graphState = marker();
  Object.assign(project.regions.find((r) => r.id === regionId), { proxyPath: victim, proxyReady: true });
  fs.writeFileSync(file, JSON.stringify(project));
  ok(addon.project_load(dir) === true, 'the crafted project loads');

  addon.timeline_modifyRegion(regionId, { startTime: 0.5 });
  ok(addon.timeline_getRegions().find((r) => r.id === regionId).startTime === 0.5, 'control: the trim applied');
  ok(fs.existsSync(victim), "a trim does not delete the file the project named");

  const view = addon.project_getMotionViewState();
  ok(view && !Buffer.isBuffer(view) && view.keep === 1 && view.nested[0].keep === 1 && !('$xlethType' in view),
    'motionView comes back as plain data');
  const graph = addon.timeline_getTracks()[0].graphState;
  ok(graph && !Buffer.isBuffer(graph) && graph.keep === 1 && !('$xlethType' in graph), 'so does graphState');

  addon.project_setMotionViewState(marker());
  ok(addon.project_getMotionViewState().keep === 1, 'a marker sent from the UI is plain data too');
} catch (e) {
  console.error(e);
  failed += 1;
} finally {
  try { addon.shutdown(); } catch {}
  fs.rmSync(tmp, { recursive: true, force: true });
}
console.log(failed === 0 ? '\nALL TESTS PASSED' : `\n${failed} FAILED`);
process.exit(failed === 0 ? 0 : 1);
