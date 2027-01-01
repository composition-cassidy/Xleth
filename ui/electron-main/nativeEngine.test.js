import { EventEmitter } from 'node:events';
import { createRequire } from 'node:module';
import { afterEach, beforeEach, expect, it, vi } from 'vitest';

// The Node/native switch in worker.js, and what a native reply looks like to the
// rest of the app. The pipe itself: bridge/test_engine_host.js.
const require = createRequire(import.meta.url);
const fs = require('fs');
const childProcess = require('child_process');
const nativeEngine = require('./nativeEngine.js');
const { toWorkerMessage } = nativeEngine;
const real = { fork: childProcess.fork, start: nativeEngine.startNativeEngine };
let engine, missing, isPackaged;

beforeEach(() => {
  engine = Object.assign(new EventEmitter(), {
    pid: 4242, stdout: new EventEmitter(), stderr: new EventEmitter(), send: vi.fn(), kill: vi.fn(),
  });
  childProcess.fork = vi.fn(() => engine);
  nativeEngine.startNativeEngine = vi.fn(() => engine);
  missing = null;
  isPackaged = false;
  vi.spyOn(fs, 'existsSync').mockImplementation((p) => !missing || !String(p).endsWith(missing));
  require.cache[require.resolve('electron')] = {
    exports: { app: { get isPackaged() { return isPackaged; }, getPath: () => 'C:\\no such folder', getAppPath: () => 'C:\\app' } },
  };
});
afterEach(() => {
  childProcess.fork = real.fork;
  nativeEngine.startNativeEngine = real.start;
  vi.restoreAllMocks();
  vi.unstubAllEnvs();
  vi.unstubAllGlobals();
});

async function start(host) {
  vi.stubEnv('XLETH_ENGINE_HOST', host);
  delete require.cache[require.resolve('./worker.js')];
  const worker = require('./worker.js');
  worker.init({ log: () => {} });
  const started = worker.startWorker();
  engine.emit('message', { ready: true });
  await started;
  return worker;
}

it('XLETH_ENGINE_HOST=node runs a source build under Node', async () => {
  const worker = await start('node');
  expect(nativeEngine.startNativeEngine).not.toHaveBeenCalled();
  expect(childProcess.fork).toHaveBeenCalledTimes(1);
  expect(childProcess.fork.mock.calls[0][0]).toMatch(/addon-worker\.js$/);
  expect(worker.getFrameShmName()).toBe('XlethFrameBuffer');
});

it.each([undefined, '', 'native'])('XLETH_ENGINE_HOST=%s starts xleth-engine.exe and gives the preview its own name', async (host) => {
  const worker = await start(host);
  expect(childProcess.fork).not.toHaveBeenCalled();
  expect(nativeEngine.startNativeEngine.mock.calls[0][0]).toMatch(/bridge\\build\\Release\\xleth-engine\.exe$/);
  expect(worker.getFrameShmName()).toBe('XlethFrameBuffer-4242');
});

it('a packaged build has no Node host', async () => {
  isPackaged = true;
  vi.stubGlobal('process', Object.assign(Object.create(process), { resourcesPath: 'C:\\res' }));
  await start('node');
  expect(childProcess.fork).not.toHaveBeenCalled();
});

it('says what is missing instead of falling back to the Node host', async () => {
  missing = 'xleth-engine.exe';
  await expect(start(undefined)).rejects.toThrow(/xleth-engine\.exe is missing/);
  expect(childProcess.fork).not.toHaveBeenCalled();
});

it('shapes replies as addon-worker.js does', () => {
  const pixels = Buffer.from([1, 2, 3, 4]);
  expect(toWorkerMessage('getFrameRGBA', { id: 1, r: { width: 1, height: 1, data: pixels } }))
    .toEqual({ id: 1, frame: { w: 1, h: 1, data: pixels } });
  expect(toWorkerMessage('getCurrentFrame', { id: 1, r: { width: 9, height: 9, data: Buffer.alloc(0) } }))
    .toEqual({ id: 1, result: { width: 0, height: 0 } });
  const midi = toWorkerMessage('midi_importFull', { id: 1, r: { metadata: '{}', noteData: new ArrayBuffer(3) } });
  expect(Buffer.isBuffer(midi.result.noteData)).toBe(true);
  expect(toWorkerMessage('x', { id: 1, r: new Float32Array([1, 2]) })).toEqual({ id: 1, result: [1, 2] });
  expect(toWorkerMessage('x', { id: 1, r: { post: new Float32Array([1]), pre: null, jpeg: pixels } }))
    .toEqual({ id: 1, result: { post: [1], pre: null, jpeg: pixels } });
  expect(toWorkerMessage('x', { id: 1, r: undefined })).toEqual({ id: 1, result: null });
  expect(toWorkerMessage('x', { id: 1, e: 'broken' })).toEqual({ id: 1, error: 'broken' });
  expect(toWorkerMessage('x', { id: 1, e: 'Unknown engine command: x', unknown: true }))
    .toEqual({ id: 1, result: null, notImplemented: true });
});
