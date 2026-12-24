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
//   signal    the signal's name when there was one: a crash on Linux is a signal
//             (Windows reports the fault as the exit code)
const FAULT_SIGNALS = new Set(['SIGSEGV', 'SIGBUS', 'SIGFPE', 'SIGILL', 'SIGABRT', 'SIGTRAP', 'SIGSYS']);

function isLoadCrash({ code, signal = null, stopping, ageMs }) {
  if (FAULT_SIGNALS.has(signal)) return true;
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
function engineDeathDialog({ plugin, blamed, projectName }) {
  const by = plugin && plugin.vendor ? ` by ${plugin.vendor}` : '';
  const message = plugin
    ? `XLETH's audio engine stopped while loading ${plugin.plugin}${by}.`
    : "XLETH's audio engine stopped unexpectedly.";
  const quarantine = plugin && blamed
    ? `${plugin.plugin} will be quarantined, so the project opens with a placeholder where it was. `
    : '';
  const project = projectName ? `"${projectName}"` : 'your project';
  return {
    message,
    detail: `${quarantine}Restart XLETH to reopen ${project} from its last save. Changes made after that save are lost.`,
    buttons: ['Restart XLETH', 'Not now'],
  };
}

module.exports = { HANG_MS, isLoadCrash, loadAgeMs, relaunchArgs, reopenDirFromArgv, engineDeathDialog };
