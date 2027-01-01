'use strict';

// Decisions made when the engine worker dies while a project is open. Pure
// functions (no electron) so they are unit-tested; worker.js and main.js act on them.

// A load younger than this at the moment the engine was stopped is not a hang.
const HANG_MS = 30_000;
const REOPEN_FLAG = '--xleth-reopen=';

// Was the plugin named in the load breadcrumb at fault for this exit?
//   code      worker exit code (null when killed by a signal)
//   stopping  XLETH itself asked the worker to stop
//   ageMs     how long that load had been running (NaN/undefined = unknown)
// A stop from outside (Task Manager and worker.kill() both give 1 or null) during
// a load that had not been running long is the user's doing, not the plugin's.
// Everything else is blamed: a fault code, an exit() from inside the plugin, or a
// load that had already hung for HANG_MS when it was stopped.
function isLoadCrash({ code, stopping, ageMs }) {
  const stoppedFromOutside = !!stopping || code === 1 || code === null;
  if (!stoppedFromOutside) return true;
  return !(Number.isFinite(ageMs) && ageMs >= 0 && ageMs < HANG_MS);
}

function loadAgeMs(crumb, now = Date.now()) {
  const t = Date.parse(crumb && crumb.ts);
  return Number.isFinite(t) ? now - t : NaN;
}

// argv for app.relaunch(): the same switches, reopening `dir` at start.
function relaunchArgs(argv, dir) {
  const rest = argv.slice(1).filter((a) => !String(a).startsWith(REOPEN_FLAG));
  return dir ? [...rest, REOPEN_FLAG + dir] : rest;
}

function reopenDirFromArgv(argv) {
  const hit = argv.find((a) => String(a).startsWith(REOPEN_FLAG));
  const dir = hit ? String(hit).slice(REOPEN_FLAG.length) : '';
  return dir || null;
}

// Text for the dialog shown when the engine dies under an open project.
//   project    { name } of the open project, or null when it was never saved
//   atWelcome  no project is open yet; without an engine none can be
function engineDeathDialog({ plugin, blamed, project, atWelcome }) {
  const by = plugin && plugin.vendor ? ` by ${plugin.vendor}` : '';
  const message = plugin
    ? `XLETH's audio engine stopped while loading ${plugin.plugin}${by}.`
    : "XLETH's audio engine stopped unexpectedly.";
  const quarantine = plugin && blamed
    ? `${plugin.plugin} will be quarantined, so ${project ? 'the project opens' : 'projects open'} with a placeholder where it was. `
    : '';
  const next = atWelcome ? 'Restart XLETH to keep working.' : project
    ? `Restart XLETH to reopen "${project.name}" from its last save. Changes made after that save are lost.`
    : 'This project was never saved, so it cannot be reopened. Restart XLETH to keep working.';
  return {
    message,
    detail: quarantine + next,
    buttons: ['Restart XLETH', atWelcome ? 'Close XLETH' : 'Not now'],
  };
}

// Text for the dialog shown when the engine never got going.
function engineStartDialog({ reason, logPath }) {
  return {
    message: "XLETH's audio engine could not start.",
    detail: `${reason}\n\nRestart XLETH to try again. If this keeps happening, install XLETH again.\n\nLog: ${logPath}`,
    buttons: ['Restart XLETH', 'Close XLETH'],
  };
}

module.exports = { HANG_MS, isLoadCrash, loadAgeMs, relaunchArgs, reopenDirFromArgv, engineDeathDialog, engineStartDialog };
