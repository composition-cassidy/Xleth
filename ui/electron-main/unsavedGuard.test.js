import { EventEmitter } from 'events';
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import guard from './unsavedGuard.js';

// A window whose page does `react` when it is asked.
let ipcMain, page, win, deps;
function setup({ dirty = true, react = () => {}, ready = true, crashed = false } = {}) {
  ipcMain = new EventEmitter();
  page = Object.assign(new EventEmitter(), { isCrashed: () => crashed, send: vi.fn(() => react()) });
  win = { webContents: page, isDestroyed: () => false, isMinimized: () => true, restore: vi.fn(), focus: vi.fn() };
  deps = {
    log: vi.fn(), ipcMain, getWindow: () => win, isWorkerReady: () => ready,
    callWorker: vi.fn(async () => dirty), askNative: vi.fn(async () => false),
  };
  guard.init(deps);
}
const asking = () => ipcMain.emit('xleth:close:asking', {});
const answer = (value) => ipcMain.emit('xleth:close:answer', {}, value);

beforeEach(() => { vi.useFakeTimers(); });
afterEach(() => { vi.useRealTimers(); });

describe('mayClose', () => {
  it('closes at once when nothing is unsaved, or the engine is gone', async () => {
    setup({ dirty: false });
    expect(await guard.mayClose()).toBe(true);
    setup({ ready: false });
    expect(await guard.mayClose()).toBe(true);
    expect(page.send).not.toHaveBeenCalled();
    expect(deps.askNative).not.toHaveBeenCalled();
  });

  it.each([true, false])('returns the page\'s answer (%s), however long the user takes', async (ok) => {
    setup({ react: asking });
    const result = guard.mayClose();
    await vi.advanceTimersByTimeAsync(60_000);
    answer(ok);
    expect(await result).toBe(ok);
    expect(win.restore).toHaveBeenCalled();   // the dialog must be visible
    expect(deps.askNative).not.toHaveBeenCalled();
  });

  it('asks once when closing and quitting overlap, and again the next time', async () => {
    setup({ react: asking });
    const both = Promise.all([guard.mayClose(), guard.mayClose()]);
    await vi.advanceTimersByTimeAsync(0);
    answer(false);
    expect(await both).toEqual([false, false]);
    expect(page.send).toHaveBeenCalledTimes(1);
    const next = guard.mayClose();
    await vi.advanceTimersByTimeAsync(0);
    answer(true);
    expect(await next).toBe(true);
    expect(page.send).toHaveBeenCalledTimes(2);
  });

  it.each([
    ['the page is hung', { react: () => {} }, true],
    ['the page already crashed', { crashed: true }, true],
    ['the page crashes while asking', { react: () => { asking(); page.emit('render-process-gone', {}, {}); } }, true],
    ['the page could not ask', { react: () => { asking(); answer(null); } }, true],
  ])('falls back to a message box when %s', async (_what, options, dirty) => {
    setup(options);
    const result = guard.mayClose();
    await vi.advanceTimersByTimeAsync(3000);
    expect(await result).toBe(false);
    expect(deps.askNative).toHaveBeenCalledWith(dirty);
  });

  it('falls back to a message box when the engine does not answer', async () => {
    setup();
    deps.callWorker.mockReturnValue(new Promise(() => {}));
    const result = guard.mayClose();
    await vi.advanceTimersByTimeAsync(5000);
    expect(await result).toBe(false);
    expect(deps.askNative).toHaveBeenCalledWith(false);
  });
});
