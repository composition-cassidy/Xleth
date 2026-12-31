'use strict';
//
// Runs a bridge test against xleth-engine.exe instead of the Node addon:
//
//   node run_contract_tests.js --host=native          every test
//   node -r ./native_host_shim.js test_transport_contract.js
//
// It answers require('…/xleth_native.node') with an object that has the same
// functions, each a blocking call over the engine's pipe. The tests do not change.
//

const { spawn } = require('child_process');
const crypto = require('crypto');
const fs = require('fs');
const Module = require('module');
const path = require('path');
const { PROTOCOL_VERSION, HEADER_BYTES, encode, decode, messageBytes } = require('../ui/electron-main/engineWire');

const sleep = (ms) => Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, ms);
const alive = (pid) => { try { process.kill(pid, 0); return true; } catch { return false; } };

// What the engine answers to, read from the sources it is built from, so
// `typeof addon.x === 'function'` stays a real question.
function methodNames() {
  const src = path.resolve(__dirname, '..');
  const read = (file) => fs.readFileSync(path.join(src, file), 'utf8');
  return new Set([
    ...read('engine/src/XlethRpcDispatch.inc').matchAll(/XLETH_RPC_(?:VALUE|VOID)\("(\w+)"/g),
    ...read('engine/src/XlethEngineService.cpp').matchAll(/method == "(\w+)"/g),
    ...read('engine-host/src/EngineHostMain.cpp').matchAll(/^\s*\{ "(\w+)",\s+"\w+" \},$/gm),
  ].map((m) => m[1]));
}

function startEngine(exe) {
  const pipe = `\\\\.\\pipe\\xleth-engine-${crypto.randomUUID()}`;
  const token = crypto.randomBytes(32).toString('hex');
  const child = spawn(exe, [], {
    env: { ...process.env, XLETH_ENGINE_PIPE: pipe, XLETH_ENGINE_TOKEN: token },
    stdio: ['ignore', 'inherit', 'inherit'],
    windowsHide: true,
  });
  child.unref();
  if (!child.pid) throw new Error(`could not start ${exe}`);

  let fd;
  for (const start = Date.now(); fd === undefined;) {
    try { fd = fs.openSync(pipe, 'r+'); } catch (err) {
      if (!alive(child.pid) || Date.now() - start > 30_000) throw new Error(`xleth-engine.exe did not open its pipe: ${err.message}`);
      sleep(5);
    }
  }

  const write = (buffer) => {
    for (let at = 0; at < buffer.length;) at += fs.writeSync(fd, buffer, at);
  };
  const readInto = (buffer, from) => {
    for (let at = from; at < buffer.length;) {
      const got = fs.readSync(fd, buffer, at, buffer.length - at, null);
      if (got === 0) throw new Error('xleth-engine.exe has gone');
      at += got;
    }
  };
  const receive = () => {
    const header = Buffer.alloc(HEADER_BYTES);
    readInto(header, 0);
    const whole = Buffer.allocUnsafe(messageBytes(header));
    header.copy(whole);
    readInto(whole, HEADER_BYTES);
    return decode(whole);
  };

  write(encode({ token, v: PROTOCOL_VERSION }));
  const hello = receive();
  if (hello.ev !== 'ready' || hello.v !== PROTOCOL_VERSION) throw new Error('xleth-engine.exe is from another version');

  // Leaving a test must leave no engine behind; every test checks that.
  process.on('exit', () => {
    try { fs.closeSync(fd); } catch { /* the engine went first */ }
    for (const start = Date.now(); alive(child.pid);) {
      if (Date.now() - start > 8000) {
        console.error(`[native_host_shim] xleth-engine.exe (${child.pid}) outlived the test`);
        process.kill(child.pid);
        process.exitCode = 1;
        return;
      }
      sleep(10);
    }
  });

  let id = 0;
  return (method, args) => {
    id += 1;
    write(encode({ id, m: method, a: args }));
    let reply;
    do reply = receive(); while (reply.id === undefined);   // skip events
    if (reply.e !== undefined) throw new Error(reply.e);
    return reply.r;
  };
}

function nativeAddon(directory) {
  const names = methodNames();
  const call = startEngine(path.join(directory, 'xleth-engine.exe'));
  const addon = { host_echo: (...args) => call('host_echo', args) };
  for (const name of names) addon[name] = (...args) => call(name, args);
  return addon;
}

const loadNode = Module._extensions['.node'];
Module._extensions['.node'] = (module, filename) => {
  if (path.basename(filename) !== 'xleth_native.node') return loadNode(module, filename);
  module.exports = nativeAddon(path.dirname(filename));
};
