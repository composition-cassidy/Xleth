import { EventEmitter } from 'node:events';
import { createRequire } from 'node:module';
import { afterEach, beforeEach, expect, it, vi } from 'vitest';

// worker.js with a stand-in for Electron and for the engine process.
const require = createRequire(import.meta.url);
const fs = require('fs');
const nativeEngine = require('./nativeEngine.js');
const realStart = nativeEngine.startNativeEngine;
let engine, worker, onUnexpectedExit, onReply;

beforeEach(async () => {
  engine = Object.assign(new EventEmitter(), {
    stdout: new EventEmitter(), stderr: new EventEmitter(), send: vi.fn(), kill: vi.fn(),
  });
  nativeEngine.startNativeEngine = () => engine;
  vi.spyOn(fs, 'existsSync').mockReturnValue(true);
  require.cache[require.resolve('electron')] = {
    exports: { app: { isPackaged: false, getPath: () => 'C:\\no such folder', getAppPath: () => 'C:\\app' } },
  };
  delete require.cache[require.resolve('./worker.js')];
  worker = require('./worker.js');
  onUnexpectedExit = vi.fn();
  onReply = vi.fn();
  worker.init({ log: () => {}, onUnexpectedExit, onReply });
  const started = worker.startWorker();
  engine.emit('message', { ready: true });
  await started;
});
afterEach(() => { nativeEngine.startNativeEngine = realStart; vi.restoreAllMocks(); });

it('reports a crash also when a call was being sent to the dying engine', () => {
  engine.emit('error', new Error('Channel closed'));
  engine.emit('exit', 1);
  expect(onUnexpectedExit).toHaveBeenCalledTimes(1);
});

it('does not report the exit XLETH asked for', () => {
  worker.killWorker();
  engine.emit('exit', null);
  expect(onUnexpectedExit).not.toHaveBeenCalled();
});

it('reports what the engine answered, but no failed call', async () => {
  const load = worker.callWorker('project_load', ['C:\\A']);
  engine.emit('message', { id: engine.send.mock.calls[0][0].id, result: true });
  expect(await load).toBe(true);
  const failed = worker.callWorker('project_load', ['C:\\B']);
  engine.emit('message', { id: engine.send.mock.calls[1][0].id, error: 'broken' });
  await expect(failed).rejects.toThrow('broken');
  expect(onReply.mock.calls).toEqual([['project_load', ['C:\\A'], true]]);
});

it('subscribes to the events somebody waits for, and hands them over', async () => {
  const handler = vi.fn();
  worker.onEngineEvent('export:progress', handler);
  engine.emit('message', { ready: true });
  expect(engine.send.mock.calls[0][0]).toMatchObject({ method: 'events_subscribe', args: [['export:progress']] });
  engine.emit('message', { ev: 'export:progress', data: { running: true } });
  engine.emit('message', { ev: 'transport', data: {} });
  expect(handler.mock.calls).toEqual([[{ running: true }]]);
});
