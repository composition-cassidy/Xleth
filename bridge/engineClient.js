'use strict';
// A UI that is not Electron, for the tests: it starts xleth-engine.exe and talks to it
// as ENGINE_API.md says.
const assert = require('assert');
const crypto = require('crypto');
const net = require('net');
const path = require('path');
const { spawn } = require('child_process');
const { once } = require('events');
const { encode, MessageReader, PROTOCOL_VERSION } = require('../ui/electron-main/engineWire');

const DIR = path.resolve(__dirname, 'build', 'Release');
const EXE = path.join(DIR, 'xleth-engine.exe');
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

class Engine {
  constructor() {
    this.events = [];        // { ev, data, at }
    this.acknowledge = true;
    this.calls = new Map();
    this.lastId = 0;
  }

  async start() {
    const pipe = `\\\\.\\pipe\\xleth-events-test-${crypto.randomUUID()}`;
    const token = crypto.randomBytes(32).toString('hex');
    this.child = spawn(EXE, [], {
      env: { ...process.env, XLETH_ENGINE_PIPE: pipe, XLETH_ENGINE_TOKEN: token,
        PATH: [DIR, path.resolve(__dirname, '../build/vcpkg_installed/x64-windows/bin'), process.env.PATH].join(';') },
      stdio: ['ignore', 'pipe', 'pipe'], windowsHide: true,
    });
    this.log = '';
    for (const s of [this.child.stdout, this.child.stderr]) s.on('data', (d) => { this.log = (this.log + d).slice(-20_000); });
    this.exited = once(this.child, 'exit').then(([code]) => code);
    for (let tries = 0; ; tries += 1) {
      this.socket = net.connect(pipe);
      try { await once(this.socket, 'connect'); break; } catch (err) { if (tries > 500) throw err; }
      await sleep(10);
    }
    this.socket.on('error', () => {});
    const reader = new MessageReader((m) => this.onMessage(m));
    this.socket.on('data', (d) => reader.push(d));
    const ready = new Promise((r) => { this.onReady = r; });
    this.socket.write(encode({ token, v: PROTOCOL_VERSION }));
    await ready;
    return this;
  }

  onMessage(m) {
    if (m.ev === 'ready') { this.onReady(); return; }
    if (m.ev) {
      this.events.push({ ev: m.ev, n: m.n, data: m.d, at: performance.now() });
      if (this.acknowledge) this.socket.write(encode({ ack: m.n }));
      return;
    }
    const { resolve, reject } = this.calls.get(m.id);
    this.calls.delete(m.id);
    if (m.e !== undefined) reject(new Error(m.e)); else resolve(m.r);
  }

  call(method, ...args) {
    this.lastId += 1;
    const id = this.lastId;
    const reply = new Promise((resolve, reject) => this.calls.set(id, { resolve, reject }));
    this.socket.write(encode({ id, m: method, a: args }));
    return reply;
  }

  of(name) { return this.events.filter((e) => e.ev === name).map((e) => e.data); }
  last(name) { return this.of(name).at(-1); }

  // Waits for an event that is already here or still to come.
  async until(name, is, ms = 10_000) {
    for (const end = Date.now() + ms; Date.now() < end; await sleep(5)) {
      const hit = this.of(name).find(is);
      if (hit) return hit;
    }
    throw new Error(`no such ${name} within ${ms} ms; the last one was ${JSON.stringify(this.last(name))}`);
  }

  async close() {
    await this.call('shutdown');
    this.socket.destroy();
    assert.strictEqual(await Promise.race([this.exited, sleep(8000).then(() => 'still running')]), 0, 'the engine ends with its UI');
  }
}

module.exports = { Engine, EXE, sleep };
