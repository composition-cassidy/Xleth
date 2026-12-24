'use strict';

// Name of the shared memory that carries preview frames from the engine to the
// windows. Windows keeps such names per login session and drops the object with
// its last handle, so a fixed name does. /dev/shm is shared by every user and
// keeps the object until someone unlinks it: two instances would collide and a
// killed engine would leave a file behind, so the name carries our pid.

const fs = require('fs');
const path = require('path');
const crypto = require('crypto');

const PREFIX = 'xleth-frame-';
const SHM_DIR = '/dev/shm';

function frameShmName(platform = process.platform, pid = process.pid) {
  if (platform === 'win32') return 'XlethFrameBuffer';
  return `${PREFIX}${pid}-${crypto.randomBytes(8).toString('hex')}`;
}

function processAlive(pid) {
  try { process.kill(pid, 0); return true; } catch (e) { return e.code === 'EPERM'; }
}

// Removes frame buffers whose XLETH is gone. Only this user's can be unlinked.
function sweepStaleFrameShm({ dir = SHM_DIR, platform = process.platform, alive = processAlive } = {}) {
  if (platform === 'win32') return 0;
  let removed = 0;
  let names = [];
  try { names = fs.readdirSync(dir); } catch { return 0; }
  for (const name of names) {
    const m = /^xleth-frame-(\d+)-[0-9a-f]{16}$/.exec(name);
    if (!m || alive(Number(m[1]))) continue;
    try { fs.unlinkSync(path.join(dir, name)); removed += 1; } catch {}
  }
  return removed;
}

module.exports = { frameShmName, sweepStaleFrameShm };
