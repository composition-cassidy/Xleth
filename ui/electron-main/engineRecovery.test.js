import { describe, expect, it } from 'vitest';
import recovery from './engineRecovery.js';

const { isLoadCrash, loadAgeMs, relaunchArgs, reopenDirFromArgv, engineDeathDialog } = recovery;

describe('isLoadCrash', () => {
  it('blames a fault code whatever the timing', () => {
    expect(isLoadCrash({ code: 3221225477, stopping: false, ageMs: 200 })).toBe(true);
    expect(isLoadCrash({ code: 3221226505, stopping: false, ageMs: NaN })).toBe(true);
  });
  it('blames a plugin that exits the process itself', () => {
    expect(isLoadCrash({ code: 0, stopping: false, ageMs: 200 })).toBe(true);
  });
  it('does not blame a load that was stopped from outside while still young', () => {
    expect(isLoadCrash({ code: 1, stopping: false, ageMs: 4000 })).toBe(false);
    expect(isLoadCrash({ code: null, stopping: true, ageMs: 4000 })).toBe(false);
  });
  it('blames a load that had already hung when it was stopped', () => {
    expect(isLoadCrash({ code: 1, stopping: false, ageMs: 45_000 })).toBe(true);
    expect(isLoadCrash({ code: null, stopping: true, ageMs: 45_000 })).toBe(true);
  });
  it('blames a fault signal (Linux), not a kill from outside', () => {
    expect(isLoadCrash({ code: null, signal: 'SIGSEGV', stopping: false, ageMs: 200 })).toBe(true);
    expect(isLoadCrash({ code: null, signal: 'SIGTERM', stopping: false, ageMs: 4000 })).toBe(false);
    expect(isLoadCrash({ code: null, signal: 'SIGKILL', stopping: false, ageMs: 4000 })).toBe(false);
  });
  it('blames when the load time is unknown', () => {
    expect(isLoadCrash({ code: 1, stopping: false, ageMs: NaN })).toBe(true);
  });
});

describe('reopen after an engine death', () => {
  it('reads the load age from the breadcrumb', () => {
    expect(loadAgeMs({ ts: '2026-12-04T10:00:00.000Z' }, Date.parse('2026-12-04T10:00:05.000Z'))).toBe(5000);
    expect(Number.isNaN(loadAgeMs({}, 0))).toBe(true);
  });
  it('round-trips the project folder through argv, spaces included', () => {
    const dir = 'D:\\My Projects\\Remix 1';
    const args = relaunchArgs(['electron.exe', '.', '--xleth-reopen=C:\\old'], dir);
    expect(args).toEqual(['.', `--xleth-reopen=${dir}`]);
    expect(reopenDirFromArgv(['electron.exe', ...args])).toBe(dir);
    expect(reopenDirFromArgv(['electron.exe', '.'])).toBe(null);
  });
  it('names the plugin and only promises quarantine when it is blamed', () => {
    const blamed = engineDeathDialog({ plugin: { plugin: 'Foo', vendor: 'Bar' }, blamed: true, projectName: 'Remix' });
    expect(blamed.message).toContain('Foo by Bar');
    expect(blamed.detail).toContain('quarantined');
    expect(blamed.detail).toContain('"Remix"');
    const notBlamed = engineDeathDialog({ plugin: { plugin: 'Foo' }, blamed: false, projectName: 'Remix' });
    expect(notBlamed.detail).not.toContain('quarantined');
    expect(engineDeathDialog({ plugin: null, blamed: false }).message).toContain('unexpectedly');
  });
});
