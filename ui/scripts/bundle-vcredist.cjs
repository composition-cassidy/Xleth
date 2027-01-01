// electron-builder afterPack hook: ship the Visual C++ runtime app-local, so XLETH runs on a PC
// that never installed the Visual C++ Redistributable.
const { execFileSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');

// Windows looks beside the importing module, not in sibling folders, so each folder needs a copy.
const NEEDED = {
  bridge: ['msvcp140.dll', 'msvcp140_atomic_wait.dll', 'vcruntime140.dll', 'vcruntime140_1.dll'],
  shm_helper: ['msvcp140.dll', 'vcruntime140.dll', 'vcruntime140_1.dll'],
  // Replaces Python's own vcruntime140 copies, which are older than this msvcp140.
  'separation_sidecar/runtime': ['msvcp140.dll', 'msvcp140_1.dll', 'vcruntime140.dll', 'vcruntime140_1.dll'],
};

// The newest installed redist: it must be at least as new as the compiler that built the binaries.
function redistDir() {
  const vswhere = path.join(process.env['ProgramFiles(x86)'], 'Microsoft Visual Studio', 'Installer', 'vswhere.exe');
  const found = execFileSync(vswhere, ['-latest', '-products', '*', '-find',
    'VC\\Redist\\MSVC\\*\\x64\\Microsoft.VC*.CRT\\msvcp140.dll'], { encoding: 'utf8' })
    .split(/\r?\n/).filter(Boolean).sort();
  if (!found.length) throw new Error('Visual C++ redist folder not found in the latest Visual Studio');
  return path.dirname(found.at(-1));
}

module.exports = async function bundleVcRedist(context) {
  // electron-builder skips a missing extraResources file without failing.
  const engine = path.join(context.appOutDir, 'resources', 'bridge', 'xleth-engine.exe');
  if (!fs.existsSync(engine)) throw new Error(`${engine} was not packaged. Run: build.bat bridge`);
  const from = redistDir();
  for (const [folder, dlls] of Object.entries(NEEDED)) {
    // copyFileSync throws on a missing DLL or folder, which fails the build.
    for (const dll of dlls) {
      fs.copyFileSync(path.join(from, dll), path.join(context.appOutDir, 'resources', folder, dll));
    }
  }
  console.log(`  • bundled Visual C++ runtime from ${from}`);
};
