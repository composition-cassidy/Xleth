import { describe, expect, it } from 'vitest';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));

// Electron 41.10.7 opens a frameless window too small when it is created with
// resizable: false (the splash came up 592x376 instead of 640x400, with
// scrollbars). Such a window has to be locked with setResizable(false) instead.
describe('frameless windows', () => {
  it('are locked after creation, not in their options', () => {
    for (const file of ['../main.js', 'welcome.js']) {
      const src = fs.readFileSync(path.join(here, file), 'utf8');
      expect(src, file).not.toMatch(/^\s*resizable:\s*false/m);
      expect(src, file).toMatch(/\.setResizable\(false\)/);
    }
  });
});
