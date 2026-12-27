'use strict';
//
// bridge/test_shutdown_during_capture.js
//
// Closing XLETH during an audio performance capture must stop the capture's
// drain thread: it reads the audio engine, and a std::thread still joinable at
// process exit calls std::terminate.
//
// The engine runs in a child process, because what is under test is how it
// exits. Needs an audio device.
//

const path = require('path');
const { spawnSync } = require('child_process');

function child() {
  const release = path.resolve(__dirname, 'build', process.env.XLETH_NATIVE_CONFIG || 'Release');
  process.env.PATH = `${release};${process.env.PATH}`;
  process.env.XLETH_BRIDGE_DISABLE_PREVIEW_GPU = '1';
  const addon = require(path.join(release, 'xleth_native.node'));
  // Twice: the capture that was cut off must not block one after a restart.
  for (let i = 1; i <= 2; i += 1) {
    addon.initialize({});
    addon.startAudioPerformanceCapture({ seconds: 60, label: 'shutdown' });
    const t0 = Date.now();
    addon.shutdown();
    console.log(`[child] shutdown ${i} took ${Date.now() - t0} ms`);
  }
  // No process.exit(): a normal exit runs the engine's static destructors.
}

function parent() {
  const r = spawnSync(process.execPath, [__filename, 'child'], { encoding: 'utf8', timeout: 60000 });
  const out = r.stdout + r.stderr;
  // Named in full so the runner can tell a computer with no audio device.
  if (/AudioEngine::initialize\(\) failed/.test(out)) { console.error('AudioEngine::initialize() failed'); process.exit(1); }
  (out.match(/^\[child\].*$/gm) || []).forEach((line) => console.log(line));
  const how = r.error ? r.error.code : r.status === null ? r.signal : `0x${r.status.toString(16)}`;
  console.log(`  ${r.status === 0 ? 'PASS' : 'FAIL'}  shutdown during a capture: clean exit (${how})`);
  if (r.status !== 0) console.log(out.split('\n').slice(-12).join('\n'));
  process.exit(r.status === 0 ? 0 : 1);
}

if (process.argv[2]) child();
else parent();
