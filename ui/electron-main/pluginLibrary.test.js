import { afterEach, beforeEach, describe, expect, it } from 'vitest';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { FRECENCY, applyKeptUse as rendererApplyKeptUse, DAY_MS } from '../src/plugins/frecency.js';

const lib = await import('./pluginLibrary.js');
const { createPluginLibraryStore, engineDataDir, applyKeptUse, HALF_LIFE_DAYS } = lib.default ?? lib;

// Manual timers so debounce is observable.
function manualTimers() {
  let next = 1;
  const timers = new Map();
  return {
    setTimer: (fn, ms) => { const id = next++; timers.set(id, { fn, ms }); return id; },
    clearTimer: (id) => { timers.delete(id); },
    runAll: () => { const t = [...timers.values()]; timers.clear(); t.forEach((x) => x.fn()); },
    count: () => timers.size,
  };
}

let dir;
beforeEach(() => { dir = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth-pluginlib-')); });
afterEach(() => { fs.rmSync(dir, { recursive: true, force: true }); });

const file = () => path.join(dir, 'plugin-library.json');
const read = () => JSON.parse(fs.readFileSync(file(), 'utf8'));

describe('plugin-library.json store', () => {
  it('lives in the engine data dir %APPDATA%\\Xleth, not Electron userData', () => {
    expect(engineDataDir({ APPDATA: 'C:\\Users\\u\\AppData\\Roaming' }))
      .toBe(path.join('C:\\Users\\u\\AppData\\Roaming', 'Xleth'));
  });

  it('starts with the v1 defaults and writes nothing until a change', () => {
    const t = manualTimers();
    const s = createPluginLibraryStore({ dir, ...t });
    expect(s.getLibraryMeta()).toEqual({ version: 1, formatOrder: ['CLAP', 'VST3', 'VST'], families: {} });
    expect(s.flushSync()).toBe(false);
    expect(fs.existsSync(file())).toBe(false);
  });

  it('debounces writes and writes atomically', () => {
    const t = manualTimers();
    const s = createPluginLibraryStore({ dir, now: () => 1234, ...t });
    s.setFavorite('fabfilter::proq4', true);
    s.setHidden('xleth::fedda', true);
    expect(t.count()).toBe(1);               // one pending debounced write
    expect(fs.existsSync(file())).toBe(false);
    t.runAll();
    expect(fs.existsSync(`${file()}.tmp`)).toBe(false);
    const disk = read();
    expect(disk.version).toBe(1);
    expect(disk.families['fabfilter::proq4']).toMatchObject({ favorite: true, favoritedAt: 1234 });
    expect(disk.families['xleth::fedda']).toMatchObject({ hidden: true, favorite: false });
  });

  it('flushSync writes the pending change immediately (app quit)', () => {
    const t = manualTimers();
    const s = createPluginLibraryStore({ dir, ...t });
    s.setCategoryOverride('kilohearts::disperser', 'modulation');
    expect(s.flushSync()).toBe(true);
    expect(read().families['kilohearts::disperser'].categoryOverride).toBe('modulation');
    expect(t.count()).toBe(0);
  });

  it('validates arguments', () => {
    const s = createPluginLibraryStore({ dir, ...manualTimers() });
    expect(() => s.setFavorite('nokey', true)).toThrow(/familyKey/);
    expect(() => s.setPreferredFormat('a::b', 'AU')).toThrow(/format/);
    expect(() => s.setCategoryOverride('a::b', 'Bad Id')).toThrow(/categoryId/);
    expect(s.setPreferredFormat('a::b', 'VST3').preferredFormat).toBe('VST3');
    expect(s.setPreferredFormat('a::b', null).preferredFormat).toBe(null);
    expect(s.setFavorite('a::b', false).favoritedAt).toBe(null);
  });

  it('recordKeptUse: uses, lastUsedAt and the frecency formula', () => {
    const s = createPluginLibraryStore({ dir, ...manualTimers() });
    const t0 = Date.UTC(2026, 10, 1);
    expect(s.recordKeptUse('a::b', t0)).toMatchObject({ uses: 1, lastUsedAt: t0, frecency: { score: 1, updatedAt: t0 } });
    const r = s.recordKeptUse('a::b', t0 + 14 * DAY_MS);
    expect(r.uses).toBe(2);
    expect(r.frecency.score).toBeCloseTo(1.5, 12);
  });

  it('uses the same formula and half-life as the renderer', () => {
    expect(HALF_LIFE_DAYS).toBe(FRECENCY.halfLifeDays);
    const t0 = Date.UTC(2026, 0, 1);
    const cases = [[{ score: 0, updatedAt: 0 }, t0], [{ score: 3, updatedAt: t0 }, t0 + 5 * DAY_MS],
      [{ score: 7.25, updatedAt: t0 }, t0 + 40 * DAY_MS], [{ score: 2, updatedAt: t0 }, t0 - DAY_MS]];
    for (const [f, ts] of cases) expect(applyKeptUse(f, ts)).toEqual(rendererApplyKeptUse(f, ts));
  });

  it('reloads what it wrote and sanitises bad records', () => {
    fs.writeFileSync(file(), JSON.stringify({
      version: 1,
      formatOrder: ['VST3', 'AU'],
      families: {
        'a::b': { favorite: true, favoritedAt: 5, preferredFormat: 'AU', uses: 2.7, frecency: { score: -1 } },
        bogus: { favorite: true },
      },
    }));
    const s = createPluginLibraryStore({ dir, ...manualTimers() });
    const meta = s.getLibraryMeta();
    expect(meta.formatOrder).toEqual(['VST3', 'CLAP', 'VST']);
    expect(Object.keys(meta.families)).toEqual(['a::b']);
    expect(meta.families['a::b']).toMatchObject({ favorite: true, favoritedAt: 5, preferredFormat: null, uses: 2, frecency: { score: 0 } });
  });

  it('moves a corrupt file aside and never overwrites a newer schema', () => {
    fs.writeFileSync(file(), '{nope');
    const logs = [];
    createPluginLibraryStore({ dir, now: () => 99, log: (m) => logs.push(m), ...manualTimers() });
    expect(fs.existsSync(`${file()}.corrupt-99`)).toBe(true);
    expect(logs.join('\n')).toMatch(/\[PluginLib\].*not valid JSON/);

    fs.writeFileSync(file(), JSON.stringify({ version: 2, families: {} }));
    const s = createPluginLibraryStore({ dir, ...manualTimers() });
    s.setFavorite('a::b', true);
    expect(s.flushSync()).toBe(false);
    expect(read().version).toBe(2);
  });
});
