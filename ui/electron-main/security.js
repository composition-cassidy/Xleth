'use strict';

// ── Renderer hardening ───────────────────────────────────────────────────────
// XLETH's windows run without context isolation (preload hands them live frame
// buffers), so any foreign page loaded into one of them would get the whole
// window.xleth API: files, plugins, program launch. These rules make sure only
// XLETH's own pages are ever loaded, and check the few calls that reach outside
// the app. Pure functions are exported for the tests.

const fs = require('fs');
const path = require('path');
const { fileURLToPath } = require('url');

const EXTERNAL_PROTOCOLS = new Set(['http:', 'https:', 'mailto:']);

// Links handed to the system browser. file:, smb:, javascript: and custom
// schemes can start programs or leak credentials, so they are refused.
function isSafeExternalUrl(url) {
  try {
    return EXTERNAL_PROTOCOLS.has(new URL(String(url)).protocol);
  } catch {
    return false;
  }
}

// Pages a window may navigate to: XLETH's own files, or the Vite dev server.
function isOwnPage(url, { appDir, devServer = null }) {
  let u;
  try { u = new URL(String(url)); } catch { return false; }
  if (devServer && u.origin === new URL(devServer).origin) return true;
  if (u.protocol !== 'file:' || u.host !== '') return false;
  let file;
  try { file = fileURLToPath(u); } catch { return false; }
  const rel = path.relative(appDir, file);
  return rel !== '' && !rel.startsWith('..') && !path.isAbsolute(rel);
}

// What "open this file" may open: folders, and the kinds of file XLETH writes or
// imports. The system would run an .exe, .bat or .desktop file.
const OPENABLE = new Set([
  '.mp4', '.mov', '.mkv', '.webm', '.avi', '.wmv',
  '.wav', '.mp3', '.flac', '.ogg', '.aac', '.m4a', '.mid', '.midi',
  '.png', '.jpg', '.jpeg', '.bmp', '.webp', '.gif',
  '.txt', '.log', '.json', '.zip',
]);

function isOpenablePath(filePath) {
  if (typeof filePath !== 'string' || !path.isAbsolute(filePath)) return false;
  try {
    const stat = fs.statSync(filePath);
    return stat.isDirectory() || (stat.isFile() && OPENABLE.has(path.extname(filePath).toLowerCase()));
  } catch {
    return false;
  }
}

const ALLOWED_PERMISSIONS = new Set(['clipboard-read', 'clipboard-sanitized-write', 'fullscreen', 'pointerLock']);

function init({ app, session, shell, log, appDir, devServer = null }) {
  const own = (url) => isOwnPage(url, { appDir, devServer });

  app.on('web-contents-created', (_event, contents) => {
    contents.setWindowOpenHandler(({ url }) => {
      if (isSafeExternalUrl(url)) shell.openExternal(url);
      else log(`[Security] blocked window.open: ${String(url).slice(0, 200)}`);
      return { action: 'deny' };
    });
    // Links and scripts only: loadURL / loadFile from the main process pass.
    const guard = (event, url) => {
      if (own(url)) return;
      event.preventDefault();
      log(`[Security] blocked navigation: ${String(url).slice(0, 200)}`);
    };
    contents.on('will-navigate', guard);
    contents.on('will-redirect', guard);
    contents.on('will-attach-webview', (event) => event.preventDefault());
  });

  app.whenReady().then(() => {
    session.defaultSession.setPermissionRequestHandler((_wc, permission, callback) => {
      callback(ALLOWED_PERMISSIONS.has(permission));
    });
    session.defaultSession.setPermissionCheckHandler((_wc, permission) => ALLOWED_PERMISSIONS.has(permission));
  });
}

module.exports = { init, isSafeExternalUrl, isOwnPage, isOpenablePath };
