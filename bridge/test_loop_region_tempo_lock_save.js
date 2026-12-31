'use strict';
//
// bridge/test_loop_region_tempo_lock_save.js - the loop region and Tempo lock
// belong to the project: saved, restored, and reset by a new project.
//
// Run: cd bridge && node test_loop_region_tempo_lock_save.js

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

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth-loop-save-'));
const state = () => JSON.stringify([addon.timeline_getLoopRegion(), addon.timeline_getTempoLocked()]);

try {
  ok(addon.initialize({}) === true, 'engine initializes');
  ok(addon.project_create(dir, 'Loop') === true, 'project created');
  ok(addon.project_load(dir) === true && !addon.project_isDirty(), 'and opened');
  const defaults = state();

  addon.timeline_setTempoLocked(true);
  ok(!addon.project_isDirty(), 'setting Tempo lock to what it was is not a change');
  addon.timeline_setTempoLocked(false);
  ok(addon.project_isDirty(), 'turning Tempo lock off is an unsaved change');
  addon.timeline_setLoopRegion({
    startTick: 960, endTick: 9600, loopEnabled: true, renderOrigin: 'normalized',
    tailMode: 'wrap', tailThresholdDb: -48, tailMaxSeconds: 3,
  }, 1);
  const changed = state();
  ok(changed !== defaults && addon.project_save() === true && !addon.project_isDirty(), 'both changed and saved');

  addon.project_newBlank();
  ok(state() === defaults, 'a new project starts with the defaults');
  ok(addon.project_load(dir) === true && state() === changed, 'the saved project brings both back');

  // A project from before they were saved.
  const file = path.join(dir, 'project.json');
  const old = JSON.parse(fs.readFileSync(file, 'utf8'));
  delete old.loopRegion;
  delete old.tempoLocked;
  fs.writeFileSync(file, JSON.stringify(old));
  ok(addon.project_load(dir) === true && state() === defaults, 'an old project loads with the defaults');
} catch (e) {
  console.error(e);
  failed += 1;
} finally {
  try { addon.shutdown(); } catch {}
  fs.rmSync(dir, { recursive: true, force: true });
}
console.log(failed === 0 ? '\nALL TESTS PASSED' : `\n${failed} FAILED`);
process.exit(failed === 0 ? 0 : 1);
