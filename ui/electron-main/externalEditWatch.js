'use strict';

// Pure half of "Edit in External Editor" (external-edit.js owns the files, the
// timers and the IPC): deciding when a file an editor is writing has finished,
// reading what ffmpeg's banner says about it, and naming the working file.

const { parseFfmpegDuration } = require('./ffmpegDuration');

// A file is reported once its size and mtime have held still for this many
// polls in a row after a change (polls are ~500 ms apart, so ~1 s): never a
// file an editor is still writing.
const STABLE_POLLS = 2;

/**
 * Stable-file detector. `baseline` is the folder as it was when the session
 * began ([{ name, size, mtimeMs }]): those files are not news. The returned
 * function takes the folder as it is now and returns the names that changed
 * (or appeared) since they were last reported and then stopped changing.
 * A file that settles empty is never reported.
 */
function createStableDetector(baseline = [], stablePolls = STABLE_POLLS) {
  const same = (a, b) => !!a && a.size === b.size && a.mtimeMs === b.mtimeMs;
  const known = new Map(baseline.map((f) => [f.name, { size: f.size, mtimeMs: f.mtimeMs }]));
  const pending = new Map();
  return function poll(files) {
    const ready = [];
    const seen = new Set();
    for (const f of files) {
      seen.add(f.name);
      if (same(known.get(f.name), f)) { pending.delete(f.name); continue; }
      const p = pending.get(f.name);
      if (!same(p, f)) { pending.set(f.name, { size: f.size, mtimeMs: f.mtimeMs, held: 0 }); continue; }
      p.held += 1;
      if (p.held < stablePolls) continue;
      pending.delete(f.name);
      known.set(f.name, { size: f.size, mtimeMs: f.mtimeMs });
      if (f.size > 0) ready.push(f.name);
    }
    // Deleted: forget it, so the same file written again later counts as new.
    for (const name of [...known.keys(), ...pending.keys()]) {
      if (!seen.has(name)) { known.delete(name); pending.delete(name); }
    }
    return ready;
  };
}

/**
 * { duration, sampleRate, channels, layout } from the banner `ffmpeg -i` prints,
 * or null when it shows no audio stream with a duration (not audio, or cut short).
 * `channels` is null for a layout ffmpeg names without a count ("5.1"); `layout`
 * is always the text as printed.
 */
function parseFfmpegAudioInfo(stderr) {
  const duration = parseFfmpegDuration(stderr);
  const m = /Stream #[^\n]*?Audio:[^\n]*?(\d+) Hz, ([^,\r\n]+)/.exec(String(stderr || ''));
  if (!m || !(duration > 0)) return null;
  const layout = m[2].trim();
  const count = /^(\d+) channels?$/.exec(layout);
  const channels = layout === 'mono' ? 1 : layout === 'stereo' ? 2 : count ? Number(count[1]) : null;
  return { duration, sampleRate: Number(m[1]), channels, layout };
}

/** A sample name as a Windows-safe file stem (never empty, no trailing dot or space). */
function safeFileStem(name) {
  const stem = String(name ?? '').replace(/[<>:"/\\|?*\x00-\x1f]/g, '_').replace(/[. ]+$/, '').trim().slice(0, 80);
  return stem || 'sample';
}

module.exports = { STABLE_POLLS, createStableDetector, parseFfmpegAudioInfo, safeFileStem };
