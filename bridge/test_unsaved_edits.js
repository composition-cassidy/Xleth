'use strict';
//
// bridge/test_unsaved_edits.js - edits that cannot be undone still mark the
// project unsaved, and playback or automation never does.
//
// Run: cd bridge && node test_unsaved_edits.js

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

const tmp  = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth-unsaved-'));
const dir  = path.join(tmp, 'project');
const file = path.join(dir, 'project.json');

function tone(name, hz) {
  const rate = 48000, n = rate;
  const b = Buffer.alloc(44 + n * 2);
  b.write('RIFF', 0); b.writeUInt32LE(36 + n * 2, 4); b.write('WAVEfmt ', 8);
  b.writeUInt32LE(16, 16); b.writeUInt16LE(1, 20); b.writeUInt16LE(1, 22);
  b.writeUInt32LE(rate, 24); b.writeUInt32LE(rate * 2, 28); b.writeUInt16LE(2, 32); b.writeUInt16LE(16, 34);
  b.write('data', 36); b.writeUInt32LE(n * 2, 40);
  for (let i = 0; i < n; i++) b.writeInt16LE(Math.round(9000 * Math.sin((2 * Math.PI * hz * i) / rate)), 44 + i * 2);
  const out = path.join(tmp, name);
  fs.writeFileSync(out, b);
  return out;
}

const dirty = () => addon.project_isDirty();
const save  = () => addon.project_save() === true && !dirty();
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
// Saves first, so each edit is judged alone.
function marks(label, edit) {
  if (!save()) { ok(false, `${label}: could not save first`); return; }
  edit();
  ok(dirty(), `${label} marks the project unsaved`);
}
function leaves(label, call) {
  if (!save()) { ok(false, `${label}: could not save first`); return; }
  call();
  ok(!dirty(), `${label} does not`);
}

(async () => {
  ok(addon.initialize({}) === true, 'engine initializes');
  // Start-up applies the user's default stretch method before Welcome creates a project.
  const byDefault = addon.timeline_getGlobalStretchMethod() === 2 ? 3 : 2;
  addon.timeline_setGlobalStretchMethod(byDefault);
  const fresh = path.join(tmp, 'fresh');
  ok(addon.project_create(fresh, 'Fresh') === true && !dirty(), 'a project just created is saved');
  ok(addon.project_load(fresh) === true && addon.timeline_getGlobalStretchMethod() === byDefault, 'and its file has the default stretch method');

  ok(addon.project_create(dir, 'Unsaved') === true && addon.project_load(dir) === true && !dirty(), 'project created and opened');

  const a = tone('a.wav', 220), b = tone('b.wav', 440);

  let sourceId = -1;
  marks('importing a file', () => { sourceId = addon.project_importSource(a); });
  leaves('a failed import', () => { try { addon.project_importSource(path.join(tmp, 'none.wav')); } catch {} });

  const regionId = addon.timeline_addRegion({ name: 'Tone', label: 'Tone', sourceId, startTime: 0, endTime: 1 });
  marks('swapping sample audio', () => ok(addon.audio_swapRegionAudio(regionId, b).success, 'swap worked'));
  marks('replacing missing sample audio', () => ok(addon.project_relinkRegionAudio(regionId, b), 'relink worked'));
  marks('reverting sample audio', () => ok(addon.audio_revertRegionAudio(regionId).success, 'revert worked'));
  leaves('a failed swap', () => addon.audio_swapRegionAudio(regionId, path.join(tmp, 'none.wav')));

  const blur = addon.timeline_getMotionBlur();
  marks('motion blur on or off', () => addon.timeline_setMotionBlur({ enabled: !blur.enabled }));
  marks('the motion blur shutter', () => addon.timeline_setMotionBlur({ shutterAngle: 90 }));
  leaves('setting motion blur to what it was', () => addon.timeline_setMotionBlur({ enabled: !blur.enabled, shutterAngle: 90 }));

  const method = addon.timeline_getGlobalStretchMethod();
  marks('the global stretch method', () => addon.timeline_setGlobalStretchMethod(method === 2 ? 3 : 2));
  leaves('setting the stretch method to what it was', () => addon.timeline_setGlobalStretchMethod(addon.timeline_getGlobalStretchMethod()));
  leaves('Remove all with nothing missing', () => addon.audio_removeAllMissing());

  // Playback with an automated effect parameter.
  const trackId = addon.timeline_addTrack({ name: 'T', type: 'Clip' });
  addon.audio_addEffect(trackId, 'delay', 0);
  const chain = addon.audio_getEffectChain(trackId);
  const { effectInstanceId } = (typeof chain === 'string' ? JSON.parse(chain) : chain)[0];
  const laneId = addon.automation_addLane({ ownerTrackId: trackId });
  const envelopeId = addon.automation_addEnvelope({
    ownerTrackId: trackId, effectInstanceId, parameterId: 'mix',
    points: [{ tick: 0, value: 0 }, { tick: 960 * 2, value: 1 }],
  });
  const clipId = addon.automation_addClip({ laneId, envelopeId, positionTicks: 0, durationTicks: 960 * 16 });
  ok(laneId > 0 && envelopeId > 0 && clipId > 0, 'automation set up');
  ok(save(), 'saved');
  addon.play();
  await sleep(1500);
  const at = addon.getTransportState().positionBeats;
  const mix = addon.automation_evaluateAtTick({ ownerTrackId: trackId, effectInstanceId, parameterId: 'mix' }, 960);
  addon.stop();
  ok(at > 1 && mix.found, 'played through an automated mix');
  ok(!dirty(), 'playback and automation do not mark the project unsaved');

  // A project that uses a plugin this computer does not have.
  save();
  const json = JSON.parse(fs.readFileSync(file, 'utf8'));
  const gone = '<PLUGIN name="Gone" format="VST3" manufacturer="None" file="C:/none/Gone.vst3" uniqueId="1" uid="1"/>';
  JSON.stringify(json, (key, v) => {
    if (v?.pluginId === 'delay' && v.state) v.pluginDescription = gone;
    return v;
  });
  fs.writeFileSync(file, JSON.stringify(json));
  ok(addon.project_load(dir) === true && !dirty(), 'project with a missing plugin opens as saved');
  ok(JSON.parse(addon.audio_getMissingPlugins()).length === 1, 'one plugin is missing');
  addon.audio_removeAllMissing();
  ok(dirty(), 'removing the missing plugins marks the project unsaved');

  addon.project_newBlank();
  ok(!dirty(), 'a new project starts as saved');
})().catch((e) => { console.error(e); failed += 1; }).finally(() => {
  try { addon.shutdown(); } catch {}
  fs.rmSync(tmp, { recursive: true, force: true });
  console.log(failed === 0 ? '\nALL TESTS PASSED' : `\n${failed} FAILED`);
  process.exit(failed === 0 ? 0 : 1);
});
