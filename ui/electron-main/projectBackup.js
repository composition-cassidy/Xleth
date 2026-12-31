'use strict';

// Every save keeps the project.json it replaced as project.json.bak
// (ProjectManager.cpp, replaceProjectFile). When project.json cannot be read,
// this offers that backup. No electron: unit-tested.

const fs = require('fs');
const path = require('path');

function isReadable(file) {
  try {
    const project = JSON.parse(fs.readFileSync(file, 'utf8').replace(/^\uFEFF/, ''));
    return !!project && typeof project === 'object' && !Array.isArray(project);
  } catch { return false; }
}

// Puts the backup in place of a damaged project.json if the user agrees. The
// damaged file is kept as project.json.damaged. `ask({ name, savedAt })` → bool.
async function offerBackup(dir, ask) {
  const file = path.join(dir, 'project.json');
  const backup = `${file}.bak`;
  if (isReadable(file) || !isReadable(backup)) return;
  if (!(await ask({ name: path.basename(dir), savedAt: fs.statSync(backup).mtime }))) return;
  if (fs.existsSync(file)) fs.renameSync(file, `${file}.damaged`);
  fs.copyFileSync(backup, file);
}

module.exports = { offerBackup };
