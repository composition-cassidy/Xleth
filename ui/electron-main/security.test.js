import { afterEach, beforeEach, describe, expect, it } from 'vitest';
import fs from 'fs';
import os from 'os';
import path from 'path';
import { pathToFileURL } from 'url';
import security from './security.js';
import media from './media-protocol.js';
import shm from './frame-shm-name.js';

const { isSafeExternalUrl, isOwnPage, isOpenablePath, resolveExportPath } = security;

let dir;
beforeEach(() => { dir = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth-security-')); });
afterEach(() => { fs.rmSync(dir, { recursive: true, force: true }); });

describe('external links', () => {
  it('opens web and mail links', () => {
    for (const u of ['https://example.com/a', 'http://example.com', 'mailto:a@example.com']) expect(isSafeExternalUrl(u)).toBe(true);
  });
  it('refuses everything that is not a web or mail link', () => {
    for (const u of ['file:///etc/passwd', 'javascript:alert(1)', 'smb://host/share', 'ms-msdt:/id', '/usr/bin/true', '', null]) {
      expect(isSafeExternalUrl(u)).toBe(false);
    }
  });
});

describe('page navigation', () => {
  const page = (...p) => pathToFileURL(path.join(dir, ...p)).href;
  it('allows only files of the app and the dev server', () => {
    const opts = { appDir: path.join(dir, 'app'), devServer: 'http://localhost:5173' };
    expect(isOwnPage(page('app', 'dist', 'index.html') + '?view=node-editor', opts)).toBe(true);
    expect(isOwnPage('http://localhost:5173/x', opts)).toBe(true);
    expect(isOwnPage('http://localhost:5174/x', opts)).toBe(false);
    expect(isOwnPage(page('evil.html'), opts)).toBe(false);
    expect(isOwnPage(page('app-evil', 'x.html'), opts)).toBe(false);
    expect(isOwnPage('https://example.com', opts)).toBe(false);
    expect(isOwnPage('data:text/html,x', opts)).toBe(false);
  });
  it('drops the dev server in a packaged build', () => {
    expect(isOwnPage('http://localhost:5173/', { appDir: dir })).toBe(false);
  });
});

describe('open path', () => {
  it('opens folders and media, not programs or missing files', () => {
    const make = (name) => { const p = path.join(dir, name); fs.writeFileSync(p, 'x'); return p; };
    expect(isOpenablePath(dir)).toBe(true);
    expect(isOpenablePath(make('Render.MP4'))).toBe(true);
    for (const n of ['a.exe', 'a.bat', 'a.desktop', 'a.sh', 'noext']) expect(isOpenablePath(make(n))).toBe(false);
    expect(isOpenablePath(path.join(dir, 'missing.mp4'))).toBe(false);
    expect(isOpenablePath('relative.mp4')).toBe(false);
  });
});

describe('export paths', () => {
  let opts;
  beforeEach(() => {
    const privateDir = path.join(dir, 'data');
    fs.mkdirSync(path.join(privateDir, 'themes'), { recursive: true });
    fs.writeFileSync(path.join(privateDir, 'xleth-settings.json'), '{}');
    opts = { ext: '.json', privateDir };
  });
  it('allows other folders, also new ones, and adds the extension', () => {
    expect(resolveExportPath(path.join(dir, 'a.xlethui.json'), opts)).toBe(path.join(dir, 'a.xlethui.json'));
    expect(resolveExportPath(path.join(dir, 'new', 'sub', 'a'), opts)).toBe(path.join(dir, 'new', 'sub', 'a.json'));
    expect(resolveExportPath(path.join(dir, 'data-2', 'a.json'), opts)).toBe(path.join(dir, 'data-2', 'a.json'));
  });
  it("refuses XLETH's own data folder, however it is spelled", () => {
    const d = opts.privateDir;
    const spellings = [path.join(d, 'xleth-settings.json'), path.join(d, 'xleth-settings'), path.join(d, 'new', 'a.json'),
      path.join(d, 'themes', 'a.json'), `${dir}/x/../data/xleth-settings.json`];
    if (process.platform !== 'win32') {
      fs.symlinkSync(d, path.join(dir, 'link'));
      fs.symlinkSync(path.join(d, 'xleth-settings.json'), path.join(dir, 'file.json'));
      spellings.push(path.join(dir, 'link', 'xleth-settings.json'), path.join(dir, 'link', 'new', 'a.json'), path.join(dir, 'file.json'));
    }
    for (const p of spellings) expect(() => resolveExportPath(p, opts), p).toThrow('data folder');
  });
  it('refuses links to files that do not exist', () => {
    if (process.platform === 'win32') return;
    fs.symlinkSync(path.join(opts.privateDir, 'later.json'), path.join(dir, 'dangling.json'));
    fs.symlinkSync(path.join(opts.privateDir, 'later'), path.join(dir, 'dangling-dir'));
    for (const p of ['dangling.json', path.join('dangling-dir', 'a.json')]) {
      expect(() => resolveExportPath(path.join(dir, p), opts), p).toThrow('broken link');
    }
  });
  it('refuses paths that are not absolute', () => {
    for (const p of ['a.json', '', null]) expect(() => resolveExportPath(p, opts)).toThrow('invalid');
  });
});

describe('xleth-media URLs', () => {
  it('serves media files only', () => {
    expect(media.resolveMediaUrl('xleth-media://local/home/me/.ssh/id_rsa')).toBe(null);
    expect(media.resolveMediaUrl('xleth-media://local/etc/passwd')).toBe(null);
    expect(media.resolveMediaUrl('xleth-media://other/a.wav')).toBe(null);
    expect(media.resolveMediaUrl('xleth-media://local/%E0%A4%A.wav')).toBe(null);
    expect(media.resolveMediaUrl('xleth-media://local/a%00.wav')).toBe(null);
  });
  it('keeps the drive letter form', () => {
    expect(media.resolveMediaUrl('xleth-media://e/Shows/a%20b.mp4').filePath.replace(/\\/g, '/')).toBe('E:/Shows/a b.mp4');
  });
  it('round-trips buildAudioUrl', async () => {
    const { buildAudioUrl } = await import('../src/constants/labels.js');
    if (process.platform === 'win32') return;
    const p = '/home/me/Müsik #1/100% kick?.wav';
    expect(media.resolveMediaUrl(buildAudioUrl(p))).toEqual({ filePath: p, contentType: 'audio/wav' });
  });
});

describe('frame buffer names', () => {
  it('is fixed on Windows and unique elsewhere', () => {
    expect(shm.frameShmName('win32')).toBe('XlethFrameBuffer');
    expect(shm.frameShmName('linux', 42)).toMatch(/^xleth-frame-42-[0-9a-f]{16}$/);
    expect(shm.frameShmName('linux', 42)).not.toBe(shm.frameShmName('linux', 42));
  });
  it('sweeps only buffers of dead processes', () => {
    const names = [shm.frameShmName('linux', 1), shm.frameShmName('linux', 2), 'xleth-frame-2-nothex', 'other'];
    for (const n of names) fs.writeFileSync(path.join(dir, n), '');
    expect(shm.sweepStaleFrameShm({ dir, platform: 'linux', alive: (pid) => pid === 1 })).toBe(1);
    expect(fs.readdirSync(dir).sort()).toEqual([names[0], names[2], names[3]].sort());
  });
});
