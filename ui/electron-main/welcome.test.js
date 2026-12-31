import fs from 'fs';
import os from 'os';
import path from 'path';
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import { createProject } from './welcome.js';

let parentDir, deps;
const create = (name) => createProject({ parentDir, name, width: 1280, height: 720, fps: 30, aspectRatio: '16:9' }, deps);

beforeEach(() => {
  parentDir = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth-welcome-'));
  deps = { callWorker: vi.fn(async () => true), askReplaceProject: vi.fn(async () => false) };
});
afterEach(() => { fs.rmSync(parentDir, { recursive: true, force: true }); });

describe('Create project on Welcome', () => {
  it('does not ask for a new folder, or one without a project', async () => {
    fs.mkdirSync(path.join(parentDir, 'Clips'));
    expect(await create('New')).toEqual({ ok: true, dir: path.join(parentDir, 'New'), name: 'New' });
    expect((await create('Clips')).ok).toBe(true);
    expect(deps.askReplaceProject).not.toHaveBeenCalled();
    expect(deps.callWorker).toHaveBeenCalledTimes(2);
  });

  describe('in a folder that holds a project', () => {
    // The folder name drops the "?".
    beforeEach(() => {
      fs.mkdirSync(path.join(parentDir, 'Remix'));
      fs.writeFileSync(path.join(parentDir, 'Remix', 'project.json'), '{}');
    });

    it('asks, and leaves it alone when the user says no', async () => {
      expect(await create('Remix?')).toEqual({ ok: false, cancelled: true });
      expect(deps.askReplaceProject).toHaveBeenCalledWith('Remix');
      expect(deps.callWorker).not.toHaveBeenCalled();
    });

    it('replaces it when the user says yes', async () => {
      deps.askReplaceProject.mockResolvedValue(true);
      expect((await create('Remix?')).ok).toBe(true);
      expect(deps.callWorker).toHaveBeenCalledWith('project_create', [path.join(parentDir, 'Remix'), 'Remix?', expect.any(Object)]);
    });
  });
});
