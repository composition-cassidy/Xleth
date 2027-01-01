import { expect, it } from 'vitest';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

// electron-builder skips an extraResources file it cannot find without failing, so
// a dropped or misspelt entry only shows once the installed app cannot start its
// engine. scripts/bundle-vcredist.cjs checks the built package itself.
const uiDir = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const text = fs.readFileSync(path.join(uiDir, 'electron-builder.json'), 'utf8');

it('packages the native engine with its helpers, and neither Node nor ffmpeg.exe', () => {
  const bridge = JSON.parse(text).extraResources.find((e) => e.to === 'bridge' && e.from.endsWith('Release'));
  expect(bridge.filter).toEqual(['xleth-engine.exe', 'xleth-editor-host.exe', 'xleth-plugin-scanner.exe']);
  expect(text).not.toMatch(/node\.exe|vendor\/node|addon-worker|xleth_native|ffmpeg\.exe|ffmpeg\/bin/);
});
