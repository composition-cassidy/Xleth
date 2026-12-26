import { afterEach, beforeEach, describe, expect, it } from 'vitest';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { execFileSync } from 'node:child_process';

const mod = await import('./projectZip.js');
const { buildProjectZip } = mod.default ?? mod;

let root, project, outside;
const put = (file, data) => {
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, data);
};

// Names in a ZIP's central directory (no unzip dependency needed).
function zipNames(file) {
  const b = fs.readFileSync(file);
  const end = b.lastIndexOf(Buffer.from('PK\x05\x06'));
  const names = [];
  for (let i = 0, at = b.readUInt32LE(end + 16); i < b.readUInt16LE(end + 10); i++) {
    const len = b.readUInt16LE(at + 28);
    names.push(b.toString('utf8', at + 46, at + 46 + len));
    at += 46 + len + b.readUInt16LE(at + 30) + b.readUInt16LE(at + 32);
  }
  return names.sort();
}

const run = (dest, progress = []) => buildProjectZip({
  projectDir: project,
  destPath: dest,
  mode: 'full',
  senderWin: { isDestroyed: () => false, webContents: { send: (_c, p) => progress.push(p) } },
  log: () => {},
});

beforeEach(() => {
  root = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth zip [t] '));
  project = path.join(root, 'project');
  outside = path.join(root, 'clip.mp4');
  put(outside, 'outside');
  put(path.join(project, 'project.json'), JSON.stringify({ sources: [{ filePath: outside }] }));
  put(path.join(project, 'media', 'clip.mp4'), 'inside');
  put(path.join(project, 'exports', 'render.wav'), Buffer.alloc(2e6, 1));
  put(path.join(project, 'exports', 'older.zip'), 'old export');
});

afterEach(() => fs.rmSync(root, { recursive: true, force: true }));

describe('buildProjectZip', () => {
  const expected = ['exports/render.wav', 'media/clip.mp4', 'media/clip_1.mp4', 'project.json'];

  it('saves into the project it is packing without packing any ZIP', async () => {
    const dest = path.join(project, 'exports', 'project.zip');
    const progress = [];
    await run(dest, progress);
    expect(zipNames(dest)).toEqual(expected);

    await run(dest); // exporting again over the first one
    expect(zipNames(dest)).toEqual(expected);
    expect(fs.readdirSync(path.dirname(dest)).sort()).toEqual(['older.zip', 'project.zip', 'render.wav']);

    expect(progress.filter((p) => p.running).every((p) => p.percent <= 99)).toBe(true);
    expect(progress.at(-1)).toMatchObject({ phase: 'done', percent: 100 });
  }, 20000);

  // A junction is a second spelling of the same folder, which a path comparison misses.
  it.runIf(process.platform === 'win32')('is not fooled by another path to the same folder', async () => {
    const alias = path.join(root, 'alias');
    execFileSync('cmd', ['/c', 'mklink', '/J', alias, project], { stdio: 'ignore' });
    const dest = path.join(alias, 'exports', 'project.zip');
    await run(dest);
    expect(zipNames(dest)).toEqual(expected);
    fs.rmdirSync(alias);
  }, 20000);

  it('keeps the previous ZIP and leaves no partial file when an export fails', async () => {
    const dest = path.join(root, 'out.zip');
    put(dest, 'previous good zip');
    const fail = buildProjectZip({
      projectDir: project,
      destPath: dest,
      mode: 'full',
      // A source disappears after the file list was made.
      senderWin: { isDestroyed: () => false, webContents: { send: (_c, p) => {
        if (p.phase === 'archiving') fs.rmSync(path.join(project, 'exports', 'render.wav'), { force: true });
      } } },
      log: () => {},
    });
    await expect(fail).rejects.toThrow('ENOENT');
    expect(fs.readFileSync(dest, 'utf8')).toBe('previous good zip');
    expect(fs.existsSync(path.join(root, 'out.part.zip'))).toBe(false);
  });
});
