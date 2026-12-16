'use strict';

// Seconds from the `Duration: HH:MM:SS.cc` line `ffmpeg -i` prints, or null
// when there is none (unreadable file, or `Duration: N/A`).
function parseFfmpegDuration(stderr) {
  const m = /^\s*Duration: (\d+):(\d\d):(\d\d(?:\.\d+)?)/m.exec(String(stderr || ''));
  return m ? Number(m[1]) * 3600 + Number(m[2]) * 60 + Number(m[3]) : null;
}

module.exports = { parseFfmpegDuration };
