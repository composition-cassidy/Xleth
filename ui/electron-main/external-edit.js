'use strict';

// ── Edit in External Editor ──────────────────────────────────────────────────
// Right-click a sample → its current audio is written to
// <project>/external-edits/r<id>_<name>/<name>.wav and opened in the user's
// audio editor: the executable in settings `externalAudioEditorPath`, or the OS
// default app for .wav when that is empty. This module then watches that one folder and tells the renderer
// when the working file was saved over, or a new .wav was exported beside it,
// once the file has stopped changing and ffmpeg can read it.
//
// Applying the result is the renderer calling the existing
// audio.swapRegionAudio. Nothing here changes the project; the engine is only
// asked for the region, source and project lists. Not on the RPC manifest for
// the same reason as separation.js: no engine handler is involved.

const { ipcMain, shell, app } = require('electron');
const fs = require('fs');
const path = require('path');
const { execFile, spawn } = require('child_process');
const { callWorker } = require('./worker');
const { loadSettings } = require('./settings');
const { ffmpegInput } = require('./security');
const { createStableDetector, parseFfmpegAudioInfo, safeFileStem } = require('./externalEditWatch');

const POLL_MS = 500;
const EDITOR_SETTING = 'externalAudioEditorPath';

let ffmpegExecutable = () => 'ffmpeg';
let log = () => {};

// regionId -> { timer, workingPath, original }. One session per sample.
const sessions = new Map();

function runFfmpeg(args, timeout) {
  return new Promise((resolve) => {
    execFile(ffmpegExecutable(), ['-hide_banner', '-nostdin', ...args], { timeout, windowsHide: true },
      (err, _stdout, stderr) => resolve({ err, stderr }));
  });
}

// `ffmpeg -i` with no output exits 1 by design: the banner on stderr is the answer.
async function probe(filePath) {
  return parseFfmpegAudioInfo((await runFfmpeg(ffmpegInput(filePath), 6000)).stderr);
}

async function listWavs(dir) {
  let names = [];
  try { names = await fs.promises.readdir(dir); } catch { return []; }
  const files = [];
  for (const name of names) {
    if (!/\.wav$/i.test(name)) continue;
    try {
      const st = await fs.promises.stat(path.join(dir, name));
      if (st.isFile()) files.push({ name, size: st.size, mtimeMs: st.mtimeMs });
    } catch { /* gone between readdir and stat */ }
  }
  return files;
}

function stop(regionId) {
  const session = sessions.get(regionId);
  if (!session) return;
  clearInterval(session.timer);
  sessions.delete(regionId);
}

function stopAll() {
  for (const regionId of [...sessions.keys()]) stop(regionId);
}

function watch(regionId, dir, baseline, wc) {
  const detect = createStableDetector(baseline);
  let busy = false;
  const timer = setInterval(async () => {
    if (busy) return;
    if (wc.isDestroyed()) { stop(regionId); return; }
    busy = true;
    try {
      for (const name of detect(await listWavs(dir))) {
        const filePath = path.join(dir, name);
        const info = await probe(filePath);
        // Ended (applied, discarded, project closed) while the probe ran.
        if (sessions.get(regionId)?.timer !== timer || wc.isDestroyed()) return;
        log(`[ExternalEdit] region ${regionId}: ${name} ${info ? 'is ready' : 'is not readable audio'}`);
        wc.send('xleth:externalEdit:processed', info
          ? { regionId, filePath, info }
          : { regionId, filePath, error: 'not-audio' });
      }
    } catch (e) {
      log(`[ExternalEdit] watch error: ${e.message}`);
    } finally {
      busy = false;
    }
  }, POLL_MS);
  if (typeof timer.unref === 'function') timer.unref();
  return timer;
}

// Resolves '' when the editor started, else the reason it did not. Never a shell string.
function launch(exe, filePath) {
  if (!exe) return shell.openPath(filePath);
  return new Promise((resolve) => {
    if (!fs.existsSync(exe)) { resolve(`The audio editor was not found: ${exe}`); return; }
    try {
      const child = spawn(exe, [filePath], { detached: true, stdio: 'ignore' });
      child.once('error', (e) => resolve(e.message));
      child.once('spawn', () => { child.unref(); resolve(''); });
    } catch (e) {
      resolve(e.message);
    }
  });
}

// Write the audio the region plays now. Mirrors the engine's regionAudioOriginFor:
// swapped audio is the whole swapped file, otherwise the region's range of its source.
async function renderWorkingFile(region, sources, workingPath) {
  const swapped = region.hasSwappedAudio && region.swappedAudioPath ? region.swappedAudioPath : '';
  if (/\.wav$/i.test(swapped)) {
    await fs.promises.copyFile(swapped, workingPath); // bit-exact, no second quantisation
    return '';
  }
  const source = (sources || []).find((s) => s && s.id === region.sourceId);
  const input = swapped || (source && source.filePath);
  if (!input) return 'This sample has no source file.';
  const start = Math.min(region.startTime, region.endTime);
  const length = Math.abs(region.endTime - region.startTime);
  const range = swapped ? [] : ['-ss', String(start), '-t', String(length)];
  // 16-bit PCM at the source's own rate, as Export Audio writes it.
  const { err } = await runFfmpeg(['-y', ...range, ...ffmpegInput(input), '-vn', '-c:a', 'pcm_s16le', workingPath], 60000);
  return err ? 'Could not write the sample audio for editing.' : '';
}

async function start(event, regionId) {
  const fail = (error) => ({ success: false, error });
  let session = sessions.get(regionId);

  // Already being edited: reopen the same working file, never render over unsaved work.
  if (!session) {
    const [regions, sources, info] = await Promise.all([
      callWorker('timeline_getRegions'), callWorker('timeline_getSources'), callWorker('project_getInfo'),
    ]);
    const region = (regions || []).find((r) => r && r.id === regionId);
    if (!region) return fail('Sample not found.');
    // The engine keeps replaced audio in the project folder and refuses a swap without one.
    if (!info || !info.projectDir) return fail('Save the project first: edited audio is kept in its folder.');
    const stem = safeFileStem(region.name);
    const dir = path.join(info.projectDir, 'external-edits', `r${regionId}_${stem}`);
    // Swap Audio copies an applied file to swapped/r<id>_<file name>, replacing a file of
    // that name. Each edit gets a name not used there yet ("name", "name 2", ...), so
    // applying it never destroys the audio the sample played before.
    let fileStem = stem;
    for (let n = 2; info.swappedDir
      && fs.existsSync(path.join(info.swappedDir, `r${regionId}_${fileStem}.wav`)); n += 1) fileStem = `${stem} ${n}`;
    const workingPath = path.join(dir, `${fileStem}.wav`);
    try {
      await fs.promises.mkdir(dir, { recursive: true });
      const error = await renderWorkingFile(region, sources, workingPath);
      if (error) return fail(error);
    } catch (e) {
      return fail(`Could not write the sample audio for editing: ${e.message}`);
    }
    const original = await probe(workingPath);
    if (!original) return fail('Could not write the sample audio for editing.');
    // Another start for this sample finished while this one was rendering.
    if (sessions.has(regionId)) stop(regionId);
    session = { workingPath, original, timer: watch(regionId, dir, await listWavs(dir), event.sender) };
    sessions.set(regionId, session);
    log(`[ExternalEdit] region ${regionId}: editing ${workingPath}`);
  }

  const exe = loadSettings()[EDITOR_SETTING];
  const launchError = await launch(typeof exe === 'string' ? exe.trim() : '', session.workingPath);
  if (launchError) {
    stop(regionId);
    return fail(`Could not open the audio editor: ${launchError}`);
  }
  return { success: true, workingPath: session.workingPath, original: session.original };
}

function init(deps) {
  const { safeHandler } = deps;
  if (typeof deps.ffmpegExecutable === 'function') ffmpegExecutable = deps.ffmpegExecutable;
  if (typeof deps.log === 'function') log = deps.log;

  ipcMain.handle('xleth:externalEdit:start',
    safeHandler((event, regionId) => start(event, Number(regionId))));

  // Applied, discarded, or (no id) the project was replaced: stop watching.
  ipcMain.handle('xleth:externalEdit:end', (_, regionId) => {
    if (regionId == null) stopAll(); else stop(Number(regionId));
    return true;
  });

  app.on('before-quit', stopAll);
}

module.exports = { init };
