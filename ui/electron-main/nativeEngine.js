'use strict';

// Starts xleth-engine.exe and gives worker.js what child_process.fork() gives it
// for the Node host: a child process with send(), 'message', 'error' and 'exit'.
// Messages have the shape ui/addon-worker.js sends, so worker.js handles both alike.

const net = require('net');
const crypto = require('crypto');
const { spawn } = require('child_process');
const { PROTOCOL_VERSION, encode, MessageReader } = require('./engineWire');

const CONNECT_RETRY_MS = 10;

const STRICT_IPC = process.env.XLETH_STRICT_IPC === '1';

function newConnection() {
  return {
    pipe: `\\\\.\\pipe\\xleth-engine-${crypto.randomUUID()}`,
    token: crypto.randomBytes(32).toString('hex'),
  };
}

// The conversions ui/addon-worker.js does before a result reaches the renderer.
function toWorkerMessage(method, { id, r, e, unknown }) {
  if (unknown) {
    return STRICT_IPC ? { id, error: `Unimplemented engine method '${method}' (XLETH_STRICT_IPC=1)` }
      : { id, result: null, notImplemented: true };
  }
  if (e !== undefined) return { id, error: e };
  if ((method === 'getCurrentFrame' || method === 'getFrameRGBA') && r && r.data) {
    return r.data.length ? { id, frame: { w: r.width, h: r.height, data: r.data } }
      : { id, result: { width: 0, height: 0 } };
  }
  if (method === 'midi_importFull' && r && r.noteData instanceof ArrayBuffer) {
    return { id, result: { metadata: r.metadata, noteData: Buffer.from(r.noteData) } };
  }
  const isTyped = (v) => ArrayBuffer.isView(v) && !Buffer.isBuffer(v);
  if (isTyped(r)) return { id, result: Array.from(r) };
  if (r && typeof r === 'object' && !Buffer.isBuffer(r) && Object.values(r).some(isTyped)) {
    return { id, result: Object.fromEntries(Object.entries(r).map(([k, v]) => [k, isTyped(v) ? Array.from(v) : v])) };
  }
  return { id, result: r === undefined ? null : r };
}

function startNativeEngine(exe, { cwd, env, connection = newConnection() }) {
  const child = spawn(exe, [], {
    cwd,
    env: { ...env, XLETH_ENGINE_PIPE: connection.pipe, XLETH_ENGINE_TOKEN: connection.token },
    stdio: ['ignore', 'pipe', 'pipe'],
    windowsHide: true,
  });
  const methods = new Map();   // id → method, until answered
  const warned = new Set();
  let ready = false;
  let over = false;
  let socket = null;

  // Whatever broke the connection, an engine nobody can talk to must not stay.
  const giveUp = (message) => {
    if (over) return;
    over = true;
    child.emit('error', new Error(message));
    child.kill();
  };
  child.once('exit', () => { over = true; if (socket) socket.destroy(); });
  child.once('error', () => { over = true; });

  const onMessage = (message) => {
    if (message.ev === 'ready') {
      if (message.v !== PROTOCOL_VERSION) giveUp(`xleth-engine.exe speaks version ${message.v}, XLETH needs ${PROTOCOL_VERSION}. Rebuild it: build bridge`);
      else { ready = true; child.emit('message', { ready: true }); }
      return;
    }
    if (message.ev) {
      child.emit('message', { ev: message.ev, data: message.d });
      // The engine keeps the next value of this event back until it hears this.
      socket.write(encode({ ack: message.n }));
      return;
    }
    const method = methods.get(message.id);
    methods.delete(message.id);
    if (message.unknown && !warned.has(method)) {
      warned.add(method);
      child.stderr.emit('data', Buffer.from(`[Worker] UNIMPLEMENTED method '${method}' - not in xleth-engine.exe (stale build?)\n`));
    }
    child.emit('message', toWorkerMessage(method, message));
  };

  // The engine creates the pipe, so it may not be there yet. The caller's own
  // ready limit (worker.js) ends the wait if it never is.
  const connect = () => {
    if (over) return;
    const reader = new MessageReader(onMessage);
    socket = net.connect(connection.pipe);
    let connected = false;
    socket.on('connect', () => {
      connected = true;
      socket.write(encode({ token: connection.token, v: PROTOCOL_VERSION }));
    });
    socket.on('data', (chunk) => {
      try { reader.push(chunk); } catch (err) { giveUp(err.message); }
    });
    socket.on('error', () => {});   // 'close' follows
    socket.on('close', () => {
      if (over) return;
      if (!connected) { setTimeout(connect, CONNECT_RETRY_MS); return; }
      // Normally the engine is ending and 'exit' is about to say why.
      setTimeout(() => giveUp(ready ? 'the connection to the engine was lost'
        : 'the engine refused the connection. It may be from another version of XLETH'), 1000);
    });
    child.pipe = socket;   // perf.js reads its byte counters
  };
  connect();

  child.send = ({ id, method, args }) => {
    methods.set(id, method);
    socket.write(encode({ id, m: method, a: args || [] }));
  };
  return child;
}

module.exports = { startNativeEngine, toWorkerMessage };
