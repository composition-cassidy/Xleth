'use strict';
//
// bridge/test_unicode_project_path.js - a project folder whose name is outside
// the Windows ANSI code page must open and save. The engine used to read its
// UTF-8 path as ANSI and report "project.json not found".
//
// Run: cd bridge && node test_unicode_project_path.js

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

const tmp     = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth-unicode-'));
const plain   = path.join(tmp, 'plain');
const renamed = path.join(tmp, 'IDFB 2： Йо 日本 é');
const made    = path.join(tmp, 'New： 日本');

try {
  ok(addon.initialize({}) === true, 'engine initializes');

  // A folder made elsewhere (Explorer, another tool) opens and saves in place.
  ok(addon.project_create(plain, 'Plain') === true, 'project created');
  fs.renameSync(plain, renamed);
  ok(addon.project_load(renamed) === true, 'a non-ANSI folder loads');
  addon.timeline_addTrack({ name: 'T', type: 'Clip' });
  ok(addon.project_save() === true, 'and saves');
  ok(JSON.parse(fs.readFileSync(path.join(renamed, 'project.json'), 'utf8')).tracks.length === 1,
    'into that folder');

  // New Project puts its files under the name asked for, not a garbled one.
  ok(addon.project_create(made, 'New') === true, 'a non-ANSI project is created');
  ok(fs.existsSync(path.join(made, 'project.json')), 'under the requested name');
  ok(fs.readdirSync(tmp).length === 2, 'with no garbled folder beside it');
} catch (e) {
  console.error(e);
  failed += 1;
} finally {
  try { addon.shutdown(); } catch {}
  fs.rmSync(tmp, { recursive: true, force: true });
}
console.log(failed === 0 ? '\nALL TESTS PASSED' : `\n${failed} FAILED`);
process.exit(failed === 0 ? 0 : 1);
