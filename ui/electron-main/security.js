'use strict';

// ── Trust boundaries of the main process ─────────────────────────────────────
// XLETH windows run without context isolation (the preview reads shared memory
// straight into the page), so any page in one of them can use all of
// window.xleth: spawn programs, read and write files, load plugins. That is why
// the check is on the WINDOW, not on each IPC channel: a window only ever shows
// XLETH's own pages. The rest of this file covers paths that arrive inside a
// project somebody else made.
//
// Electron is required lazily so the checks are testable from plain node.

const fs = require('fs');
const path = require('path');
const { fileURLToPath } = require('url');

function isOwnPage(url, { appDir, devOrigin }) {
  try {
    const u = new URL(url);
    if (devOrigin && u.origin === devOrigin) return true;
    if (u.protocol !== 'file:') return false;
    const rel = path.relative(appDir, fileURLToPath(u)); // throws on encoded slashes
    return !!rel && !/^\.\.([\\/]|$)/.test(rel) && !path.isAbsolute(rel);
  } catch {
    return false;
  }
}

function isWebLink(url) {
  try { return ['http:', 'https:'].includes(new URL(url).protocol); } catch { return false; }
}

// The installed-font list (queryLocalFonts, for text pictures) is for XLETH's
// own pages only. Every other permission keeps Electron's default, which grants.
function permissionCheck(permission, pageUrl, own) {
  return permission !== 'local-fonts' || isOwnPage(pageUrl, own);
}

// `ffmpeg -i` also opens URLs, and a source path can come from a shared project.
function ffmpegInput(filePath) {
  return ['-protocol_whitelist', 'file', '-i', String(filePath)];
}

const BUNDLED_MEDIA_EXT = new Set(('wav mp3 flac ogg oga opus aac m4a wma aif aiff aifc caf ac3 eac3 dts amr ape wv mka au '
  + 'mp4 m4v mov avi mkv webm wmv flv f4v mpg mpeg mpe m2v ts mts m2ts vob ogv 3gp 3g2 mxf asf divx dv y4m rm rmvb '
  + 'png jpg jpeg jfif bmp webp gif tif tiff tga avif heic jxl').split(' ').map((e) => `.${e}`));

// "Export Project as ZIP" copies files from anywhere on this PC into an archive
// made for sharing, and the list of paths is project data.
function isBundledMedia(filePath) {
  return BUNDLED_MEDIA_EXT.has(path.extname(String(filePath)).toLowerCase());
}

// Network computers named by any path in a parsed project. Just checking whether
// \\host\share\x.mp4 exists makes Windows sign in to `host` with the user's account.
function networkHosts(project) {
  const hosts = new Set();
  const walk = (value, key) => {
    if (typeof value === 'string') {
      if (key === 'state') return; // a plugin's base64 blob, which can start with "//"
      // \\host\x, //host/x, \\?\UNC\host\x, \??\UNC\host\x; \\?\C:\x is a local drive.
      const m = /^(?:file:)?[\\/](?:[\\/]+|\?\?[\\/]+)(?:[?.]+[\\/]+)?(?:UNC[\\/]+)?([^\\/]+)[\\/]+[^\\/]/i.exec(value);
      if (m && !/^[a-z]:$/i.test(m[1])) hosts.add(m[1].toLowerCase());
    } else if (value && typeof value === 'object') {
      Object.entries(value).forEach(([k, v]) => walk(v, k));
    }
  };
  walk(project);
  return [...hosts];
}

// Asks once per network computer before the engine touches a project that points
// at it. Resolves false when the user declines. The project's own host is fine:
// opening the project already contacted it.
async function confirmNetworkPaths(dir, { ask, loadSettings, saveSettings }) {
  const file = path.join(dir, 'project.json');
  if (!fs.existsSync(file)) return true; // the engine reports it
  let project;
  // The engine's parser stops at the closing brace and would load a file with junk
  // after it. What cannot be checked here is not loaded.
  try { project = JSON.parse(fs.readFileSync(file, 'utf8').replace(/^\uFEFF/, '')); } catch { return false; }
  const known = new Set([...(loadSettings().trustedNetworkHosts || []), ...networkHosts([path.join(dir, 'x')])]);
  const unknown = networkHosts(project).filter((h) => !known.has(h));
  if (!unknown.length) return true;
  if (!(await ask(unknown))) return false;
  const settings = loadSettings();
  settings.trustedNetworkHosts = [...(settings.trustedNetworkHosts || []), ...unknown];
  saveSettings(settings);
  return true;
}

// Every window, whoever creates it: links open in the user's browser, and
// nothing but XLETH's own pages can replace the page.
function lockWindows({ appDir, devOrigin, log }) {
  const { app, shell } = require('electron');
  app.on('web-contents-created', (_event, contents) => {
    contents.setWindowOpenHandler(({ url }) => {
      if (isWebLink(url)) shell.openExternal(url);
      else log(`[Security] blocked window: ${url.slice(0, 200)}`);
      return { action: 'deny' };
    });
    const guard = (event) => {
      if (isOwnPage(event.url, { appDir, devOrigin })) return;
      event.preventDefault();
      log(`[Security] blocked navigation: ${event.url.slice(0, 200)}`);
    };
    contents.on('will-navigate', guard);
    contents.on('will-redirect', guard);
    contents.session.setPermissionCheckHandler((wc, permission) =>
      permissionCheck(permission, wc?.getURL(), { appDir, devOrigin }));
  });
}

module.exports = {
  isOwnPage,
  isWebLink,
  permissionCheck,
  ffmpegInput,
  isBundledMedia,
  networkHosts,
  confirmNetworkPaths,
  lockWindows,
};
