'use strict';

// ── Export Project as ZIP ─────────────────────────────────────────────────────
// Bundles the project into a portable .zip. In 'full' mode external source media
// is copied into media/ and every in-project path is rewritten to project-relative
// so the archive opens on any machine with no relinking. In 'projectOnly' mode the
// large sources are left out (recipient relinks them) but samples are still bundled.
// Proxies are never shipped — they regenerate on demand.

const fs = require('fs');
const path = require('path');
const { isBundledMedia } = require('./security');

function sanitizeZipName(name) {
  return String(name).replace(/[<>:"/\\|?*\x00-\x1f]/g, '_') || 'file';
}

function isUnderArchivedSubdir(rel) {
  return /^(media|swapped|exports)\//i.test(rel);
}

// Every file under media/, swapped/ and exports/. ZIPs are left out: they are
// earlier exports (exports/ is the default save place), never project content.
function listProjectFiles(projectDir) {
  const files = [];
  for (const sub of ['media', 'swapped', 'exports']) {
    const dir = path.join(projectDir, sub);
    if (!fs.existsSync(dir)) continue;
    for (const rel of fs.readdirSync(dir, { recursive: true })) {
      const src = path.join(dir, rel);
      if (/\.zip$/i.test(rel) || !fs.statSync(src).isFile()) continue;
      files.push({ src, name: `${sub}/${rel.split(path.sep).join('/')}` });
    }
  }
  return files;
}

async function buildProjectZip({ projectDir, destPath, mode, senderWin, log }) {
  const archiver = require('archiver');
  const send = (p) => {
    if (senderWin && !senderWin.isDestroyed())
      senderWin.webContents.send('zip-export:progress', p);
  };
  send({ running: true, phase: 'preparing', percent: 0 });

  const proj = JSON.parse(fs.readFileSync(path.join(projectDir, 'project.json'), 'utf8'));

  const insideProject = (p) => {
    if (!p) return false;
    const rel = path.relative(projectDir, p);
    return !!rel && !rel.startsWith('..') && !path.isAbsolute(rel);
  };
  const relInProject = (p) =>
    insideProject(p) ? path.relative(projectDir, p).split(path.sep).join('/') : null;

  // Listed before the output exists, so it cannot pack itself and the progress
  // total is complete from the first byte.
  const files = listProjectFiles(projectDir);
  const usedMediaNames = new Set(
    files.filter((f) => f.name.startsWith('media/')).map((f) => f.name.slice(6).toLowerCase()));
  const uniqueMediaName = (absPath) => {
    const base = sanitizeZipName(path.basename(absPath));
    let name = base, i = 1;
    while (usedMediaNames.has(name.toLowerCase())) {
      const ext = path.extname(base);
      name = `${base.slice(0, base.length - ext.length)}_${i++}${ext}`;
    }
    usedMediaNames.add(name.toLowerCase());
    return `media/${name}`;
  };

  // Media Pool sources.
  if (Array.isArray(proj.sources)) {
    for (const s of proj.sources) {
      const rel = relInProject(s.filePath);
      if (rel && isUnderArchivedSubdir(rel)) {
        s.filePath = rel;                                  // shipped with the listed files
      } else if (mode === 'full' && s.filePath && !isBundledMedia(s.filePath)) {
        log(`[ZipExport] not a media file, left out: ${s.filePath}`);
      } else if (mode === 'full' && s.filePath && fs.existsSync(s.filePath)) {
        const zipRel = uniqueMediaName(s.filePath);        // external/root → copy into media/
        files.push({ src: s.filePath, name: zipRel });
        s.filePath = zipRel;
      }
      // projectOnly, or a missing file: leave s.filePath untouched (recipient relinks).
      s.proxyPath = '';                                    // proxies are not shipped
    }
  }

  // Region audio that lives inside the project → rewrite to relative (these dirs ship).
  if (Array.isArray(proj.regions)) {
    for (const r of proj.regions) {
      const sw = relInProject(r.swappedAudioPath);
      if (sw) r.swappedAudioPath = sw;
      const au = relInProject(r.audioFilePath);
      if (au) r.audioFilePath = au;
    }
  }

  const total = files.reduce((n, f) => n + fs.statSync(f.src).size, 0);

  // Written beside the destination and renamed at the end: a failed or killed
  // export leaves an earlier ZIP intact.
  const partPath = `${destPath.replace(/\.zip$/i, '')}.part.zip`;
  const output = fs.createWriteStream(partPath);
  const closed = new Promise((resolve) => output.once('close', resolve));
  const archive = archiver('zip', { zlib: { level: mode === 'full' ? 6 : 9 } });
  try {
    await new Promise((resolve, reject) => {
      output.on('close', resolve);
      output.on('error', reject);
      archive.on('error', reject);
      archive.on('warning', reject); // a file it skipped would be missing from a "good" ZIP
      archive.on('progress', (data) => {
        const done = (data.fs && data.fs.processedBytes) || 0;
        // 100 is left to 'done': the archive is still being written at this point.
        const percent = total > 0 ? Math.min(99, Math.round((done / total) * 100)) : 0;
        send({ running: true, phase: 'archiving', percent });
      });
      archive.pipe(output);

      archive.append(JSON.stringify(proj, null, 4), { name: 'project.json' });
      for (const f of files) archive.file(f.src, { name: f.name });
      archive.finalize();
    });
    fs.renameSync(partPath, destPath);
  } catch (e) {
    archive.abort();
    output.destroy();
    await closed;
    fs.rmSync(partPath, { force: true });
    throw e;
  }

  send({ running: false, phase: 'done', percent: 100, path: destPath });
}

module.exports = { buildProjectZip };
