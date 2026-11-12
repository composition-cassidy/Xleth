# Plugin Hosting Log

Running log of the plugin-hosting phases that follow the P0 audit
([PLUGIN_HOSTING_AUDIT.md](PLUGIN_HOSTING_AUDIT.md)). Newest phase last.

---

## P1 — Scan pipeline hardening

Branch `ui-rebuild/phase-0`, on top of `b6ee84e` (P0 audit). WIP commit `e427c4e`, then the
close-out commit that adds this log. VST3 is still the only registered format: no
`JUCE_PLUGINHOST_*` define changed.

### What changed, in one paragraph

The engine now owns the VST3 search folders (`plugin-settings.json`). It enumerates them
per format with JUCE's `searchPathsForPlugins`, which treats a `.vst3` bundle as one item.
That removes the duplicate UniFlange entry at the source, and on load the cache collapses
any bundle/inner-binary duplicate already on disk. Scans are incremental by `fileTime`, and
crash, timeout and failure results persist in `plugin-scan-failures.json` so known crashers
are skipped. A scan builds a new `KnownPluginList` and swaps it in under a mutex. Cancel
merges the partial results into the old list instead of wiping it. Every on-disk file is
written temp-file + rename.

### Files

**Added**

| file | role |
|---|---|
| `tools/test-plugins/CMakeLists.txt` | `XlethTestCrash.vst3` / `XlethTestHang.vst3` fixtures (test-only, not shipped) |
| `tools/test-plugins/src/XlethTestCrash.cpp` | `GetPluginFactory` writes through a null pointer |
| `tools/test-plugins/src/XlethTestHang.cpp` | `GetPluginFactory` sleeps forever |
| `ui/src/components/mixer/__tests__/VstBrowser.searchPaths.test.jsx` | localStorage → engine migration + scan-without-paths |
| `docs/PLUGIN_HOSTING_LOG.md` | this log |

**Changed**

| file | change |
|---|---|
| `engine/src/audio/PluginRegistry.{h,cpp}` | rewritten: settings, failure list, per-format enumeration, incremental/full scan, atomic list swap, non-destructive cancel, cache dedupe, legacy-id fallback, full JSON escaping, atomic writes |
| `scanner/src/ScannerMain.cpp` | `SCAN:<format>\|<path>`, specific `FAIL:` reasons, append-mode log, hard exit on disconnect, SEH filter + no WER dialog, long worker IPC timeout |
| `engine/src/XlethEngineService.cpp` | new/changed handlers (below); hand dispatch of `audio_scanPlugins` removed |
| `bridge/src/XlethAddon.cpp` | hand-written `audio_scanPlugins` wrapper + export removed |
| `ui/rpc-manifest.js` | 5 entries (1 migrated, 4 new) |
| `bridge/src/XlethRpcExports.inc`, `engine/src/XlethRpcDispatch.inc` | regenerated (`scripts/generate-rpc-registries.js`) |
| `ui/preload.js` | hand-written `scanPlugins(paths)` wrapper removed (manifest provides it) |
| `ui/electron-main/vst3.js` | hand-written `xleth:audio:scanPlugins` handler removed |
| `ui/src/components/mixer/VstBrowser.jsx` | folders read/written through the engine; one-time localStorage migration; scan sends `{ mode: 'incremental' }` |
| `ui/src/stores/vstStore.js` | empty `catch {}` → `console.error('[PluginLib] …', err)` |
| `CMakeLists.txt` | `option(XLETH_BUILD_TEST_PLUGINS … OFF)` → `add_subdirectory(tools/test-plugins)` |

### RPCs

All are manifest pass-throughs (`returns: 'value'`), in the `audio.*` namespace of
`window.xleth`.

| method | args | returns |
|---|---|---|
| `audio_scanPlugins` *(changed; moved from hand dispatch into the manifest)* | `{ mode?: 'incremental' \| 'full', retryFailed?: boolean }` (default `incremental`, `retryFailed` false). **No paths.** | `{ ok: true }` or `{ ok: false, error: 'scan-in-progress' \| 'scanner-missing' \| 'bad-mode' }` |
| `audio_cancelPluginScan` *(new)* | — | `{ ok: true, wasScanning: boolean }` |
| `audio_getScanProgress` *(extended)* | — | `{ scanning, done, scanned /* = done, legacy */, total, current /* path */, skippedUnchanged, skippedFailed, failedNew, failedCount /* persisted list size */, cancelled /* last scan */, mode /* 'incremental'\|'full'\|'' */ }` |
| `audio_getPluginSearchPaths` *(new)* | — | `{ [format]: { defaults: string[], user: string[], useDefaults: boolean } }`, one key per registered format (`"VST3"` today) |
| `audio_setPluginSearchPaths` *(new)* | `(format: string, user: string[], useDefaults: boolean = true)` | `{ ok: true }` or `{ ok: false, error: 'scan-in-progress' \| 'unknown-format' \| 'bad-args' \| 'write-failed' }` |
| `audio_getFailedPlugins` *(changed source)* | — | JSON **string** (unchanged transport) of the persisted list: `[{ filePath /* legacy, = path */, path, format, reason, fileTime, firstSeen, lastAttempt, attempts }]` |
| `audio_retryFailedPlugins` *(new)* | `(paths: string[] \| 'all')` | `{ ok: true, removed: number }` or `{ ok: false, removed, error: 'scan-in-progress' \| 'scanner-missing' \| 'nothing-to-retry' \| 'bad-args' }`. It removes those entries, then runs an incremental scan limited to those paths with the failure skip off. |
| `audio_getScannedPlugins` *(unchanged shape)* | — | JSON string `[{ id, name, vendor, category, format, filePath, numInputs, numOutputs, hasEditor }]`, now fully escaped |

Scanner protocol: coordinator → `SCAN:<formatName>|<path>`; worker → `OK:<one
PluginDescription XML per line>` or `FAIL:<reason>`, where the reason is `unknown-format`,
`no-types-found`, `exception` or `bad-request`. The coordinator records `crash` (connection
lost) and `timeout` (no reply within 10 s) itself.

### On-disk files (`%APPDATA%\Xleth\`)

All are written to `<name>.tmp`, then `std::filesystem::rename`, which is MSVC's
`MoveFileExW(MOVEFILE_REPLACE_EXISTING)`.

- **`plugin-settings.json`**, schema 1. Created on the first `audio_setPluginSearchPaths`.
  Until then every format uses `{ user: [], useDefaults: true }`. Unregistered format keys
  read from disk are kept on write.
  ```json
  { "version": 1, "searchPaths": { "VST3": { "user": ["D:\\Plugins\\VST3"], "useDefaults": true } } }
  ```
  VST3 defaults come from `VST3PluginFormat::getDefaultLocationsToSearch()`:
  `%LOCALAPPDATA%\Programs\Common\VST3` and `C:\Program Files\Common Files\VST3`.
- **`plugin-scan-failures.json`**, schema 1.
  ```json
  { "version": 1, "entries": [ { "format": "VST3", "path": "C:\\…\\XlethTestCrash.vst3",
      "reason": "crash", "fileTime": 1794450115301, "firstSeen": "2026-11-12T12:34:06.135+10:00",
      "lastAttempt": "2026-11-12T12:34:06.135+10:00", "attempts": 1 } ] }
  ```
  `reason` is one of `crash`, `timeout`, `no-types-found`, `exception`, `unknown-format`.
  `fileTime` is ms since epoch. For a bundle it is the max mtime of the bundle directory and
  every file in `Contents\*-win\`.
- **`plugin-cache.xml`**: JUCE `KnownPluginList` XML, same format as before. Each entry's
  `fileTime` attribute is now the item's `fileTime` above, which is what incremental
  change detection compares against.
- `scanner-log.txt` sits next to the scanner exe and is opened in append mode. The engine
  rotates it to `scanner-log.prev.txt` once per scan, just before the first scanner launch,
  so a scan that loads nothing leaves it untouched.

### Scan rules as implemented

- **Enumeration.** For each registered format: defaults (if `useDefaults`) plus the user
  folders, then `searchPathsForPlugins(paths, recursive=true, allowAsync=false)`. These calls
  are DLL-free on the engine side.
- **Skip rules.**
  - An item in the failure list whose `fileTime` is unchanged is skipped in both modes,
    unless `retryFailed` is set.
  - In incremental mode, an item whose cached entries all match its `fileTime` keeps them
    without being loaded. "Owned" means `fileOrIdentifier` is the item path or lies inside it.
  - Everything else is scanned.
- **Lazy launch.** The scanner process is spawned only when the first item actually needs
  loading.
- **Merge.** The new list starts from the previous one.
  - Entries owned by an attempted item are replaced by its fresh results, or dropped if it
    failed.
  - Nothing else is touched unless the scan completed unrestricted. In that case, entries
    owned by no enumerated item are dropped and logged: the file no longer exists, or it is
    outside the search paths.
  - The list is swapped under `listMutex_`, then saved. `scanning` goes false last.
- **Readers.** `findPluginByIdentifier`, `getPluginListAsJSON` and `saveScanResults` copy the
  `shared_ptr` snapshot under the same mutex. Their only callers are message-thread RPCs and
  `AudioGraph::addNode` / `createEffect` / `fromJSON` (message thread). The audio thread
  never touches the registry.
- **Lookup fallback.** If the exact `createIdentifierString()` doesn't match, the legacy
  `<format>-<name>-<hex pathhash>-<hex uid>` form is parsed and matched on format plus
  `uniqueId` **or** `deprecatedUid`, with the name as tie-break. Logged as `[PluginReg] legacy id …`.

### Smoke results

These were run against the freshly built `bridge/build/Release/xleth_native.node` from a
standalone Node harness, one process per "app start", with `XLETH_STRICT_IPC=1`, against the
real `%APPDATA%\Xleth`. The user's data was restored afterwards.

1. **PASS. Clean full scan of the default folders → UniFlange once.**
   `VST3: 1 folder(s) searched, 221 item(s) found` … `complete: 218 scanned ok, 3 failed …
   list 22 -> 220 … in 179.8s`. UniFlange appears once:
   `VST3-UniFlange-e566882c-ad82305`, `…\XLETH\UniFlange.vst3` (bundle path).
   The 3 real failures were Guitar Rig 6 (`exception`: JUCE "Cannot resolve plugin FX"),
   ZENOLOGY (`timeout`) and Addictive Drums 2 (`timeout`).
2. **PASS. Restart with the old duplicated cache → one entry plus a collapse line.**
   `[PluginReg] collapsed duplicate VST3 "UniFlange": kept …\UniFlange.vst3\Contents\x86_64-win\UniFlange.vst3 (2/2 io), dropped …\UniFlange.vst3 (0/0 io)`,
   `loaded 22 plugin(s) … (1 duplicate(s) collapsed)`. On disk: 23 → 22 entries.
   *Caveat:* see deviation 9 on how the 2-entry file was rebuilt.
3. **PASS. Incremental right after → nothing loaded.**
   `incremental scan: 221 item(s), 0 to scan, 218 unchanged, 3 known failure(s) skipped`,
   `in 0.0s`. `scanner-log.txt` was byte-identical before and after (md5
   `5bca908b59b528c9745a95a4e6140b5b`, same mtime). No new `[PluginScanner] [pid N] Process
   started` line, so the scanner was never spawned. `skippedUnchanged` (218) equals the
   number of files that have cache entries. The other 3 are counted in `skippedFailed`.
4. **PASS. Crash and hang fixtures.**
   - The fixtures were built standalone (`cmake -S tools/test-plugins`) and their folder was
     added as a VST3 user path.
   - First scan: `FAILED …XlethTestCrash.vst3: crash`, `FAILED …XlethTestHang.vst3:
     timeout`. Both landed in `plugin-scan-failures.json` with those reasons, and the engine
     stayed responsive.
   - Scanner log for the crash fixture: `FATAL: unhandled exception 0xC0000005 while
     scanning "…XlethTestCrash.vst3"`. For the hang fixture: `Coordinator disconnected —
     exiting`. No scanner process was left behind.
   - Incremental rescan: `0 to scan, 218 unchanged, 5 known failure(s) skipped`, and the
     scanner log was unchanged (never spawned).
   - `audio_retryFailedPlugins([crash path])` → `{ok:true, removed:1}`, `incremental scan
     (restricted): 1 item(s), 1 to scan`, attempted again → `crash`.
   - Timing after the IPC-timeout change: crash detected in 2.0 s (4.1 s total), hang in
     10.0 s (10.1 s total). Before the change: 16.1 s and 18.1 s.
5. **PASS. Cancel a full scan halfway → the cache keeps everything.**
   Cancelled at `110/221`: `CANCELLED: 108 scanned ok … list 220 -> 220 (kept 111, replaced
   109 …)`. Cache entries before 220, after 220, lost 0.
6. **PASS. `audio_setPluginSearchPaths` during a scan.**
   It returned `{"error":"scan-in-progress","ok":false}`, and so did a second
   `audio_scanPlugins`. The paths were unchanged afterwards.
7. **PASS (engine). FX-chain preset with the pre-P1 UniFlange id.**
   - The preset id `VST3-UniFlange-753847fd-ad82305` (the inner-binary path) is not in the
     list. Only `…-e566882c-…` is.
   - Applying the FX Chain Library `effects` array through
     `audio_applyMasterEffectChainPreset` gives `[PluginReg] legacy id
     "VST3-UniFlange-753847fd-ad82305" resolved by format+uid to
     "VST3-UniFlange-e566882c-ad82305"`, `{"added":1,…,"skipped":[]}`, and the chain node
     has `missing:false, crashed:false`.
   - A project whose stored `pluginDescription` points at the dropped inner-binary path
     (with the legacy `pluginId`) loads through `project_load` with `missing:false` and
     `getMissingPlugins` → `[]`. `fromJSON` still instantiates from the stored description.

Also run:

- `bridge/test_rpc_manifest.js`: **354/354**.
- `generate-rpc-registries.js --check`: clean.
- Related vitest (`rpcManifest`, `components/mixer`, `fx-chains`): **601/601**.
- New `VstBrowser.searchPaths.test.jsx`: **4/4**.
- Full vitest: **5367 passed, 2 skipped, 0 failed** (336 files).
- `cmake --build bridge/build` (addon + scanner) and `cmake --build build` (root: engine,
  scanner, editor host, all engine test exes): both exit 0.

### Deviations from the P1 prompt

1. **`build.bat` was not run.** Its dispatch does `taskkill /F /IM electron.exe`, and the
   user's dev app was running. The same compiles ran directly instead: `cmake --build
   bridge/build --config Release` (what `build.bat bridge` compiles) and `cmake --build build
   --config Release` (`build.bat engine`). The locked `xleth_native.node` was renamed aside
   (`xleth_native.node.inuse-*`) so the link could proceed.
2. **`audio_scanPlugins` moved into the RPC manifest.** It used to be hand-dispatched because
   `vst3.js` reshaped the path list. With an options object there is nothing to reshape, and
   the old reshape (`paths.length ? [paths] : []`) would have silently dropped the object.
3. **New RPC `audio_cancelPluginScan`.** No cancel RPC existed (`cancelScan()` was
   unreachable from the UI), and smoke test 5 needs one.
4. **Migration trigger.** `audio_getPluginSearchPaths` returns the pure `{[format]: …}` map,
   so the renderer cannot tell whether `plugin-settings.json` exists. The rule is: if the
   legacy key is present, union-merge it into `VST3.user` and delete the key only on
   `{ok:true}`. This is idempotent. Against an old engine the write fails and the key is
   kept.
5. **Lookup fallback matches `uniqueId` or `deprecatedUid`.** JUCE embeds `uniqueId` in the
   id when it is non-zero. UniFlange's id ends in `ad82305` (its `uniqueId`); its
   `deprecatedUid` is `961d138`. Matching only the deprecated uid would never resolve it.
6. **Stale pruning also covers entries outside the search paths**, not only files that no
   longer exist. This applies only on a completed, unrestricted scan. It replaces the old
   "clear everything" behaviour, so removing a folder still removes its plugins. Cancelled
   and retry scans never prune.
7. **IPC timeouts were tuned (not asked).** Coordinator: `launchWorkerProcess(…, 2000)`.
   Scanner: `initialiseFromCommandLine(…, 120000)`. The JUCE default of 8 s cost 8 s to
   detect a dead scanner plus 8 s to tear the pipe down: 16 s per crasher, measured. The
   long worker-side timeout stops a slow (not hung) plugin from making the scanner give up
   on itself, because its ping countdown only resets on the IPC thread that sits inside the
   plugin. A full re-scan of all 223 items gave the same 218 OK and the same failures, so no
   slow load was misread as a crash.
8. **The scanner exits hard** (`TerminateProcess`) on disconnect and on an unhandled SEH
   fault, after logging it. It also sets `SEM_NOGPFAULTERRORBOX`. A normal return would join
   a thread stuck in the plugin, and a WER dialog would turn a crash into a timeout.
9. **Smoke 2's original file.** The on-disk 23-entry `plugin-cache.xml` (2026-06-12) was
   rewritten at 12:22 by another process that loaded the new addon the moment it linked. The
   user's app worker was not it: it was still the 11:58 process running the old engine. That
   happened before the backup copy was taken. The 2-entry version was rebuilt from the
   collapsed file plus the exact audit §8 values for entry B (bundle path, 0/0 I/O,
   `fileTime 19d004aee9b`, same `uniqueId`/`uid`). Restored afterwards as
   `%APPDATA%\Xleth\plugin-cache.xml` (and `plugin-cache.pre-p1-backup.xml`).
10. **Retry semantics.** `audio_retryFailedPlugins` removes the entry before rescanning, as
    specified, so a file that fails again starts a fresh entry (`attempts: 1`, new
    `firstSeen`). `attempts` grows only for failures that recur without a retry.
11. **Additive fields.** In `getScanProgress`: `scanned` (= `done`, for `ScanProgressBar`),
    `skippedFailed`, `cancelled`, `mode`. In `getFailedPlugins`: the legacy `filePath`,
    which `VstBrowser` renders.
12. **A file that fails a rescan loses its cached entries.** It was re-scanned, so it is not
    "unchanged". A plugin that now crashes on load should not stay insertable.

### Found, not fixed

- **The FX Chain Library flags legacy-id presets as "not installed".**
  `FxChainMenuLayer.jsx:83` → `findUnavailablePluginIds` does an exact-id `Set` check, so a
  preset holding a pre-P1 id shows ▲ even though loading it works (the engine resolves it,
  smoke 7). P3 (migration map) or P4 (browser) should resolve ids through the engine.
- **Fast-path descriptions report 0/0 I/O.** A bundle with `moduleinfo.json` is described
  without loading the DLL, so any fresh scan stores UniFlange as `0/0`. The dedupe keeps the
  2/2 inner entry only until the next scan replaces it. The P3 library should not rely on
  these counts, or the scanner could force the slow path.
- **The 10 s per-file timeout is too short for some real instruments.** ZENOLOGY and
  Addictive Drums 2 time out on every scan. They may just be slow, or they may show a
  dialog. Consider a longer or configurable timeout, or a single retry with a longer
  timeout.
- **Instruments are listed as effects** (audit §6). The default-folder scan here has 220
  entries, VSTis included.
- **`useDefaults: true` widens the scan.** It is the spec's default, so the user's next scan
  covers the whole `C:\Program Files\Common Files\VST3` (221 items here) instead of only the
  subfolders they had added (22 plugins). The UI to turn defaults off is P5.
- **A running app on old binaries.** With a renderer hot-reloaded against an older
  main/engine, `VstBrowser` shows no folders and Scan does nothing until the app restarts on
  the new addon. Migration fails safe in that state: the legacy key is kept.
- **Bridge/contract tests share the real `%APPDATA%\Xleth`.** Any process that loads the
  addon runs `loadScanResults` on the real cache, and since P1 can rewrite it (collapse).
  `PluginRegistry(const juce::File& dataDir)` exists for tests, but `MixEngine` always uses
  the default.
- **A plugin that opens a modal dialog during a scan** blocks until the 10 s timeout. There
  is no headless guard.
- **Pre-existing warnings seen while building:** `XlethDelayEffect.h(463)` C4390 (empty
  controlled statement) and `MixEngine.cpp(4629)` C4858 (discarded return value).

### Not done (out of scope by instruction)

- No VST2 or CLAP, and no `JUCE_PLUGINHOST_*` change.
- No plugin menu or `VstBrowser` redesign. The only UI work is the migration and moving its
  folder list onto the engine.
- Project plugin storage and `fromJSON` are unchanged.
- No changes to the editor host, `MixEngine::addEffect` locking or undo.
- Scanning never moved in-process, and JUCE's dead-man's-pedal is not used.
- Nothing was pushed.

---

## P2 — Host safety & editor host

Branch `ui-rebuild/phase-0`, on top of `87d06c1` (P1 close-out). Code commit `52998b3`, then
the commit that adds this section. VST3 is still the only
registered format: no `JUCE_PLUGINHOST_*` define changed, and nothing in the engine process
loads a DLL to inspect it.

### What changed, in one paragraph

Before the scanner is ever spawned, the engine now parses each plugin binary's PE headers
(machine type and export names, read as bytes) and records a binary it could never load as a
"can't load" failure. Every third-party load in the engine — insert, project load, resolve —
is wrapped in a breadcrumb file that names the plugin and the phase. It is written before the
plugin code runs and deleted when the load finishes or fails cleanly. If the engine dies
mid-load, Electron names the plugin in the error the UI gets. The next engine start turns the
breadcrumb into a quarantine entry and a one-time notice. A quarantined plugin is never
instantiated by a project load: it becomes the usual missing-plugin placeholder (state kept)
with reason `quarantined` until it is unquarantined. The editor host now receives the exact
`PluginDescription` plus the engine's sample rate and block size (INIT protocol v2), so it
opens the right class instead of `descriptions[0]` at 48000/480. A stale exe is reported as
`protocol-mismatch` instead of opening the wrong plugin or hanging.

### Files

**Added**

| file | role |
|---|---|
| `engine/src/audio/PluginBinaryInspector.{h,cpp}` | PE preflight: machine, export names, VST3 bundle resolution, per-format required-export table. Pure std, no JUCE. Built as the `XlethPluginInspect` static lib. |
| `engine/src/audio/PluginLoadBreadcrumb.{h,cpp}` | RAII breadcrumb scope (`begin` / `setPhase` / `finish`), startup `takeOrphan`, pid liveness |
| `engine/test/test_plugin_binary_inspector.cpp` | ctest: System32 x64 DLL, SysWOW64 x86 DLL, text renamed `.dll`, 512-byte truncation, prefix sweep, VST3 bundles, missing path |
| `tools/test-plugins/src/XlethTestNoEntry.cpp` | x64 bundle whose DLL exports `XlethTestNotTheFactory` only |
| `tools/test-plugins/src/XlethTestCrashOnCreate.cpp` | SDK-free `IPluginFactory`; `createInstance` writes through null (`XLETH_TEST_CRASH_HARD=1` → `__fastfail`) |
| `tools/test-plugins/src/XlethTestCrashOnCreate.moduleinfo.json` | copied into the bundle's `Contents\Resources\`, so the scan takes JUCE's fast path and never calls `createInstance` |
| `ui/src/components/__tests__/pluginQuarantine.test.jsx` | notice fires once; quarantined dialog row → `unquarantinePlugin` |

**Changed**

| file | change |
|---|---|
| `engine/CMakeLists.txt` | `XlethPluginInspect` lib (linked PUBLIC into `XlethEngineCore`), `PluginLoadBreadcrumb.cpp`, `test_plugin_binary_inspector` + `add_test` |
| `engine/src/audio/PluginRegistry.{h,cpp}` | preflight in the scan loop; quarantine list (load/save/query/unquarantine); startup breadcrumb recovery; `takeLastLoadCrash`; `getDataDir` |
| `engine/src/audio/AudioGraph.{h,cpp}` | breadcrumb at `addNode`/`createEffect` (insert), `fromJSON` (projectLoad) and `tryResolvePlugin` (resolveMissing); quarantine → placeholder; `tryResolvePlugin` refuses quarantined; `missingReason` + quarantine key on missing nodes; `getPluginDescription` |
| `engine/src/audio/EffectChainManager.{h,cpp}` | `getPluginDescription` pass-through |
| `engine/src/audio/EditorProcessCoordinator.{h,cpp}` | INIT v2 (`buildInitMessage`), `VERS` ack, version guard, `isProtocolMismatch` |
| `engine/src/audio/MixEngine.{h,cpp}` | `openPluginEditor` sends the description + current rate/block, records `getLastEditorOpenError()`, reaps a failed coordinator off-thread; `getMissingPluginsJSON` keeps the graph's `pluginVendor` |
| `editor-host/src/EditorHostMain.cpp` | parses INIT v2, replies `VERS` or `ERR_ protocol-mismatch`, instantiates exactly the given description at the given rate/block (the argv test fallback keeps `findAllTypesForFile`) |
| `engine/src/XlethEngineService.cpp` | `Audio_GetLastLoadCrash`, `Audio_UnquarantinePlugin`; additive `error` on `audio_openPluginEditor` |
| `ui/rpc-manifest.js` | 2 entries |
| `bridge/src/XlethRpcExports.inc`, `engine/src/XlethRpcDispatch.inc` | regenerated (`scripts/generate-rpc-registries.js`) |
| `ui/electron-main/worker.js` | `worker.on('exit')` reads the breadcrumb (pid-checked) and names the plugin; `getLastExitPlugin()` |
| `ui/src/XlethRoot.jsx` | one startup toast for `audio.getLastLoadCrash()` through the existing `ToastProvider` |
| `ui/src/components/MissingPluginsDialog.jsx` | quarantined row says so; its Retry calls `audio.unquarantinePlugin` |
| `ui/src/components/devices/EffectDevice.jsx` | status line for a quarantined placeholder |
| `tools/test-plugins/CMakeLists.txt` | the two fixtures + moduleinfo copy |

### RPCs

Both new methods are manifest pass-throughs (`returns: 'value'`) in `window.xleth.audio.*`.

| method | args | returns |
|---|---|---|
| `audio_getLastLoadCrash` *(new)* | — | `null`, or the breadcrumb of the load that killed the previous engine: `{ version: 1, pid, format, name, vendor, fileOrIdentifier, uniqueId, deprecatedUid, phase, context, ts, quarantined: true }`. **Consuming it clears it**, so the second call returns `null`. |
| `audio_unquarantinePlugin` *(new)* | `(format: string, uniqueId: string \| number, deprecatedUid: string \| number)`. Uids are the lower-case hex strings reported by `getMissingPlugins` / `getLastLoadCrash`; a number is converted to hex. | `{ ok: true, removed: boolean, resolved: number, failed: number }` or `{ ok: false, error: 'bad-args' }`. It removes the entry, then retries every placeholder of that plugin through `MixEngine::tryResolvePlugin` (breadcrumb context `resolveMissing`, so a repeat crash re-quarantines it). |
| `audio_openPluginEditor` *(additive)* | unchanged | `{ hasEditor }`, plus on failure `error: 'protocol-mismatch' \| 'editor-host-missing' \| 'editor-host-error' \| 'timeout' \| 'no-description'` |
| `audio_getMissingPlugins`, `audio_getEffectChain`, `audio_getMasterEffectChain` *(additive)* | unchanged | A missing node also carries `missingReason: 'quarantined' \| 'missing'`. A missing VST node also carries `pluginFormat`, `pluginVendor`, `uniqueId` and `deprecatedUid` (hex). `missingReason` is computed live from the quarantine list, so it flips to `missing` the moment the plugin is unquarantined. |

### Quarantine storage: a separate `plugin-quarantine.json`

It is **not** a new reason in `plugin-scan-failures.json`. That list is keyed by path and
driven by scans: prune-on-complete, `fileTime` skips, and `audio_retryFailedPlugins` removing
entries. A load crash is keyed by **format + uniqueId + deprecatedUid**, so a moved or
reinstalled plugin stays quarantined. Mixing the two would let a scan silently un-quarantine
it. All three files below live in `%APPDATA%\Xleth\` and are written temp-file + rename.

- **`plugin-load-inflight.json`** (the breadcrumb):
  `{ version: 1, pid, format, name, vendor, fileOrIdentifier, uniqueId, deprecatedUid, phase: "instantiate"|"prepare"|"setState", context: "insert"|"projectLoad"|"resolveMissing", ts }`.
- **`plugin-quarantine.json`**, schema 1:
  ```json
  { "version": 1, "entries": [ { "format": "VST3", "uniqueId": "e783521a", "deprecatedUid": "5923c135",
      "name": "XlethTestCrashOnCreate", "vendor": "Xleth Test", "fileOrIdentifier": "…\\XlethTestCrashOnCreate.vst3",
      "phase": "instantiate", "context": "insert", "crashedAt": "2026-11-12T13:18:24.951+10:00", "crashes": 1 } ] }
  ```
  A second crash of the same key increments `crashes` instead of adding a row.
- **`plugin-load-crash.json`**: the recovered breadcrumb plus `quarantined: true`. It is kept
  until `audio_getLastLoadCrash` consumes it, so the notice survives an engine start that
  never reached the UI.

### Breadcrumb rules as implemented

- **Where.** One RAII type, `PluginLoadBreadcrumb`, at three choke points:
  - `AudioGraph::addNode` → `createEffect` (context `insert`). `createEffect` opens it before
    `createPluginInstance`. If no scope is passed, it uses a local one.
  - `AudioGraph::fromJSON` (`projectLoad`).
  - `AudioGraph::tryResolvePlugin` (`resolveMissing`).
- **Phases.** `instantiate` covers `createPluginInstance` and the `GuardedPluginWrapper`
  constructor, which negotiates buses. It changes to `prepare` before `addProcessorToGraph`:
  the APG rebuilds synchronously on the message thread, so the plugin's `prepareToPlay` runs
  there. It changes to `setState` before `setStateInformation`.
- **Clearing.** The scope's destructor deletes the file. This covers success, clean failure,
  a `nullptr` instance, and an SEH-caught fault.
- **Thread.** Always the JUCE message thread (the worker's Node main thread). Never the
  audio thread.
- **Write cost.** One small temp-file write and rename per phase. No `FlushFileBuffers`: a
  process crash does not lose data already handed to the OS.
- **Startup.** `PluginRegistry::initialise` runs `recoverLoadCrash()`. If the file exists and
  its pid is not a live process, it is moved into the quarantine and `plugin-load-crash.json`.
  If the pid is live (another engine is mid-load), the file is left alone.
- **Blind vs explicit loads.**
  - **Blind loads are refused for a quarantined plugin:** `fromJSON` (projects, FX-chain
    loads) and `tryResolvePlugin` (`audio_retryMissingPlugin`).
  - **An explicit insert is allowed** and logged
    (`[PluginHost] inserting quarantined plugin … on explicit request`). See deviation 3.

### Preflight rules as implemented

- **When it runs.** In `PluginRegistry::runScan`, for every item in the work list, before the
  lazy scanner launch and before `SCAN:`. Items skipped as unchanged or as known failures are
  not re-inspected.
- **Non-`Ok` result.** The item is recorded in `plugin-scan-failures.json` (`attempts`,
  `fileTime`, as in P1) and counted as attempted, so stale cache entries for it are dropped.
  The scanner is never spawned for it.
- **Reasons**, distinct from the scanner's `crash` / `timeout` / `no-types-found` /
  `exception` / `unknown-format`:

  | status | reason | meaning |
  |---|---|---|
  | `WrongArch32` | `not-64bit` | `IMAGE_FILE_MACHINE_I386`, or a bundle with only `Contents\x86-win\` |
  | `WrongArchArm64` | `arm64` | `IMAGE_FILE_MACHINE_ARM64`, or a bundle with only `arm64*-win` |
  | `NoEntryPoint` | `no-entry-point` | none of the format's required exports (VST3 `GetPluginFactory`; VST `VSTPluginMain`/`main`; CLAP `clap_entry`) |
  | `NotPE` | `not-a-binary` | no MZ/PE, an unknown machine, any out-of-bounds header/section/export offset (truncation), or a bundle with no Windows binary |
  | `Unreadable` | `unreadable` | missing or cannot be opened |

- **Parser.** Reads only the DOS header, COFF header, optional header data directories,
  section table, export directory and name strings, each with a bounds check against the file
  size. It caps sections at 96, names at 65 536, and name length at 1 KiB. The RVA → file
  offset map goes through the section table; a zero-filled tail counts as not on disk.
- **Logging.** `[PluginPreflight] VST3 <path>: <reason> (machine=…, N export(s), binary …) - not sent to the scanner`.
  The completion line now reads `N failed (M by preflight)`.

### INIT protocol v2

Coordinator → editor host. One `key=value` per line; `desc` is **last**, and its value runs to
the end of the message:

```
INIT
protocolVersion=2
sampleRate=<double, e.g. 48000.000>
blockSize=<int>
parentHwnd=<uppercase hex HWND, or empty>
state=<base64 plugin state, or empty>
desc=<PluginDescription::createXml(), TextFormat().singleLine().withoutHeader()>
```

- **New host reply.** `VERS\n2` as soon as it accepts a valid INIT. If `protocolVersion` is
  missing or different, it replies `ERR_\nprotocol-mismatch` and quits. A malformed v2 INIT
  gets `ERR_\nbad-init: description|rate/block`.
- **Engine.** An `ERR_` that arrives **before** `VERS`, or `ERR_ protocol-mismatch`, sets
  `isProtocolMismatch()`. The engine then logs
  `[EditorHost] stale editor-host exe — rebuild (bridge-clean)`. A pre-v2 exe reads
  `protocolVersion=2` as a plugin path and fails fast with `ERR_ no plugins found in: …`, so
  this catches a stale exe next to a fresh `.node`.
- **Instantiation.** The host calls `createPluginInstance(desc, sampleRate, blockSize, error)`
  with exactly that description. It never calls `findAllTypesForFile` on this path; only the
  manual `xleth-editor-host.exe <path>` fallback still does.
- **Unchanged.** PARM, STAT, STRM, STOP, CLOS, REDY and CLSD.

### Electron side

- **`worker.on('exit')`.** It reads `plugin-load-inflight.json` and checks that `crumb.pid`
  equals the worker's pid. If so, `addonError` and every pending rejection become
  `XLETH's engine stopped while loading <name> by <vendor> (<phase>, exit code N)`. The Error
  objects also carry `{ plugin, vendor, phase }`. `getLastExitPlugin()` returns the same
  triple. There is no respawn.
- **Startup notice.** `XlethRootInner` calls `reportLastPluginLoadCrash` on mount, which shows
  an `error`-level toast through the existing `ToastProvider`/`showToast`. The engine read and
  the toast sit inside one module-level promise, so a StrictMode double mount neither loses
  the consumed record nor shows it twice.

### Smoke results

**How they were run.** A standalone Node harness drives the **real**
`ui/electron-main/worker.js`, which forks the real `ui/addon-worker.js` and the freshly built
`bridge/build/Release/xleth_native.node`. Only `require('electron')` is stubbed. One worker
process stands for one "app start". `XLETH_STRICT_IPC=1`, against the real `%APPDATA%\Xleth`;
`%APPDATA%\Xleth` was backed up first and restored afterwards (cache byte-identical).
Fixtures were built standalone (`cmake -S tools/test-plugins`) and copied into two scratch
folders: A = NoEntry plus two extra preflight inputs, B = CrashOnCreate. Search paths were
`[…\VST3\XLETH, A, B]` with `useDefaults:false`.

1. **PASS. Preflight unit tests.** `ctest -R test_plugin_binary_inspector`: `ALL TESTS PASSED (32 checks)`.
   - System32 `kernel32.dll` → `Ok`, `AMD64`, more than 500 exports including `CreateFileW`;
     with `VST3` → `NoEntryPoint`.
   - SysWOW64 `kernel32.dll` → `WrongArch32` / `I386`.
   - Text renamed `.dll` → `NotPE`; `MZ` + garbage → `NotPE`.
   - The first 512 bytes of the x64 DLL → `NotPE`, with or without a format.
   - Prefix sweep, 0–4096 bytes in steps of 16 → no crash, never `Ok`.
   - VST3 bundles: `x86_64-win` → parses the inner binary; `x86-win` only → `WrongArch32`;
     no binary → `NotPE`. A missing path → `Unreadable`.
   - Installed `UniFlange.vst3` → `Ok`.
2. **PASS. `XlethTestNoEntry` → `no-entry-point`, scanner never spawned.**
   - The scan of folder A ended `done 11, failedNew 3, skippedUnchanged 8`, with
     `[PluginPreflight] … XlethTestNoEntry.vst3: no-entry-point (machine=AMD64, 1 export(s), …) - not sent to the scanner`.
   - The extra inputs gave `XlethTestOld32.vst3: not-64bit (machine=I386)` and
     `XlethTestNotABinary.vst3: not-a-binary`. All three are in `plugin-scan-failures.json`
     with those reasons.
   - `scanner-log.txt` was byte-identical before and after (`1759B md5=4c1399a9…`, same
     mtime). `scanner-log.prev.txt` was also unchanged, so no rotation happened, and there
     were **0** `scanner launched` lines during that scan. Neither log mentions any of the
     three.
   - The following scan of B launched the scanner once, and CrashOnCreate scanned OK through
     the moduleinfo fast path: `VST3-XlethTestCrashOnCreate-71540c43-e783521a`.
3. **PASS — both branches exercised.**
   - **SEH branch (the fixture as specified: null write in `createInstance`).**
     `audio_addMasterEffect` rejected after 7 ms with `Failed to add master effect…`. The log
     shows `[PluginHost] CRASH: "XlethTestCrashOnCreate" during createPluginInstance — not loaded`.
     **The breadcrumb file was gone, and the engine was alive:** the next
     `getMasterEffectChain` answered with the chain intact.
   - **Engine-death branch.** This used the same fixture with `XLETH_TEST_CRASH_HARD=1`
     (`__fastfail`, which SEH cannot catch).
     - The worker exited with code `3221226505` (0xC0000409).
     - The pending call rejected with
       **`XLETH's engine stopped while loading XlethTestCrashOnCreate by Xleth Test (instantiate, exit code 3221226505)`**,
       and the error carried `plugin/vendor/phase`. `getLastExitPlugin()` returned
       `{plugin:"XlethTestCrashOnCreate",vendor:"Xleth Test",phase:"instantiate"}`.
     - The breadcrumb stayed on disk with the dead worker's pid, `phase:"instantiate"`,
       `context:"insert"`.
   - **Next start.**
     - The log shows `[PluginHost] previous engine (pid 11236) died while loading VST3 "XlethTestCrashOnCreate" by Xleth Test (phase instantiate, context insert) - quarantined`.
     - `plugin-quarantine.json` has 1 entry.
     - `audio_getLastLoadCrash` #1 returned the object (**one notice**); #2 returned `null`.
   - **Project load.** A project whose master chain holds CrashOnCreate with state
     `UDItU1RB…` (29 bytes) loaded with
     `[PluginHost] "XlethTestCrashOnCreate" is quarantined … placeholder kept, state preserved (29 bytes)`.
     - `getMissingPlugins` returned `missingReason:"quarantined"`, `pluginFormat:"VST3"`,
       `uniqueId:"e783521a"`, `deprecatedUid:"5923c135"`, `pluginVendor:"Xleth Test"`.
     - `audio_retryMissingPlugin` returned `{success:false}`
       (`… is quarantined - not resolved`).
     - `project_save` wrote the node back with `missing:true`, the description, and
       **`state` identical to the original**.
   - **Retry.** `audio_unquarantinePlugin("VST3","e783521a","5923c135")` returned
     `{ok:true, removed:true, resolved:0, failed:1}`.
     - The retry really ran: `CRASH … (retry) — placeholder kept`. With the soft fixture it
       is SEH-caught, the breadcrumb is gone, and the engine is alive.
     - Afterwards the quarantine list was empty and the row's `missingReason` was `missing`.
     - A second unquarantine returned `removed:false`; bad arguments returned
       `{ok:false, error:'bad-args'}`.
   - Re-run on the final binary: same results.
4. **PASS (single class). UniFlange editor.** `audio_openPluginEditor` returned
   `{hasEditor:true}` in 592 ms.
   - `editor-host.log`: `Sending VERS 2`;
     `init v2 received plugin="UniFlange" format=VST3 uid=ad82305 … sr=48000.0 bs=480 stateLen=3684`;
     `loading exact description "UniFlange" (VST3 uid=ad82305) at 48000.0 Hz / 480`;
     `REDY 900x390`.
   - No `findAllTypesForFile` and no argv fallback. `isPluginEditorOpen` was true and
     `closePluginEditor` succeeded.
   - **Multi-class: not tested.** No multi-class VST3 is installed here: the cache has no two
     entries sharing a file.
5. **PASS. Pre-change `xleth-editor-host.exe`** (the Nov 9 build, saved before any rebuild)
   swapped into `bridge/build/Release`.
   - `audio_openPluginEditor` returned **`{hasEditor:false, error:"protocol-mismatch"}` in 94 ms**.
   - The engine log: `ERR_ received: no plugins found in: protocolVersion=2` →
     `[EditorHost] stale editor-host exe — rebuild (bridge-clean)`.
   - The first run took **8097 ms**. The failed coordinator was destroyed inline and blocked
     for JUCE's 8 s IPC teardown, which is why it is now reaped off-thread (deviation 8).
   - After restoring the v2 exe, the editor opened again in 641 ms.

Also run:

- `build.bat engine` → `[build.bat] engine OK`: root engine, all engine test exes, the
  scanner and the editor host.
- `cmake --build bridge/build --config Release` (addon + scanner + editor host): exit 0. No
  new warnings in the touched files; `EditorHostMain.cpp(113)` C4996 `fopen` is pre-existing.
- Full `ctest --test-dir build -C Release`: **97/101 pass**. The 4 failures are all on the known-failing baseline (`test_flip_orientation_golden`, `test_xlethfilter_analog`, `test_frame_collector`, `test_real_render`); none is plugin-related.
- `bridge/test_rpc_manifest.js`: **356/356**. `generate-rpc-registries.js --check`: clean.
- vitest over `components/__tests__`, `components/mixer`, `components/devices`,
  `stores/__tests__` and `src/__tests__`: **78 files, 1031 tests, all passed**. That includes
  the new `pluginQuarantine.test.jsx` (3/3). Its first version caught a real double-toast bug
  under concurrent mounts, fixed before commit.
- eslint on the touched UI files: clean.

### Deviations from the P2 prompt

1. **`build.bat bridge` was not run.** Its `npx cmake-js` misdetects VS2026 on this machine
   ("no VC++ compiler"), independent of this change. The bridge was built with
   `cmake --build bridge/build --config Release`, as in P1. `build.bat engine` was run and
   passed.
2. **Commits.** The three parts share `MixEngine`, `XlethEngineService.cpp`, the manifest and
   the registries, and those files carry another session's uncommitted WIP. So the code went
   in as **one** commit, with each mixed file staged as HEAD + only the P2 hunks
   (blob reconstruction), followed by a docs commit. It was not one commit per build.
3. **An explicit insert of a quarantined plugin is allowed** (logged); only blind loads are
   refused (project/FX-chain `fromJSON`, `tryResolvePlugin`). Refusing inserts would leave no
   UI way out of quarantine for a plugin that crashed on insert: it is in no project, so there
   is no placeholder row to retry.
4. **Minimal UI wiring beyond the notice.**
   - `MissingPluginsDialog`: a quarantined row's detail reads "Quarantined: it crashed XLETH's
     engine while loading", and its existing **Retry** button calls `audio.unquarantinePlugin`.
   - `EffectDevice`: the status line for a quarantined placeholder.
   - Without these, the new state could not be seen or left from the UI. There is no new
     surface and no redesign.
5. **`ERR_` framing.** The host sends `ERR_\nprotocol-mismatch` (the existing `ERR_\n<message>`
   framing), not `ERR_:protocol-mismatch`. The engine also treats any `ERR_` before `VERS` as
   a mismatch, because a pre-v2 exe cannot know to say "protocol-mismatch".
6. **New `VERS` message** (host → engine), needed for 5.
7. **The INIT `desc` is single-line XML** (`singleLine().withoutHeader()`) and the last field,
   so line framing stays unambiguous. The host also accepts multi-line XML there.
8. **A failed editor open hands its coordinator to the existing reaper thread** after
   detaching it from the plugin (`setWorkerPlugin(nullptr)`). Smoke 5 measured 8.1 s → 94 ms.
9. **`getMissingPluginsJSON` keeps `pluginVendor`** from the graph instead of overwriting it
   with `""`.
10. **Fixture extras.** `XLETH_TEST_CRASH_HARD=1` makes `XlethTestCrashOnCreate` uncatchable,
    so the engine-death path can be tested on demand; SEH catches the null write. Smoke 2 also
    used a 32-bit bundle (a SysWOW64 DLL under `x86-win`) and a text `.vst3`.
11. **Unit tests use the existing ctest harness** (`add_executable` + `add_test`), not a new
    `XLETH_BUILD_TESTS` option. The prefix sweep steps 16 bytes: step 1 took 50 s because
    every PE-looking write is AV-scanned.
12. **`XlethPluginInspect` is a standalone static lib** the scanner could link, but **the
    scanner does not call it**. The engine never sends it a binary that fails preflight.
13. **`missingReason` is not persisted.** It is recomputed on load from the quarantine list,
    so the project format is unchanged.

### Found, not fixed

- **UI callers ignore `audio_openPluginEditor`'s result.** `EffectDevice.jsx`,
  `effectEditorOpeners.js` and `EffectModule.jsx` drop `{hasEditor:false, error}`. The
  protocol-mismatch error therefore reaches the RPC result and the engine log, but no toast.
- **New exe + v1 INIT is not exercised end-to-end** (old `.node` with a fresh exe → host
  `ERR_ protocol-mismatch`). It needs a pre-change engine build. The code path is the same
  version check smoke 5 hit from the other side.
- **No multi-class VST3 is installed**, so the per-class editor check (smoke 4, part 2) was not
  run.
- **Concurrent engines share one breadcrumb file.** With the dev app and a test harness both
  loading plugins, one engine's `finish()` can delete the other's breadcrumb. The pid checks
  prevent misattribution, but a crash in that window would go unrecorded.
- **Not every load ends in a plugin crash.** Killing the engine (closing the app, Task Manager)
  during a long plugin load is blamed on that plugin and quarantines it. The notice tells the
  user, and Retry undoes it.
- **A reused pid after reboot.** If the dead engine's pid now belongs to a live process, the
  breadcrumb is left alone until that pid dies.
- **Third-party calls outside the three choke points are not breadcrumbed:**
  `resetCrashedPlugin` (re-prepare + state restore), `AudioGraph::reprepare` on device
  changes, and state saves.
- **An SEH-caught `createInstance` fault unwinds without C++ destructors**, so JUCE's module
  handle may leak. The engine stayed responsive afterwards (smoke 3), but long-term heap
  integrity after such a fault is not proven.
- **`getChainState` takes the quarantine mutex once per missing node** on each chain poll. It
  is cheap and runs on the message thread, but it is new work on a hot UI path.
- **The exit code in the crash message is printed in decimal** (`3221226505`). Hex
  (`0xC0000409`) would be more recognisable.
- **Pre-existing:** `EditorHostMain.cpp(113)` C4996 `fopen`.

### Not done (out of scope by instruction)

- No new plugin format, and no `JUCE_PLUGINHOST_*` change.
- No DLL is loaded in the engine for inspection: preflight is a PE parse only.
- `MixEngine::addEffect`'s `chainsMutex_` scope is unchanged.
- No engine auto-respawn and no project auto-reload.
- No UI redesign: the notice goes through the existing toast. See deviation 4 for the two
  status-text and Retry wirings.
- The project file format is unchanged.
- Nothing was hand-dispatched: both RPCs are in `ui/rpc-manifest.js`.
- Nothing was pushed.

---

## P3 — VST2 via FST 0.177.0

Branch `feat/vst2-fst` in the isolated worktree `C:\Users\Krasen\Desktop\XLETH-vst2`, from `6029eab` (license
adoption). Commits: `44531f1` (evaluation doc), `a65f29f` (implementation), `b4f866d` (speaker-arrangement capacity
fix), then the commit that adds this section. Not merged into `ui-rebuild/phase-0`, not pushed.

**License found:** `LICENSE` = GNU AGPL v3 text; `ui/package.json` and `README.md` declare **AGPL-3.0-or-later**.
FST is GPL-3.0-or-later, Carla's VeSTige header GPL-2.0-or-later, vst-rs MIT — all usable under it.

### What changed, in one paragraph

JUCE 8.0.6 can host VST2 again. Its `pluginterfaces/vst2.x/aeffect{,x}.h` includes resolve to a forwarding shim
over **FST 0.177.0** (vendored unmodified). The 31 values FST leaves as placeholders (`100000+__LINE__` or flag
`0`) that JUCE uses are filled, one cited line each, from **Carla** (28) and **vst-rs** (the 3 pin flags); a
`static_assert` per value proves FST had only a placeholder, so a real FST value can never be overridden. Two FST
flexible-array structs are completed without changing their plugin-visible layout: `MidiKeyName` (compile-only,
unreachable) and `VstSpeakerArrangement` (the 8-speaker capacity JUCE's allocator assumes — without it JUCE
overran its own heap block on every VST2 load). `JUCE_PLUGINHOST_VST=1` at all four sites; all three processes log
their formats; VST2 has its own default folders; preflight now runs over the whole work list before any load, so
the progress total counts only files that will really be loaded.

### FST

| | |
|---|---|
| Version | 0.177.0 (upstream tag v0.177.0, April 2025) |
| Tarball | http://deb.debian.org/debian/pool/main/f/fst/fst_0.177.0.orig.tar.bz2 (Debian orig = unmodified upstream; git.iem.at refuses automated clients) |
| MD5 | `ee2456253226c78e8ffc37288d46e89e` — matches |
| SHA-256 | `580fdfb93789a3842c913ab6ec63b0539271758e1b05470a116ba36fdfd5a300` |
| Vendored | `third_party/fst/{LICENSE, README.md, VERSION, PATCHES.md, fst/fst.h, fst/aeffect.h, fst/aeffectx.h}` — **no local patch** (0.177.0 handles MSVC itself: `FST_WARNING` → `__pragma(message)`, auto `FST_DONT_DEPRECATE_UNKNOWN`, and `_fstEffect → AEffect` under `FST2VST`, so no shim alias is needed either) |
| Symbol diff vs JUCE | 206 `Vst2::` names used; **0 missing** (0.115.0: 5); **40 placeholders** (0.115.0: 92). Full table: `docs/VST2_FST_EVALUATION.md` |

### Shim files

- `third_party/fst-compat/pluginterfaces/vst2.x/aeffect.h` — includes `xleth_vst2_sourced_values.h` in phase
  RENAME, then FST's `fst/aeffect.h`, then the values header in phase DEFINE. Include-guarded.
- `third_party/fst-compat/pluginterfaces/vst2.x/aeffectx.h` — forwards to the shim `aeffect.h`.
- `third_party/fst-compat/xleth_vst2_sourced_values.h` — the values and the two struct completions below.
- Include path: `third_party/fst-compat` is added `BEFORE` to `XlethEngineCore` (PRIVATE), `XlethEngineHeaders`
  (INTERFACE), `xleth-plugin-scanner` and `xleth-editor-host`. JUCE's bundled `VST3_SDK/pluginterfaces` has no
  `vst2.x` directory, so nothing can shadow it.

### Value sources

Carla = `falkTX/Carla@97a9e0740baf6df2df942495c02532a624c44682`; vst-rs = `RustAudio/vst-rs@ab74a5682df4fc08e1f78a28fac12aad1ff5fe0b`
(repo archived; LICENSE = MIT, © 2015 Marko Mijalkovic). CRITICAL/PERIPHERAL as defined in the evaluation.

| Name | Tag | Value | Source |
|---|---|---|---|
| `kVstPinIsStereo` | CRITICAL (bus layout, JUCE 2253/2305) | `1 << 1` | vst-rs `src/api.rs:747` `ChannelFlags::STEREO` (owner-approved source) |
| `kVstPinUseSpeaker` | CRITICAL (bus layout, JUCE 2244/2302) | `1 << 2` | vst-rs `src/api.rs:749` `ChannelFlags::SPEAKER` |
| `kVstPinIsActive` | (not used by JUCE; used by the probe) | `1` | vst-rs `src/api.rs:745` `ChannelFlags::ACTIVE` |
| `effSetBypass` | CRITICAL | 44 | Carla `source/utils/CarlaVst2Utils.hpp:61` |
| `audioMasterIdle` / `PinConnected` / `IOChanged` / `GetAutomationState` | CRITICAL | 3 / 4 / 13 / 24 | Carla `vestige.h:54 / 55 / 64 / 75` |
| `audioMasterGetNumAutomatableParameters` / `SetOutputSampleRate` | CRITICAL (conservative) | 11 / 30 | Carla `vestige.h:62 / 81` |
| `kVstAutomationWriting` / `Reading` | CRITICAL | `1<<6` / `1<<7` | Carla `vestige.h:156 / 157` |
| `audioMasterSetTime`, `GetParameterQuantization`, `GetInputLatency`, `GetOutputLatency`, `GetPreviousPlug`, `GetNextPlug`, `WillReplaceOrAccumulate`, `OfflineStart`, `OfflineRead`, `OfflineWrite`, `OfflineGetCurrentPass`, `OfflineGetCurrentMetaPass`, `VendorSpecific`, `SetIcon`, `GetLanguage`, `OpenWindow`, `CloseWindow` | PERIPHERAL (JUCE's "none of these are handled (yet)" list) | 9, 12, 18, 19, 20, 21, 22, 25, 26, 27, 28, 29, 35, 36, 38, 39, 40 | Carla `vestige.h:60, 63, 69, 70, 71, 72, 73, 76, 77, 78, 79, 80, 87, 88, 90, 91, 92` |
| `audioMasterGetOutputSpeakerArrangement` | PERIPHERAL | 31 | Carla `CarlaVst2Utils.hpp:31` aliases it to `audioMasterGetSpeakerArrangement` = 31, `vestige.h:83` |
| `effEditTop` | PERIPHERAL (`#if JUCE_MAC` only) | 20 | Carla `vestige.h:120` |
| `kVstSmpte*fps` (10 names) | PERIPHERAL | FST's own placeholder kept | **No stub added**: unreachable, see SMPTE decision |
| `MidiKeyName` | PERIPHERAL | compile-only struct completion | FST's own layout + FST's `kVstMaxNameLen` (fst.h:432, 637-641); unreachable, see below |
| `VstSpeakerArrangement` | CRITICAL (every VST2 load) | capacity `speakers[8]` | FST's members/offsets (fst.h:548-552, static_asserted) + the 8 JUCE's allocator assumes (`juce_VSTCommon.h:228`) |

Conflict check: of the JUCE-used names with a real value in both FST and Carla, **80 agree, 0 conflict**.

### Pin-flag validation

`xleth-plugin-scanner.exe --vst2-pins <dll>` (debug probe, not used by the IPC scan) loads each type, dispatches
`effGetInput/OutputProperties` per pin and prints `[VST2Pins]` lines plus the bus layout JUCE derived. Where the
JUCE-hosted probe could not run (see "Found, not fixed"), a bare loader (no JUCE, same shim) was used and is
marked *raw*.

| Plugin (vendor) | in pins: flags / arrangementType | out pins | JUCE buses | Verdict |
|---|---|---|---|---|
| kHs Gain (Kilohearts) | 7, 5 / 1 | 7, 5 / 1 | in [Stereo] out [Stereo] | ACTIVE on all, STEREO on first of pair, SPEAKER + kSpeakerArrStereo(1) |
| Disperser (Kilohearts) | 7, 5 / 1 | 7, 5 / 1 | Stereo / Stereo | same |
| LexPlate (Lexicon) | 7, 7 / 1 | 7, 7 / 1 | Stereo / Stereo | sets STEREO on both pins; harmless (JUCE steps by the stereo layout) |
| MComb (MeldaProduction) | 3, 3, 3, 3 / 1 (In 1, In 2, Sidechain 1, Sidechain 2) | 3, 3 / 1 | in [Stereo, Stereo] out [Stereo] | ACTIVE+STEREO, no SPEAKER; main + sidechain bus correct |
| CamelCrusher (Camel Audio) | ret 0 (not implemented) | 3, 3 / 0 | Stereo / Stereo | ACTIVE+STEREO |
| Goyo (Supertone) *raw* | 7, 5 / 1 | — | — | same pattern as Kilohearts |
| TH-U (Overloud) *raw* | 7, 5 / 1 | — | — | same pattern |
| Vinyl, Vocal Doubler (iZotope), Decapitator (SoundToys) | ret 0 | ret 0 | Stereo / Stereo (canonical fallback) | do not answer pin queries |

**Result: PASS.** 5 vendors through JUCE (7 with *raw*), no bit outside {1, 2, 4}, bit value 2 always on the first
pin of a stereo pair, value 4 always together with `arrangementType` 1 (`kSpeakerArrStereo`, FST fst.h:352). FST's
own `notes/realworld.org:160-169` guesses "probably kVstPinIsActive=1; kVstPinUseSpeaker=2" from seeing `flags=3`;
the data contradicts that guess (Kilohearts/Supertone/Overloud put value 4 on every pin and value 2 only on the
first of each pair) and matches vst-rs.

In XLETH (engine insert log): `[PluginHost] insert "CamelCrusher" (VST): plugin reports in ["Input" Stereo] out
["CP 1" Stereo]` → `wrapper uses in ["Input" Stereo] out ["Output" Stereo]` — **one stereo in / out bus**.

### SMPTE decision (no stub)

JUCE writes the SMPTE fields only inside `if (auto* currentPlayHead = getPlayHead())`
(`juce_VSTPluginFormat.cpp:2380`; SMPTE at `:2422-2435`). XLETH never installs an `AudioPlayHead`: there is no
`setPlayHead`/`getPlayHead`/`AudioPlayHead` anywhere in `engine/`, `editor-host/`, `scanner/` or `bridge/src`, and
`AudioProcessorGraph` hands every node the graph's own (null) playhead (`juce_AudioProcessorGraph.cpp:864`, `:1972`).
So the whole block is unreachable and FST's own placeholders for `kVstSmpte*fps` are kept; nothing is stubbed.

### MidiKeyName (compile-only)

FST declares `char keyName[]` (flexible), which MSVC cannot value-initialise (`Vst2::MidiKeyName keyName{};`,
juce_VSTPluginFormat.cpp:1340 → C2466). The shim gives the same two leading fields and `char keyName[kVstMaxNameLen]`
(FST's documented length). Unreachable: it is used only in `getNameForMidiNoteNumber`, which nothing in XLETH calls
and `GuardedPluginWrapper` does not forward.

### Files changed

| file | change |
|---|---|
| `third_party/fst/*` | new: FST 0.177.0 (5 files) + `VERSION` + `PATCHES.md` |
| `third_party/fst-compat/pluginterfaces/vst2.x/aeffect{,x}.h`, `third_party/fst-compat/xleth_vst2_sourced_values.h` | new: shim + cited values + struct completions |
| `engine/CMakeLists.txt`, `scanner/CMakeLists.txt`, `editor-host/CMakeLists.txt` | `JUCE_PLUGINHOST_VST=1` at the four sites; shim include `BEFORE` |
| `engine/src/audio/PluginRegistry.{cpp,h}` | `[PluginHost] engine: registered plugin formats`; `defaultLocationsFor` (VST2 folders); `[VST2] default folders`; preflight over the whole work list before loading, total excludes rejects, `[PluginPreflight] rejected N of M (…)` |
| `engine/src/audio/AudioGraph.cpp` | `[PluginHost] insert … plugin reports / wrapper uses` bus layouts (XLETH_DEBUG, message thread); comments |
| `engine/src/audio/GuardedPluginWrapper.h`, `MixEngine.h` | comments: every third-party format is wrapped/edited the same way |
| `scanner/src/ScannerMain.cpp` | `[PluginHost] scanner: registered plugin formats`; `--vst2-pins` probe; comments |
| `editor-host/src/EditorHostMain.cpp` | `[PluginHost] editor-host: registered plugin formats`; comments/usage |
| `tools/test-plugins/CMakeLists.txt`, `src/XlethTestVst2Crash.cpp`, `src/XlethTestNotAPlugin.cpp` | VST2 fixtures (`<out>/vst2/`), behind `XLETH_BUILD_TEST_PLUGINS` (default OFF) |
| `docs/VST2_FST_EVALUATION.md` | the evaluation (commit `44531f1`) |

VST3-only assumptions in the engine: there were none in logic. `GuardedPluginWrapper`, crash badges
(`crashed` from the wrapper), snapshot retirement, missing-plugin resolution and `MixEngine::openPluginEditor` all
key on the `PluginDescription`/wrapper, never on the format name; only comments said "VST3".

### Default VST2 search folders

`VSTPluginFormat::getDefaultLocationsToSearch()` (registry `HKLM\Software\VST\VSTPluginsPath` — absent here,
`%ProgramFiles%\Steinberg\VstPlugins`, `%ProgramFiles%\VstPlugins`), then, if they exist,
`C:\Program Files\VSTPlugins`, `C:\Program Files\Steinberg\VSTPlugins`, `C:\Program Files\Common Files\VST2`,
`C:\Program Files\Common Files\Steinberg\VST2`, de-duplicated case-insensitively. On this machine:
`C:\Program Files\Steinberg\VstPlugins; C:\Program Files\VstPlugins; C:\Program Files\Common Files\VST2`.

### Smoke results

Standalone Node harness loading the worktree's `bridge/build/Release/xleth_native.node`, one process per "app
start", `XLETH_STRICT_IPC=1`, real `%APPDATA%\Xleth` backed up first and restored afterwards (SHA-256 identical).
Fixtures built standalone (`cmake -S tools/test-plugins`) into a scratch folder added as a VST user path.

1. **PASS (order noted).** All three processes log both formats:
   `[PluginHost] engine: registered plugin formats: VST, VST3`; scanner-log `[PluginHost] scanner: registered plugin
   formats: VST, VST3`; editor-host.log `[PluginHost] editor-host: registered plugin formats: VST, VST3`. The order is
   JUCE's `addDefaultFormats` order (VST before VST3), not "VST3, VST".
2. **PASS.** Incremental scan: `VST: 4 folder(s) searched, 102 item(s) found` (3 defaults + fixture folder),
   `VST3: 221`. `incremental scan: 323 item(s), 304 to scan, 19 unchanged`. Preflight: `rejected 5 of 304 (VST
   no-entry-point=3, VST not-64bit=1, VST3 not-a-binary=1); progress total now 318` — progress `total` went 323 → 318
   and ended `done 318 / total 318`. **80 VST2 plugins** found (Kilohearts 42, SoundToys 18, Lexicon 7, Image-Line 4,
   iZotope 2, Spectrasonics 2, MeldaProduction, Camel Audio, KORG, Roland Cloud, osoumen). VST2 failures:
   `no-entry-point` 3 (iZotope `iZVinyl.dll`/`iZVocalDoubler.dll` helper DLLs, the NotAPlugin fixture),
   `not-64bit` 1 (`OTT.dll`, x86), `crash` 17 (the crash fixture + 16 real plugins, see "Found, not fixed"),
   `timeout` 1 (UJAM VB-MELLOW). **Zero engine crashes**: the engine answered RPCs throughout and after.
3. **PASS.** CamelCrusher (VST2) on a track: inserted (one stereo in/out bus, above), 2.5 s of playback →
   `crashed:false`; `audio_openPluginEditor` → `{hasEditor:true}` in 574 ms, editor-host.log `init v2 received
   plugin="CamelCrusher" format=VST uid=43614372 … sr=48000.0 bs=480 stateLen=2572` → `loading exact description
   "CamelCrusher" (VST uid=43614372)` → `REDY 345x373`; knob moved (`audio_setEffectParameter(#0 = 0.73)` → true);
   editor closed; saved. The saved state blob changed with the knob (A ≠ B). In a fresh process `project_load` →
   saved again → **state byte-identical to the post-knob save** (B == C, 2572 chars), `missing plugins []`.
4. **PASS.** `XlethTestNotAPlugin.dll` → `[PluginPreflight] VST …XlethTestNotAPlugin.dll: no-entry-point
   (machine=AMD64, 1 export(s)) - not sent to the scanner`; it appears **0 times** in `scanner-log.txt`.
   `XlethTestVst2Crash.dll` → scanner-log `FATAL: unhandled exception 0xC0000005 while scanning …` →
   `crash (detected after 2035 ms)` in the failure list; the engine stayed alive.
5. **PASS.** UniFlange (VST3): `plugin reports in ["Input" Stereo] out ["Output" Stereo]`, playback `crashed:false`,
   editor `{hasEditor:true}` in 578 ms (`loading exact description "UniFlange" (VST3 uid=ad82305)`, `REDY 900x390`),
   knob → state changed, reload → state byte-identical (3684 chars).
6. **None installed.** No WaveShell-style shell plugin is installed; the scan found no VST2 file with more than one
   type. JUCE's shell path (one `PluginDescription` per `effShellGetNextPlugin` uid, `hasSharedContainer`) and the
   P2 editor-host-by-description path are unchanged, and P1's cache dedupe only collapses entries whose PATHS differ,
   so same-file shell sub-plugins would be kept as separate entries — but this was not exercised.

Also: `build.bat all` passed twice (after `a65f29f` and after `b4f866d`), 0 compile/link errors;
`ctest -R test_plugin_binary_inspector` passed. No Electron instance was running at either build.

### VST3-only UI strings left for P5 (not changed)

- `ui/src/components/mixer/effectCatalog.js:98` `'No plugins scanned - scan VST3 plugins in Settings'`, `:99`
  `VST_GROUP_LABEL = 'VST3 Plugins'`, comment `:128`.
- `ui/src/components/mixer/EffectChainPanel.jsx:138` `` `VST3 Plugins (${n})` ``.
- `ui/src/components/SettingsPanel.jsx:95` `'Scan and manage VST3 plugins'`, `:1227` `"VST3 plugin library"`.
- `ui/src/components/mixer/VstBrowser.jsx:20` **`const FORMAT = 'VST3'`** (the folder UI only edits VST3 folders —
  VST2 folders are defaults-only until P5), `:105-106` `'Add VST3 Search Folder'` / `'…scan for VST3 plugins.'`,
  `:144` `"Add a VST3 search folder"`, `:167` `aria-label="VST3 plugins"`.
- Comments: `MissingPluginsDialog.jsx:5`, `fx-chains/chainDocument.js:106`, `fx-chains/chainLibrary.js:51`,
  `windowing/panels/fxgraph/GraphAddMenu.tsx:7`, `stores/vstStore.js:3`.

### Deviations

1. **Two FST structs completed in the shim** (not in the prompt): `VstSpeakerArrangement` gets capacity
   `speakers[8]` because JUCE's allocator assumes it — a real host-side heap overrun otherwise (CamelCrusher and
   MComb died during the scan before the fix and load after it); `MidiKeyName` gets FST's documented length because
   MSVC cannot value-initialise a flexible array. Plugin-visible members and offsets are FST's, `static_assert`ed.
   The 8 comes from JUCE's code (`juce_VSTCommon.h:228`), not from Carla or vst-rs.
2. **31 sourced values, not 30.** `kVstPinIsActive` (vst-rs `api.rs:745`) was added for the probe; JUCE does not
   use it.
3. **Format log order** is `VST, VST3` (JUCE's registration order).
4. **"Move a knob"** was done through the engine (`audio_setEffectParameter`, index 0) with the editor open, not
   by dragging the plugin GUI; and the restore was verified by comparing saved state blobs, because no RPC reads a
   third-party parameter value on a chain (`audio_get/setGraphEffectParameter*` only serve FX-graph instances).
   The editor host received no `PARM` for that change (engine→editor push was not exercised).
5. **Harness**: a direct addon harness (P1 style), not the real `worker.js` (P2 style); the app UI was not
   launched. `XLETH_STRICT_IPC=1` was set but only matters for the Electron IPC layer.
6. **Pin-flag table** includes two *raw* rows (Goyo, TH-U) from a JUCE-free loader, because those plugins die
   inside the JUCE-hosted probe.

### Found, not fixed

- **16 real VST2 plugins die inside the JUCE-hosted scanner** (`crash` in the failure list): Ample Guitar SC,
  KORG TRITON Extreme, KSHMR Essentials (+Kick), Spitfire LABS, Overloud TH-U, Scaler 3 (+Audio), XLN Addictive
  Drums 2, Supertone Clear and Goyo, reFX Vanguard, and the four FL Studio VSTi wrappers (FL 11/20). The process
  exits with code **127** and no SEH fault (our filter logs nothing). The same files load, open, answer every
  call JUCE makes (identify, rate, block, open, speaker arrangement, pins, names, category, version, re-open,
  close) and unload cleanly in a bare loader using the same shim, with or without `SetErrorMode`, per-monitor DPI v2
  and `OleInitialize`; they call only `audioMasterVersion` (a real FST value) during that sequence, so neither a
  sourced value nor the headers are implicated. Cause not found; most are instruments whose VST3 builds scan fine.
  The engine is never affected (scan-time only; nothing that failed the scan is offered for insert).
- **No engine→editor parameter push for this path**: a parameter changed through `audio_setEffectParameter` while
  the editor is open produced no `PARM` in `editor-host.log` (VST3 behaves the same; pre-existing).
- **No RPC reads a third-party parameter value on a normal chain**; `audio_getEffectParameters` returns `[]` for
  wrapped plugins and the graph-parameter RPCs reject chain instances (`unknown_effect_instance` / `master_track`).
- **VST2 duplicates VST3 copies of the same plugin** in the list (e.g. Kilohearts, LABS) — expected until P4/P5.
- **Restricted retry picks the first matching format.** `audio_retryFailedPlugins` for a path that is no longer
  under any search folder falls back to the first format whose `fileMightContainThisPluginType` is true; for a
  `.dll` that is now `VST` (correct), but any non-plugin `.dll` retried that way would be tried as VST2.
- Pre-existing warnings seen: `EditorHostMain.cpp(113)` C4996 `fopen`; FST's own C4200 (zero-sized arrays) ×3 and
  its `FST_WARNING` messages ("document origin of …").

### Not done

- No Steinberg VST2 SDK, no `juce_VSTInterface.h`, no JUCE source edits, no 32-bit bridge, no VST2/VST3 dedupe,
  no UI layout or label changes, no SPDX headers.
- Not merged into `ui-rebuild/phase-0`, not pushed; the worktree is kept.

---

## P4 — Plugin library model

Branch `feat/plugin-library` in the worktree `C:\Users\Krasen\Desktop\XLETH-vst2`, cut from `feat/vst2-fst`
(`a8496ef`, P3). Commits: `be25670` (engine RPC, identity, taxonomy, frecency core), then the main-process store,
renderer store and insert hooks, then this section. Not merged, not pushed. No visible UI change.

### What changed, in one paragraph

The engine now hands the renderer a structured plugin library (`audio_getPluginLibrary`) with a path-free
`stableId` next to the old path-hashed id, plus version, `isInstrument` and `fileTime`. Every insert path accepts a
`stableId`. Project saves write `stableId` and `familyKey` next to each third-party node's `pluginDescription`
(additive; loading is unchanged). One normaliser, implemented in C++ and JS and pinned by shared test vectors,
groups the same product across VST3/VST2/CLAP into a family. One taxonomy now serves stock and third-party effects.
Electron main owns the user's per-family metadata (`%APPDATA%\Xleth\plugin-library.json`), and a renderer store
merges the three sources into families with selectors, fuzzy search and usage frecency. A use counts only when the
insert is kept (20 s, or still there at save).

### Files

**Added**

| file | role |
|---|---|
| `engine/src/audio/PluginIdentity.{h,cpp}` | C++ family-key normaliser (`XlethPluginIdentity` static lib, pure std + Win32 `NormalizeString`/`LCMapStringEx`/`GetStringTypeW`) |
| `engine/test/test_plugin_identity.cpp` | ctest: the shared family-key vectors |
| `ui/src/plugins/familyKey.js` (+ `.test.js`) | JS family key, stock keys, vendor near-miss finder |
| `ui/src/plugins/pluginTaxonomy.js` (+ `.test.js`) | `CATEGORIES`, keyword table, `categorize()` |
| `ui/src/plugins/frecency.js` (+ `.test.js`) | `FRECENCY` constants, decay, `rankFrecency` (gold/frequent/recent); the test also covers the tracker |
| `ui/src/plugins/keptUseTracker.js` | pending-insert tracker (20 s timer, flush on save, cancel on project load) |
| `ui/electron-main/pluginLibrary.js` (+ `.test.js`) | the `plugin-library.json` store and its IPC handlers |
| `ui/src/stores/pluginLibraryStore.js` (+ `__tests__/pluginLibraryStore.test.js`) | the renderer view model, selectors, search, kept-use wiring |

**Changed**

| file | change |
|---|---|
| `engine/src/audio/PluginRegistry.{h,cpp}` | `stableIdFor(desc)`; `findPluginByIdentifier` accepts a stableId between the exact and the P1 legacy match |
| `engine/src/audio/AudioGraph.cpp` | `addNode` canonicalises a stableId to the legacy id; `toJSON` writes `stableId` + `familyKey` |
| `engine/src/XlethEngineService.cpp` | `Audio_GetPluginLibrary`; deprecation comment on `Audio_GetScannedPlugins` |
| `engine/CMakeLists.txt` | `XlethPluginIdentity` lib (PUBLIC into `XlethEngineCore`), `test_plugin_identity` + `add_test` |
| `ui/rpc-manifest.js`, `bridge/src/XlethRpcExports.inc`, `engine/src/XlethRpcDispatch.inc` | one entry; registries regenerated |
| `ui/main.js` | `pluginLibrary.init({ log })`; `pluginLibrary.flushSync()` first thing in `before-quit` |
| `ui/preload.js` | `window.xleth.pluginLibrary.*` |
| `ui/src/stores/effectChainStore.js` | kept-use tracking in `addEffect` (chain) and `addGraphEffectNodeForTrack` (graph) |
| `ui/src/XlethRoot.jsx` | `flushKeptInsertsForSave()` before each of the three `project.save`/`saveAs` calls |
| `ui/src/stores/vstStore.js` | reads through `pluginLibraryStore`, maps to the old shape; the deprecated RPCs stay as fallback |
| `ui/src/components/mixer/effectCatalog.js` | `EFFECT_CATEGORIES` built from taxonomy ids/labels; Time → Delay + Reverb |
| `ui/src/components/mixer/NodeEditor.jsx` | `// TODO(P5): remove` on the stale list |

### RPC

`audio_getPluginLibrary()` (manifest pass-through, `returns: 'value'`, `window.xleth.audio.getPluginLibrary`) returns
a **real object** (structured clone over the worker's `serialization: 'advanced'`), not a JSON string:

```ts
{
  entries: Array<{
    stableId: string,        // `${format}:${uniqueIdHex}:${deprecatedUidHex}`, e.g. "VST3:ad82305:961d138"
    legacyId: string,        // createIdentifierString(), e.g. "VST3-UniFlange-753847fd-ad82305"
    format: 'VST3' | 'VST',  // 'CLAP' later, same shape
    name: string, vendor: string, version: string,
    rawCategory: string,     // PluginDescription::category, untouched
    isInstrument: boolean,
    numInputs: number, numOutputs: number,
    fileOrIdentifier: string, fileTime: number,   // ms since epoch
  }>,
  failures:    Array<{ format, path, reason, fileTime, firstSeen, lastAttempt, attempts }>,          // P1/P2 list
  quarantined: Array<{ format, uniqueId, deprecatedUid, name, vendor, fileOrIdentifier,
                       phase, context, crashedAt, crashes }>,                                         // P2
}
```

Uid hex is `PluginLoadBreadcrumb::uidHex` (lower case, JUCE `toHexString`), the same form the quarantine uses.
`audio_getScannedPlugins` is unchanged and marked deprecated (engine and manifest comments).

**Identifier lookup** (`PluginRegistry::findPluginByIdentifier`), in order: exact `createIdentifierString()`; a
stableId (any id containing `:`, which JUCE identifiers never do); the P1 legacy `format + uid` fallback.
`AudioGraph::addNode` (every chain and graph insert goes through it) turns a resolvable stableId into the legacy id
before creating the node, so the node's `pluginId` looks exactly like a legacyId insert to the chain payload, the FX
Chain Library and the vendor tags.

**Project save.** `AudioGraph::toJSON` (the only writer of `pluginDescription`) also writes, for each third-party
node (missing placeholders included):

```json
{ "pluginId": "VST3-Pro-C 2-f1a6549f-763029ad", "pluginDescription": "<PLUGIN …/>",
  "stableId": "VST3:763029ad:ee537cab", "familyKey": "fabfilter::proc2" }
```

`fromJSON` is untouched: it ignores both fields and still instantiates from `pluginDescription`.

### `plugin-library.json` (schema 1)

`%APPDATA%\Xleth\plugin-library.json`, the engine's data dir (JUCE `userApplicationDataDirectory` + `Xleth`).
Electron's `userData` is `%APPDATA%\xleth-ui` (or whatever `--user-data-dir` says), so the engine's directory is
used explicitly (`process.env.APPDATA`, falling back to `app.getPath('appData')`). The startup log line confirms it:
`[PluginLib] library file C:\Users\…\AppData\Roaming\Xleth\plugin-library.json (engine data dir; Electron userData is …)`.

```json
{ "version": 1,
  "formatOrder": ["CLAP", "VST3", "VST"],
  "families": {
    "fabfilter::proc2": {
      "favorite": false, "favoritedAt": null,
      "hidden": false,
      "categoryOverride": null,
      "preferredFormat": null,
      "frecency": { "score": 1, "updatedAt": 1794467754616 },
      "uses": 1, "lastUsedAt": 1794467754616 } } }
```

- Stock effects are families keyed `xleth::<stockId>` (e.g. `xleth::compressor`).
- Single writer (Electron main). Writes are debounced 500 ms, go to `plugin-library.json.tmp` and are then renamed,
  and are flushed synchronously in `before-quit`.
- Invalid JSON is moved aside to `plugin-library.json.corrupt-<ms>` and the store starts empty. A file with a newer
  schema is read but never written. Bad records are sanitised on load: unknown formats, non-category ids,
  negative scores and keys without `::` are dropped or reset.
- Why main and not `localStorage`: one writer, it survives renderer reloads and HMR, the file can be inspected next
  to `plugin-cache.xml`, and it is not tied to a Chromium storage partition. The reasoning is in the header comment of
  `electron-main/pluginLibrary.js`. Favorites and frecency never go into project files or `localStorage`.

### Main-process API and transport

The same pattern as `fx-chains.js` / `knob-presets.js`: `ipcMain.handle('xleth:pluginLibrary:<name>')` registered by
`pluginLibrary.init()` in `main.js`, and an explicit `window.xleth.pluginLibrary` namespace in `preload.js`. It is
not an engine RPC and not in the manifest.

| preload method | channel | returns |
|---|---|---|
| `getLibraryMeta()` | `xleth:pluginLibrary:getLibraryMeta` | the whole document (copy) |
| `setFavorite(familyKey, bool)` | `…:setFavorite` | the family record (`favoritedAt` = now / null) |
| `setHidden(familyKey, bool)` | `…:setHidden` | the family record |
| `setCategoryOverride(familyKey, categoryId \| null)` | `…:setCategoryOverride` | the family record |
| `setPreferredFormat(familyKey, 'CLAP' \| 'VST3' \| 'VST' \| null)` | `…:setPreferredFormat` | the family record |
| `recordKeptUse(familyKey, ts)` | `…:recordKeptUse` | the family record (`uses+1`, `lastUsedAt`, frecency) |

Invalid arguments reject (`invalid familyKey`, `invalid format`, `invalid categoryId`).

### Family key

`familyKey(vendor, name) = norm(vendor) + '::' + norm(name)`. `norm`:

1. NFKD, drop combining marks (U+0300–036F, U+1AB0–1AFF, U+1DC0–1DFF, U+20D0–20FF, U+FE20–FE2F), lower-case.
2. Split into words on every non-letter/non-digit.
3. Drop trailing `vst3`, `vst2`, `vst`, `clap`, `x64`, `64bit` and the pair `64 bit` (which covers `(x64)`,
   `64-bit` and `(VST3)`). The last remaining word is never dropped.
4. Vendor only: `.` is removed before the split (`S.A.` → `sa`). Trailing `llc inc ltd gmbh co corp sa ab oy bv
   srl pty` are dropped the same way.
5. Join the remaining words.

`ui/src/plugins/familyKey.js` and `engine/src/audio/PluginIdentity.cpp` implement it twice, because the engine writes
it into project files. Both run the same 14 exact-key vectors (`familyKey.test.js`, `test_plugin_identity.cpp`). On
the real library, the keys the engine wrote into `project.json` equalled the renderer's for all three saved nodes.
Families are never merged on name alone. A normalised name under two different normalised vendors is logged as
`[PluginLib] vendor near-miss: "<name>" under "<vendor>" / "<vendor>" - kept as N families`.

### Taxonomy

`CATEGORIES` (display order): `dynamics` Dynamics, `eq-filter` EQ & Filter, `distortion` Distortion, `modulation`
Modulation, `delay` Delay, `reverb` Reverb, `pitch` Pitch, `spatial` Spatial, `utility` Utility, `analysis`
Analysis, `unsorted` Unsorted.

`categorize({ rawCategory, name, format }) → { categoryId, source }`. `rawCategory` is split on `| ; , /`; each
segment is one phrase. These segments are ignored: `fx effect audio-effect instrument stereo mono mastering tools`.
Phrases match keywords on whole words, and the first category in this priority order wins:

| priority | category | keywords |
|---|---|---|
| 1 | reverb | reverb, **verb** (added, see deviation 4) |
| 2 | delay | delay, echo |
| 3 | pitch | pitch, pitch shift, harmonizer, pitch correction, tuning |
| 4 | distortion | distortion, saturation, overdrive, bitcrush, lofi, amp |
| 5 | modulation | modulation, chorus, flanger, phaser, tremolo, vibrato, rotary, ring |
| 6 | dynamics | dynamics, compressor, limiter, gate, expander, transient, de-esser |
| 7 | eq-filter | eq, equalizer, filter |
| 8 | spatial | spatial, surround, panner, imager, widener, stereo-image |
| 9 | analysis | analyzer, meter, spectrum, analysis |
| 10 | utility | utility, restoration, gain, tools |

If no declared token matches (VST2's JUCE categories are `Effect`, `Synth`, …), the same table is tried on the
name split on CamelCase (`ValhallaVintageVerb` → `valhalla vintage verb`), and the source is `name-guess`.
Otherwise the result is `unsorted` with source `none`. In the store, a family takes, in order: a user override
(`override`); the first variant in format order that **declares** a category (so a VST2 build inherits its VST3
sibling's); a name guess on the active variant.

**Stock catalog.** `EFFECT_CATEGORIES` keeps exact membership, takes `id` and `label` from `CATEGORIES`, and only
lists categories with stock members: Dynamics (11), EQ & Filter (2), Distortion (3), Modulation (5), **Delay (1)
`delay`**, **Reverb (1) `reverb`**, Pitch (1), Utility (2). The old Time category split by function: `delay` is a
delay line (XlethDelayEffect), `reverb` is a reverberator (XlethReverbEffect).

### Frecency

```js
FRECENCY = { halfLifeDays: 14, keptAfterMs: 20000, goldTopN: 8, goldMinScore: 2.5, frequentTopN: 12, recentTopN: 10 }
```

- A kept use applies `score = score * 0.5 ** (Δdays / 14) + 1`, written by main. `electron-main/pluginLibrary.test.js`
  pins main's formula and half-life to the renderer's. Reading applies the same decay up to now.
- A use is **kept** when the insert survives 20 s or is still present at a project save, whichever comes first. It
  is recorded once per insert.
  - Chain mode: `nodeKey = chain:<key>:<nodeId>`. The existence check asks the engine for the chain (same `nodeId`,
    and the same `pluginId` unless the insert was by stableId).
  - Graph mode: `nodeKey = graph:<track>:<effectInstanceId>`. The check looks in that track's `graphState`.
- The family key resolves lazily when the use is kept (stock id → `xleth::<id>`; legacyId/stableId → the library
  entry).
- A project load cancels every pending insert. Project load, FX Chain Library load, preset application and graph
  undo/redo never call the two hooks.
- Tiers are ranked by current score over non-hidden, non-instrument families. **Gold**: the top 8 with score ≥ 2.5;
  ranks 1–3 get `goldRank`. **Frequent**: the top 12 with score ≥ 1. **Recent**: the top 10 by `lastUsedAt`.

### Store and selectors (`ui/src/stores/pluginLibraryStore.js`)

`usePluginLibraryStore` (zustand, like `vstStore`). `load()` (concurrent callers share one load) → `status`,
`entries`, `failures`, `quarantined`, `meta`, `nearMisses`, and derived:

| selector | contents |
|---|---|
| `families` | non-hidden, non-instrument families (stock + third-party), alphabetical |
| `byCategory(id)` | `families` in that category, alphabetical; never sorted by usage |
| `favorites` | favorite families by `favoritedAt` (oldest first) |
| `frequent` / `recent` | `rankFrecency` lists |
| `hiddenFamilies`, `instruments`, `duplicates` (more than one variant), `failures`, `quarantined` | as named |
| `search(query, limit?)` | fuzzy, see below |
| `getFamily`, `familyKeyForPluginId`, `resolveFamilyKey` | lookups |
| `setFavorite`, `setHidden`, `setCategoryOverride`, `setPreferredFormat`, `recordKeptUse` | call main, merge the returned record |
| `report()` | devtools summary (`window.__xlethPluginLibrary.getState().report()`) |

`Family = { familyKey, displayName, vendor, isStock, stockId, isInstrument, categoryId, categorySource, variants,
active, pluginId, favorite, favoritedAt, hidden, tier, goldRank, score, uses, lastUsedAt }`. `active` is the
`preferredFormat` variant if present, otherwise the first by `formatOrder`. Instruments are excluded from every FX
selector and from tier ranking.

**Search.**
- Haystack: displayName, vendor, category label and formats, lower-cased once per derive.
- Each query term scores the best of: haystack prefix (100 + 2n), word start (80 + 2n), substring (50 + n), scattered
  subsequence (10 + 20·n/span + 2 per word-start hit). Every term must match.
- Favorite and frecency add at most 10 % of the text score (`SEARCH_BONUS_CAP`).
- Ties fall back to the precomputed alphabetical position.
- Benchmark (vitest, 1,026 families, 8 queries × 20 runs): **median 0.07 ms, p90 0.10–0.17 ms**; the limit is 5 ms.
  The first version sorted ties with `localeCompare` and had a 10 ms p90; the precomputed order fixed it.

Module exports besides the store: `trackKeptInsert`, `flushKeptInsertsForSave`, `cancelKeptInserts`,
`buildFamilies`, `buildSearchIndex`, `searchFamilies`, `toLegacyPluginList`, `toLegacyFailureList`.

`vstStore.fetchPlugins` / `fetchFailed` now call `pluginLibraryStore.load()` and map entries/failures to the exact
old payload (`id = legacyId`, `category = rawCategory`, `filePath = fileOrIdentifier`, `hasEditor: true`, same
order). They fall back to `getScannedPlugins` / `getFailedPlugins` only if the library RPC is missing.

### Smoke results

**How they were run.**
- The real Electron app from the worktree, launched in **dev mode** through Playwright `_electron`:
  `main.js --user-data-dir=<scratch>` with `XLETH_STRICT_IPC=1`.
- Vite on :5173 served the worktree's `ui/`.
- The freshly built `bridge/build/Release/xleth_native.node` ran against the real `%APPDATA%\Xleth`, which was
  backed up first.
- A scratch project was created through the Welcome window.
- Dev mode is what lets `page.evaluate(() => import('/src/stores/effectChainStore.js'))` return the app's **own**
  store instance, so inserts went through the real `addEffect` choke point and engine.
- Afterwards `%APPDATA%\Xleth` was restored: `plugin-cache.xml` SHA-256 is identical to the backup
  (`3a216195…`), and the smoke's `plugin-library.json` and `plugin-scan-failures.json` were removed.

1. **PASS. Unit tests.**
   - `familyKey.test.js` 25/25, `pluginTaxonomy.test.js` 16/16, `frecency.test.js` 15/15 (decay math, the 2.5
     threshold, audition, save-before-20 s, project-load cancel).
   - `electron-main/pluginLibrary.test.js` 9/9 and `pluginLibraryStore.test.js` 14/14.
   - Search benchmark: **1,026 families, median 0.07 ms, p90 0.10–0.17 ms** (limit 5 ms).
   - C++ `test_plugin_identity`: passed, the same vectors as JS. `test_plugin_binary_inspector` still passes.
2. **PASS. `pluginLibraryStore.report()` on the real library.**
   - **The user's cache (22 VST3).** 48 families: 22 third-party and 26 stock. **0 multi-variant families**, because
     the cache holds no VST2. Name-guess 2 (`TAL-Chorus-LX` → modulation, `TAL Reverb 4 Plugin` → reverb, both
     `Fx` only). Unsorted 1 (`UniFlange`, `Fx` only). Near-misses 0.
     Histogram (FX families, stock included): dynamics 18, eq-filter 6, distortion 4, modulation 6, delay 3,
     reverb 7, pitch 1, spatial 0, utility 2, analysis 0, unsorted 1.
   - **A full scan of the default VST3 + VST2 folders** (same session, then restored). 317 files in 213.6 s,
     22 failures (as in P3). 301 entries → **276 families** (250 third-party + 26 stock): 227 FX families,
     **49 instruments** (excluded from FX selectors), 0 hidden.
   - **51 multi-variant families.** 48 are `VST3+VST`, for example `kilohearts::carveeq`, `kilohearts::disperser`,
     `kilohearts::faturator`, the whole kHs line and `spectrasonics::keyscape`, all with VST3 active by
     `formatOrder`. 2 are `VST+VST` (`imageline::flstudiovsti`, `…multi`). 1 is `VST3+VST3`
     (`alloyaudio::alloysampler`); see Found, not fixed.
   - **Vendor near-miss log lines: none.** No normalised name appears under two normalised vendors on this machine,
     so the console printed no `[PluginLib] vendor near-miss` line. The rule is covered by the unit test.
   - **Category histogram (FX families, stock included):**

     | dynamics | eq-filter | distortion | modulation | delay | reverb | pitch | spatial | utility | analysis | unsorted |
     |---|---|---|---|---|---|---|---|---|---|---|
     | 39 | 35 | 16 | 21 | 8 | 16 | 15 | 11 | 3 | 4 | **59** |

     **name-guess 10**: EchoBoy → delay, FilterFreak1/2 → eq-filter, JUNO-60 CHORUS / Phaser-DDL / TAL-Chorus-LX →
     modulation, kHs Gain → utility, kHs Gate / kHs Trance Gate → dynamics, TAL Reverb 4 Plugin → reverb.
     **Unsorted 59**: mostly VST2 builds whose JUCE category is `Effect` and whose name has no keyword (SoundToys
     ×17, Lexicon ×7: `LexHall`, `LexPlate`, `LexRoom` and others), VST3s that declare only `Fx`, and VST3s with
     unlisted words (`Fx|Mastering`, `Fx|Vocals`, `Fx|Guitar`, `Fx|Channel Strip|Tools`).
3. **PASS. Kept use.**
   - Inserted UniFlange (chain mode, by legacyId) at t=0. At 10 s `plugin-library.json` had no record for it. At 20 s
     main logged `[PluginLib] kept use echelon::uniflange: uses=1 score=1.000`, and the file then held
     `"uses": 1, "frecency": { "score": 1, … }`.
   - **Audition:** FabFilter Micro, inserted at t≈0 and deleted 1.6 s later, has **no record** after 23 s. The
     renderer logged `[PluginLib] insert chain:1:4 (…) not kept (timer)`.
   - **Save before 20 s:** Pro-C 2, inserted then saved 1.3 s later through `flushKeptInsertsForSave()` (what
     `XlethRoot`'s Save calls) + `project.save()`, gave `{flushed: 1}` and `uses: 1` immediately.
4. **PASS. Insert by `stableId` and by `legacyId`.** TAL-Chorus-LX was inserted with
   `addEffect(key, "VST3:65b7c2a3:4da53878")` and UniFlange with its legacyId. The engine chain shows both
   `missing:false, crashed:false`, and the stableId node carries the legacy `pluginId`
   `VST3-TAL-Chorus-LX-7d6827fd-65b7c2a3`. The stableId insert was also counted as a kept use
   (`taltoguaudioline::talchoruslx`, uses 1).
5. **PASS. Project JSON.**
   - The saved `project.json` has `stableId` + `familyKey` on all three third-party nodes, for example
     `{"pluginId":"VST3-Pro-C 2-f1a6549f-763029ad","stableId":"VST3:763029ad:ee537cab","familyKey":"fabfilter::proc2"}`.
   - The engine-written `familyKey` equals the renderer's for all three.
   - **Old project:** a copy with both fields stripped (`"stableId"` absent from the file) loaded with
     `project.load → true`. All three nodes came back `missing:false, crashed:false`, `getMissingPlugins` returned
     `[]`, and the pending-insert list was emptied by the load.
6. **PASS. Stock menu.** `buildEffectChainMenuItems` (the menu `EffectChainPanel` and `DeviceChain` render) gives
   `Dynamics (11), EQ & Filter (2), Distortion (3), Modulation (5), Delay (1), Reverb (1), Pitch (1), Utility (2),
   VST3 Plugins (n)`. The 26 stock effects are identical in membership and order to `EFFECT_CATEGORIES` at
   `a8496ef`, with Time → Delay + Reverb.

Also run:
- **`build.bat all` → `[build.bat] all OK (bridge + engine + ui)`.**
- `bridge/test_rpc_manifest.js`: **357/357**.
- `generate-rpc-registries.js --check`: clean.
- Full vitest: **5463 passed, 2 skipped, 1 failed**. The failure is `MangleSection.test.js`, pre-existing; see Found,
  not fixed.
- eslint on every touched UI file: clean.

### Deviations

1. **Branch / worktree.** The work is in the P3 worktree on a new branch `feat/plugin-library` (from
   `feat/vst2-fst`). It is not on `ui-rebuild/phase-0`: P4 builds on P3, which only exists there, and the main
   checkout carries another session's uncommitted export WIP.
2. **The family key is implemented in C++ as well as JS.** The engine writes `familyKey` into project files, so it
   needs the normaliser too. Both sides are pinned by the same vectors. Known gap: characters outside the BMP are
   separators in C++ but may be letters in JS.
3. **`AudioGraph::addNode` canonicalises a stableId to the legacy id.** Without that, a stableId insert would put a
   new id shape on the node and in the FX Chain Library and every `plugin.id === pluginId` lookup. Instantiation is
   unchanged.
4. **`verb` added to the reverb keywords.** The required `ValhallaVintageVerb → reverb (name-guess)` cannot match a
   whole word otherwise. `Springverb`-style compounds still do not match.
5. **Taxonomy word matching is CamelCase-aware for names** (needed for `EchoBoy`). The ignored-token list applies to
   declared categories only, so `tools` in a *name* can still reach utility.
6. **A family's category prefers any variant that declares one** over a name guess on the active variant. This is
   why a VST2 build inherits its VST3 sibling's category.
7. **Stock families use `categorySource: 'declared'`.** Their membership is declared by us.
8. **Kept-use timestamp** = the insert time, not the 20 s check time.
9. **Autosave is not a flush point.** Only the three explicit save paths in `XlethRoot.jsx` flush. Autosave runs in
   main every ≥ 1 min, so the 20 s timer almost always fires first.
10. **`vstStore` now reads through the library**, mapped to the identical legacy payload. `getScannedPlugins` and
    `getFailedPlugins` stay as fallbacks, so P5 still has one consumer to remove.
11. **Extra fields on `Family`:** `stockId`, `isInstrument`, `pluginId`, `uses`, `favoritedAt`, plus a debug
    `report()` and `window.__xlethPluginLibrary`. None is rendered.
12. **Smoke 2 also ran a full scan of the default folders**, restored afterwards. The user's cache has no VST2, so
    the cross-format pairs only show up after a scan.

### Found, not fixed

- **Unsorted is large on a real library (59 of 227).** Lexicon (`LexHall`, `LexPlate`, `LexRoom`, `LexChamber`),
  SoundToys, and VST3 tags such as `Mastering`, `Vocals`, `Guitar` and `Channel Strip` have no keyword. Candidates for
  P5 or a table revision: `hall`, `plate`, `room`, `chamber` → reverb; `channel strip` → dynamics; also
  `flange`/`flanger` stems (stock-name `UniFlange` is unsorted as a third-party plugin).
- **Same-format pairs inside one family:** `alloyaudio::alloysampler` (two VST3 entries) and the FL Studio VSTi
  wrappers (two VST2 entries). `active` takes the first by format, and `preferredFormat` cannot choose between two
  variants of the same format.
- **The legacy `nodeGraphStore.addEffect`** (`NodeEditor.jsx`) inserts without kept-use tracking. It is outside the
  two named choke points and slated for removal in P5.
- **`MangleSection.test.js` fails in this worktree only.** `core.autocrlf=true` checks out `mangleModes.js` as CRLF,
  and the test regex needs `\n\n`. It is unrelated to P4.
- **VST3-only labels** listed in P3 (`VST3 Plugins (n)`, scan hints) are unchanged (P5).

### Not done (out of scope by instruction)

- No UI, layout or component changes. Nothing reads the new store visibly.
- Project instantiation is unchanged: `fromJSON` ignores `stableId`/`familyKey`.
- Families are never auto-merged by name; category lists are never sorted by usage.
- Favorites and frecency are not in project files or `localStorage`.
- No new npm dependencies. The engine RPC goes through `ui/rpc-manifest.js`.
- Chain-mode undo is not touched. The audio thread / `processBlock` is not touched.
- Nothing merged or pushed.

---

## P5 — Plugin browser UI

Branch `feat/plugin-library` in the worktree `C:\Users\Krasen\Desktop\XLETH-vst2` (P5 builds on P4, which only exists
there; the main checkout still carries another session's export WIP). Commits: `71f337c` (code), `674d0e7` (fixes found
by the smoke), then this section. Not merged, not pushed.

### What changed, in one paragraph

Every audio "add effect" surface now opens one search-first popover, `PluginBrowser`, built on `pluginLibraryStore`
(P4): the Devices chain's "Drop effects here", `EffectChainPanel`'s "+", the FX Graph's canvas right-click / Add node,
and the legacy `NodeEditor`'s pane right-click. Stock and third-party effects are one list of families; the search
field has focus on open; a rail picks what an empty query lists. The VST3-only scan panel in Settings > Plugins is
replaced by `PluginManager` (folders per format, scan with progress, Problems grouped by meaning, duplicates, hidden,
instruments). A favourite is the user's star (accent); "gold" is earned by kept use and drawn with its own fixed-hue
tokens. The old menu builders, the stale `NodeEditor` category list, `VstBrowser`, `ScanProgressBar` and the
`audio_getScannedPlugins` RPC are gone.

### Components

| file | role |
|---|---|
| `ui/src/components/plugins/PluginBrowser.jsx` (+ `.module.css`) | the popover: header (field + count), rail, windowed list, footer, row context menu |
| `ui/src/components/plugins/pluginBrowserModel.js` | pure view model: rail, lists per rail row, format chip, match ranges, windowing, placement |
| `ui/src/components/plugins/PluginManager.jsx` (+ `.module.css`) | Settings > Application > Plugins: Folders, Scan, Problems, Duplicates, Hidden, Instruments |
| `ui/src/components/plugins/pluginManagerModel.js` | failure grouping, reason text, format choices, scan summary, refusal text |
| `ui/src/plugins/pickInsert.js` | `pluginIdForPick(family, variant)`: stock id, else the variant's legacy id |
| `ui/src/plugins/pluginManagerNav.js` | "Manage plugins…" → Settings > Plugins (optionally a section); consumed once |
| `ui/src/plugins/engineStopNotice.js` | the runtime engine-death toast (E) |
| tests | `components/plugins/__tests__/PluginBrowser.test.jsx` (18), `PluginManager.test.jsx` (5), `plugins/engineStopNotice.test.js` (2), `GraphStatePreviewAddMenu.test.tsx` rewritten (14) |

**Entry points.** All four render `<PluginBrowser anchor anchorEl? onPick(family, variant) onClose actions? />`.
`onPick` gets the family and its active variant (`null` for stock); the caller inserts `pluginIdForPick(...)` through
its existing path (`effectChainStore.addEffect`, `addGraphEffectNodeForTrack` via `onAddEffectNode`,
`nodeGraphStore.addEffect`), so P4's kept-use tracking is unchanged. The FX Graph passes its modulators as `actions`.

**Rail.** In order: (FX Graph only: Modulators heading + Macro / Envelope / LFO / Sidechain input, divider), ★ Favorites
(count; when empty, the hint "Star a plugin to pin it here"), Frequent, Recent, divider, one row per category with a
non-zero count (stock + third-party merged, alphabetical, Unsorted last), divider, Vendors (collapsible, alphabetical,
per-vendor counts, stock = XLETH), All (count). Empty sections are hidden except Favorites. Opens on Favorites if any,
else Frequent if any, else the first category. A rail row that empties (its last member hidden) falls back to that rule.

**List.** 28px rows: star · name (search hits in semibold) · gold ◆ · vendor (muted; stock = "XLETH") · format chip
(Plex Mono, `VST3` / `VST2` / `CLAP`, JUCE's `VST` shown as `VST2`; only for a multi-variant family or a non-default
pick). Single click inserts; the star toggles without inserting. Any non-empty query searches every family with
`pluginLibraryStore.search` and ignores the rail (unsorted `name-guess` / `none` entries included). Unsorted shows the
hint row "No category declared — right-click → Move to… to file these." Past 300 rows the list is windowed (fixed
28px rows, 8 rows overscan, scroll position read once per animation frame); no windowing library was added.

**Row context menu** (kit `TrackContextMenu`): Add to / Remove from Favorites · Move to category ▸ (every category,
the current one checked, then "Reset to automatic", enabled only for an override) · Use format ▸ (one per variant, only
with more than one) · Hide · Show in Explorer (third-party only; the existing `shell.showItemInFolder` IPC).

**Empty states.** No third-party plugins at all: "No third-party plugins yet" + "Manage plugins…" button under the
list. No search results: "No match for “…”" + a "Manage plugins…" link. Footer: "Manage plugins…" and, when there are
failures or quarantined plugins, "N plugins couldn't load", which opens the Manager at Problems.

**PluginManager.**
1. **Folders**: every registered format from `audio_getPluginSearchPaths` (VST3 and VST2 today), defaults read-only
   with "Use default folders", added folders with remove, "Add <format> folder…" (the app's folder picker; the native
   dialog `xleth:dialog:addVstSearchPath` is its fallback). A refusal (`scan-in-progress`, …) shows inline.
   The P1 one-shot migration of the pre-P1 `localStorage` VST3 list moved here unchanged.
2. **Scan**: "Scan for changes" (incremental, primary), "Full rescan", "Cancel" while scanning; progress done / total,
   the current file, unchanged and new-failure counts; `audio_getScanProgress` is polled every 300 ms during a scan and
   every 2 s otherwise, only while the page is open; the scanning → idle edge reloads `pluginLibraryStore`.
3. **Problems**: Misbehaved (`crash`, `timeout`, `exception`, `no-types-found`; Retry each + Retry all →
   `audio_retryFailedPlugins(paths)`), Can't load (`not-64bit`, `arm64`, `no-entry-point`, `not-a-binary`,
   `unreadable`, `unknown-format`; explanation only, Retry for `unreadable`; 32-bit reads "32-bit plugin — XLETH is
   64-bit only."), Quarantined ("Allow again" → `audio_unquarantinePlugin`).
4. **Duplicates**: each multi-variant effect family (instruments left out) with a format Select (`setPreferredFormat`).
5. **Hidden**: hidden families with Unhide.
6. **Instruments**: the count, and "Instrument hosting isn't supported yet — these are hidden from effect lists."

**E. Engine-death notice.** P2 surfaced the crash on the NEXT launch (a toast after the engine quarantined the plugin)
but the run-time error — every pending and later RPC rejecting with "XLETH's engine stopped while loading <name> by
<vendor> (…)" — reached only `console.warn`. The three insert paths now hand their errors to `engineStopNotice`, which
shows one error toast through the existing `ToastProvider` (XlethRoot registers `showToast`): "XLETH's engine stopped
while loading <name> by <vendor>. Restart XLETH to keep working; the plugin will be quarantined." Shown once per plugin.

### Deleted

| what | where | references before deleting |
|---|---|---|
| `buildEffectChainMenuItems` | `components/mixer/EffectChainPanel.jsx` | EffectChainPanel, DeviceChain, GraphAddMenu, one test → all migrated |
| `buildEffectPickerGroups`, `filterEffectPickerGroups`, `countEffectPickerOptions`, `sortRackVstPlugins`, `formatVstPluginLabel`, `NO_SCANNED_PLUGINS_LABEL`, `VST_GROUP_LABEL` | `components/mixer/effectCatalog.js` | GraphAddMenu + `effectCatalog.test.js` → migrated / rewritten |
| `buildGraphAddMenuItems`, `resolveEffectSelection` | `windowing/panels/fxgraph/GraphAddMenu.tsx` | GraphStatePreview → new props |
| the stale category list (still had "Time") | `components/mixer/NodeEditor.jsx` | its own add menu → PluginBrowser |
| `VstBrowser.jsx`, `VstBrowser.module.css`, `__tests__/VstBrowser.searchPaths.test.jsx` | `components/mixer/` | SettingsPanel → PluginManager; the test → `PluginManager.test.jsx` |
| `ScanProgressBar.jsx` (`useScanProgress` absorbed into PluginManager) | `components/mixer/` | VstBrowser only |
| `audio_getScannedPlugins` | `ui/rpc-manifest.js`, generated `XlethRpcExports.inc` / `XlethRpcDispatch.inc`, `Audio_GetScannedPlugins` in `XlethEngineService.cpp`, `PluginRegistry::getPluginListAsJSON` | only `vstStore`'s fallback; no engine test, bridge test or tool called it |

**`vstStore` was NOT deleted.** Five components still read its `plugins` list to name a chain node or tag its vendor
(EffectDevice, EffectModule, InsertList, FxChainMenuLayer, FxGraphPanel). It is now a read-only adapter that mirrors
`pluginLibraryStore.plugins` (subscribe); `failedPlugins`, `browserOpen`/`openBrowser`/`closeBrowser` and both RPC
fallbacks are gone. `audio_getFailedPlugins` stays in the engine and manifest (the brief only named the scanned list).

**Strings.** User-facing: Settings' Plugins summary ("Scan and manage VST3 plugins" → "Plugin folders, scanning,
problems and duplicates"), the section title "VST3 plugin library" (gone with VstBrowser), "VST3 Plugins (n)" and
"No plugins scanned - scan VST3 plugins in Settings" (gone with the builders), "Add VST3 Search Folder" / "…scan for
VST3 plugins." / "Add a VST3 search folder" / `aria-label="VST3 plugins"` (gone with VstBrowser), the native dialog
title "Add VST3 Search Path" → "Add plugin folder", and the standalone splash fallback "Scanning VST3 plugins…" →
"Scanning plugins…". Comments listed in P3: MissingPluginsDialog, chainDocument, chainLibrary, GraphAddMenu, vstStore,
preload, `electron-main/vst3.js`.

### Tokens

Gold is the ONE exception to "derived from `--theme-accent`": a fixed hue (~45°) whose lightness and chroma are tuned per
ramp, so it reads as gold whatever accent the user picks. Defined in the ramp table (`theming/tokens/neutralRamp.ts`,
with the explanation), emitted by `deriveTheme` (`derivation.ts`), catalogued (`catalog.ts`, Foundations / ui-semantic),
aliased for the kit in `ui-kit/tokens.css` (`--ui-plugin-gold*`). Components read them through CSS variables only.

| token | dark (Default, Warm, Cool) | light | high contrast |
|---|---|---|---|
| `--theme-plugin-gold` (edge, ◆) | `#D3AD3C` (HSL 45 63 53) | `#84660B` (HSL 45 85 28; 4.4:1 on g1) | `#F5C73D` (HSL 45 90 60) |
| `--theme-plugin-gold-muted` (sweep tail) | `#8A7842` | `#A68D3F` | `#B8952E` |
| `--theme-plugin-gold-wash` (ranks 1–3) | `rgba(211, 173, 60, 0.06)` | `rgba(196, 152, 28, 0.10)` | `rgba(245, 199, 61, 0.08)` |

`themes.test.ts` asserts, for all five shipped themes: gold ≥ 3:1 on g0–g3, HSL hue 40–50°, the value equals its ramp
row, and the wash is an `rgba`. Motion: `--mo-shine` in `ui-kit/motion.css` (Flat 0 ms, Smooth / Lively 600 ms, and 0
under `prefers-reduced-motion: reduce` even when the user told the tier not to follow the system). The sweep is
`[data-mo-shine]:hover::after { animation: mo-shine-sweep var(--mo-shine) var(--mo-ease-out) 1 both }`: one pass of
`translate` per hover, never idle, never looping; Flat's kill switch also zeroes it.

### Keyboard map

| key | where | does |
|---|---|---|
| (any printable key) | anywhere in the popover | goes to the search field |
| ↑ / ↓, PageUp / PageDown | field / list | move the selection (1 / 10) |
| Enter | field / list | insert the selected row, or the top row |
| Tab / Shift+Tab | anywhere | toggle the keyboard between the list (driven from the field) and the rail |
| ↑ / ↓ | rail | move the rail cursor; an item is selected as the cursor reaches it |
| → / ← | rail, on Vendors | expand / collapse |
| Enter / Space | rail | an item: back to the list; Vendors: toggle; a modulator: add it |
| ContextMenu / Shift+F10 | list | the row menu for the selected row |
| Esc | anywhere (row menu open: closes the menu) | close |

`role="combobox"` field with `aria-activedescendant` into a `role="listbox"` list of `role="option"` rows
(`aria-selected`); the rail is a second listbox. The keyboard row carries the 1px selection outline. Closing from the
keyboard (Enter, Esc) skips the exit fade; a mouse pick keeps the tier's exit.

### Smoke results

**How they were run.**
- The real Electron app from the worktree in **dev mode**, launched through Playwright `_electron` with
  `main.js --user-data-dir=<scratch>` and `XLETH_STRICT_IPC=1`; Vite on :5173 served the worktree's `ui/`
  (`launch.json` `vite-vst2-dev`). A fresh project was created through the Welcome window each launch.
- The bridge was freshly built (`build.bat all`, `.node` newer than every engine edit).
- `%APPDATA%\Xleth` was backed up first (it held only `plugin-cache.xml`, 22 VST3). Afterwards `plugin-cache.xml` was
  restored (SHA-256 `3a216195…`, identical to before) and the smoke's `plugin-library.json`,
  `plugin-scan-failures.json` and `plugin-settings.json` were moved out to the session scratchpad.
- Timing is measured in the page: `performance.now()` at the Enter keydown (capture phase), then a MutationObserver
  for the popover's removal and for the new device in the chain, and the next `requestAnimationFrame`.
- Screenshots are in the session scratchpad (`smoke/shots/`); the ones referenced below were sent with the report.

1. **PASS. Four entry points, "pro q" + Enter.** In every case the field had focus on open, the top result was
   `Pro-Q 4 | FabFilter` (the installed Pro-Q), Enter inserted it and closed the popover.

   | entry point | inserted (engine) | Enter → popover gone |
   |---|---|---|
   | Devices chain, "Drop effects here" (master) | `getMasterEffectChain` → `VST3-Pro-Q 4-a3607a0f-beb1ab47`, `missing:false`, `crashed:false` | **4.2 ms**; the placeholder device painted at 5.5 ms; open took 41–53 ms |
   | EffectChainPanel "+" (track 1) | `getEffectChain(1)` → `VST3-Pro-Q 4-…` | **3.1–3.4 ms** |
   | NodeEditor pane right-click (track 1) | `getEffectChain(1)` → a second `VST3-Pro-Q 4-…` | **1.8–1.9 ms** |
   | FX Graph canvas right-click (track 1, after "Convert chain to FX Graph") | a graph node `Pro-Q 4 · FabFilter` | **2.8 ms** |

   EffectChainPanel and NodeEditor have no mount point in the shipped shell (see Found, not fixed), so the smoke
   mounted the REAL components inside the running app (`import()` of the module, `createRoot` into a fixed host),
   against the app's own stores and engine. The FX Graph rail showed `Macro / Envelope / LFO / Sidechain input`.
   The first run failed: a click on the rail left the field without the keyboard (and Space started the transport);
   fixed in `674d0e7` (Deviations 8).
2. **PASS. Category view, chips.** After a full scan (smoke 7): EQ & Filter (35) lists stock `Xleth EQ`, `Xleth Filter`
   with third-party families alphabetically; `Disperser | Kilohearts | VST3` and `kHs 3-Band EQ … | VST3` carry a chip
   (VST3 + VST2 families), `Chroma | Xynth Audio`, `DeBoom | Eventide` have none; `Carve EQ` shows `VST2` after
   Use format. Every vendor cell starts at x = 751 with or without a chip (it did not before `674d0e7`).
   Screenshot `s2_category_mixed_chip_final.png`.
3. **PASS. Star.** Starring Pro-C 2 set `aria-pressed="true"`, wrote `"favorite": true, "favoritedAt": 1794470648224`
   and it appeared under Favorites (1). The filled star's computed colour is `rgb(51, 206, 214)` = `--ui-value`
   (`#33CED6`), not gold (`rgb(211, 173, 60)`). **After a restart** the browser opened on Favorites with Pro-C 2.
   Screenshots `s3_favorites_star.png`, `s5_gold_sweep_midway.png` (the filled accent star beside gold rows).
4. **PASS. Gold.** With the app closed, `plugin-library.json` got scores 5 / 4 / 3 for `fabfilter::proc3`,
   `fabfilter::prol2`, `fabfilter::prog`. Frequent: Pro-C 3, Pro-L 2, Pro-G, each with `data-gold`, `goldRank` 1 / 2 / 3,
   `box-shadow: rgb(211, 173, 60) 2px 0 0 0 inset`, the wash `linear-gradient(rgba(211, 173, 60, 0.06) …)` and the ◆.
   Dynamics (39) stays alphabetical: `… Pro-C 2, ◆ Pro-C 3, Pro-DS, ◆ Pro-G, ◆ Pro-L 2, Pro-MB …`.
   Screenshots `s4_gold_frequent.png`, `s4_gold_category_dynamics.png`.
5. **PASS. Shine.** Motion tier Smooth (the default). Hovering a gold row: `getAnimations({subtree:true})` →
   `mo-shine-sweep` on `::after`, 600 ms, 1 iteration, `running` at 250 ms, `finished` at 950 ms and still `finished`
   (no new animation) at 2 450 ms. With `prefers-reduced-motion: reduce` emulated: the tier in force became `flat`,
   `--mo-shine` computed `0ms`, and a hover gave a 0 ms animation.
6. **PASS. Context menu, persisted.** The menu on Carve EQ read `Add to Favorites, Move to category, Use format, Hide,
   Show in Explorer`. Use format ▸ VST2 on Carve EQ, Move to category ▸ Modulation on the third-party UniFlange
   (Echelon, Unsorted), and Hide on FabFilter Micro were written (`preferredFormat: "VST"`,
   `categoryOverride: "modulation"`, `hidden: true`) and **after a restart**: Carve EQ shows `VST2`, `echelon::uniflange`
   is `modulation` with source `override`, Micro is gone from search, and Settings > Plugins > Hidden lists
   `Micro FabFilter [Unhide]`. Screenshot `s6_manager_hidden_after_restart.png`.
7. **PASS. Plugin Manager.** Reached from the browser's footer ("Manage plugins…" closes the popover and opens
   Settings > Plugins). Folders lists VST3 and VST2 (JUCE's `VST`) with their defaults. Fixtures in a scratch VST2
   folder (set through `audio_setPluginSearchPaths`): `Old32Fx.dll` (a 32-bit Windows DLL) and `NotAPlugin.dll` (a
   64-bit DLL without a plugin entry point).
   - **Full rescan:** 317 files in 215 s; the page showed `28 / 317`, the current file (`kHs Phase Distortion.dll`)
     and `28 of 317 · 7 new failures` mid-scan (`s7_manager_scanning.png`); 27 failures at the end.
   - **Scan for changes** (incremental): 323 of 323 in 4 s, `296 unchanged`, the 27 known failures skipped.
   - Library afterwards: 298 entries → 274 families, 227 FX, 47 instruments (hidden from effect lists), 50 duplicates,
     reasons `crash 16, timeout 4, exception 1, no-entry-point 3, not-64bit 2, not-a-binary 1`.
   - **Problems (27)** grouped: Misbehaved (21, each with Retry, plus Retry all), Can't load (6, no Retry):
     `Old32Fx.dll` and the user's real `OTT.dll` read "32-bit plugin — XLETH is 64-bit only.", `NotAPlugin.dll`,
     `iZVinyl.dll`, `iZVocalDoubler.dll` read "Not a VST2 binary: the file has no plugin entry point.", `codec.vst3`
     reads "Not a Windows plugin binary …". Quarantined: none on this machine (the group is covered by the unit test).
     `s7_manager_cant_load.png`.
   - **Retry** on `Ample Guitar SC.dll` (crash): `[PluginUI] retry 1: removed 1`, then a 1-file restricted scan
     (`1 of 1 · 1 new failure`); it crashed again and is listed again (P1 semantics: the old entry is removed, so
     `attempts` restarts at 1).
   - The browser footer read "27 plugins couldn't load"; clicking it opened the Manager scrolled to Problems
     (`s7_browser_footer_failures.png`).
8. **PASS. Grep.** `git grep` (excluding `docs/` and `ui/dist/`) for `buildEffectChainMenuItems`,
   `buildEffectPickerGroups`, `buildGraphAddMenuItems`, `resolveEffectSelection`, `VstBrowser`, `ScanProgressBar`,
   `getPluginListAsJSON`, `Audio_GetScannedPlugins`, `audio_getScannedPlugins`, `getScannedPlugins`,
   `NO_SCANNED_PLUGINS_LABEL`, `VST_GROUP_LABEL`, `sortRackVstPlugins`, `formatVstPluginLabel`,
   `filterEffectPickerGroups`, `countEffectPickerOptions`: **0 lines**. `VST3 Plugins`, `scan VST3`,
   `VST3 plugin library`, `VST3 Search`, `VST3 search folder`, `Scanning VST3`: **0 lines**; what is left of "VST3
   plugins" is six engine C++ comments about how VST3 plugins behave.
9. **PASS. Themes.** Frequent with the three gold rows, captured on Light (`--theme-plugin-gold #84660B`, accent
   `#006C71`), High contrast (`#F5C73D`, accent `#33CED6`) and Default (`#D3AD3C`). Gold reads as gold on each; the
   accent is untouched. Screenshots `s9_theme_xleth-light.png`, `s9_theme_xleth-high-contrast.png`,
   `s9_theme_xleth-default.png`.

Also run:
- **`build.bat all` → `[build.bat] all OK (bridge + engine + ui)`**, twice (after `71f337c`'s code and after the fixes).
- `bridge/test_rpc_manifest.js`: **356/356** (357 before; one method removed). `generate-rpc-registries.js --check`: clean.
- Full vitest: **5485 passed, 2 skipped, 1 failed** — the failure is `MangleSection.test.js`, pre-existing (CRLF, P4).
- New / rewritten: PluginBrowser 18, PluginManager 5, engineStopNotice 2, GraphStatePreviewAddMenu 14, effectCatalog 3,
  themes +5 (gold per theme), motion +1 (shine).
- `eslint` on every touched UI file and `stylelint` on `src/**/*.module.css` + `src/ui-kit/**/*.css`: clean.

### Deviations

1. **Branch / worktree.** P5 is on `feat/plugin-library` in the `XLETH-vst2` worktree (P4 lives only there; the main
   checkout carries another session's uncommitted export WIP).
2. **Token names are `--theme-plugin-gold`, `--theme-plugin-gold-muted`, `--theme-plugin-gold-wash`**, not
   `--plugin-gold*`: the theme schema rejects any token without the `--theme-` prefix (`themeSchema.ts`). Components
   read the kit aliases `--ui-plugin-gold*` (`ui-kit/tokens.css`), the same pattern as every `--ui-*` colour.
3. **The UI face is Barlow, not IBM Plex Sans.** The project's face is `--ui-font` (Barlow; DESIGN.md 4) and Plex Sans
   is not bundled. Numerics, counts and format chips use Plex Mono (`--ui-font-mono`) as asked.
4. **The 600 ms shine exceeds the motion budget** (DESIGN.md 27: Smooth ≤ 240 ms, Lively ≤ 400 ms). It is a named
   channel `--mo-shine` (Flat 0, Smooth / Lively 600 ms) that the budget test exempts by name and checks on its own
   (Flat 0, ≤ 600 ms, one iteration, hover only, the reduced-motion guard). The reduced-motion guard lives in
   `motion.css` (the one sheet allowed to mention it), so the sweep stops under the OS setting even when the user
   told the tier not to follow it.
5. **Unsorted is listed last** among the categories, not in its alphabetical place (it is the leftovers, not a category).
6. **FX Graph modulators are rail actions.** The four entry points use the same component and props; the FX Graph also
   passes `actions` (Macro, Envelope, LFO, Sidechain input), drawn at the TOP of the rail (below eleven categories they
   were under the fold) and never searched. A graph that can take modulators but no effect node keeps the kit menu
   with the modulators only.
7. **`vstStore` stays** as a read-only adapter (five components resolve node names / vendors from it); its RPC
   fallbacks and browser state are gone. `audio_getFailedPlugins` stays in the engine and manifest.
8. **`PanelFrame.claimFocus` changed** (outside the files the brief named, but required): its capture-phase mousedown
   focused the panel `<section>` for a press inside a popover portaled from that panel, which took the keyboard from
   the search field. It still claims the panel, but moves DOM focus only for a press inside the section's own DOM.
   The popover root also stops pointer / mouse / key propagation up the React tree (a panel's own key handlers never
   see Backspace typed in the field).
9. **A keyboard close (Enter, Esc) skips the exit fade**; a mouse pick keeps the tier's exit (anti-daw-ui-slop 6.2:
   nothing triggered from the keyboard animates).
10. **Popover corner radius 4px** (DESIGN.md 5: popovers), rows 28px as the brief asks (DESIGN.md's list rows are 24).
11. **The engine-death notice text** is "XLETH's engine stopped while loading <name> by <vendor>. Restart XLETH to keep
    working; the plugin will be quarantined." — it adds what to do, since the engine does not respawn.
12. **Smoke specifics:** folders were set through the RPC (the folder picker is the app's own modal, not driven);
    EffectChainPanel and NodeEditor were mounted in the running app (no shipped mount point); "pro q" found Pro-Q 4
    (installed), not Pro-Q 3.

### Found, not fixed

- **A plugin used once never reaches Frequent.** `rankFrecency` requires `score ≥ 1` and a single kept use decays below
  1 as soon as time passes (Pro-Q 4: `score: 1` written, read back just under 1), so it shows in Recent only. P4
  constants; a `≥ 1 − ε` or `uses ≥ 1` rule would fix it.
- **No shipped mount point for `EffectChainPanel` or `NodeEditor`.** `EffectChainPanel`'s default export is only
  rendered by tests (the app imports its helpers); `NodeEditor` is behind `NodeEditorWindow`, which renders "Legacy Node
  Editor Disabled". Both were migrated as the brief asks; they are dead UI.
- **"Convert chain to FX Graph" labels nodes with the raw legacy id** (`VST3-Pro-Q 4-a3607a0f-beb1ab47`), not the plugin
  name; a node added through the browser is named `Pro-Q 4`. Pre-existing.
- **`audio_getFailedPlugins` has no UI consumer left** (the library carries failures); a candidate for removal like
  `audio_getScannedPlugins`.
- **Video effects keep their own add menu** (`VideoDeviceChain`, kit `TrackContextMenu`); they are not plugins and were
  out of scope. The legacy `.effect-chain-add-menu` rules in `app.css` remain for it.
- **Duplicates cannot choose between two variants of the same format** (P4: `alloyaudio::alloysampler`, the FL Studio
  VSTi wrappers); the format Select offers one choice per format.
- **Unsorted is still large** on a full library (58 of 227 FX families; P4 listed candidate keywords).
- **Not exercised live:** "Show in Explorer" (it would open an Explorer window), "Allow again" (no quarantined plugin
  on this machine; unit-tested), and the run-time engine-death toast (unit-tested against the exact worker message;
  reproducing it needs the P2 crash fixture build).
- **The hint bar shows a row's `title`** (name — vendor and the full path) on hover; long paths are cut by the bar.
- `npm run check:legacy-css` reports `app.css` 62 lines under its baseline in this worktree (unrelated; not updated).
- `MangleSection.test.js` fails in this worktree (CRLF checkout; pre-existing).

### Not done (out of scope by instruction)

- No plugin thumbnails or screenshots; categories and vendors are never sorted by usage; nothing is auto-pinned.
- No idle, looping or pulsing animation; the shine runs on hover only.
- Gold is not an accent rotation; the star never uses gold.
- No canvas UI was replaced with DOM.
- No engine or C++ change beyond removing the dead `audio_getScannedPlugins` RPC (and one header comment).
- No new npm dependency (the list windowing is ~20 lines of fixed-row arithmetic).
- No IPC while typing, scrolling or dragging in the browser: it reads `pluginLibraryStore`.
- Nothing merged or pushed.

---

## P6 — CLAP core

Branch `feat/plugin-library` in the worktree `C:\Users\Krasen\Desktop\XLETH-vst2` (P6 builds on P3–P5, which only exist
there). Commits: `930786f` (CLAP host core), `082d35b` (latency observer, after `test_pdc_stage1` caught the first
version), then this section. Not merged, not pushed. **No GUI (P7), effects only.**

### What changed, in one paragraph

XLETH now hosts CLAP effects through its own JUCE `AudioPluginFormat` / `AudioPluginInstance` adapter, the static library
`xleth_clap_host`, linked by the engine, the scanner and the editor host and registered in all three format managers
(`VST, VST3, CLAP`). A CLAP effect is scanned out of process (the scanner also creates, `init()`s and destroys each
descriptor once, so a plugin that crashes on create is caught there), gets a path-free P4 `stableId`
(`CLAP:<fnv>:<fnv>`), merges into the same family as its VST3/VST2 builds (CLAP active by `formatOrder`), and is inserted,
processed, automated, saved and restored inside `GuardedPluginWrapper` like VST3. Host → plugin parameter changes from any
number of threads go through atomics and a dirty bitset into preallocated CLAP events; plugin → host changes come back
through an SPSC ring drained on the main thread. `stop_processing()` always runs as the audio thread before
`deactivate()`. A plugin's `request_restart` (e.g. a latency change) is serviced on the main thread and reported to PDC
through the wrapper. A CLAP plugin has no editor yet: the chain payload says `hasEditor:false`, the device shows a disabled
"Open editor", and `audio_openPluginEditor` answers `error:'no-editor'` without spawning the editor host.

### CLAP headers

| | |
|---|---|
| Upstream | `free-audio/clap`, latest tag **1.2.10** (no GitHub "releases" exist; tags are the releases) |
| Commit | `195b42a004144fab0b3cf95e9c067187d15365b7` (2026-07-13, "CLAP 1.2.10") |
| Vendored | `third_party/clap/{include/, LICENSE (MIT), VERSION}` — header-only, unmodified, no build step |
| Notices | one row in `THIRD_PARTY_NOTICES.md` |

### Files

**Added**

| file | role |
|---|---|
| `engine/src/audio/clap/ClapModule.{h,cpp}` | `LoadLibraryExW` + `clap_entry` version check + `init(path)`; ref-counted per path (case-insensitive); `deinit()` + `FreeLibrary` after the last owner, on the main thread (an off-thread last owner queues it for the next main tick) |
| `engine/src/audio/clap/ClapPluginFormat.{h,cpp}` | `juce::AudioPluginFormat` "CLAP": descriptors → `PluginDescription`, FNV-1a-32 ids, collision refusal, default folders, `*.clap` search, instance creation |
| `engine/src/audio/clap/ClapPluginInstance.{h,cpp}` | `juce::AudioPluginInstance` + `ClapParameter` (`HostedParameter`): lifecycle, audio role, buffers, params, state, sleep/tail, transport |
| `engine/src/audio/clap/ClapHost.{h,cpp}` | one `clap_host_t` per instance + thread-check, log, params, state, latency, tail, audio-ports, timer-support vtables; thread identity; violation counter |
| `engine/src/audio/clap/ClapEventLists.{h,cpp}` | fixed-capacity input/output event lists (param value + gesture) |
| `engine/src/audio/clap/ClapMainThread.{h,cpp}` | the CLAP main-thread tick (see deviations 2–3) and the log sink; JUCE-free header for the bridge |
| `engine/src/audio/clap/ClapLatencyObserver.h` | JUCE-free hook: a restart changed the latency outside the owner paths |
| `engine/test/test_clap_host.cpp` | conformance + threaded soak against the gain fixture, with an audio-thread `operator new` hook |
| `tools/test-plugins/src/XlethTestClapCrash.cpp` | `clap_entry.init` writes through null |
| `tools/test-plugins/src/XlethTestClapGain.cpp` | the conformance target (299 lines, clap headers only) |
| `third_party/clap/*` | the headers |

**Changed**

| file | change |
|---|---|
| `engine/CMakeLists.txt` | `xleth_clap_host` (JUCE **headers only**, same module defines as the consumers — linking a `juce::` module target would compile JUCE into it and duplicate it at link time), PUBLIC into `XlethEngineCore`; `test_clap_host` |
| `scanner/CMakeLists.txt`, `editor-host/CMakeLists.txt` | link `xleth_clap_host` (neither links `XlethEngineCore`) |
| `engine/src/audio/PluginRegistry.{cpp,h}` | `addFormat(new ClapPluginFormat())`; `[ClapHost] default folders` line; comments |
| `scanner/src/ScannerMain.cpp` | CLAP in both format managers; CLAP log lines → `scanner-log.txt` |
| `editor-host/src/EditorHostMain.cpp` | CLAP in both format managers; CLAP log lines → `editor-host.log` |
| `bridge/src/XlethAddon.cpp` | the libuv timer that drives the CLAP main-thread tick in the engine worker |
| `engine/src/audio/GuardedPluginWrapper.{h,cpp}` | implements `ClapLatencyObserver` (restart → `refreshReportedLatency()` → graph `LatencyChangeSignal`); `attach/detachLatencyChangeSignal` |
| `engine/src/audio/AudioGraph.cpp` | `computePDC` subscribes wrappers to the signal (and detaches them like stock nodes); chain payload `hasEditor` |
| `engine/src/audio/MixEngine.cpp` | `openPluginEditor`: no editor → `no-editor`, no editor host spawned |
| `engine/src/audio/GraphEffectParameters.cpp` | hidden CLAP params left out of the FX Graph listing; CLAP `readOnly` reported |
| `engine/src/XlethEngineService.cpp` | comment on `audio_openPluginEditor`'s `no-editor` |
| `ui/src/components/devices/EffectDevice.jsx` | `hasEditor:false` → status line + disabled "Open editor", no pop-out |
| `ui/src/components/mixer/EffectModule.jsx` | no Edit action when `hasEditor:false` |
| `ui/src/components/devices/__tests__/everyStockEffectIsADevice.test.jsx` | +1 test for the disabled button |
| `tools/test-plugins/CMakeLists.txt` | the two `.clap` fixtures in `<out>/clap/`; `test_clap_host` registered with ctest when they are built |
| `THIRD_PARTY_NOTICES.md` | CLAP row |

No RPC was added, removed or hand-dispatched; the manifest is unchanged.

### Identity and scanning

- One `PluginDescription` per descriptor: `pluginFormatName "CLAP"`, `fileOrIdentifier` = the `.clap` path, `name`,
  `manufacturerName = vendor`, `version`, `descriptiveName = description`, `category` = features joined with `|`
  (`audio-effect|utility|stereo`), `isInstrument` = feature `instrument`, `hasSharedContainer` = more than one descriptor,
  `uniqueId = deprecatedUid = FNV-1a-32(id)` (`com.xleth.test.clap-gain` → `f418616b`). The full id is logged:
  `[ClapHost] found "XlethTestClapGain" by Xleth Test, id "com.xleth.test.clap-gain" -> uid f418616b, …`.
- Two descriptors of one file with the same hash: both are skipped at scan time and `createPluginInstance` refuses
  (`uid … is ambiguous in this file`). Never a guess.
- `findAllTypesForFile` runs on the main thread; the scanner calls it on its IPC thread, so it is marshalled with
  `callFunctionOnMessageThread` (the scanner's main loop pumps). A crash there still kills the scanner → `crash`.
- `searchPathsForPlugins`: `*.clap` files, recursive. `fileMightContainThisPluginType`: the extension.
  `doesPluginStillExist`: the file. PE preflight (P2) already had `CLAP → clap_entry`.
- P4 identity needed no change: `stableId = CLAP:f418616b:f418616b`, `familyKey = xlethtest::xlethtestclapgain`, written
  into `project.json` by `toJSON`.

### Default folders

`ClapPluginFormat::getDefaultLocationsToSearch()`, from the comments in `clap/entry.h`:
`%COMMONPROGRAMFILES%\CLAP`, `%LOCALAPPDATA%\Programs\Common\CLAP`, then every directory in `CLAP_PATH`
(`;`-separated). They are the `"CLAP"` defaults of `plugin-settings.json` (P1 schema: computed, not stored; the user list and
`useDefaults` are stored). On this machine: `C:\Program Files\Common Files\CLAP; C:\Users\…\AppData\Local\Programs\Common\CLAP`
(neither exists), `CLAP_PATH` unset.

### Thread model

| CLAP annotation | runs on |
|---|---|
| `[main-thread]`: `init`, `destroy`, `activate`, `deactivate`, `on_main_thread`, params `count/get_info/get_value/value_to_text/text_to_value`, state, `latency.get`, audio-ports, timers | the JUCE message thread (= the worker's Node main thread in the engine) |
| `[audio-thread]`: `start/stop_processing`, `reset`, `process`, `tail.get`, `params.flush` while active | whichever thread calls `processBlock` (live callback or export), marked by `ScopedAudioThread`; or the main thread while it holds the instance's **audio role** (below) |
| `[thread-safe]` host calls: `request_restart`, `request_callback`, `request_process`, `request_flush`, `log`, `tail.changed` | only set an atomic flag or write a preallocated ring |

- `is_main_thread` = `MessageManager::existsAndIsCurrentThread()`; `is_audio_thread` = a `thread_local` flag.
- **Audio role**: an atomic per instance. `processBlock` takes it with one CAS and outputs bypass if the main thread holds
  it. The main thread takes it to stop processing with the callback idle and to flush parameters while active and idle.
  CLAP allows any thread to be the audio thread while exclusivity holds.
- **Main-thread tick** (10 ms): services every request flag, timers, the log ring and the param ring. In the scanner and
  editor host one `juce::Timer` drives it. **In the engine worker JUCE's message queue is never pumped** (libuv does not
  dispatch Win32 messages — see the PARM comment in `EditorProcessCoordinator.cpp`), so `callAsync` and `juce::Timer`
  never fire there; the addon drives the tick from a `uv_timer` on the Node main thread instead. Only CLAP clients are
  serviced; JUCE's own queue is left alone.
- **Log**: `[ClapPlugin:<name>] <severity>: …` through the engine log, the scanner log or the editor-host log. On the audio
  thread a message goes into a 32-slot preallocated SPSC ring that the tick prints (`first process() (logged from the
  audio thread)` arrives that way); full ring → dropped and counted.
- **Assertions**: `XLETH_CLAP_EXPECT_MAIN/AUDIO` jassert in Debug and count in every build
  (`xleth::clap::threadViolationCount()`), logging each site once (never on the audio thread).
- Not provided: `thread-pool` (optional), `posix-fd-support` (Windows), `gui` (P7), note ports and the other
  instrument-only extensions.

### Parameter change mechanism

- JUCE parameters are built after `init()` in the plugin's `get_info` order; a sorted `(clap_id, index)` table maps the
  non-contiguous ids. `getParameterID()` = the decimal CLAP id.
- **Host → plugin** (UI, the envelope/LFO applier thread, the editor-host PARM mirror — concurrently):
  `ClapParameter::setValue` stores the plain value in an `atomic<double>` and sets a bit in an `atomic<uint64_t>`
  bitset. Gesture begin/end (JUCE `parameterGestureChanged`) set bits in two more bitsets. `processBlock` exchanges each
  word with 0 and emits `GESTURE_BEGIN`, `PARAM_VALUE`, `GESTURE_END` at time 0 into the preallocated input list
  (capacity 3 × params + 8; anything that does not fit stays dirty for the next block). Cookies are always `nullptr`.
- **Plugin → host**: `PARAM_VALUE` / gestures in the output list update the cached plain value on the audio thread and go
  into a 1024-entry SPSC ring; the main tick calls `sendValueChangedMessageToListeners` / `begin/endChangeGesture` (with an
  echo guard and per-parameter gesture de-duplication). JUCE listeners never run on the audio thread.
- **Idle flush**: `request_flush`, or anything still dirty while nothing processed for 2 × block + 50 ms, is delivered with
  `params.flush` — on the main thread when inactive, under the audio role when active. `getStateInformation` flushes first,
  so a change made with the transport stopped is in the saved state.
- Plain ↔ normalised conversion lives in exactly one place (`ClapParameter::toPlain/toNormalised`); stepped values are
  rounded, `numSteps = max − min + 1`. `IS_HIDDEN` and `IS_READONLY` are not automatable; a read-only parameter ignores
  host writes. Hidden parameters stay in JUCE's list (stable indices, still settable by id) and are left out of the FX Graph
  parameter listing. `value_to_text` / `text_to_value` run on the main thread; other callers get the last text or a number.
- `rescan(VALUES)` re-reads values; `INFO`/`TEXT` refresh names, flags and ranges for existing ids; **`ALL` (structural)
  is ignored** beyond refreshing what still exists — logged once as `[ClapHost] structural param rescan ignored`.

### Lifecycle and teardown rules

- `prepareToPlay(sr, maxBlock)` (main): quiesce → `deactivate()` if active → (re)allocate every buffer → `activate(sr, 1,
  maxBlock)` → `latency.get()` → `setLatencySamples`. Not on the main thread → bypass (never activated off-thread).
- First `processBlock` after activate calls `start_processing()` (audio thread).
- **Stop before deactivate** (`quiesceAudio`, used by `releaseResources`, restart and destruction):
  1. set `bypassAudio_`; the next `processBlock` calls `stop_processing()` and clears `processingStarted_` (the ack);
  2. the main thread waits for it, bounded by 2 × block + 50 ms, but only if the callback ran recently;
  3. then it takes the audio role; if processing is still started the callback is idle, so it calls `stop_processing()`
     itself inside `ScopedAudioThread` (no other thread can be processing).
  A `processBlock` that never returns within 3 s marks the instance wedged: no `deactivate/destroy` is called under a
  running `process()` (the instance is leaked instead, logged).
- `request_restart` (main tick): quiesce → deactivate → activate (same rate and block) → resume; `processBlock` outputs
  bypass meanwhile. If the latency changed, the instance tells `GuardedPluginWrapper` (`ClapLatencyObserver`), which runs
  the existing non-RT `refreshReportedLatency()` and raises the graph's `LatencyChangeSignal`; MixEngine's applier thread
  recomputes PDC (`[PDCNotify] recomputed PDC for 1 chain(s) after a latency change outside the owner paths`).
  `latency.changed` during `activate` is read right after it; outside `activate` it schedules a restart.
- Destruction (main): stop → deactivate → `destroy()` → `clap_host_t` freed → module released.
- `reset()` is deferred to the next `processBlock` (CLAP `reset` is `[audio-thread & active]`; JUCE calls it from the
  audio thread or from a chain-claim worker).

### Audio

- Main ports only: JUCE buses take the main port's channel count. A 1- or 2-channel port accepts a mono or stereo bus
  (`isBusesLayoutSupported`); anything else is rejected. Mono plugin on the wrapper's stereo bus: input `(L+R)/2`, output to
  both channels. Extra ports (sidechain, aux) get preallocated silence / scratch outputs; logged once per instance.
- `clap_process_t` from preallocated `clap_audio_buffer_t`s: outputs point into the JUCE buffer, inputs into a preallocated
  dry copy of it (no in/out aliasing, and `CLAP_PROCESS_ERROR` restores the dry block). `constant_mask = 0`,
  `steady_time` = running sample count, `transport` from `getPlayHead()->getPosition()` (null: XLETH installs no playhead,
  P3), blocks longer than `maxBlock` are processed in chunks.
- Sleep: `SLEEP` with silent input, `CONTINUE_IF_NOT_QUIET` with silent input and output under −120 dBFS, `TAIL` after
  `tail.get()` samples of silent input → `stop_processing()`; an event or any non-zero input sample wakes it with
  `start_processing()`. `getTailLengthSeconds` from `tail.get()` (≥ `INT32_MAX` → infinity).

### State

`getStateInformation` → `state.save` into a `MemoryOutputStream` (the write callback returns the byte count, −1 on
error; chunks ≤ 1 GiB); `setStateInformation` → `state.load` from a `MemoryInputStream` (the read callback returns what
it read, 0 at end of stream), then values are re-read with `get_value`. Both are main-thread only and refused (counted as
violations) elsewhere. No parameter-value fallback when a plugin has no state extension (params.h).

### Smoke results

**How they were run.** Fixtures built standalone (`cmake -S tools/test-plugins`) into the session scratchpad.
`%APPDATA%\Xleth` was backed up first (it held only `plugin-cache.xml`, SHA-256 `3a216195…`, and
`plugin-cache.pre-p1-backup.xml`) and restored afterwards: both SHA-256 identical, and the smoke's `plugin-settings.json`,
`plugin-scan-failures.json` and `plugin-library.json` moved out to the session scratchpad. Phase A: a direct addon harness (P3 style) loading the freshly built
`bridge/build/Release/xleth_native.node`, one process per app start, real audio device (Focusrite, WASAPI shared,
48 kHz / 480). Phase B: the real Electron app from the worktree in dev mode (Vite on :5173), launched through Playwright
`_electron` with an isolated `--user-data-dir` and `XLETH_STRICT_IPC=1`, driving the app's own stores.

1. **PASS. All three processes register CLAP.**
   engine `[PluginHost] engine: registered plugin formats: VST, VST3, CLAP`;
   scanner-log `[PluginHost] scanner: registered plugin formats: VST, VST3, CLAP`;
   editor-host.log `[PluginHost] editor-host: registered plugin formats: VST, VST3, CLAP`
   (manual launch on the gain fixture: `plugin returned null editor (no UI)` → clean shutdown, no process left).
2. **PASS. Scan.** Search paths CLAP = the fixture folder, VST3 = the lookalike folder (smoke 5), VST2 none.
   `XlethTestClapCrash.clap` → scanner-log `FATAL: unhandled exception 0xC0000005 while scanning …` →
   `[PluginScan] FAILED …XlethTestClapCrash.clap: crash (detected after 3363 ms …)`, failure list `reason:"crash",
   format:"CLAP"`; the engine answered the next RPC. `XlethTestClapGain` →
   `{"stableId":"CLAP:f418616b:f418616b","legacyId":"CLAP-XlethTestClapGain-4159a281-f418616b","rawCategory":"audio-effect|utility|stereo","isInstrument":false,"numInputs":2,"numOutputs":2}`;
   the P4 taxonomy files it under Utility (`source: declared`).
3. **PASS. Insert / process / automate / save / reload / latency / restart.**
   - Inserted by `stableId` (`audio_addEffect`, and in the app through `effectChainStore.addEffect`): `missing:false,
     crashed:false, hasEditor:false`; `audio_openPluginEditor` → `{"hasEditor":false,"error":"no-editor"}`.
   - Audio: dry −5.68 dBFS → through the plugin at 0 dB −5.87 (64-sample delay, same level) → Gain −12 dB −17.74 dBFS
     (Δ −12.06 dB).
   - Automation, engine side: Gain alternated −24/−6 dB every 120 ms from outside the audio thread → mean peaks −37.1 /
     −20.8 dBFS (16.3 dB apart). **Timeline automation clips cannot target any third-party parameter** (by design, see
     Found, not fixed), so the timeline-driven test used the FX Graph: in the app, `convertChainToGraphMode` → expose Gain →
     `addGraphLfoNodeForTrack` → `connectLfoToParameterForTrack` (base 0.5, depth 1). During playback the LFO (evaluated on
     the audio thread from the transport, applied by MixEngine's applier thread through `setGraphEffectParameterNormalized`)
     moved Gain 0.500 ↔ 1.000 (−24 ↔ +12 dB); mean track peak −7.4 dBFS where Gain > 0.9 vs −38.5 dBFS where < 0.65.
     The graph parameter list showed Gain and Peak (read-only) and **not** the hidden Latency switch.
   - Latency 64: `audio_getGraphTopology` → node and output `cumulativeLatency` 64.
   - Hidden Latency switch (`audio_setEffectParameter(…, '1', 1)`): playing → `activate 48000 Hz, latency 256 samples`,
     `[ClapHost] XlethTestClapGain: restart done (latency 64 -> 256 samples)`, `[PDCNotify] recomputed PDC for 1 chain(s)
     after a latency change outside the owner paths`, topology 256; back → 64. Stopped → the idle flush delivered it
     (audio role) and the same restart ran. Audio still −17.74 dBFS afterwards, not crashed. Engine teardown stats:
     `4 restart(s), 2 stop(s) on the audio thread, 2 on the main thread, 19 idle flush(es)`; fixture `thread-check
     violations: 0`.
   - Save: `project.json` node `stableId "CLAP:f418616b:f418616b"`, `familyKey "xlethtest::xlethtestclapgain"`, state
     20 bytes `XCG1` + Gain −12.0000 dB. Fresh process `project_load` → node live, latency 64, track plays at −17.87 dBFS
     (−17.74 before), re-save → **state byte-identical**.
4. **None installed.** No CLAP plugin exists in either default folder and `CLAP_PATH` is unset, so no real plugin was
   tested. Nothing was downloaded.
5. **PASS (with a stand-in VST3).** No plugin is installed as both CLAP and VST3, so P2's moduleinfo fixture was copied
   and renamed `XlethTestClapGain` / vendor `Xleth Test` (scanned through JUCE's fast path, never loaded or inserted).
   In the app: one family `xlethtest::xlethtestclapgain` with variants `CLAP:f418616b:f418616b` and
   `VST3:e783521b:5923c136`; `formatOrder ["CLAP","VST3","VST"]` → active CLAP, pick
   `CLAP-XlethTestClapGain-4159a281-f418616b`; `setPreferredFormat(…, 'VST3')` → pick
   `VST3-XlethTestClapGain-de7d0359-e783521b`; cleared → CLAP again.
6. **PASS (Debug harness; engine counted in Release).** `test_clap_host` built in **Debug** (every jassert live) ran a
   **300 s** soak: real-time audio thread (480 samples / 10 ms), two producer threads hammering Gain (one with gestures),
   two latency restarts under load, state round trip, idle flush, both teardown branches. 30136 blocks, 33267 parameter
   events in, 18589 plugin → host notifications (all on the main thread). **0 `JUCE Assertion failure`, 0 leak reports,
   0 host thread-check violations, 0 fixture violations, 0 allocations on the CLAP audio thread** (the repo's
   `operator new` hook pattern from `test_effect_audio_thread_reset`, counting while the CLAP audio-thread flag is set).
   This was repeated on the final code (`082d35b`): 30136 blocks, 33273 events in, 18695 notifications out, again 0
   assertion failures, 0 leaks, 0 violations, 0 audio-thread allocations. The engine itself was not built in Debug (its Debug build needs debug vcpkg FFmpeg/Rubber Band); in the
   Release engine the fixture's own thread checks (OS thread id + host thread-check) reported 0 violations in every run
   and the app log has no `THREAD-CHECK VIOLATION` line.

Also run:
- `build.bat all` → `[build.bat] all OK (bridge + engine + ui)`, after each commit.
- `test_clap_host` Release (6 s): ALL TESTS PASSED.
- Full `ctest --test-dir build -C Release`: **98/102 pass**; the 4 failures are the known-failing baseline
  (`test_flip_orientation_golden`, `test_xlethfilter_analog`, `test_frame_collector`, `test_real_render`).
  `test_pdc_stage1` passes (it failed 11 checks on the first latency approach, see deviation 4).
- `bridge/test_rpc_manifest.js` 356/356; `generate-rpc-registries.js --check` clean.
- Full vitest: **5486 passed, 2 skipped, 1 failed** — `MangleSection.test.js`, pre-existing (CRLF checkout, P4/P5); +1 new
  test for the disabled editor button. eslint clean on touched files.

### Deviations

1. **Branch / worktree**: `feat/plugin-library` in `XLETH-vst2`, as for P4/P5.
2. **No `callAsync` and no `juce::Timer` per CLAP timer in the engine.** The engine worker never pumps JUCE's message queue,
   so both would never fire. Every CLAP request is an atomic flag serviced by one main-thread tick (`ClapMainThread`),
   driven by a `uv_timer` in the addon (engine) or one `juce::Timer` (scanner, editor host). Timer-support timers are fired
   from that tick (10 ms resolution; shorter periods are clamped, which timer-support.h allows).
3. **`request_callback` / `request_restart` / `request_flush` set flags** instead of calling `callAsync`: they may be
   called from the audio thread, where `callAsync` would allocate. The tick is the "weak/alive token": instances
   unregister on the main thread before they die.
4. **Latency reporting needed engine changes outside the CLAP library.** `computePDC` only subscribed stock effects to
   `LatencyChangeSignal`, so a restart outside the owner paths left PDC stale. `GuardedPluginWrapper` now implements a
   CLAP-only `ClapLatencyObserver` and is subscribed like stock nodes. A first version listened to every inner latency
   notification (`AudioProcessorListener`); a ctest run caught it (`test_pdc_stage1`, 11 failures: the wrapper must never
   publish from `processBlock` or ahead of an owner refresh) and it was replaced (`082d35b`) before the final build. VST3/VST2 behaviour is
   unchanged.
5. **The scanner also instantiates each descriptor** (create → `init` → audio ports → destroy) after reading the factory,
   to fill the channel counts and to catch a plugin that crashes on create out of process.
6. **Inputs point into a dry copy, outputs into the JUCE buffer** (the brief said `data32` points into the JUCE buffer):
   avoids in-place aliasing that CLAP does not promise plugins handle, and lets `CLAP_PROCESS_ERROR` restore the dry block.
7. **Mono plugins accept a stereo bus** (fold L+R, duplicate the output): `GuardedPluginWrapper` always asks stereo; rejecting
   it would leave a mono plugin unusable. Anything above two channels is still rejected.
8. **`reset()` is deferred** to the next `processBlock` (audio thread).
9. **Hidden parameters stay in JUCE's list** (non-automatable, left out of the FX Graph listing) so ids/indices are stable
   when `IS_HIDDEN` flips at run time and the fixture's hidden switch can be set.
10. **State is main-thread only**: `get/setStateInformation` off the main thread return empty / do nothing (and count a
    violation). Today every caller is on the main thread; P7's editor-host STAT path is not (see Found, not fixed).
11. **Automation smoke** used the FX Graph LFO (and RPC producers) because timeline automation clips are stock-only.
12. **Smoke 5 used a renamed VST3 fixture**; smoke 6's Debug run is the `test_clap_host` harness, not the whole app.
13. **Additive**: chain payload `hasEditor`, `openPluginEditor` error `no-editor`, CLAP `readOnly` in the FX Graph
    descriptor list, a read-only "Peak" parameter on the gain fixture (exercises plugin → host), `test_clap_host`.
14. Format log order is `VST, VST3, CLAP` (CLAP is added after JUCE's defaults).

### Limitations

- **Structural parameter rescan** (`CLAP_PARAM_RESCAN_ALL`): parameters cannot be added or removed on a live JUCE
  processor; existing ids are refreshed, new ones are invisible until the plugin is re-inserted.
- **Sidechain and extra ports** are not routed (silence in, outputs discarded); main ports only, mono/stereo only.
- **Notes**: an effect that declares note inputs is hosted as an effect; no note ports, no note events (logged once).
- No GUI (P7), no instruments, no MIDI, no `param_mod`, voice-info, remote controls, preset discovery, thread pool.
- Audio-port changes (`audio-ports.rescan` beyond names) are ignored and logged once.
- `getText` off the main thread returns the last text or a number.

### Found, not fixed

- **Timeline automation clips cannot target any third-party parameter** (VST3, VST2 or CLAP):
  `EffectChainManager::resolveAutomationParameter` is "Stock effects only … the v1 scope boundary", so such clips stay dead.
  Third-party parameters move only through FX Graph modulators (LFO, envelope, macro) or RPCs.
- **JUCE's message queue is never pumped in the engine worker** (pre-existing; documented in
  `EditorProcessCoordinator.cpp`). `AudioGraph::markDirty`'s debounce `juce::Timer` and `MixEngine`'s
  `SourceTransformSettleTimer` therefore never fire there either. The CLAP tick deliberately does not change that.
- **P7 must route editor-host STAT/PARM to the main thread for CLAP**: `EditorProcessCoordinator` applies them on its IPC
  poll thread, and a CLAP instance refuses state off the main thread.
- **`audio_getEffectLatency` serves stock effects only**; a third-party node's latency is readable only through
  `audio_getGraphTopology`'s `cumulativeLatency`.
- **FST (P3) has no row in `THIRD_PARTY_NOTICES.md`** (only CLAP was added here).
- **JUCE parameter listeners run on the producer's thread** for host-side `setValueNotifyingHost` (pre-existing JUCE
  behaviour for every format).
- A bare addon harness's `project_load` does not re-map regions to decoded samples (the renderer does); the reload smoke
  re-maps it itself.
- Pre-existing warnings: `EditorHostMain.cpp(116)` C4996 `fopen`; FST's C4200 ×3; JUCE `juce_VSTPluginFormat.cpp(1372)`
  C5054.

### Not done (out of scope by instruction)

- No GUI (`ext/gui.h`); `hasEditor()` is false.
- No instruments, note ports, MIDI, per-note modulation, `param_mod`, voice-info, remote-controls or preset-discovery.
- No allocation, lock, logging, `std::function` or `callAsync` on the audio thread (measured: 0 allocations).
- No `clap-host` or `juce_clap_hosting` code vendored or copied.
- No RPC added or hand-dispatched; no UI beyond the disabled editor button.
- No real CLAP plugin downloaded or installed.
- Nothing merged or pushed.

---

## P7 — CLAP GUI

Branch `feat/plugin-library` in the worktree `C:\Users\Krasen\Desktop\XLETH-vst2`, on top of P6 (`3077732`).
Commits: `e907458` (CLAP GUI), `b7a51ef` (worker → editor PARM sender), then this section. Not merged, not pushed.

### What changed, in one paragraph

A CLAP plugin that exposes `CLAP_EXT_GUI` with win32 support now has an editor. `ClapPluginInstance::createEditor()` returns
a `ClapEditor` (`juce::AudioProcessorEditor`), and `xleth-editor-host.exe` shows it exactly like a VST3/VST2 editor: a
`DocumentWindow`, an owned popup of Electron's main window, with PARM/STAT mirroring and the existing CLSD close path.
The plugin is embedded into a dedicated plain Win32 container window hosted by `juce::HWNDComponent`, never into the
frame. If it only supports floating windows, it gets its own window, made transient for the editor window, and the JUCE
editor shows a placeholder. Sizes, resize hints, `adjust_size`, plugin-requested resizes, `set_scale` and DPI changes,
`request_show/hide` and `closed` are all handled. The plugin GUI is torn down before its container and its instance. While
testing, the engine → editor half of the PARM mirror turned out never to send anything, for any format. It is fixed with
a coalescing sender thread in `EditorProcessCoordinator`, so automation now moves plugin GUIs.

### Files

**Added**

| file | role |
|---|---|
| `engine/src/audio/clap/ClapEditor.{h,cpp}` | the editor: embedding (container window class `XlethClapEditorContainer` + `HWNDComponent`), floating fallback, sizes/hints/`adjust_size`, DPI, host_gui requests, teardown, 30 Hz flush-poll timer. In `xleth_clap_host` (JUCE headers only; `juce_gui_extra` is already compiled into every consumer through `juce_audio_processors`) |

**Changed**

| file | change |
|---|---|
| `engine/src/audio/clap/ClapHost.{h,cpp}` | `clap_host_gui_t` (always offered: plugins query host extensions in `init()`); every call only sets a flag, except `request_resize` **on the main thread**, which calls the open editor's `ClapGuiHandler` inline; `ClapGuiRequests takeGuiRequests()`; `hasEverRequestedFlush()` |
| `engine/src/audio/clap/ClapPluginInstance.{h,cpp}` | GUI mode decided once at construction (`is_api_supported(win32, false)` → embedded, else `(win32, true)` → floating, else none; logged `[ClapGui] … win32 embedded`); `hasEditor()` = mode ≠ none (P6's always-false stub removed); `createEditor()` (refused in the engine worker); `editorPollFlush()`; teardown: an editor still open when the instance dies is told to destroy the plugin GUI first |
| `engine/src/audio/EditorProcessCoordinator.{h,cpp}` | worker → editor PARM: coalesced per parameter index, sent from a coordinator thread (see "Engine → editor PARM"); the coordinator's own IPC writes are serialised by a mutex |
| `editor-host/src/EditorHostMain.cpp` | **format-agnostic** `DecoratorConstrainer` on `EditorWindow` (see deviation 3); comments |
| `engine/src/audio/MixEngine.cpp` | comment only (`no-editor` is now "a CLAP plugin without win32 GUI") |
| `engine/CMakeLists.txt` | `ClapEditor.cpp` in `xleth_clap_host` |
| `engine/test/test_clap_host.cpp` | P6's "no editor" check → "P7: hasEditor, win32 embedded" |
| `tools/test-plugins/src/XlethTestClapGain.cpp`, `tools/test-plugins/CMakeLists.txt` | the GUI below; `user32`/`gdi32` |

No RPC, no IPC message, no INIT protocol change (still v2), no UI change.

### Embedding approach

- **Container**: `ClapEditor` registers a window class (`XlethClapEditorContainer`, black background, `WM_DESTROY` hook) in
  the module that contains the code, and creates the container hidden, unparented, as `WS_POPUP | WS_CLIPCHILDREN |
  WS_CLIPSIBLINGS`. `juce::HWNDComponent::setHWND(container)` fills the editor. When the editor window is shown,
  `HWNDComponent` flips the style to `WS_CHILD`, calls `SetParent(container, peer)` and keeps it sized in physical pixels.
  The JUCE peer is `WS_CLIPCHILDREN`, so JUCE never paints over it.
- **Order** (gui.h): constructor: `create(win32, false)` → `set_scale(display scale)` → `can_resize` →
  (`get_resize_hints`) → `get_size` → `setSize` on the editor and the container. Then, on the first CLAP main-thread tick
  where the container really is a child of the editor's peer (`GetParent(container) == peer HWND`): `set_parent(container)`
  → `show()`. The container is the plugin's parent for its whole life; only the container is re-parented.
- Reading `Desktop::getDisplays()` before creating the container makes JUCE set the process DPI awareness (per-monitor v2)
  first, so the container and the editor window match.
- **Floating** (`is_api_supported(win32, false)` false, `(win32, true)` true): `create(win32, true)`; on the first tick with
  a peer: `set_transient(<DocumentWindow HWND>)` → `suggest_title(<plugin name>)` → `show()`. The editor is a 380×84
  placeholder ("<name> / Plugin window opened separately"), not resizable.
- **Engine process**: `createEditor()` returns `nullptr` (logged `createEditor refused in the engine process`) when the
  CLAP tick is externally pumped, which is true only in the engine worker. The engine never calls it anyway (third-party
  editors always go to `xleth-editor-host.exe`); this is a guard.
- **The editor host needed no CLAP-specific code.** Its only change is the generic constrainer (deviation 3). `closed`
  and `set_parent` failure close the window through `DocumentWindow::closeButtonPressed()`, which is the existing
  `EditorWindow::onClose` → stop the audio pump → `CLSD` → quit path. `request_show/hide` use the top-level component.

### Sizing rules

- CLAP win32 sizes are **physical** pixels; JUCE sizes are logical. `logical = round(physical / scale)`,
  `physical = round(logical × scale)`. Here `scale` is the scale handed to `set_scale`: the primary display's scale
  before the window exists, then the peer's platform scale. Rounding at fractional scales is tolerated to ±1 logical px
  (no ping-pong).
- **Initial size**: `get_size()` after `set_scale`. The editor and the container get it, and the `DocumentWindow`
  centres on it.
- **Resizable** (`can_resize()`): `setResizable(true, false)` and a `HintConstrainer` on the editor, built from
  `get_resize_hints()`:
  - `!can_resize_horizontally` / `!vertically` lock that axis;
  - `preserve_aspect_ratio` (with both axes free) → `setFixedAspectRatio(w / h)`;
  - minimum 32×32;
  - after the JUCE checks, `adjust_size()` on the physical size (the granularity comes from the plugin).
  Not resizable: the window is not resizable, and any host-side size change snaps back to the plugin's size.
- **User drag**: the native frame drag is checked by the window's `DecoratorConstrainer` → the editor's
  `HintConstrainer`, so the frame only ever offers sizes the plugin accepts. In `resized()`: physical size →
  `adjust_size(&w, &h)` → `set_size(w, h)` → adopt the result. On `false`, the plugin's `get_size()` is adopted. A
  `request_resize` arriving inside `set_size` is recorded and wins.
- **Plugin-initiated** `request_resize(w, h)`:
  - on the main thread: applied inline, so `true` means "applied" (gui.h);
  - on any other thread: acknowledged (`true`) and applied on the next main tick (≤ 10 ms);
  - `set_size` is not called back (gui.h: "the host doesn't have to").
  The editor's `setSize` resizes the `DocumentWindow` (`setContentOwned(…, resizeToFit)`).
- `resize_hints_changed` → `can_resize` and `get_resize_hints` re-read; the constrainer and both resizable flags are
  updated.

### DPI rules

- `set_scale(<display scale>)` before `get_size`.
- `juce::NativeScaleFactorNotifier` reports the peer's platform scale: when the peer appears, and on every per-monitor
  DPI change (moved to another monitor, or the Windows scale changed). The next main tick compares it with the scale in
  use. If it differs: `set_scale(new)` → `get_size()` → apply as a plugin-chosen size. `[ClapGui] … display scale a -> b:
  set_scale -> …, get_size -> …` is logged.
- `set_scale` returning **false** means the plugin handles DPI itself. Its sizes are still physical, so nothing is scaled
  on top; the host only converts physical ↔ logical with the real display scale. Both TAL plugins return false.
- Floating windows: no `set_scale` (the plugin owns its window); a scale change is only logged.

### Show / hide / close

- `request_show` → the `DocumentWindow` is shown and brought to front, then `show()`.
- `request_hide` → `hide()`, then the window is hidden. The engine still counts the editor as open.
- `closed(was_destroyed)` → `true`: `destroy()` only (acknowledgement, no `hide()` on a dead window); then (either value)
  the window is closed through the CLSD path.

### Teardown rules (main thread)

1. Normal close (title bar X, `CLOS` from the engine, `closed`): `quit()` → `EditorHostApp::shutdown` deletes the window
   → `ResizableWindow` deletes its content **before** its peer → `~ClapEditor`:
   - `hide()` (if shown) → `destroy()`;
   - then the container (`HWNDComponent::setHWND(nullptr)` → `DestroyWindow`);
   - then `editorBeingDeleted`.
   The instance is destroyed after its window (`plugin_` is reset after `window_`).
2. A parent destroyed first: the container's `WM_DESTROY` runs `hide()` → `destroy()` while the plugin's child windows
   still exist (children get `WM_DESTROY` after their parent).
3. An instance destroyed with its editor still open: `~ClapPluginInstance` calls `destroyPluginGui` before
   `stop → deactivate → destroy`.
4. Teardown also unregisters the host_gui handler and the main-tick client and stops the poll timer, so nothing reaches
   the plugin's GUI afterwards. The fixture counts "plugin destroyed while its gui exists" as a violation; it never fired.

### Parameter round trip

- **GUI → engine**:
  1. A plugin GUI change becomes output events.
  2. They are delivered by `process()` if the editor-host instance is processing (it does while the engine streams audio
     to it for metering, `STRM`), otherwise by `params.flush` (`request_flush` → P6 main-tick flush).
  3. The plugin → host ring → `sendValueChangedMessageToListeners` → the editor host's `ParamSyncListener` → `PARM` →
     `EditorProcessCoordinator` → `setWrappedParameterValue` → `ClapParameter::setValue` → the next block.
- **Engine → GUI**: an engine-side change (FX Graph LFO/envelope applier, RPC) → `setValueNotifyingHost` → the
  coordinator's listener → **sender thread** → `PARM` → editor host `setValueNotifyingHost` → `ClapParameter::setValue`
  → P6 idle flush (or `process()`) → the plugin's GUI.
- **Flush-poll fallback**: `ClapEditor` runs a 30 Hz `juce::Timer` → `editorPollFlush()`. It flushes only while the
  editor is open, nothing is processing (`process()` carries the events otherwise), and the plugin has **never** called
  `request_flush`. The first change delivered this way is logged (`… arrived through the 30 Hz poll flush … compatibility
  fallback in use`); the close line reports `request_flush seen: …, flush-poll fallback: N poll(s), M delivered change(s)`.
  **Needed by no tested plugin**: the fixture (default), TAL-Reverb-4 and TAL-Chorus-LX all call `request_flush`
  (`… request_flush seen: yes, … 0 delivered change(s)`). It was proven with the fixture's `XLETH_TEST_CLAP_NO_FLUSH=1`:
  13 changes delivered, the drag still audible.

### Engine → editor PARM (found during smoke 1, fixed)

`EditorProcessCoordinator::ParamSyncListener` sent worker → editor `PARM` via `MessageManager::callAsync`. That never runs
in the engine worker: libuv does not pump JUCE's queue, which is P6's documented reason for the CLAP tick. So no engine-side
change ever reached any editor (P3 had recorded it as "no engine→editor parameter push … VST3 behaves the same"). Evidence
before the fix:

- engine log: `[EditorCoord] [ParamSync] worker→editor paramIdx=…` lines;
- 0 `Sending PARM worker→editor` lines;
- the editor host received nothing.

Now the listener stores `index → latest value` under a mutex and notifies a coordinator thread. That thread sends one
`PARM` per index per batch, then sleeps 10 ms (≤ ~100 batches/s, bursts collapse). It is joined in the destructor before
the pipe is closed, and sends are skipped once the editor is closed. All of this coordinator's `sendMessageToWorker`
calls (INIT, CLOS, PARM, STAT, STRM, STOP) go through one mutex, because JUCE's pipe write only takes a read lock.
`onWorkerPluginMutated_` is not called for these changes: the engine-side setter that made them already refreshed latency.
This one queued callback never ran before either. Format-agnostic: VST3 and VST2 editors now follow automation too
(smoke 5).

### The fixture GUI (`XlethTestClapGain.clap`)

- A GDI window: a title line (gain, size in px, scale), a Gain slider and two buttons.
  - The slider drag emits `GESTURE_BEGIN`, `PARAM_VALUE`, `GESTURE_END` from `flush`/`process` and calls `request_flush`.
  - **Resize** toggles 400×160 ↔ 600×240 logical through `request_resize`.
  - **Aspect** toggles the 5:2 hint and calls `resize_hints_changed`.
- Resizable: width 300..1000 logical in 10-physical-px steps; height 5:2 while the aspect lock is on, otherwise
  120..400. Host → plugin values repaint it (30 ms repaint timer). `set_scale` is honoured (all sizes are
  `round(logical × scale)`).
- Test switches (environment, inherited by the editor host from the engine):
  - `XLETH_TEST_CLAP_FLOATING=1`: floating only;
  - `XLETH_TEST_CLAP_NO_SCALE=1`: `set_scale` returns false and the GUI follows `WM_DPICHANGED_AFTERPARENT` itself;
  - `XLETH_TEST_CLAP_NO_FLUSH=1`: never calls `request_flush`.
- The window class is unregistered in `clap_entry.deinit` (its procedure lives in the DLL). Every GUI call is
  thread-checked like the rest of the fixture.

### Smoke results

**How they were run.**

- Engine side: a direct addon harness (P6 Phase A style) on the freshly built `bridge/build/Release/xleth_native.node`,
  one process per run, `XLETH_STRICT_IPC=1`, real audio device (Focusrite, WASAPI shared, 48 kHz / 480). It inserts the
  plugin, then opens its editor with `audio_openPluginEditor`, which spawns the real `xleth-editor-host.exe`.
- The editor window was driven by a PowerShell/Win32 helper, because computer use could not target the editor-host
  process (it is not an installed application):
  - mouse messages posted to the plugin's own HWND (slider drags, buttons, a 4×3 grid of vertical drags for real
    plugins);
  - the native frame-sizing path for corner drags (`WM_ENTERSIZEMOVE`, `WM_SIZING(WMSZ_BOTTOMRIGHT)` → the window's
    constrainer rewrites the rect → `SetWindowPos`, `WM_EXITSIZEMOVE`);
  - `WM_CLOSE` for the title-bar X;
  - `PrintWindow` captures.
- Real app: Electron from the worktree in dev mode (Vite :5173), Playwright `_electron`, isolated `--user-data-dir`,
  `XLETH_STRICT_IPC=1`.
- `%APPDATA%\Xleth` was backed up first and restored afterwards. Both files are SHA-256 identical (`3a216195…`,
  `29b530aa…`), and the runs' `plugin-settings.json` / `plugin-scan-failures.json` were moved aside.
- One display: 1920×1080 at 100 %.

1. **PASS (25/25) — `XlethTestClapGain`, embedded.**
   - **Open**: `{hasEditor:true}` in ~1.29 s. `create(win32) ok, set_scale(1.00) -> true, can_resize yes, get_size
     400x160 physical -> editor 400x160 logical` → `set_parent(container 0x…, child of 0x…) ok, show() -> ok`. Window
     client, container and plugin window are all 400×160; the plugin window's parent is the container, and the
     container's parent is the editor window.
   - **Slider drag** 0 → −24 dB: 13 × `Sending PARM editor→worker idx=0`, last `value=0.500000`. Track peak −5.87 →
     −29.87 dBFS, **−24.00 dB** (also −23.83 / −23.94 in reruns).
   - **Engine → GUI**: `audio_setEffectParameter(Gain = +6 dB)` → editor host `applied from worker paramIdx=0
     value=0.916667`. The capture shows the slider at "Gain 6.0 dB". The engine instance stayed at +6.00 dB after the
     editor closed.
   - **Resize button**: `request_resize 600x240 physical -> editor 600x240 logical` (inline, main thread); window client,
     container and plugin are 600×240.
   - **Corner drag, aspect on** (diagonal, 6 steps): constrained per step to 596×271 … 456×215 window; final client and
     plugin 440×176 = 5:2 on 10 px steps; `user resize 440x176 -> adjust_size 440x176 -> set_size ok`.
   - **Aspect button** → `resize hints: horizontal yes, vertical yes, aspect free`. Corner drag to a 65 px tall window →
     client and plugin 570×120 (height clamped by `adjust_size`, width on 10 px steps).
   - **Title-bar close** → the engine reports the editor closed. `hide() -> destroy() (editor closed)` before the
     instance is destroyed; fixture `thread-check violations: 0`; no host violation; the engine node is not crashed.
2. **Partly run — no second monitor, Windows scale not changed.**
   - The DPI-change path (`NativeScaleFactorNotifier` → `set_scale(new)` → `get_size`) was **not exercised**. This
     machine has one display at 100 %, and changing the Windows display scale is a system setting I did not change.
   - Exercised at 100 %: `set_scale(1.00) -> true` (fixture), and the refused branch — the fixture with
     `XLETH_TEST_CLAP_NO_SCALE=1` (`set_scale(1.00) -> false (plugin handles DPI itself; sizes stay physical)`), all
     other smoke-1 checks passing — and both TAL plugins (`-> false`).
   - **To run it**: open the fixture's editor, change Windows scale to 125 % (or drag the window to a monitor with
     another scale), and look in `bridge/editor-host.log` for `display scale 1.00 -> 1.25: set_scale -> true, get_size ->
     ok 500x200 physical` and a crisp 500×200 window.
3. **PASS — real CLAP plugins with GUIs** (TAL, JUCE + clap-juce-extensions, found as downloads in
   `E:\Downloads_Moved\…`, copied into the session scratchpad and scanned from there; nothing installed).
   - **TAL-Chorus-LX 1.6.3** (`CLAP:3969b232:3969b232`), 14/14:
     - embedded 400×240; `set_scale(1.00) -> false`, `can_resize no`; a forced corner resize snaps back to 400×240;
     - engine → editor `PARM idx 0` applied;
     - 12 grid drags → 10 `PARM editor→worker` (idx 0, 1);
     - the capture shows the full TAL GUI inside the frame;
     - clean close (rerun to record it: `request_flush seen: yes, flush-poll fallback: 0 poll(s)`).
   - **TAL Reverb 4 Plugin 4.0.4** (`CLAP:b8346c:b8346c`), **10 open/tweak/resize/close cycles**, 50/50:
     - `can_resize yes`, no hints (`adjust_size` only), 612×604; `user resize 652x644 -> adjust_size 652x644 -> set_size
       ok`, and the GUI re-laid-out at the new size;
     - the first cycle's drags produced 46 `PARM editor→worker`;
     - every cycle: engine reports closed, the editor host logged `exit`, no violation/FATAL/exception, **0 editor-host
       processes left**, engine node not crashed;
     - **editor-host memory** (one process per open): first open 72.6 MB working set / 67.5 MB private, tenth open
       70.4 / 67.2 MB (range 69.0–72.6 WS, 66.6–67.9 private) — no growth;
     - `hide()` returns false for both TAL plugins (logged, harmless).
4. **PASS (19/19) — floating-only, with the fixture** (`XLETH_TEST_CLAP_FLOATING=1`; no floating-only CLAP plugin is
   installed).
   - `create(win32, floating) ok` → `set_transient(editor window 0x…) -> ok, suggest_title, show() -> ok`. The plugin's
     top-level window is titled "XlethTestClapGain", owned by the editor window, and visible; the editor shows the
     placeholder.
   - (A) WM_CLOSE on the plugin's window → `host_gui.closed(was_destroyed=true)` → `destroy()` only → `the plugin closed
     its window - closing the editor window` → `CLSD` → the engine reports closed.
   - (B) Closing the placeholder → `hide() -> destroy()` (`gui: destroyed`).
   - 0 fixture violations.
5. **PASS — VST3/VST2 editor regression.**
   - **UniFlange** (VST3, `VST3:ad82305:961d138`), 2 cycles:
     - opens;
     - engine → editor `PARM idx 0` applied (it was never delivered before this phase);
     - GUI drags → 15 `PARM editor→worker` (idx 8, 18);
     - corner drags constrained by its own `checkSizeConstraint` (stays 900×390);
     - clean closes;
     - 92.8 → 88.8 MB WS.
   - **CamelCrusher** (VST2, `VST:43614372:43614372`), 2 cycles:
     - opens;
     - engine → editor applied;
     - GUI drag → `PARM editor→worker idx=3`;
     - fixed size kept;
     - clean closes;
     - 60.5 → 60.8 MB WS.
6. **PASS (11/11 on the evidence) — the real app.**
   - CLAP gain inserted through `effectChainStore.addEffect` (`hasEditor:true`), chain → graph mode, Gain port exposed,
     FX Graph LFO (1.5 s) connected. Timeline automation clips are stock-only (P6), so the LFO is the transport-driven
     automation path for third-party parameters.
   - `openPluginEditor` from the app → `{hasEditor:true}`. The editor window's owner is the Electron main window
     (`parented to 0xF50A2E`, `GetWindow(GW_OWNER)` = 0xF50A2E), with the plugin embedded in the container.
   - **During 1.8 s of playback the editor host applied 126 Gain values from the engine, range 0.501..1.000.** Captures
     show the slider moving (+10.5 dB, then −9.1 dB).
   - Transport stopped, GUI drag → engine `getGraphEffectParameterValue` = 0.100 ("−52.8 dB").
   - Title-bar close → the app's engine reports closed.
   - The last assertion (`hide() -> destroy()`, 0 violations) read the log before the editor host had written its
     teardown lines, so it reported FAIL. The finished log has `hide() -> destroy() (editor closed)`, `thread-check
     violations: 0` and `exit`.

Also run:

- `build.bat all` → `[build.bat] all OK (bridge + engine + ui)` after `e907458`; `b7a51ef` was built with `cmake --build bridge/build`, then `build.bat all` again (below).
- `test_clap_host` (Release, 6 s, the GUI-enabled fixture): **ALL TESTS PASSED**, including **0 allocations on the CLAP
  audio thread**, 0 host and 0 fixture thread-check violations.
- Full `ctest --test-dir build -C Release`: **98/102 pass**; the 4 failures are the known-failing baseline
  (`test_flip_orientation_golden`, `test_xlethfilter_analog`, `test_frame_collector`, `test_real_render`), as in P6.
- `bridge/test_rpc_manifest.js` 356/356; `generate-rpc-registries.js --check` clean.
- Final `build.bat all` on `b7a51ef` → `[build.bat] all OK (bridge + engine + ui)`.

### Deviations

1. **Branch / worktree**: `feat/plugin-library` in `XLETH-vst2`, as for P4–P6 (P6 exists only there).
2. **The container is created as a hidden, unparented `WS_POPUP`** rather than `WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN`.
   - A `WS_CHILD` needs its parent at creation, and the editor's window does not exist yet when `createEditor()` runs
     (the editor host needs the size first).
   - `juce::HWNDComponent` turns it into `WS_CHILD` of the editor's peer and owns its `DestroyWindow`.
   - It has its own window class and `WS_CLIPCHILDREN`.
   - `set_parent` waits until it really is a child.
3. **The editor host got one generic change**: a `DecoratorConstrainer` on `EditorWindow`, the same pattern as JUCE's
   AudioPluginHost.
   - Why: with a native frame, a corner drag is checked by the **window's** constrainer; the editor's own constrainer is
     never consulted. Without it, the plugin's hints and `adjust_size` could only be applied after the fact, with the
     window fighting the drag.
   - It is format-agnostic: VST3 editors are now constrained during the drag by their `checkSizeConstraint`. JUCE's
     `VST3PluginWindow` is its own constrainer, so this is what JUCE's own host does. VST2 editors keep JUCE's default
     constrainer (no limits).
   - No CLAP code is in the editor host.
4. **An engine fix outside the CLAP library**: the `EditorProcessCoordinator` PARM sender (above). The brief assumed
   the PARM mirror worked in both directions; worker → editor never did, for any format. Without the fix, "automate gain
   → the slider follows" cannot pass.
5. **host_gui requests are flags serviced by the CLAP main tick** (P6's mechanism), not `callAsync`. The one exception:
   `request_resize` on the main thread is applied inline, because gui.h says the answer then means "applied".
6. **The flush poll stops for good once the plugin has called `request_flush`**: it is a per-plugin compatibility
   fallback, not a per-change one.
7. **`request_hide` hides the editor window, but the engine still counts the editor as open** (no new IPC message).
8. **Smoke tooling**: posted Win32 mouse messages and the native `WM_SIZING`/`SetWindowPos` sizing path instead of real
   mouse input. Computer use could not be granted the editor-host process. The plugin and the JUCE window cannot tell a
   posted message from a real one, but OS-level drag details (capture across windows, the modal sizing loop itself) were
   not exercised.
9. **Smoke 1's "automate gain on the timeline"**: in the engine harness, by an engine-side `setValueNotifyingHost`
   (RPC); in the real app, by the FX Graph LFO during playback. Timeline automation clips are stock-only (P6).
10. **Smoke 4 used the fixture** with `XLETH_TEST_CLAP_FLOATING=1`. **Smoke 2** used the `set_scale`-refused variant at
    100 %; the DPI-change half was not run.
11. **Fixture extras**: the three environment switches; a C++14-safe `clampd` (the standalone fixture build is C++14);
    `destroy()` with a live GUI counts as a violation.
12. **`test_clap_host`**: P6's "no editor" assertion now expects a win32 embedded editor.
13. **Commits**: the code went in as one commit after the first `build.bat all`, and the coordinator fix (found by smoke
    1) as a second commit after its bridge build.

### Found, not fixed

- **Engine → editor STAT has the same dead `callAsync`.** `ParamSyncListener::audioProcessorChanged` (a preset or
  program change in the engine instance) still queues its `STAT` send on JUCE's never-pumped queue, so it never reaches
  the editor host. It needs the same sender-thread treatment.
- **CLAP `state.mark_dirty` is still a no-op**, so the editor host never sends `STAT` for CLAP. GUI-only state (anything
  not a parameter, e.g. a plugin's internal preset name or an A/B slot) changed in a CLAP editor does not reach the engine
  instance until the project is reloaded from it. Wiring it needs two things:
  - the engine to apply `STAT` on the main thread (CLAP refuses state off it; the coordinator applies `STAT` on its IPC
    poll thread — P6's open item);
  - a loop guard (a `mark_dirty` caused by the `STAT` load must not bounce back).
- **Read-only output parameters are mirrored both ways.** While `STRM` metering runs, the editor-host instance processes
  audio too, and its read-only "Peak" is sent editor → worker. The engine's own Peak now really is sent worker → editor
  (coalesced). It is harmless — read-only writes are ignored and echoes are suppressed — but it is IPC and log traffic at
  meter rate. A format-agnostic filter would need a "read-only" notion JUCE does not have.
- **`ParamSyncListener` logs with `fprintf` on whatever thread changed the value** (for VST3 output parameters, the audio
  thread). Pre-existing; the new code only replaces the `callAsync` with a mutex + notify.
- **Fixed aspect ratio + a one-axis frame drag**: JUCE's `ComponentBoundsConstrainer` keeps the unchanged axis, so
  dragging only the right edge of a 5:2 window does nothing; diagonal drags work. This is JUCE behaviour (AudioPluginHost
  behaves the same).
- **Keyboard input into embedded CLAP GUIs was not tested.** Text fields, and plugins that rely on host key forwarding,
  were not covered: JUCE's window and the plugin's child window share focus.
- **No per-monitor DPI change was exercised** (smoke 2).

### Not done (out of scope by instruction)

- No in-process CLAP editor in the engine process (`createEditor` refuses there).
- No reparenting into Electron as a true child; the owned-popup model is unchanged (`parented to 0x…`).
- No change to stock-effect editors (`PluginEditorHost`).
- No new IPC message and no INIT protocol change (still v2).
- No audio-thread work: the only audio-thread-reachable additions are three atomic flags in the fixture's
  `process()`/`flush()`. The host's audio path is unchanged and still measures 0 allocations.
- No real plugin installed or downloaded; nothing merged or pushed.
