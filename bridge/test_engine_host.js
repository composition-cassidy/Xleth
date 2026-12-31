'use strict';
//
// bridge/test_engine_host.js — the pipe between XLETH and xleth-engine.exe:
// what survives the trip, who may connect, and what happens when messages are
// huge or split, or when either side dies in the middle of one.
//
// Never calls initialize(), so it needs no audio device or GPU. The engine's own
// behaviour behind the pipe is what `run_contract_tests.js --host=native` checks.
//
const assert = require('assert');
const crypto = require('crypto');
const fs = require('fs');
const net = require('net');
const path = require('path');
const { execFileSync, spawn } = require('child_process');
const { once } = require('events');
const { encode, MessageReader, PROTOCOL_VERSION } = require('../ui/electron-main/engineWire');
const { startNativeEngine } = require('../ui/electron-main/nativeEngine');

const DIR = path.resolve(__dirname, 'build', 'Release');
const EXE = path.join(DIR, 'xleth-engine.exe');
if (!fs.existsSync(EXE)) { console.log(`[SKIP] ${EXE} not found (build bridge)`); process.exit(0); }
process.env.PATH = [DIR, path.resolve(__dirname, '../build/vcpkg_installed/x64-windows/bin'), process.env.PATH].join(';');

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const within = (ms, promise, what) => Promise.race([promise,
  sleep(ms).then(() => { throw new Error(`${what}: nothing after ${ms} ms`); })]);
// Not once(): that rejects on the EPIPE a refused client gets first.
const closed = (socket) => new Promise((r) => { socket.on('error', () => {}); socket.on('close', r); });
const newConnection = () => ({
  pipe: `\\\\.\\pipe\\xleth-engine-test-${crypto.randomUUID()}`, token: crypto.randomBytes(32).toString('hex'),
});

// xleth-engine.exe with nothing between it and the test.
function startRaw(connection) {
  const child = spawn(EXE, [], {
    env: { ...process.env, XLETH_ENGINE_PIPE: connection.pipe, XLETH_ENGINE_TOKEN: connection.token },
    stdio: ['ignore', 'ignore', 'pipe'], windowsHide: true,
  });
  child.log = '';
  child.stderr.on('data', (d) => { child.log += d; });
  child.gone = once(child, 'exit').then(([code]) => code);
  return child;
}

async function connect(pipe) {
  for (let tries = 0; ; tries += 1) {
    const socket = net.connect(pipe);
    try { await once(socket, 'connect'); return socket; } catch (err) { if (tries > 500) throw err; }
    await sleep(10);
  }
}

// A connected, accepted client. next() is the next message from the engine.
async function open(connection) {
  const socket = await connect(connection.pipe);
  const waiting = [], arrived = [];
  const reader = new MessageReader((m) => { if (waiting.length) waiting.shift()(m); else arrived.push(m); });
  socket.on('data', (d) => reader.push(d));
  socket.on('error', () => {});
  const next = () => within(30_000, arrived.length ? Promise.resolve(arrived.shift()) : new Promise((r) => waiting.push(r)), 'reply');
  socket.write(encode({ token: connection.token, v: PROTOCOL_VERSION }));
  assert.deepStrictEqual(await next(), { ev: 'ready', v: PROTOCOL_VERSION });
  return { socket, next };
}

async function engine(run) {
  const connection = newConnection();
  const child = startRaw(connection);
  try {
    const client = await open(connection);
    await run({ ...client, child, connection });
    client.socket.destroy();
    assert.strictEqual(await within(8000, child.gone, 'engine exit'), 0, 'the engine ends when its UI goes');
  } finally { child.kill(); }
}

const tests = {
  'every value comes back as it was sent': () => engine(async ({ socket, next }) => {
    const sent = [undefined, null, true, 0, 1.5, 2 ** 53, 1e308, NaN, Infinity, -Infinity, '', 'Mañe’lu ： 日本 🎛',
      [], {}, [undefined, [null, NaN]], { a: { b: undefined, c: [1, 'x'] } },
      Buffer.from([0, 1, 255]), new Uint8Array([9, 8]), new Float32Array([0.1, NaN, -Infinity]), new ArrayBuffer(5),
      { nested: { peaks: new Float32Array(3) } }, new Uint8Array(0)];
    socket.write(encode({ id: 1, m: 'host_echo', a: sent }));
    assert.deepStrictEqual((await next()).r, sent);
    socket.write(encode({ id: 2, m: 'host_echo', a: ['a\ud800b'] }));
    assert.deepStrictEqual((await next()).r, ['a\ufffdb']);
  }),

  'an address or a bad range is refused, and the engine carries on': () => engine(async ({ socket, next }) => {
    const raw = (id, arg) => {
      const json = Buffer.from(JSON.stringify({ id, m: 'host_echo', a: [arg] }));
      const header = Buffer.alloc(8);
      header.writeUInt32LE(json.length, 0);
      socket.write(Buffer.concat([header, json]));
    };
    raw(1, { $xlethType: 'Buffer', address: 4096, byteLength: 16 });
    assert.ok((await next()).e, 'an address instead of bytes');
    raw(2, { $xlethType: 'Buffer', at: 0, byteLength: 16 });
    assert.match((await next()).e, /outside its message/);
    raw(3, { $xlethType: 'Buffer', at: 2 ** 40, byteLength: 1 });
    assert.match((await next()).e, /outside its message/);
    raw(4, { $xlethType: 'something', at: 0, byteLength: 0 });
    assert.match((await next()).e, /unknown value type/);
    // The JavaScript side drops the marker from the caller's own objects.
    socket.write(encode({ id: 5, m: 'host_echo', a: [{ $xlethType: 'Buffer', address: 4096, byteLength: 16 }] }));
    assert.deepStrictEqual((await next()).r, [{ address: 4096, byteLength: 16 }]);
    socket.write(encode({ id: 6, m: 'initFrameOutput', a: [new Uint8Array(64), 2, 2] }));
    assert.match((await next()).e, /initVideoSharedMemory/);
    socket.write(encode({ id: 7, m: 'no_such_method', a: [] }));
    assert.strictEqual((await next()).unknown, true);
  }),

  'very large messages': () => engine(async ({ socket, next }) => {
    const bytes = crypto.randomBytes(200 * 1024 * 1024);
    const text = 'é"\n'.repeat(8 * 1024 * 1024);
    socket.write(encode({ id: 1, m: 'host_echo', a: [bytes, text] }));
    const [bytesBack, textBack] = (await next()).r;
    assert.ok(bytes.equals(bytesBack), '200 MB of bytes');
    assert.ok(text === textBack, '32 MB of text');
  }),

  'an impossible size ends the engine instead of filling memory': async () => {
    const connection = newConnection();
    const child = startRaw(connection);
    const { socket } = await open(connection);
    socket.write(Buffer.from([255, 255, 255, 127, 255, 255, 255, 127]));
    assert.strictEqual(await within(8000, child.gone, 'engine exit'), 0);
  },

  'messages split and glued together anywhere': () => engine(async ({ socket, next }) => {
    socket.setNoDelay(true);
    const one = encode({ id: 1, m: 'host_echo', a: ['bit by bit', new Float32Array([1, 2])] });
    for (const byte of one) { socket.write(Buffer.from([byte])); await new Promise(setImmediate); }
    assert.deepStrictEqual((await next()).r, ['bit by bit', new Float32Array([1, 2])]);

    const many = Buffer.concat([2, 3, 4, 5].map((id) => encode({ id, m: 'host_echo', a: [id, Buffer.alloc(id * 1000, id)] })));
    for (let at = 0; at < many.length; at += 777) { socket.write(many.subarray(at, at + 777)); await sleep(1); }
    for (const id of [2, 3, 4, 5]) assert.deepStrictEqual(await next(), { id, r: [id, Buffer.alloc(id * 1000, id)] });

    // The same the other way: every way to cut two replies in two.
    const replies = Buffer.concat([encode({ id: 8, r: 'x' }), encode({ id: 9, r: [1] })]);
    for (let cut = 0; cut <= replies.length; cut += 1) {
      const got = [];
      const reader = new MessageReader((m) => got.push(m));
      reader.push(replies.subarray(0, cut));
      reader.push(replies.subarray(cut));
      assert.deepStrictEqual(got, [{ id: 8, r: 'x' }, { id: 9, r: [1] }]);
    }
  }),

  'the engine keeps working while the UI is slow to read': () => engine(async ({ socket, next }) => {
    socket.pause();
    const big = Buffer.alloc(4 * 1024 * 1024, 7);
    for (let id = 1; id <= 10; id += 1) socket.write(encode({ id, m: 'host_echo', a: [big] }));
    await sleep(500);
    socket.resume();
    for (let id = 1; id <= 10; id += 1) assert.strictEqual((await next()).id, id);
  }),

  'waveform reads wait for everything else already sent': () => engine(async ({ socket, next }) => {
    const call = (id, m, a = []) => encode({ id, m, a });
    // The first call keeps the engine busy while the rest arrive.
    socket.write(Buffer.concat([call(1, 'host_echo', [new Array(400_000).fill(1.5)]),
      call(2, 'waveform_getFilePeaks'), call(3, 'waveform_getClipPeaks'), call(4, 'host_echo'), call(5, 'host_echo')]));
    const order = [];
    while (order.length < 5) order.push((await next()).id);
    assert.ok(order.indexOf(4) < order.indexOf(2) && order.indexOf(5) < order.indexOf(2), `order ${order}`);
    assert.ok(order.indexOf(2) < order.indexOf(3), `order ${order}`);
  }),

  'the UI dies in the middle of a message': async () => {
    const whole = encode({ id: 1, m: 'host_echo', a: [Buffer.alloc(100_000)] });
    for (const cut of [3, 8, 60, 50_000]) {
      await engine(async ({ socket }) => {
        await new Promise((r) => socket.write(whole.subarray(0, cut), r));
      });
    }
  },

  'the engine dies in the middle of a message': async () => {
    const child = startNativeEngine(EXE, { cwd: DIR, env: process.env });
    child.stdout.resume(); child.stderr.resume();
    child.on('error', () => {});
    const messages = [];
    child.on('message', (m) => messages.push(m));
    await within(30_000, once(child, 'message'), 'ready');
    child.send({ id: 1, method: 'host_echo', args: [Buffer.alloc(64 * 1024 * 1024)] });
    child.pipe.once('data', () => child.kill());
    await within(8000, once(child, 'exit'), 'exit');
    await sleep(200);
    assert.deepStrictEqual(messages, [{ ready: true }], 'half a reply is never delivered');
  },

  'another process already holds the pipe name': async () => {
    const connection = newConnection();
    const squatter = net.createServer((s) => s.on('error', () => {})).listen(connection.pipe);
    await once(squatter, 'listening');
    const child = startNativeEngine(EXE, { cwd: DIR, env: process.env, connection });
    let log = '';
    child.stderr.on('data', (d) => { log += d; });
    child.on('error', () => {});
    child.on('message', () => assert.fail('talked to the wrong process'));
    const [code] = await within(8000, once(child, 'exit'), 'exit');
    squatter.close();
    assert.strictEqual(code, 3);
    assert.match(log, /already be in use/);

    // And nobody can join a name the engine holds.
    await engine(async ({ connection: held }) => {
      const thief = net.createServer().listen(held.pipe);
      const [err] = await once(thief, 'error');
      assert.match(err.code, /EADDRINUSE|EACCES|EBUSY/);
    });
  },

  'a stranger is refused and does not keep the UI out': async () => {
    const connection = newConnection();
    const child = startRaw(connection);
    try {
      const wrong = await connect(connection.pipe);
      wrong.write(encode({ token: 'guess', v: PROTOCOL_VERSION }));
      await within(3000, closed(wrong), 'refusal');
      const old = await connect(connection.pipe);
      old.write(encode({ token: connection.token, v: PROTOCOL_VERSION + 1 }));
      await within(3000, closed(old), 'refusal of another version');
      const silent = await connect(connection.pipe);
      await within(8000, closed(silent), 'refusal of a silent client');
      const { socket } = await open(connection);
      socket.destroy();
      assert.strictEqual(await within(8000, child.gone, 'engine exit'), 0);
      assert.match(child.log, /refused a client/);
    } finally { child.kill(); }
  },

  'only the current user may open the pipe': async () => {
    const connection = newConnection();
    const child = startRaw(connection);
    try {
      const script = `
        $p = New-Object IO.Pipes.NamedPipeClientStream('.', '${connection.pipe.slice(9)}', 'InOut')
        $p.Connect(5000)
        $p.GetAccessControl().Access | ForEach-Object { $_.IdentityReference.Translate([Security.Principal.SecurityIdentifier]).Value + ' ' + $_.AccessControlType }
        'me ' + [Security.Principal.WindowsIdentity]::GetCurrent().User.Value`;
      const out = execFileSync('powershell', ['-NoProfile', '-Command', script], { encoding: 'utf8' }).trim().split(/\r?\n/);
      const me = out.pop().slice(3);
      assert.deepStrictEqual(out, [`${me} Allow`]);
    } finally { child.kill(); }
  },

  'Windows shows it as XLETH': async () => {
    const name = execFileSync('powershell', ['-NoProfile', '-Command', `(Get-Item '${EXE}').VersionInfo.FileDescription`], { encoding: 'utf8' });
    assert.strictEqual(name.trim(), 'XLETH');
  },

  'started by hand it explains itself': async () => {
    const child = spawn(EXE, [], { stdio: ['ignore', 'ignore', 'pipe'], windowsHide: true });
    let log = '';
    child.stderr.on('data', (d) => { log += d; });
    const [code] = await within(8000, once(child, 'exit'), 'exit');
    assert.strictEqual(code, 2);
    assert.match(log, /started by it/);
  },
};

(async () => {
  let failed = 0;
  for (const [name, run] of Object.entries(tests)) {
    const t0 = Date.now();
    try { await run(); console.log(`  PASS  ${name} (${Date.now() - t0} ms)`); }
    catch (err) { failed += 1; console.error(`  FAIL  ${name}\n${err.stack}`); }
  }
  console.log(failed ? `\n${failed} failed` : '\nall passed');
  process.exit(failed ? 1 : 0);
})();
