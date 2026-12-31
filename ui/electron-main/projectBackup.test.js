import fs from 'fs';
import os from 'os';
import path from 'path';
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import { offerBackup } from './projectBackup.js';

let dir;
const put = (name, text) => fs.writeFileSync(path.join(dir, name), text);
const read = (name) => fs.readFileSync(path.join(dir, name), 'utf8');
const GOOD = '{"project_name":"now"}';
const OLD = '{"project_name":"before"}';

beforeEach(() => { dir = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth-backup-')); });
afterEach(() => { fs.rmSync(dir, { recursive: true, force: true }); });

describe('offerBackup', () => {
  it('does not ask while project.json is readable, or when there is no usable backup', async () => {
    const ask = vi.fn(async () => true);
    put('project.json', GOOD);
    put('project.json.bak', OLD);
    await offerBackup(dir, ask);
    put('project.json', '{ cut off');
    put('project.json.bak', '');
    await offerBackup(dir, ask);
    fs.rmSync(path.join(dir, 'project.json.bak'));
    await offerBackup(dir, ask);
    expect(ask).not.toHaveBeenCalled();
    expect(read('project.json')).toBe('{ cut off');
  });

  it.each([['cut off', GOOD.slice(0, 9)], ['empty', ''], ['zeros', '\0'.repeat(40)], ['not a project', 'null']])(
    'restores the backup over a damaged file (%s) and keeps the damaged one', async (_what, text) => {
      const ask = vi.fn(async () => true);
      put('project.json', text);
      put('project.json.bak', OLD);
      await offerBackup(dir, ask);
      expect(ask).toHaveBeenCalledWith({ name: path.basename(dir), savedAt: expect.any(Date) });
      expect(read('project.json')).toBe(OLD);
      expect(read('project.json.bak')).toBe(OLD);
      expect(read('project.json.damaged')).toBe(text);
    });

  it('restores a missing project.json', async () => {
    put('project.json.bak', OLD);
    await offerBackup(dir, async () => true);
    expect(read('project.json')).toBe(OLD);
  });

  it('changes nothing when the user says no', async () => {
    put('project.json', '{ cut off');
    put('project.json.bak', OLD);
    await offerBackup(dir, async () => false);
    expect(read('project.json')).toBe('{ cut off');
    expect(fs.existsSync(path.join(dir, 'project.json.damaged'))).toBe(false);
  });
});
