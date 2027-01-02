'use strict';

// ── Audio + video export ─────────────────────────────────────────────────────
// Starts exports and passes the engine's progress events on to the window.

const { ipcMain } = require('electron');
const { callWorker, onEngineEvent } = require('./worker');

let getWin = () => null;

// The engine's event names, which are also the window's channels.
const running = { 'export:progress': false, 'video-export:progress': false };

function onProgress(name, progress) {
  if (!running[name]) return;   // the state of an export that ended before this start
  if (!progress.running) running[name] = false;
  const win = getWin();
  if (win && !win.isDestroyed()) win.webContents.send(name, progress);
}

// Running from before the call: a short export can end before its start is answered.
async function start(name, method, cfg) {
  const wasRunning = running[name];
  running[name] = true;
  let ok = false;
  try {
    ok = await callWorker(method, [cfg]);
    return ok;
  } finally {
    if (!ok && !wasRunning) running[name] = false;
  }
}

function init(deps) {
  const { safeHandler } = deps;
  if (deps && typeof deps.getWin === 'function') getWin = deps.getWin;

  for (const name of Object.keys(running)) onEngineEvent(name, (p) => onProgress(name, p));

  ipcMain.handle('xleth:audio:exportStart',
    safeHandler((_, cfg) => start('export:progress', 'audio_exportStart', cfg)));
  ipcMain.handle('xleth:video:exportStart',
    safeHandler((_, cfg) => start('video-export:progress', 'video_exportStart', cfg)));
}

module.exports = { init };
