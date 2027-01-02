import { createRequire } from 'node:module';
import { beforeEach, expect, it, vi } from 'vitest';

// export.js with a stand-in for Electron and for the engine: what the window hears
// about an export, and when autosave must wait for one.
const require = createRequire(import.meta.url);
const A = 'export:progress', V = 'video-export:progress';
let exporter, handlers, events, answer, send;

beforeEach(() => {
  handlers = {}; events = {};
  send = vi.fn();
  require.cache[require.resolve('electron')] = { exports: { ipcMain: { handle: (name, fn) => { handlers[name] = fn; } } } };
  require.cache[require.resolve('./worker.js')] = { exports: {
    callWorker: () => new Promise((resolve, reject) => { answer = { resolve, reject }; }),
    onEngineEvent: (name, fn) => { events[name] = fn; },
  } };
  delete require.cache[require.resolve('./export.js')];
  exporter = require('./export.js');
  exporter.init({ safeHandler: (fn) => fn, getWin: () => ({ isDestroyed: () => false, webContents: { send } }) });
});

it('passes on an export from its start to its result, and nothing else', async () => {
  events[A]({ running: false, phase: 'idle' });   // the state at start-up
  expect(send).not.toHaveBeenCalled();

  const started = handlers['xleth:audio:exportStart']({}, {});
  expect(exporter.isExportBusy()).toBe(true);
  answer.resolve(true);
  expect(await started).toBe(true);
  events[A]({ running: true, percent: 0.5 });
  events[V]({ running: false });
  expect(exporter.isExportBusy()).toBe(true);
  events[A]({ running: false, phase: 'done' });
  expect(exporter.isExportBusy()).toBe(false);
  expect(send.mock.calls).toEqual([[A, { running: true, percent: 0.5 }], [A, { running: false, phase: 'done' }]]);
});

it('hears of an export that ended before its start was answered', async () => {
  const started = handlers['xleth:video:exportStart']({}, {});
  answer.resolve(true);
  events[V]({ running: false, failed: true, error: 'disk full' });
  await started;
  expect(send.mock.calls).toEqual([[V, { running: false, failed: true, error: 'disk full' }]]);
  expect(exporter.isExportBusy()).toBe(false);
});

it('is not busy after a refused start, but still is when another export runs', async () => {
  const first = handlers['xleth:audio:exportStart']({}, {});
  answer.reject(new Error('no range'));
  await expect(first).rejects.toThrow('no range');
  expect(exporter.isExportBusy()).toBe(false);

  const second = handlers['xleth:audio:exportStart']({}, {});
  answer.resolve(true);
  await second;
  const third = handlers['xleth:audio:exportStart']({}, {});
  answer.resolve(false);
  await third;
  expect(exporter.isExportBusy()).toBe(true);
});
