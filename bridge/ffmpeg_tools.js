'use strict';
// The ffmpeg / ffprobe the test scripts synthesize media with: the vendored build on
// Windows, the ones on PATH (nix-shell) elsewhere. A missing tool gives a path that does
// not exist, which the scripts already treat as "skip".
const fs = require('fs');
const path = require('path');

const VENDORED = path.resolve(__dirname, '..', 'vendor', 'ffmpeg', 'bin');

function tool(name) {
  if (process.platform === 'win32') return path.join(VENDORED, `${name}.exe`);
  const dirs = (process.env.PATH || '').split(path.delimiter);
  return dirs.map((d) => path.join(d, name)).find((p) => fs.existsSync(p)) || path.join(VENDORED, name);
}

module.exports = { ffmpeg: tool('ffmpeg'), ffprobe: tool('ffprobe') };
