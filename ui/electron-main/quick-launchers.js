'use strict';

// ── Quick Launchers ──────────────────────────────────────────────────────────
// Extracted from ui/main.js (S5 Stage 5 decomposition). File pickers for a
// launcher .exe / .png icon and a detached spawn of the chosen executable.
// Dialogs parent to the main window via the injected getWin.

const { ipcMain, dialog } = require('electron');
const { spawn } = require('child_process');
const fs = require('fs');
const path = require('path');
const { loadSettings, saveSettings } = require('./settings');
let getWin = () => null;


// Programs the user picked or confirmed. The renderer only names a path; it must
// not be able to start anything the user has not seen.
const APPROVED_KEY = 'approvedLaunchers';

function approvedLaunchers() {
  const list = loadSettings()[APPROVED_KEY];
  return Array.isArray(list) ? list : [];
}

function approve(exePath) {
  const list = approvedLaunchers();
  if (!list.includes(exePath)) saveSettings({ ...loadSettings(), [APPROVED_KEY]: [...list, exePath] });
}

function init(deps) {
  if (deps && typeof deps.getWin === 'function') getWin = deps.getWin;

  ipcMain.handle('xleth:launcher:chooseExe', async () => {
    const { canceled, filePaths } = await dialog.showOpenDialog(getWin(), {
      title: 'Choose Executable',
      // Linux programs have no extension to filter on.
      ...(process.platform === 'win32' ? { filters: [{ name: 'Executables', extensions: ['exe'] }] } : {}),
      properties: ['openFile'],
    })
    if (canceled || !filePaths.length) return null
    approve(filePaths[0])
    return filePaths[0]
  })

  ipcMain.handle('xleth:launcher:choosePng', async () => {
    const { canceled, filePaths } = await dialog.showOpenDialog(getWin(), {
      title: 'Choose Icon (PNG)',
      filters: [{ name: 'PNG Images', extensions: ['png'] }],
      properties: ['openFile'],
    })
    return canceled || !filePaths.length ? null : filePaths[0]
  })

  ipcMain.handle('xleth:launcher:spawn', async (_, exePath) => {
    try {
      if (typeof exePath !== 'string' || !path.isAbsolute(exePath) || !fs.statSync(exePath).isFile()) {
        return { ok: false, error: 'not a program' }
      }
      // Launchers saved before approvals were recorded are confirmed once.
      if (!approvedLaunchers().includes(exePath)) {
        const { response } = await dialog.showMessageBox(getWin(), {
          type: 'question', buttons: ['Start', 'Cancel'], defaultId: 1, cancelId: 1,
          message: 'Start this program?', detail: exePath,
        })
        if (response !== 0) return { ok: false, error: 'cancelled' }
        approve(exePath)
      }
      const child = spawn(exePath, [], { detached: true, stdio: 'ignore' })
      await new Promise((resolve, reject) => { child.once('spawn', resolve); child.once('error', reject) })
      child.unref()
      return { ok: true }
    } catch (err) {
      return { ok: false, error: err.message }
    }
  })

}

module.exports = { init };
