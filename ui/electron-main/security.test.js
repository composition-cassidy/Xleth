import { describe, expect, it } from 'vitest';
import { createRequire } from 'node:module';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { pathToFileURL } from 'node:url';

const require = createRequire(import.meta.url);
const { isOwnPage, isWebLink, permissionCheck, ffmpegInput, isBundledMedia, networkHosts, confirmNetworkPaths } = require('./security.js');

const appDir = path.resolve('some app');
const own = (url, devOrigin = null) => isOwnPage(url, { appDir, devOrigin });
const fileUrl = (...p) => pathToFileURL(path.join(...p)).href;

describe('window lock', () => {
  it('accepts only pages inside the app folder', () => {
    expect(own(`${fileUrl(appDir, 'dist', 'index.html')}?view=ui-kit`)).toBe(true);
    expect(own(fileUrl(appDir, '..', 'evil.html'))).toBe(false);
    expect(own(fileUrl(`${appDir} evil`, 'index.html'))).toBe(false);
    expect(own(`${fileUrl(appDir)}/..%5C..%5Cevil.html`)).toBe(false);
    expect(own('file://server/share/index.html')).toBe(false);
    for (const u of ['https://example.com/', 'data:text/html,x', 'javascript:1', 'about:blank', '']) expect(own(u)).toBe(false);
  });

  it('accepts the dev server only when one is given', () => {
    const dev = 'http://localhost:5173';
    expect(own(`${dev}/?view=x`, dev)).toBe(true);
    expect(own(`${dev}/`)).toBe(false);
    expect(own('http://localhost:5173.evil.com/', dev)).toBe(false);
  });

  it('lists installed fonts for own pages only, and leaves other permissions alone', () => {
    const at = (permission, url) => permissionCheck(permission, url, { appDir, devOrigin: null });
    expect(at('local-fonts', fileUrl(appDir, 'index.html'))).toBe(true);
    expect(at('local-fonts', 'https://example.com/')).toBe(false);
    expect(at('local-fonts', undefined)).toBe(false);
    expect(at('media', 'https://example.com/')).toBe(true);
  });

  it('sends only web links to the browser', () => {
    expect(isWebLink('https://huggingface.co/x')).toBe(true);
    for (const u of ['file:///C:/x.exe', 'ms-msdt:/id', 'search-ms:q', 'x']) expect(isWebLink(u)).toBe(false);
  });
});

describe('project paths', () => {
  it('limits FFmpeg to files', () => {
    expect(ffmpegInput('http://x/a.mp4')).toEqual(['-protocol_whitelist', 'file', '-i', 'http://x/a.mp4']);
  });

  it('bundles media only', () => {
    for (const f of ['C:\\v\\a.MP4', 'b.wav', 'c.png', 'd.m2ts']) expect(isBundledMedia(f)).toBe(true);
    for (const f of ['C:\\Users\\me\\.ssh\\id_rsa', 'Login Data', 'x.json', 'a.mp4.txt', '']) expect(isBundledMedia(f)).toBe(false);
  });

  it('finds network computers in every spelling Windows accepts', () => {
    const project = {
      sources: [{ filePath: '\\\\Evil.com\\s\\a.mp4' }, { proxyPath: '//b.example/s/a.mp4' }],
      deep: [{ x: ['\\\\?\\UNC\\c-host\\s\\a', 'file://d.host/s/a', '\\\\e@80\\dav\\a', '\\??\\UNC\\f\\s\\a',
        '\\\\?\\GLOBALROOT\\Device\\Mup\\g\\s\\a', '//lan-pc/s/clip'] }],
      nodes: [{ state: '//8AAQID/base64State' }],
      local: ['C:\\v\\a.mp4', '\\\\?\\C:\\v\\a.mp4', 'media/a.mp4', '//', 'AC//DC', '// lead'],
    };
    expect(networkHosts(project).sort()).toEqual(['b.example', 'c-host', 'd.host', 'e@80', 'evil.com', 'f', 'globalroot', 'lan-pc']);
  });

  it('asks once per network computer and stops when declined', async () => {
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth-sec-'));
    let settings = { keep: 1 };
    const store = { loadSettings: () => settings, saveSettings: (s) => { settings = s; } };
    const asked = [];
    const run = (answer) => confirmNetworkPaths(dir, { ...store, ask: async (h) => { asked.push(h); return answer; } });
    try {
      expect(await run(false)).toBe(true); // no project.json: left for the engine to report
      fs.writeFileSync(path.join(dir, 'project.json'), JSON.stringify({ sources: [{ filePath: 'C:\\a.mp4' }] }));
      expect(await run(false)).toBe(true);
      expect(asked).toEqual([]);
      fs.writeFileSync(path.join(dir, 'project.json'), JSON.stringify({ sources: [{ filePath: '\\\\nas\\v\\a.mp4' }] }));
      expect(await run(false)).toBe(false);
      expect(settings).toEqual({ keep: 1 });
      expect(await run(true)).toBe(true);
      expect(await run(false)).toBe(true);
      fs.appendFileSync(path.join(dir, 'project.json'), ' x'); // the engine would load this
      expect(await run(true)).toBe(false);
      expect(asked).toEqual([['nas'], ['nas']]);
      expect(settings).toEqual({ keep: 1, trustedNetworkHosts: ['nas'] });
    } finally {
      fs.rmSync(dir, { recursive: true, force: true });
    }
  });
});
