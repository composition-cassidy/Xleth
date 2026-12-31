'use strict';

// Asks about unsaved changes before the workspace closes. The page asks, in the
// same dialog as New Project, because only the page can save everything (pending
// Motion view state, the Save As picker). If the engine or the page does not
// answer, main asks in a plain message box, so a hung XLETH can still be closed.

const ENGINE_WAIT_MS = 5000;
const PAGE_WAIT_MS = 3000;

let deps = null;
let asking = null;   // the question being asked: closing and quitting share it

// getWindow() → the workspace window or null; askNative(dirty) → may close.
function init(injected) { deps = injected; asking = null; }

// Resolves true when XLETH may close.
function mayClose() {
  asking ??= ask().finally(() => { asking = null; });
  return asking;
}

async function ask() {
  let dirty = false;
  try {
    if (!deps.isWorkerReady()) return true;   // no engine: nothing left to save
    dirty = await inTime(deps.callWorker('project_isDirty'), ENGINE_WAIT_MS);
    if (!dirty) return true;
    return await askPage(deps.getWindow());
  } catch (e) {
    deps.log(`[Close] could not ask about unsaved changes: ${e.message}`);
    return deps.isWorkerReady() ? deps.askNative(dirty) : true;
  }
}

function inTime(promise, ms) {
  let timer;
  const late = new Promise((_, reject) => { timer = setTimeout(() => reject(new Error('no answer')), ms); });
  return Promise.race([promise, late]).finally(() => clearTimeout(timer));
}

async function askPage(win) {
  if (!win || win.isDestroyed() || win.webContents.isCrashed()) throw new Error('no page');
  if (win.isMinimized()) win.restore();
  win.focus();
  const { ipcMain } = deps;
  const page = win.webContents;
  const off = [];
  const once = (emitter, event) => new Promise((resolve) => {
    const h = (_e, value) => resolve(value);
    emitter.once(event, h);
    off.push(() => emitter.removeListener(event, h));
  });
  const gone = once(page, 'render-process-gone').then(() => { throw new Error('the page crashed'); });
  const asked = once(ipcMain, 'xleth:close:asking');
  const answer = once(ipcMain, 'xleth:close:answer');
  try {
    page.send('xleth:close:request');
    await inTime(Promise.race([asked, gone]), PAGE_WAIT_MS);
    const ok = await Promise.race([answer, gone]);
    if (typeof ok !== 'boolean') throw new Error('the page could not ask');
    return ok;
  } finally {
    off.forEach((f) => f());
  }
}

module.exports = { init, mayClose };
