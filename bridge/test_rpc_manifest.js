'use strict';
//
// bridge/test_rpc_manifest.js — contract test for the RPC method manifest
// (AUDIT.md S1, see docs/rpc-manifest.md).
//
// Verifies, for every method declared in ui/rpc-manifest.js:
//   1. the manifest itself is well-formed (validateManifest),
//   2. the checked-in generated registries (bridge/src/XlethRpcExports.inc,
//      engine/src/XlethRpcDispatch.inc) are not stale (generator --check),
//   3. the built addon actually exports the method (catches a build that
//      predates a manifest change — the same failure Q11's strict mode turns
//      into a hard error at runtime),
//   4. the generated path works end-to-end through the real engine:
//      timeline_setBPM → timeline_getBPM round-trip, timeline_getTempoLocked,
//      and the binary-path getFrameRGBA call.
//
// Run after rebuilding the native addon:
//   cd bridge && node test_rpc_manifest.js
//

const path = require('path');
const fs   = require('fs');
const { spawnSync } = require('child_process');

// Prepend DLL dir so FFmpeg DLLs are found on Windows
const dllDir = path.resolve(__dirname, 'build/Release');
process.env.PATH = dllDir + ';' + process.env.PATH;

const { METHODS, validateManifest } = require(path.resolve(__dirname, '../ui/rpc-manifest.js'));

// Grid RPCs still follow the established hand-registered bridge path rather
// than the generated manifest because their Electron registration is grouped in
// electron-main/grid-layout.js. Keep the contract list explicit here.
const GRID_METHODS = [
  'timeline_getGridLayout',
  'timeline_setGridLayout',
  'timeline_assignTrackToGrid',
  'timeline_assignTrackToGridWithZOrder',
  'timeline_removeTrackFromGrid',
  'timeline_setFullscreenLayers',
  'timeline_setPlacementZOrder',
  'timeline_createSnapshot',
  'timeline_duplicateSnapshot',
  'timeline_deleteSnapshot',
  'timeline_renameSnapshot',
  'timeline_setActiveSnapshot',
  'timeline_listSnapshots',
  'timeline_addCue',
  'timeline_moveCue',
  'timeline_removeCue',
  'timeline_listCues',
  'timeline_getDefaultSnapshot',
];

let passed = 0;
let failed = 0;
let total  = 0;

function assert(condition, label) {
  total++;
  if (condition) {
    console.log(`  PASS  ${label}`);
    passed++;
  } else {
    console.error(`  FAIL  ${label}`);
    failed++;
  }
}

async function main() {
  console.log('=== xleth RPC manifest contract test ===\n');

  // ── 1. Manifest invariants ────────────────────────────────────────────────
  console.log('[ manifest invariants ]');
  let valid = false;
  try { valid = validateManifest(); } catch (e) { console.error('  ' + e.message); }
  assert(valid === true, 'validateManifest() passes');

  // ── 2. Generated registries are not stale ─────────────────────────────────
  console.log('\n[ generated .inc files match the manifest ]');
  const gen = spawnSync(process.execPath,
    [path.resolve(__dirname, '../scripts/generate-rpc-registries.js'), '--check'],
    { encoding: 'utf8' });
  if (gen.status !== 0) {
    console.error((gen.stdout || '') + (gen.stderr || ''));
  }
  assert(gen.status === 0, 'generate-rpc-registries.js --check reports no drift');

  // ── 3. Every manifest method is exported by the built addon ──────────────
  console.log('\n[ addon exports every manifest method ]');
  const addon = require('./build/Release/xleth_native.node');
  for (const m of METHODS) {
    assert(typeof addon[m.method] === 'function',
      `addon exports '${m.method}' (generated XlethRpcExports.inc)`);
  }
  for (const method of GRID_METHODS) {
    assert(typeof addon[method] === 'function',
      `addon exports '${method}' (grid RPC contract)`);
  }

  // ── 4. End-to-end through the generated dispatch ──────────────────────────
  console.log('\n[ generated dispatch round-trip ]');
  const ok = addon.initialize();
  assert(ok === true, 'initialize() returns true');

  const PROJECT_DIR = path.resolve(__dirname, '_test_rpc_manifest');
  if (fs.existsSync(PROJECT_DIR)) fs.rmSync(PROJECT_DIR, { recursive: true, force: true });
  const created = addon.project_create(PROJECT_DIR, 'RpcManifestTest');
  assert(created === true, 'project_create() returns true');

  addon.timeline_setBPM(137);                       // XLETH_RPC_VOID branch
  const bpm = addon.timeline_getBPM();              // XLETH_RPC_VALUE branch
  assert(bpm === 137, `timeline_setBPM(137) -> timeline_getBPM() === 137 (got ${bpm})`);

  const locked = addon.timeline_getTempoLocked();
  assert(typeof locked === 'boolean', `timeline_getTempoLocked() returns boolean (got ${typeof locked})`);

  const baseSnapshots = addon.timeline_listSnapshots();
  assert(Array.isArray(baseSnapshots) && baseSnapshots.length === 1
    && baseSnapshots[0].active === true, 'timeline_listSnapshots() returns one active Base');
  const cloneId = addon.timeline_duplicateSnapshot('RPC Clone');
  assert(typeof cloneId === 'string' && cloneId.length > 0,
    'timeline_duplicateSnapshot() returns a generated id');
  assert(addon.timeline_renameSnapshot(cloneId, 'RPC Renamed') === true,
    'timeline_renameSnapshot() renames an existing snapshot');
  assert(addon.timeline_setActiveSnapshot(baseSnapshots[0].id) === true,
    'timeline_setActiveSnapshot() activates an existing snapshot');
  assert(addon.timeline_deleteSnapshot(cloneId) === true,
    'timeline_deleteSnapshot() deletes a non-final snapshot');

  // ── Grid cues (time-based snapshot resolution) ────────────────────────────
  const baseId = baseSnapshots[0].id;
  assert(typeof addon.timeline_getDefaultSnapshot() === 'string'
    && addon.timeline_getDefaultSnapshot().length > 0,
    'timeline_getDefaultSnapshot() returns the default snapshot id string');
  // Fresh project starts with no cues.
  const cues0 = addon.timeline_listCues();
  assert(Array.isArray(cues0) && cues0.length === 0,
    'timeline_listCues() starts empty');
  // addCue returns the post-mutation list; large int64 tick survives the JS
  // double round-trip (well under the 2^53 exact-integer ceiling).
  const BIG_TICK = 4 * 960 * 1000;   // 4000 quarter-notes @ 960 PPQ
  const afterAdd = addon.timeline_addCue(BIG_TICK, baseId);
  assert(Array.isArray(afterAdd) && afterAdd.length === 1
    && afterAdd[0].tick === BIG_TICK && afterAdd[0].snapshotId === baseId,
    'timeline_addCue() inserts a cue and returns it with tick precision intact');
  // Dangling snapshotId is accepted verbatim (engine tolerates it; no reject).
  addon.timeline_addCue(960, 'no-such-snapshot');
  // Exact-tick re-add REPLACES snapshotId (no double-insert at the bridge).
  const afterReplace = addon.timeline_addCue(960, baseId);
  assert(afterReplace.length === 2,
    'timeline_addCue() at an existing tick replaces (no double-insert)');
  const replaced = afterReplace.find(c => c.tick === 960);
  assert(replaced && replaced.snapshotId === baseId,
    'timeline_addCue() exact-tick collision replaced the snapshotId');
  // listCues returns ascending tick order.
  const listed = addon.timeline_listCues();
  assert(listed.length === 2 && listed[0].tick === 960 && listed[1].tick === BIG_TICK,
    'timeline_listCues() returns cues in ascending tick order');
  // moveCue → engine bool.
  assert(addon.timeline_moveCue(960, 480) === true,
    'timeline_moveCue() relocates an existing cue (true)');
  assert(addon.timeline_moveCue(999999, 12345) === false,
    'timeline_moveCue() on a missing tick returns false (no throw)');
  // removeCue → engine bool.
  assert(addon.timeline_removeCue(480) === true,
    'timeline_removeCue() deletes an existing cue (true)');
  assert(addon.timeline_removeCue(999999) === false,
    'timeline_removeCue() on a missing tick returns false (no throw)');
  assert(addon.timeline_removeCue(BIG_TICK) === true,
    'timeline_removeCue() deletes the remaining cue (true)');
  assert(addon.timeline_listCues().length === 0,
    'timeline_listCues() empty again after removals');

  // Binary frame path: no video is loaded, so we only assert the generated
  // dispatch reaches the handler and returns without throwing. The Buffer
  // transport itself stays hand-written in ui/addon-worker.js by design.
  let frameThrew = false;
  let frame;
  try { frame = addon.getFrameRGBA(); } catch (e) { frameThrew = true; console.error('  ' + e.message); }
  assert(!frameThrew, 'getFrameRGBA() dispatches without throwing (no video loaded)');
  assert(frame === null || frame === undefined || typeof frame === 'object',
    'getFrameRGBA() returns null/undefined/object');

  console.log('\n[ final shutdown ]');
  addon.shutdown();
  assert(true, 'final shutdown() completed');

  console.log('\n' + '-'.repeat(50));
  console.log(`PASSED: ${passed}/${total} tests`);
  if (failed > 0) {
    console.error(`FAILED: ${failed}/${total} tests`);
    process.exit(1);
  }
}

main().catch(err => {
  console.error('\nUnhandled error:', err);
  process.exit(1);
});
