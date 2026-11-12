'use strict';

// ── Plugin library user metadata (P4, docs/PLUGIN_HOSTING_LOG.md) ────────────
// Owns %APPDATA%\Xleth\plugin-library.json: per-family favorites, hidden flag,
// category override, preferred format, and usage frecency. The plugin LIST
// itself is the engine's (audio_getPluginLibrary); this file only holds what
// the user did with it.
//
// Why Electron main and not renderer localStorage:
//   • one writer — every change goes through this module, so two windows or a
//     reloaded renderer can never race each other's writes;
//   • it survives renderer reloads and Vite HMR (main outlives the renderer);
//   • the file is plain JSON on disk, next to the engine's plugin-cache.xml,
//     so it can be inspected, backed up and diffed;
//   • it is not tied to a Chromium storage partition, which a profile reset,
//     a --user-data-dir change or a packaged/dev switch would silently empty.
// Favorites and frecency are user state, not project state: never written into
// project files.
//
// Directory: the ENGINE's data dir (%APPDATA%\Xleth — JUCE's
// userApplicationDataDirectory + "Xleth"), not Electron's userData
// (%APPDATA%\xleth-ui), so every plugin file lives in one place.
//
// Writes: debounced (WRITE_DEBOUNCE_MS), atomic (temp file + rename), flushed
// synchronously on app quit (main.js before-quit → flushSync()).
//
// Schema v1:
//   { version: 1, formatOrder: ['CLAP','VST3','VST'],
//     families: { <familyKey>: { favorite, favoritedAt, hidden, categoryOverride,
//                                preferredFormat, frecency: { score, updatedAt },
//                                uses, lastUsedAt } } }
// familyKey: norm(vendor)::norm(name) (src/plugins/familyKey.js) or
// xleth::<stockId> for stock effects.

const fs = require('fs');
const path = require('path');

const SCHEMA_VERSION = 1;
const FILE_NAME = 'plugin-library.json';
const WRITE_DEBOUNCE_MS = 500;
const DEFAULT_FORMAT_ORDER = Object.freeze(['CLAP', 'VST3', 'VST']);
const FORMATS = new Set(DEFAULT_FORMAT_ORDER);
// MUST equal FRECENCY.halfLifeDays in src/plugins/frecency.js
// (pinned by electron-main/pluginLibrary.test.js).
const HALF_LIFE_DAYS = 14;
const DAY_MS = 24 * 60 * 60 * 1000;
const CATEGORY_ID_RE = /^[a-z][a-z-]{0,31}$/;
const MAX_FAMILY_KEY = 512;

function engineDataDir(env = process.env, appDataFallback = null) {
  const base = env.APPDATA || appDataFallback;
  return base ? path.join(base, 'Xleth') : null;
}

function defaultFamily() {
  return {
    favorite: false,
    favoritedAt: null,
    hidden: false,
    categoryOverride: null,
    preferredFormat: null,
    frecency: { score: 0, updatedAt: 0 },
    uses: 0,
    lastUsedAt: 0,
  };
}

function num(v, d = 0) {
  return Number.isFinite(v) ? v : d;
}

function sanitiseFamily(raw) {
  const f = defaultFamily();
  if (!raw || typeof raw !== 'object') return f;
  f.favorite = raw.favorite === true;
  f.favoritedAt = f.favorite && Number.isFinite(raw.favoritedAt) ? raw.favoritedAt : null;
  f.hidden = raw.hidden === true;
  f.categoryOverride =
    typeof raw.categoryOverride === 'string' && CATEGORY_ID_RE.test(raw.categoryOverride)
      ? raw.categoryOverride : null;
  f.preferredFormat = FORMATS.has(raw.preferredFormat) ? raw.preferredFormat : null;
  f.frecency = {
    score: Math.max(0, num(raw.frecency?.score)),
    updatedAt: Math.max(0, num(raw.frecency?.updatedAt)),
  };
  f.uses = Math.max(0, Math.floor(num(raw.uses)));
  f.lastUsedAt = Math.max(0, num(raw.lastUsedAt));
  return f;
}

function emptyLibrary() {
  return { version: SCHEMA_VERSION, formatOrder: [...DEFAULT_FORMAT_ORDER], families: {} };
}

function sanitiseLibrary(raw) {
  const lib = emptyLibrary();
  if (!raw || typeof raw !== 'object') return lib;
  if (Array.isArray(raw.formatOrder)) {
    const order = raw.formatOrder.filter((f) => FORMATS.has(f));
    for (const f of DEFAULT_FORMAT_ORDER) if (!order.includes(f)) order.push(f);
    lib.formatOrder = [...new Set(order)];
  }
  if (raw.families && typeof raw.families === 'object') {
    for (const [k, v] of Object.entries(raw.families)) {
      if (isFamilyKey(k)) lib.families[k] = sanitiseFamily(v);
    }
  }
  return lib;
}

function isFamilyKey(k) {
  return typeof k === 'string' && k.length > 2 && k.length <= MAX_FAMILY_KEY && k.includes('::');
}

// Same formula as src/plugins/frecency.js applyKeptUse.
function applyKeptUse(frecency, ts) {
  const score = num(frecency?.score);
  const updatedAt = num(frecency?.updatedAt);
  const dt = ts - updatedAt;
  const decayed = score > 0 && updatedAt > 0 && dt > 0
    ? score * 0.5 ** (dt / DAY_MS / HALF_LIFE_DAYS)
    : score;
  return { score: decayed + 1, updatedAt: Math.max(updatedAt, ts) };
}

// Pure store: no Electron. `fsImpl`, `now`, timers and `log` are injectable so
// the unit test runs it against a temp dir.
function createPluginLibraryStore({
  dir,
  fsImpl = fs,
  now = () => Date.now(),
  setTimer = (fn, ms) => setTimeout(fn, ms),
  clearTimer = (id) => clearTimeout(id),
  debounceMs = WRITE_DEBOUNCE_MS,
  log = () => {},
} = {}) {
  const filePath = dir ? path.join(dir, FILE_NAME) : null;
  let lib = emptyLibrary();
  let readOnly = false; // a newer schema on disk: never overwrite it
  let dirty = false;
  let timer = null;

  function load() {
    if (!filePath) return;
    let text;
    try {
      text = fsImpl.readFileSync(filePath, 'utf8');
    } catch (e) {
      if (e && e.code !== 'ENOENT') log(`[PluginLib] cannot read ${filePath}: ${e.message}`);
      return; // no file yet: defaults
    }
    let parsed;
    try {
      parsed = JSON.parse(text);
    } catch (e) {
      const aside = `${filePath}.corrupt-${now()}`;
      try { fsImpl.renameSync(filePath, aside); } catch {}
      log(`[PluginLib] ${FILE_NAME} is not valid JSON - moved aside to ${aside}, starting empty`);
      return;
    }
    const version = parsed && parsed.version;
    if (version !== SCHEMA_VERSION) {
      if (Number.isFinite(version) && version > SCHEMA_VERSION) {
        readOnly = true;
        log(`[PluginLib] ${FILE_NAME} is schema v${version} (this build writes v${SCHEMA_VERSION}) - read-only`);
      } else {
        log(`[PluginLib] ${FILE_NAME} has version ${version} - reading best-effort as v${SCHEMA_VERSION}`);
      }
    }
    lib = sanitiseLibrary(parsed);
    log(`[PluginLib] loaded ${Object.keys(lib.families).length} family record(s) from ${filePath}`);
  }

  function writeNow() {
    if (!filePath || readOnly || !dirty) return false;
    const tmp = `${filePath}.tmp`;
    try {
      fsImpl.mkdirSync(path.dirname(filePath), { recursive: true });
      fsImpl.writeFileSync(tmp, JSON.stringify(lib, null, 2), 'utf8');
      fsImpl.renameSync(tmp, filePath);
      dirty = false;
      return true;
    } catch (e) {
      log(`[PluginLib] write failed: ${e.message}`);
      try { fsImpl.unlinkSync(tmp); } catch {}
      return false;
    }
  }

  function scheduleWrite() {
    dirty = true;
    if (timer !== null) clearTimer(timer);
    timer = setTimer(() => { timer = null; writeNow(); }, debounceMs);
  }

  function flushSync() {
    if (timer !== null) { clearTimer(timer); timer = null; }
    return writeNow();
  }

  function family(key) {
    if (!lib.families[key]) lib.families[key] = defaultFamily();
    return lib.families[key];
  }

  function requireKey(key) {
    if (!isFamilyKey(key)) throw new Error(`invalid familyKey: ${String(key).slice(0, 80)}`);
  }

  function snapshot(key) {
    return JSON.parse(JSON.stringify(lib.families[key] ?? defaultFamily()));
  }

  load();

  return {
    filePath,
    getLibraryMeta() {
      return JSON.parse(JSON.stringify(lib));
    },
    setFavorite(key, on) {
      requireKey(key);
      const f = family(key);
      const want = on === true;
      if (f.favorite !== want) {
        f.favorite = want;
        f.favoritedAt = want ? now() : null;
        scheduleWrite();
      }
      return snapshot(key);
    },
    setHidden(key, on) {
      requireKey(key);
      const f = family(key);
      const want = on === true;
      if (f.hidden !== want) { f.hidden = want; scheduleWrite(); }
      return snapshot(key);
    },
    setCategoryOverride(key, categoryId) {
      requireKey(key);
      if (categoryId !== null && !(typeof categoryId === 'string' && CATEGORY_ID_RE.test(categoryId))) {
        throw new Error('invalid categoryId');
      }
      const f = family(key);
      if (f.categoryOverride !== categoryId) { f.categoryOverride = categoryId; scheduleWrite(); }
      return snapshot(key);
    },
    setPreferredFormat(key, format) {
      requireKey(key);
      if (format !== null && !FORMATS.has(format)) throw new Error('invalid format');
      const f = family(key);
      if (f.preferredFormat !== format) { f.preferredFormat = format; scheduleWrite(); }
      return snapshot(key);
    },
    recordKeptUse(key, ts) {
      requireKey(key);
      const t = Number.isFinite(ts) && ts > 0 ? ts : now();
      const f = family(key);
      f.frecency = applyKeptUse(f.frecency, t);
      f.uses += 1;
      f.lastUsedAt = Math.max(f.lastUsedAt, t);
      scheduleWrite();
      log(`[PluginLib] kept use ${key}: uses=${f.uses} score=${f.frecency.score.toFixed(3)}`);
      return snapshot(key);
    },
    flushSync,
  };
}

// ── Electron wiring ───────────────────────────────────────────────────────────
// Same shape as the other file-backed stores (fx-chains.js, knob-presets.js):
// ipcMain.handle per call, an explicit window.xleth.pluginLibrary namespace in
// preload.js. Electron is required lazily so the store above is testable.

let store = null;

function init({ log = () => {} } = {}) {
  const { app, ipcMain } = require('electron');
  const dir = engineDataDir(process.env, app.getPath('appData'));
  const userData = app.getPath('userData');
  store = createPluginLibraryStore({ dir, log });
  log(`[PluginLib] library file ${store.filePath} (engine data dir; Electron userData is ${userData})`);

  const handle = (name, fn) => ipcMain.handle(`xleth:pluginLibrary:${name}`, (_e, ...args) => fn(...args));
  handle('getLibraryMeta', () => store.getLibraryMeta());
  handle('setFavorite', (k, v) => store.setFavorite(k, v));
  handle('setHidden', (k, v) => store.setHidden(k, v));
  handle('setCategoryOverride', (k, v) => store.setCategoryOverride(k, v));
  handle('setPreferredFormat', (k, v) => store.setPreferredFormat(k, v));
  handle('recordKeptUse', (k, ts) => store.recordKeptUse(k, ts));
}

function flushSync() {
  return store ? store.flushSync() : false;
}

module.exports = {
  init,
  flushSync,
  createPluginLibraryStore,
  engineDataDir,
  applyKeptUse,
  HALF_LIFE_DAYS,
  DEFAULT_FORMAT_ORDER,
  SCHEMA_VERSION,
  WRITE_DEBOUNCE_MS,
};
