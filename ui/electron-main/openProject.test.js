import { beforeEach, describe, expect, it } from 'vitest';
import openProject from './openProject.js';
import recents from './recentProjectsLogic.js';
import recovery from './engineRecovery.js';

const A = 'C:\\Projects\\Song A';
const B = 'C:\\Projects\\Song B';
let list;
const reply = openProject.onEngineReply;
const names = () => list.map((r) => r.name);

// What main.js does when the engine dies.
function crash() {
  const project = openProject.current();
  return {
    detail: recovery.engineDeathDialog({ plugin: null, blamed: false, project }).detail,
    reopens: recovery.reopenDirFromArgv(['XLETH.exe', ...recovery.relaunchArgs(['XLETH.exe', '--xleth-reopen=C:\\old'], project && project.dir)]),
  };
}

beforeEach(() => {
  list = [];
  openProject.init({ touchRecent: (entry) => { list = recents.withTouched(list, entry); return list; } });
});

describe('the open project', () => {
  it('is recorded when opened from the workspace', () => {
    reply('project_load', [A], true);
    reply('project_load', [B], true);
    expect(names()).toEqual(['Song B', 'Song A']);
    expect(openProject.current()).toEqual({ dir: B, name: 'Song B' });
  });

  it('is recorded when created, and keeps its name when opened again', () => {
    reply('project_create', ['C:\\Projects\\What', 'What?', {}], true);   // the folder cannot hold a "?"
    reply('project_load', [A], true);
    reply('project_load', ['c:\\projects\\what\\'], true);
    expect(names()).toEqual(['What?', 'Song A']);
    expect(openProject.current().name).toBe('What?');
  });

  it('is recorded on the first save of a new project, and on Save As', () => {
    reply('project_load', [A], true);
    reply('project_newBlank', ['world'], { ok: true });
    expect(openProject.current()).toBe(null);
    expect(names()).toEqual(['Song A']);
    reply('project_saveAs', [B, 'Song B'], true);
    expect(openProject.current().dir).toBe(B);
    reply('project_saveAs', ['D:\\Copy', 'Copy'], true);
    expect(names()).toEqual(['Copy', 'Song B', 'Song A']);
  });

  it('does not change when an open, save or New Project fails', () => {
    reply('project_load', [A], true);
    const before = list;
    reply('project_load', [B], false);
    reply('project_saveAs', [B, 'Song B'], false);
    reply('project_create', [B, 'Song B', {}], false);
    reply('project_newBlank', ['world'], { ok: false, error: 'exporting' });
    reply('project_save', [], true);
    expect(list).toBe(before);
    expect(openProject.current().dir).toBe(A);
  });
});

describe('an engine crash', () => {
  it('names and reopens the project opened with File > Open', () => {
    reply('project_load', [A], true);
    reply('project_load', [B], true);
    expect(crash().detail).toContain('reopen "Song B"');
    expect(crash().reopens).toBe(B);
  });

  it('says an unsaved project is lost, and reopens no other project', () => {
    reply('project_load', [A], true);
    reply('project_newBlank', ['world'], { ok: true });
    expect(crash().detail).toContain('never saved');
    expect(crash().detail).not.toContain('Song A');
    expect(crash().reopens).toBe(null);
  });

  it('does not promise a placeholder in an unsaved project', () => {
    const { detail } = recovery.engineDeathDialog({ plugin: { plugin: 'Foo' }, blamed: true, project: null });
    expect(detail).toContain('projects open with a placeholder');
    expect(detail).toContain('never saved');
  });
});
