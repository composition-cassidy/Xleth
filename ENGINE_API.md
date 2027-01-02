# The XLETH engine, for whoever writes a UI

`xleth-engine.exe` is XLETH without a window. It plays, draws the preview, exports, hosts plugins and holds
the open project. A UI starts it, sends it commands over a named pipe, hears about changes over the same
pipe, and reads preview pictures from shared memory. Nothing here needs Electron or Node.

Working examples in this repository:

| File | What it shows |
|---|---|
| `bridge/engineClient.js`, `test_engine_events.js` | A whole client with no Electron: start, settings, project, play, seek, export, every event, preview memory |
| `engine/src/video/PreviewMemory.h` | Reading the preview. Standard C++ only, so a Qt app can include it as it is |
| `ui/electron-main/nativeEngine.js`, `engineWire.js` | The client XLETH ships today |

**Two things the UI still has to do itself:**

- **Ask before opening a project that points at another computer.** XLETH's check is in `ui/main.js`
  ("This project uses files on another computer"). The engine opens such a project without asking.
- **Work out whether a plugin took the engine down.** See [When the engine ends](#when-the-engine-ends).

## Start and connect

1. Make up a pipe name nobody else uses, such as `\\.\pipe\xleth-engine-<uuid>`, and a random token of 32
   bytes as hex.
2. Start `xleth-engine.exe` with both in its environment: `XLETH_ENGINE_PIPE` and `XLETH_ENGINE_TOKEN`. Keep
   its DLLs, `xleth-editor-host.exe` and `xleth-plugin-scanner.exe` beside it. It takes no arguments.
   Its log goes to stdout and stderr. **Read both, or send them to a file:** a full stdout pipe blocks the engine.
3. Connect to the pipe. The engine creates it, so retry every 10 ms or so until it is there.
4. Send `{"token":"<the token>","v":1}` within 5 seconds.
5. Wait for `{"ev":"ready","v":1}`. Now calls are answered.

The pipe takes one client, run by the same Windows user. A wrong token or version is dropped, and the engine
goes on waiting. If nobody gets in within 30 seconds it ends.

## Messages

Both directions use the same frame. Numbers are little-endian:

```
u32 jsonBytes | u32 binaryBytes | json (UTF-8) | binary
```

One message is at most 1 GiB. Most have no binary part.

| Who | Message | Meaning |
|---|---|---|
| UI | `{"id":7,"m":"timeline_getClips","a":[...]}` | Call a command. `a` is its list of arguments. `id` is yours to choose. |
| Engine | `{"id":7,"r":...}` | The result |
| Engine | `{"id":7,"e":"message"}` | It failed. `"unknown":true` is added if there is no such command. |
| Engine | `{"ev":"transport","n":12,"d":{...}}` | An event |
| UI | `{"ack":12}` | Event 12 has been dealt with. No answer comes. |

`"x":true` on a reply or an event means some values are markers, because JSON cannot hold them:

| Marker | Value |
|---|---|
| `{"$xlethType":"undefined"}` | No value. Commands that return nothing answer with this. |
| `{"$xlethType":"number","value":"NaN"}` | Also `"Infinity"` and `"-Infinity"` |
| `{"$xlethType":"Float32Array","at":0,"byteLength":4096}` | Bytes in the binary part. Also `Uint8Array`, `ArrayBuffer` and `Buffer`. |

The same markers work in arguments.

**Order.** Commands run one at a time, in the order sent, and are answered in that order. The exception is
`waveform_*`, which waits until the other commands already received are done. A long command, such as opening a
project, holds up the ones behind it and most events. Sound and the running preview go on. Allow 90 seconds
for `initialize` and `project_load`, and 30 for the rest.

A request that is not JSON, or has no `id`, ends the connection.

## Start-up order

```
initialize
engine_configure({...})        any time before project_load
events_subscribe([...])
preview_openMemory()
project_load("C:/.../MyProject")
```

- `initialize({ disablePreviewGpu?: bool })` → `true`. Opens the audio device and the graphics card. Do it once.
- `project_load(dir)` → `true`, or `false` if it could not be read. In that case the previous project stays open.
- `project_create(dir, name, videoSettings?)` and `project_newBlank()` start a new one.
- After a load, ask `project_validateMedia()` for missing files and `audio_getMissingPlugins()` for plugins
  that are missing or failed. These are answers, not events.
- `audio_setMainWindowHandle(hwndHex)` lets plugin windows belong to yours.

### `engine_configure({ setting: value })` → `{ ok, errors }`

This computer's settings, all in one call. Order does not matter: the engine applies them in the order that
works. Call it after `initialize` and before a project opens, because opening one is what builds its preview
files. Later calls work too and change only what they name.

| Setting | Value |
|---|---|
| `audioOutputDevice` | A name from `audio_getOutputDevices()` |
| `audioBufferSize` | Samples |
| `audioSampleRate` | Hz |
| `globalFormantPreserve` | true or false |
| `proxyCodec` | `"h264"` or `"intra"` |
| `previewProxyHeight` | 480 or 720. Anything else counts as 720. |
| `previewResolutionScale` | 0.25, 0.5, 0.75 or 1. Others go to the nearest. |
| `previewResolutionAutoMode` | true lets the engine lower and raise the preview size by itself |
| `previewEffectsBypass` | true draws the preview without visual effects |
| `previewPosterMode` | true shows still pictures in grid cells |
| `autosaveInterval` | Minutes between autosaves. 5 until you say otherwise, 0 turns it off. See [Saving](#saving). |

These are the names in XLETH's settings file, so a UI can pick them out and pass them on. `null` means "leave
it". A setting that fails does not stop the others: `ok` is false and `errors` says why, by name, as in
`{"ok":false,"errors":{"audioOutputDevice":"..."}}`. An unknown name is an error too, so do not pass the whole
settings file.

"Delete regenerable files when closing" is not in the list because it deletes files: call
`project_setPurgeOnClose(true)`.

## Events

`events_subscribe(["transport", "project:dirty"])` replaces the whole list and returns it, sorted. An unknown
name fails and changes nothing. Each new name is answered at once with its current value, if there is one, so
there is no need to ask first. `[]` stops them all. Only subscribed events cost anything.

**Answer every event with `{"ack":n}`** once you have handled it. Until you do, the engine holds back newer
values of that event and keeps only the last. So a UI that falls behind gets one old value and then the newest,
never a queue, and the engine never waits for it. A UI that never acknowledges gets each event once.
`engine:error` is counted for each `code` separately.

An event is a whole value, not a change. Only the newest matters, and nothing is sent while nothing changes.

| Event | At most every | `d` |
|---|---|---|
| `transport` | 30 ms | As `getTransportState`, plus `timeNs` while playing. See below. |
| `export:progress` | 100 ms | `{ running, percent (0 to 1), phase, outputPath, error, clippedSamples, normalization? }`. `phase` is `rendering`, `encoding`, `done`, `cancelled` or `error`. |
| `video-export:progress` | 100 ms | `{ running, percentage (0 to 100), phase, currentFrame, totalFrames, speed, eta, error, videoEncoderName, videoEncoderFallback, complete, failed }`. `phase` is 0 idle, 1 preroll, 2 rendering, 3 finalizing. |
| `proxy:progress` | 250 ms | `{ pending, inFlight, completed, total, codec, migration, rebuild }`, the last two each `{ active, total, completed, failed, progress }` |
| `clips:rendering` | 100 ms | `{ clipIds }`: clips whose sound is being processed |
| `project:dirty` | 100 ms | `{ dirty }`: there are unsaved changes |
| `plugin:loading` | as it happens | `{ loading, name?, vendor?, format?, phase?, context? }`. Sent before the plugin's own code runs, also during a project load. |
| `plugin:editors` | 100 ms | `{ editors: [{ trackId, nodeId, status, error? }] }`: windows of third-party plugins |
| `preview:memory` | as it happens | `{ name, bytes, version, width, height }`. See [Preview pictures](#preview-pictures). |
| `engine:error` | as it happens | `{ code, message, count }`. `count` is how often this code has come up. |

`engine:error` codes:

| Code | What happened |
|---|---|
| `audio-device` | The sound device stopped. The message says whether another one took over. |
| `plugin-crashed` | A plugin crashed while playing and was switched off |
| `preview` | The preview cannot draw |
| `proxy` | A preview file could not be made. The preview reads the original instead. |
| `autosave` | An autosave failed. The message says why. The project file is as it was, and it tries again at the next interval. |
| `upkeep` | The engine's own background work failed |

A command that fails says so in its reply, not in an event.

### Play position

A `transport` event holds `isPlaying`, `bpm`, the position in beats, bars, milliseconds and samples, and `sampleRate`.

`positionBeats` is what the listener hears now: the set position less the delay of plugins and the sound
device. `rawPositionBeats` is the set position. After seeking to beat 3, `rawPositionBeats` is 3 and
`positionBeats` may say 2.98. Draw the playhead from `positionBeats`. The same goes for `...Ms`, `...Bars` and
`...Samples`.

`timeNs` is when that was true, on the computer's steady clock in nanoseconds: `std::chrono::steady_clock`, or
`QueryPerformanceCounter`, in any process. So a UI can draw a smooth playhead between events:

```
beat = positionBeats + (now - timeNs) / 1e9 * bpm / 60        while isPlaying
```

### Not sent as events

**Meters, loudness, spectrum and waveforms.** They are large or constant, and would crowd out the rest. Nothing
is sent from the audio callback either: the engine's main thread looks for changes. Ask for these for now. They
are meant to get shared memory of their own later:

| Data | Ask with today |
|---|---|
| Track and master levels | `audio_getAllPeaks`, `audio_getMasterPeak`, `audio_getTrackPeak` |
| Loudness | `audio_getMasterLoudness` |
| Effect meters and history | `audio_getEffectMeter`, `audio_drainEffectVizFrames` |
| EQ spectrum and gain reduction, filter state | `audio_eqGetSpectrumData`, `audio_eqGetBandGR`, `audio_filterGetLiveState` |
| Sampler play positions | `timeline_getSamplerPlayPositions` |
| Waveforms | `waveform_*` |

Also without an event: plugin scans (`audio_getScanProgress`), media jobs (`media_takeFinished`), poster
warm-up (`posterPrepass_getStatus`), Sandbox renders, and edits themselves. Commands that edit return the
result, and after `undo_undo` or `undo_redo` the UI reads again what it shows.

## Playing and seeking

`play()`, `pause()`, `stop()`, `transport_seek(beat)`, `setBPM(bpm)`.

`transport_seek` works at any time. While stopped the preview draws the new position by itself. Only the newest
of several quick seeks is drawn. To show another moment without moving the play position, as when hovering, use
`video_requestPreviewFrameAtTimelinePosition({ beat })`.

During a video export a seek moves the position, and the picture follows when the export is done.

## Preview pictures

`preview_openMemory()` → `{ name, bytes, version, width, height }`. The engine creates the memory, names it and
sets its size. Open `name` read-only and map `bytes` bytes. Calling it again changes nothing.

`preview:memory` comes when the picture size changes, by a setting or by automatic mode. **If `name` is the
same, there is nothing to do:** every picture carries its own size. If it is new, open that one and close the
old, which stays readable until then. At present the memory has room for 960 x 540, and a smaller picture
never needs a new one.

There is no signal for a new picture. Look at `newest` once per screen refresh; that is one number.

### Layout, version 1

Little-endian. The header is at the start, and the pictures are where the slots say.

| Offset | Type | Header |
|---|---|---|
| 0 | u32 | `magic`, 0x564C5058 |
| 4 | u32 | `version`, 1. Goes up when an old reader would misread it. Refuse one you do not know. |
| 8 | u32 | `headerBytes`, 4096 |
| 12 | u32 | `slotCount`, 2 |
| 16 | u64 | `newest`: number of the newest picture, 0 before the first. Always rises, sometimes by more than one. |
| 24 | u64 | reserved |
| 32, 96 | 64 bytes each | slot 0 and slot 1 |

| Offset in slot | Type | Slot |
|---|---|---|
| 0 | u32 | `sequence`: odd while the engine is writing this slot |
| 4, 8 | u32 | `width`, `height` |
| 12 | u32 | `stride`: bytes from one row to the next |
| 16 | u32 | `format`. 1 is 4 bytes a pixel: blue, green, red, alpha. |
| 24 | u64 | `offset` of the first pixel, from the start of the memory |
| 32 | u64 | `frame`: this picture's number |
| 40 | i64 | `publishedNs`: when it was finished, on the clock of `timeNs` |
| 48 | f64 | `seconds`: the project time it shows, or -1 if none (a black picture) |

### Reading one picture

`xleth::preview::read()` in `PreviewMemory.h` does this:

1. Read `newest`. If it is 0, or the one you already show, stop.
2. Take slot `newest % 2` and read its `sequence`. If it is odd, start again.
3. Read the slot's numbers, then read `sequence` again. If it changed, start again.
4. Check that `offset + stride * height` lies inside the memory.
5. Copy the picture.
6. Read `sequence` once more. If it changed, the copy is torn: throw it away and start again.

After a few failed tries keep the old picture until the next refresh. Use acquire reads, and an acquire fence
before steps 3 and 6. Copy first and draw the copy: a picture can be overwritten two pictures later, so do not
draw straight from the memory.

`preview_setEnabled(false)` stops drawing while nobody can see it. `true` draws again by itself.

`initVideoSharedMemory` is the older kind, for XLETH's own window: the UI names it, has to know the size and
cannot tell a torn picture. It works as it always has. A UI uses one or the other: the last one opened gets the
pictures.

## Exporting

`audio_exportStart({...})` and `video_exportStart({...})` return `true` once started. `false` means one is
already running, and bad settings are an error. Both export the project's loop/render region, or all of it if none is set. Watch
`export:progress` or `video-export:progress` until `running` is false, then look at `error`, and at `phase`
(audio) or `complete` and `failed` (video). The event for a new export starts afresh, so an old "done" cannot be
taken for the new one.

`audio_exportCancel()` and `video_exportCancel()` ask it to stop. It ends like any other, so keep watching.

Live sound, the preview and the live project come back by themselves when an export ends, whether or not anyone
watched. During a video export there is no live sound and the preview is paused. Edits are safe: the export
works on a copy.

## Saving

`project_save()` → `true`, or `false` if it did not save: no folder yet, or a control is being dragged.
`project_saveAs(dir, name)` for the first time.

**The engine autosaves by itself.** Do not run a timer of your own. Set the interval with
`engine_configure({ autosaveInterval })`, in minutes: 5 if you never do, 0 for off. Opening or creating a project
and setting the interval start the count again.

- It writes the same `project.json` as `project_save()`, and only when there are unsaved changes.
- It never saves while something plays, exports or is dragged. A save that is due then waits, and comes one to
  two seconds after the last of them ends.
- It works whether or not the UI answers.
- It does not save a project that has no folder yet. Until the first `project_saveAs`, nothing protects it.

A save shows as `project:dirty` turning false, a failed one as `engine:error` with the code `autosave`. Neither
needs an answer.

**Say when something is dragged.** Call `undo_setGesture(true)` when the mouse button goes down anywhere in your
window and `undo_setGesture(false)` when it comes up or the window loses focus. This is also what makes one drag
one undo step. An open `undo_beginGroup` and a clip or colour preview session count as a drag too. If nothing
changes for 30 seconds, the engine takes the window for dead and saves anyway: clip controls and colour as they
were before the drag, everything else as it is. Later steps of that drag count as new changes.

Edits the UI still holds back, such as a Motion view state it sends after a delay, are not in the save.

## Ending

Call `shutdown()`, wait for the reply, then close the pipe. The engine ends within a moment. It does not save
first and does not ask, so check `project:dirty` before.

### When the UI ends

If the pipe closes, the engine finishes the calls it already has, then ends, without saving anything it was not
asked to. If one is stuck for 5 seconds it ends anyway. It never outlives its UI for long.

### When the engine ends

The pipe closes. The process's exit code says why:

| Code | Meaning |
|---|---|
| 0 | The UI closed the pipe |
| 2 | Started without a pipe name and a token |
| 3 | The pipe could not be made, perhaps because the name was taken |
| 4 | No UI connected within 30 seconds |
| 5 | The UI had gone and a call was stuck |
| Anything else | A crash, such as 0xC0000005. Often a plugin. |

A plugin that crashes while playing is switched off and reported as `plugin-crashed`. One that crashes while
loading, or damages memory, can end the engine. If the last `plugin:loading` said `loading: true`, it was
probably that one. In the next engine, `audio_getLastLoadCrash()` names it, and the plugin is left out from
then on until `audio_unquarantinePlugin` lets it back in.

Edits since the last save are gone, so offer to start a new engine and open the project again. Remember the play position before you subscribe to events: a new engine's first `transport` says beat 0. Seek to the old place once the project is open.

## Every command

Taken from the engine's source, grouped by the file each is in. Full comments are there, above each function.
`name?` may be left out. Ids are numbers from other commands. Time in the timeline is in ticks, 960 to a beat.
A result is shown where the source describes it.
Many older commands do nothing, or return `undefined`, when their arguments are wrong, so check what you send.
"JSON string" means a string you have to parse once more.

### Engine and project

`engine/src/XlethEngineService.cpp`

```
initialize({ disablePreviewGpu?: boolean }) → true
engine_configure({ setting: value }) → { ok, errors: { setting: message } }
shutdown()
getVideoDuration(sourceId: number)
project_load(dir: string)
project_newBlank() → { ok: bool, error?: string }
cache_getWorldActiveJobs() → number[]
engine_setGlobalStretchMethod(method: number)
engine_getGlobalStretchMethod() → number
engine_setGlobalFormantPreserve(enabled: boolean)
engine_getGlobalFormantPreserve() → boolean
project_create(dir: string, name: string, videoSettings?: object)
project_save()
project_saveAs(dir: string, name: string)
project_hasProjectDir()
project_importSource(filePath: string)
project_getSourceUsage(sourceId) → { samples, clips, patterns }
project_removeSource(sourceId, [cascade = false]) → { samples, clips, patterns } | false
project_validateMedia()
project_relinkSource(sourceId: number, newPath: string) → boolean
project_relinkRegionAudio(regionId: number, newPath: string) → boolean
project_getInfo()
project_isDirty() → bool. True when there are edits past the last savepoint.
project_getMotionViewState() → object | null
project_setMotionViewState(state: object | null) → true
project_setPurgeOnClose(enabled: boolean) → boolean: the value now in force.
project_setAutosaveInterval(minutes: number) → true. 0 or less turns it off.
project_takeLastPurge() → null | { projectDir, freedBytes, filesRemoved, filesFailed, categories[] }
project_cleanupScan()
project_cleanupRun() → { ok, freedBytes, filesRemoved, filesFailed, categories[] }
project_isExportRunning() → bool
loadSample(filePath: string)
```

### Events

`engine/src/service/XlethSvcEvents.cpp`

```
events_subscribe(names: string[]) → string[]
```

### Playing

`engine/src/service/XlethSvcTransport.cpp`

```
setBPM(bpm: number)
transport_getState() → the same as getTransportState
play()
stop()
pause()
getTransportState() → { isPlaying, bpm, positionBeats, positionMs, positionBars, positionSamples, rawPosition..., sampleRate, loopEnabled, loopArmed, pluginCrashCount, livePresentation...LatencySamples }
transport_seek(beatPos)
```

### Tempo, undo, loop region

`engine/src/service/XlethSvcTimeline.cpp`

```
timeline_getBPM()
timeline_getTempoLocked() → boolean
timeline_setBPM(bpm)
undo_undo()
undo_redo()
undo_canUndo()
undo_canRedo()
undo_getUndoDescription()
undo_getRedoDescription()
undo_beginGroup(label?) → token
undo_setGesture(active) → undefined
undo_endGroup(token) → bool (false: that group was already closed)
timeline_getGlobalStretchMethod() → number
timeline_getLoopRegion() → { startTick, endTick, loopEnabled, renderOrigin, tailMode, tailThresholdDb, tailMaxSeconds, renderScoped (derived, read-only) }
timeline_setGlobalStretchMethod(method: number) → void
timeline_setLoopRegion(region, minLengthTicks): undo-tracked, syncs transport.
timeline_setTempoLocked(locked: boolean) → void
timeline_getSlotBakeStatus(regionId?: number)
timeline_getSamplerPlayPositions(regionId) → { positions: number[] }
```

### Tracks and routing

`engine/src/service/XlethSvcTracks.cpp`

```
timeline_getTracks()
timeline_getTrackLayout()
timeline_getRouting()
timeline_addTrack({ name, volume?, pan?, muted?, solo?, order? }) → id
timeline_removeTrack(id, opts?): cascades to clips on that track.
timeline_setTrackMuted(trackId, muted)
timeline_setTrackVisualOnly(trackId, visualOnly)
timeline_setTrackVideoHidden(trackId, hidden)
timeline_setTrackSolo(trackId, solo)
timeline_setTrackOrder(trackIds[]) - undo-tracked visible track order
timeline_setTrackLayout({ rootOrder, folders })
timeline_createTrackFolder({ name, trackIds?, rootIndex? })
timeline_setTrackFolderName(folderId: number, name: string) → boolean
timeline_setTrackFolderCollapsed(folderId: number, collapsed: boolean) → boolean
timeline_removeTrackFolder(folderId: number) → boolean
timeline_setTrackOutputRoute(trackId, targetTrackId): undo-tracked route change.
timeline_setTrackRoutes(trackId, { targetTrackId, sends: [{ targetTrackId, gain }] })
timeline_setTrackSendGain(trackId, targetTrackId, gain)
timeline_addSidechainRoute(sourceTrackId, { targetTrackId, targetEffectInstanceId, gain?, preFader?, enabled? }) → { ok:true, routeId } | { ok:false, reason }.
timeline_removeSidechainRoute(sourceTrackId, routeId) → { ok } | { ok:false, reason }.
timeline_setSidechainRouteParams(sourceTrackId, routeId, { gain?, preFader?, enabled? }) → { ok } | { ok:false, reason }.
timeline_setTrackName(trackId, name)
timeline_setTrackFxMode(trackId, mode) → true on success, false for unknown track.
timeline_setTrackGraphState(trackId, graphState, undoable?) → true on success.
timeline_setTrackColor(trackId, { mode: 'auto' | 'paletteSlot' | 'custom', slot?: 1..16, customColor?: '#RRGGBB' })
```

### Sources and samples

`engine/src/service/XlethSvcRegions.cpp`

```
timeline_getSources()
timeline_getRegions()
timeline_getRegionsByLabel(label: string)
timeline_addRegion({ sourceId?, name, label?, startTime?, endTime?, audioFilePath? }) → id
timeline_modifyRegion(id, { name?, label?, startTime?, endTime?, ... })
timeline_setSyllables(id, syllables[])
timeline_getSyllables(id) → syllables[]
timeline_removeRegion(id)
timeline_getRegionAudioInfo(regionId)
```

### Clips

`engine/src/service/XlethSvcClips.cpp`

```
timeline_addClipsBatch([{ ...same shape as timeline_addClip... }, ...]) → [id, ...]
timeline_pasteClipsBatch({ removeClipIds: [id,...], clips: [ ...addClip shape... ] })
timeline_moveClipsBatch([{ clipId, trackId, positionTicks }, ...])
timeline_removeClipsBatch([id, ...]) → number[] (ids actually removed)
timeline_autoTrimClip(clipId, thresholdDb) → { success, trimmed, newOffset?, newDuration?, reason? }
timeline_spliceClipsAtPlayhead([{clipId, splitTick}, ...])
timeline_quantizeClipsBatch(specs[])
timeline_getClips()
timeline_getClipsOnTrack(trackId: number)
timeline_getClipsInRange(startBeat: number, endBeat: number)
timeline_addClip({ trackId, regionId, positionTicks, durationTicks, regionOffsetTicks?, syllableIndex?, velocity?, pitchOffset?, pitchOffsetCents?, reversed?, stretchRatio?, stretchMethod?, formantPreserve?, fadeInPercent?, fadeOutPercent?, fadeInX1?, fadeInY1?, fadeInX2?, fadeInY2?, fadeOutX1?, fadeOutY1?, fadeOutX2?, fadeOutY2?, modulation? }) → id
timeline_removeClip(id)
timeline_moveClip(id, trackId, posTicks) → clipObject | undefined
timeline_resizeClip(id, durTicks) → clipObject | undefined
timeline_resizeClipLeft(id, posTicks, durTicks, regionOffsetTicks) → clipObject | undefined
timeline_stretchClip(id, durTicks) → clipObject | undefined
timeline_stretchClipLeft(id, posTicks, durTicks) → clipObject | undefined
timeline_pitchShiftClip(clipId, semitoneDelta, centsDelta) → clipObject
timeline_reverseClip(clipId) → clipObject
timeline_setClipParams(clipId: number, params: object)
timeline_beginClipControlEdit(clipId: number)
timeline_previewClipControlEdit(sessionId: number, patch: object)
timeline_commitClipControlEdit(sessionId: number, finalPatch: object)
timeline_cancelClipControlEdit(sessionId: number)
timeline_setClipModulation(clipId: number, modulation: object) → clipObject
timeline_setClipModulationBatch([{ clipId, modulation }, ...]) → Clip[]
```

### Patterns, notes, sampler

`engine/src/service/XlethSvcPatterns.cpp`

```
timeline_moveNotesBatch(patternId, moves[])
timeline_addNotesBatch(patternId, notes[])
timeline_editPatternNotes(patternId, notes[])
timeline_resizeNotesBatch(patternId, resizes[])
timeline_previewNote(regionId, pitch, velocity, lengthSec?)
timeline_setPatternName(patternId, name)
timeline_setPatternRegion(patternId, regionId)
timeline_convertToPatternTrack(trackId)
timeline_convertToClipTrack(trackId)
timeline_setNoteSlide(patternId, noteId, isSlide, curveCx?, curveCy?)
timeline_addPattern({ name, regionId, lengthTicks }) → patternId
timeline_getPattern(patternId) → Pattern | null
timeline_getAllPatterns() → Pattern[]
timeline_removePattern(id)
timeline_updateSamplerSettings(regionId, { rootNote?, attackMs?, decayMs?, sustain?, releaseMs?, loopEnabled?, loopStart?, loopEnd?, crossfadeEnabled? })
timeline_setSamplerModulation(regionId: number, modulation: object)
timeline_getSamplerModulation(regionId: number)
timeline_getPatternAudioInfo(patternId)
timeline_autoLoopForSelection(regionId, selStart?, selEnd?, slotIndex?)
timeline_addPatternBlock({ trackId, patternId, positionTicks, durationTicks, offsetTicks?, transposeSemis? })
timeline_addPatternBlocksBatch([{ trackId, patternId, positionTicks, durationTicks, offsetTicks?, loopEnabled?, transposeSemis? }, ...]) → PatternBlock[]
timeline_pastePatternBlocksBatch({ removeBlockIds: [id,...], blocks: [...] })
timeline_getPatternBlocks() → PatternBlock[]
timeline_removePatternBlock(id)
timeline_movePatternBlock(id, trackId, posTicks)
timeline_resizePatternBlock(id, durTicks)
timeline_resizePatternBlockLeft(id, newPosTicks, newDurTicks, newOffsetTicks)
timeline_setPatternBlockLoop(id, enabled)
timeline_transposePatternBlocksBatch(blockIds: number[], deltaSemis) → PatternBlock[]
timeline_addNote(patternId, { positionTicks, durationTicks, pitch, velocity? }) → noteId
timeline_removeNote(patternId, noteId)
timeline_moveNote(patternId, noteId, posTicks, pitch)
timeline_resizeNote(patternId, noteId, durTicks)
timeline_setNoteVelocity(patternId, noteId, velocity)
sampler_getPreviewRouting() → { mode, selectedTrackId }
sampler_setPreviewRouting(mode: number, selectedTrackId: number) → void
sampler_getPreviewRouteTrack(regionId) → number
timeline_previewNoteOff(regionId, pitch)
timeline_previewAllNotesOff(regionId)
timeline_startPatternAudition(patternId, loop) → boolean
timeline_stopPatternAudition(): ends a pattern audition; its voices release.
timeline_setPatternAuditionLoop(loop): live: off lets the current pass finish.
timeline_getPatternAuditionState() → { active, patternId, loop, positionTicks }
fsc_parse(filePath)
```

### Sample slots

`engine/src/service/XlethSvcSampleSlots.cpp`

```
timeline_addSampleSlot(regionId, filePath) → { success, slotIndex?, error? }
timeline_removeSampleSlot(regionId, slotIndex) → { success, error? }
timeline_setSlotAudio(regionId, slotIndex, filePath) → { success, error? }
timeline_duplicateSampleSlot(regionId, sourceSlotIndex) → { success, slotIndex?, error? }
```

### Automation

`engine/src/service/XlethSvcAutomation.cpp`

```
automation_getLanes(ownerTrackId?) → AutomationLane[]
automation_getClips(laneId?) → AutomationClip[]
automation_getEnvelopes(envelopeId?) → AutomationEnvelope[]
automation_addLane({ ownerTrackId, index? }) → laneId (-1 on reject)
automation_removeLane(laneId) → bool (cascades to the lane's clips)
automation_addEnvelope({ ownerTrackId, effectInstanceId, parameterId, points? })
automation_addClip({ laneId, envelopeId, positionTicks, durationTicks, offsetTicks? })
automation_addClipsBatch([{ laneId, envelopeId, positionTicks, durationTicks, offsetTicks? }, ...]) → AutomationClip[]
automation_removeClip(clipId) → bool
automation_moveClip(clipId, laneId, positionTicks) → bool
automation_resizeClip(clipId, durationTicks) → bool (false = rejected)
automation_resizeClipLeft(clipId, positionTicks, durationTicks, offsetTicks) → bool
automation_makeClipUnique(clipId) → new envelopeId (-1 on failure)
automation_addPoint(envelopeId, { tick, value, curveType?, tension? }) → bool
automation_removePoint(envelopeId, pointIndex) → bool
automation_movePoint(envelopeId, pointIndex, tick, value) → bool
automation_setPointCurve(envelopeId, pointIndex, curveType, tension) → bool
automation_setEnvelopePoints(envelopeId, points[]) → bool
automation_getClipsForEffectInstance(ownerTrackId, effectInstanceId)
automation_removeForEffectInstance(ownerTrackId, effectInstanceId) → removed count
automation_getBaseValue({ ownerTrackId, effectInstanceId, parameterId })
automation_setBaseValue({ ownerTrackId, effectInstanceId, parameterId }, value) → bool
automation_evaluateAtTick({ ownerTrackId, effectInstanceId, parameterId }, tick)
automation_getPlanDiagnostics() → { targetCount, windowCount, pointCount, overflowed, droppedTargets, droppedWindows, unresolvedClips, resolvedTargets }
automation_refreshPlan() → void
```

### Mixer and audio device

`engine/src/service/XlethSvcMixer.cpp`

```
audio_getMasterPeak() → { peakL, peakR }
audio_getMasterLoudness() → { enabled, momentary, shortTerm, integrated, momentaryMax, shortTermMax, lra, truePeakDbtp }
audio_setMasterLoudnessEnabled(enabled) → boolean (the state now in effect)
audio_resetMasterLoudness() → boolean
audio_resetMasterClip() → true. Clears the clipped-sample count and its peak.
audio_getTrackPeak(trackId) → { peakL, peakR }
audio_getAllPeaks() → { master: {peakL, peakR}, tracks: { [trackId]: {peakL, peakR} } }
audio_setTrackVolume(trackId, volume) → undefined
audio_setTrackPan(trackId, pan) → undefined
audio_setTrackSpread(trackId, spread) → undefined
audio_setMasterVolume(volume) → undefined
audio_getMasterVolume() → number
audio_setMetronome({ enabled?, volume?, sound? }) → { enabled, volume, sound }
audio_getOutputDevices() → string[]
audio_getCurrentOutputDevice() → string
audio_setOutputDevice(name) → { ok: bool, error: string }
audio_rescanDevices() → string[] (same shape as audio_getOutputDevices, so the UI reuses its existing device-list handling with no new parsing)
audio_getSupportedSampleRates() → number[]
audio_getDeviceInfo() → { sampleRate, bufferSize, latencyMs, outputDevice, driver, devicePeriodMs, deadlineMs, deadlineSource, bufferSizes, defaultBufferSize }
audio_setBufferSize(bufferSize) → { ok: bool, error: string }
audio_setSampleRate(sampleRate) → { ok: bool, error: string }
```

### Effects

`engine/src/service/XlethSvcEffects.cpp`

```
audio_setEffectVisualizationEnabled(trackId, nodeId, enabled) → bool
audio_drainEffectVizFrames(trackId, nodeId, maxBuckets) → { type: "compressor"|"unknown", schema: number, bucketSize: number ...}
audio_addEffect(trackId, pluginId, position) → { nodeId: number }
audio_removeEffect(trackId, nodeId) → bool
audio_moveEffect(trackId, nodeId, newPosition) → bool
audio_setEffectBypass(trackId, nodeId, bypassed) → bool
audio_addMasterEffect(pluginId, position) → { nodeId: number }
audio_removeMasterEffect(nodeId) → bool
audio_moveMasterEffect(nodeId, newPosition) → bool
audio_setMasterEffectBypass(nodeId, bypassed) → bool
audio_getEffectChain(trackId) → JSON array [{nodeId, pluginId, position, bypassed}, ...]
audio_getMasterEffectChain() → JSON array
audio_getEffectChainSnapshot(trackId) → JSON string (full graph serialization)
audio_getMasterEffectChainSnapshot() → JSON string (full graph serialization)
audio_applyEffectChainPreset(trackId, effectsJson, label, replace, undoable) → JSON string
audio_applyMasterEffectChainPreset(effectsJson, label, replace, undoable) → JSON string
audio_getEffectParameters(trackId, nodeId) → JSON string
audio_setEffectParameter(trackId, nodeId, paramId, value) → bool
audio_getEffectMeter(trackId, nodeId) → JSON string
audio_addGraphEffectNode(trackId, effectInstanceId, pluginId) → number engineNodeId (-1 on failure)
audio_removeGraphEffectNode(trackId, effectInstanceId) → bool
audio_getGraphEffectEngineNodeId(trackId, effectInstanceId) → number | null
audio_getGraphEffectParameters(trackId, effectInstanceId) → JSON string
audio_getGraphEffectParameterValue(trackId, effectInstanceId, parameterId) → JSON string
audio_setGraphEffectParameterNormalized(trackId, effectInstanceId, parameterId, normalizedValue) → JSON string
audio_hydrateGraphEffectNodes(trackId, graphEffectNodes) → { ok, mapping, skipped, failures }
audio_syncLinearGraphTopology(trackId, topology) → { ok, reason?, ... }
audio_syncGraphTopology(trackId, topology) → { ok, mode?, reason?, ... }
audio_adoptGraphEffectNodes(trackId, mapping) → { ok, adopted, skipped }
```

### EQ, filter, waveshaper, APEX

`engine/src/service/XlethSvcEqWs.cpp`

```
audio_eqAddBand(trackId, nodeId) → number (band index or -1)
audio_eqRemoveBand(trackId, nodeId, bandIndex) → boolean
audio_eqSetBandParam(trackId, nodeId, bandIndex, paramName, value) → boolean
audio_eqGetResponseCurve(trackId, nodeId) → Float32Array (5 x 512 floats, dB)
audio_eqGetSpectrumData(trackId, nodeId) → { post: Float32Array, pre: Float32Array | null }
audio_eqSetPreSpectrum(trackId, nodeId, enabled) → boolean
audio_eqGetBands(trackId, nodeId) → JSON string [{index, freq, gain, q, type, enabled}, ...]
audio_eqGetBandGR(trackId, nodeId) → Float32Array[16] (per-band GR in dB)
audio_eqSetGlobalParam(trackId, nodeId, paramName, value) → boolean
audio_eqGetGlobalParams(trackId, nodeId) → JSON string {linphase, oversample}
audio_eqGetSampleRate(trackId, nodeId) → number (sample rate in Hz)
audio_filterAddSlot(trackId, nodeId) → number (slot index or -1)
audio_filterRemoveSlot(trackId, nodeId, slotIndex) → boolean
audio_filterSetSlotParam(trackId, nodeId, slotIndex, paramName, value) → boolean
audio_filterGetSlots(trackId, nodeId) → JSON string
audio_filterGetResponseCurve(trackId, nodeId) → Float32Array (512 floats, dB)
audio_filterGetLiveState(trackId, nodeId) → Float32Array
audio_apexGetCurves(trackId, nodeId) → JSON string
audio_apexGetBandCurve(trackId, nodeId, band) → JSON string
audio_apexSetBandCurve(trackId, nodeId, band, curveJson) → boolean
audio_apexResetBandCurve(trackId, nodeId, band) → boolean
audio_getEffectLatency(trackId, nodeId) → { ok, pluginId, latencySamples, latencyMs, sampleRate ...}
audio_smartBalanceGetDebug(trackId, nodeId)
audio_wsGetCurvePoints(trackId, nodeId) → JSON string [[x,y], ...]
audio_wsSetCurvePoints(trackId, nodeId, pointsJSON) → boolean
audio_wsSetPreset(trackId, nodeId, presetIndex) → boolean
```

### Plugins

`engine/src/service/XlethSvcPlugins.cpp`

```
audio_setMainWindowHandle(hwndHex: string) → void
audio_scanPlugins(opts?: { mode?: 'incremental'|'full', retryFailed?: bool })
audio_cancelPluginScan() → { ok: true, wasScanning: bool }
audio_getPluginSearchPaths()
audio_setPluginSearchPaths(format: string, user: string[], useDefaults: bool)
audio_retryFailedPlugins(paths: string[] | 'all')
audio_getScanProgress() → { scanning, done, scanned (= done, legacy), total, current, skippedUnchanged, skippedFailed, failedNew, failedCount, cancelled, mode }
audio_getFailedPlugins() → JSON string: the PERSISTED failure list
audio_getPluginLibrary() → { entries: [{ stableId, legacyId, format, name, vendor, version, rawCategory, isInstrument, numInputs, numOutputs, fileOrIdentifier, fileTime }], failures: [{ format, path, reason, fileTime, firstSeen, lastAttempt, attempts }], quarantined: [{ format, uniqueId, deprecatedUid, name, vendor, fileOrIdentifier, phase, context, crashedAt, crashes }] }
audio_openPluginEditor(trackId, nodeId) → { hasEditor: boolean }
audio_closePluginEditor(trackId, nodeId) → boolean
audio_closeAllPluginEditors() → void
audio_isPluginEditorOpen(trackId, nodeId) → boolean
audio_getPluginEditorStatus(trackId, nodeId)
audio_getMissingPlugins() → JSON string
audio_retryMissingPlugin(trackId: number, nodeId: number) → { success: boolean }
audio_removeAllMissing() → void
audio_resetCrashedPlugin(trackId, nodeId) → boolean
audio_getLastLoadCrash() → { version, pid, format, name, vendor, fileOrIdentifier, uniqueId, deprecatedUid, phase, context, ts, quarantined: true } | null
audio_unquarantinePlugin(format: string, uniqueId: string|number, deprecatedUid: string|number)
```

### Preview

`engine/src/service/XlethSvcPreview.cpp`

```
preview_openMemory() → { name, bytes, version, width, height }
getCurrentFrame()
initVideoSharedMemory(name: string, width: number, height: number, capacityWidth?: number, capacityHeight?: number)
sync_getStats()
getFrameRGBA()
getSyncStats()
setVideoResolution(width: number, height: number)
timeline_getPreviewResolutionScale()
timeline_getPreviewEffectsBypass()
timeline_getPreviewPosterMode()
timeline_getPreviewProxyHeight()
timeline_setPreviewResolutionScale(scale: number): 0.25, 0.5, 0.75 or 1. Turns automatic mode off.
timeline_setPreviewEffectsBypass(enabled: boolean)
timeline_setPreviewResolutionAutoMode(enabled: boolean)
timeline_setPreviewPosterMode(enabled: boolean)
timeline_setPreviewProxyHeight(height: number): 480 or 720
```

### Picture layout

`engine/src/service/XlethSvcGrid.cpp`

```
timeline_getGridLayout() → { columns, rows, fullscreenLayers, previewFps, gapScale }
timeline_setGridLayout(layout)
timeline_setFullscreenLayers(layers: Array<{trackId, placement, opacity}>)
timeline_setPlacementZOrder(trackId, zOrder)
timeline_setPreviewFps(fps)
```

### Visual effects

`engine/src/service/XlethSvcVisualFx.cpp`

```
timeline_getVisualEffectChain(trackId) → array of {type, bypassed, params[]}
timeline_getMotionBlur() → { enabled: boolean, shutterAngle: number }
timeline_setMotionBlur({ enabled?: boolean, shutterAngle?: number }) → object
timeline_getMasterFx() → MasterFx[]
timeline_setMasterFx(list: MasterFx[]) → MasterFx[] (post-state)
timeline_setVideoFlipConfig(trackId, configObj)
timeline_setVideoHoldLastFrame(trackId, hold)
timeline_setVideoHoldLastFrameThreshold(trackId, thresholdBeats)
timeline_setVideoHoldBehavior(trackId, { smart?: boolean, keepPlaying?: boolean })
timeline_setTrackCornerRadius(trackId, value)
timeline_setTrackBounceSettings(trackId, bounceObj)
timeline_setTrackZoomPanRotSettings(trackId, zprObj)
timeline_setTrackZprTracks(trackId, tracksObj)
timeline_setTrackPingPongSettings(trackId, ppObj)
timeline_setTrackSlideNoteEffect(trackId, sObj)
timeline_setTrackNoteFade(trackId, nObj)
timeline_addVisualEffect(trackId, effectType) → number (new effect index)
timeline_removeVisualEffect(trackId, effectIndex)
timeline_reorderVisualEffect(trackId, fromIndex, toIndex)
timeline_setVisualEffectParam(trackId, effectIndex, paramIndex, value)
timeline_setVisualEffectBypassed(trackId, effectIndex, bypassed)
timeline_setVisualEffectChainPreviewMuted(trackId, muted)
timeline_setTrackVisualEffectChainOrder(trackId, newOrder[])
```

### Color grade

`engine/src/service/XlethSvcColorGrade.cpp`

```
colorGrade_get({ level, id })
colorGrade_getAll()
colorGrade_preview({ level, id }, grade)
colorGrade_commit({ level, id }, grade, label?)
colorGrade_cancel({ level, id })
colorGrade_setMany([{ level, id, grade }], label?)
colorGrade_analyze(target, { refresh? }) → { ok, analysis, auto, error }
colorGrade_setCompare(enabled: boolean): show the preview without grades
colorGrade_checkLut(filePath: string) → { ok, error?, ... }
```

### Lens, Roam, Sweep, clones

`engine/src/service/XlethSvcLensRoam.cpp`

```
timeline_setClipLens(clipId, params) → { clipId, changed, lens }
timeline_resetClipLens(clipId) → { clipId, changed, lens }
timeline_setTrackLens(trackId, regionId, params) → { trackId, regionId, changed, explicit, lens }
timeline_resetTrackLens(trackId, regionId) → { trackId, regionId, changed, explicit, lens }
timeline_setTrackRoam(trackId, params) → { trackId, changed, roam }
timeline_resetTrackRoam(trackId) → { trackId, changed, roam }
timeline_getLensRoam({ clipIds?, sources?: [{trackId, regionId}], trackIds? })
timeline_setNoteLensMode(notes: [{patternId, noteId}], mode: 'Follow'|'Nudge'|'Own')
timeline_setNoteLensKeys(note: {patternId, noteId}, keys: [{channel, anchor, pos, value, interp?, bez?, elastic?}])
timeline_revertNotesToFollow(notes: [{patternId, noteId}]) → { changed, notes }
timeline_setHitCurve(trackId, regionId, curve: { keys: [...], zones?: {headTicks?, tailTicks?, shortNote?} })
timeline_applyHitPreset(trackId, regionId, name: 'Still'|'Punch'|'Punch + drift'|'Zoom pulse')
timeline_setTrackRoamKeys(trackId, keys: [{channel, anchor: 'Origin', pos, value, interp?, bez?, elastic?}])
timeline_setTrackSweepKeys(trackId, keys: [{channel, anchor: 'Origin', pos, value, interp?, bez?, elastic?}])
timeline_setTrackFxKeys(trackId, keys: [{uid, param, pos, value, interp?, bez?, elastic?}])
timeline_setTrackParent(trackId, parentTrackId (-1: none), opts?)
timeline_setTrackMasks(trackId, masks[]) → { trackId, changed, masks }
timeline_addClone(sourceTrackId, kind: 'Voice'|'Trail', opts?)
timeline_setCloneSettings(trackId, patch) → { trackId, changed, clone }
timeline_reorderClones(sourceTrackId, cloneIds[]) → { sourceTrackId, changed }
timeline_setNotesVoicePin(notes: {patternId, noteId}[], pin: number (-1: automatic))
timeline_getVoiceAssignment(trackId) → { trackId, voices, cloneIds, patterns: [{ patternId, notes: [{ noteId, voice, overflow }] }] }
timeline_setClipLensKeys(clipId, keys: [{channel, anchor: 'Origin', pos, value, interp?, bez?, elastic?}])
timeline_setNotesLensKeys(entries: [{patternId, noteId, keys: [...]}]) → { changed, notes }
timeline_getHitPresets() → [{ name, keys: [...], zones: {headTicks, tailTicks} }]
```

### Preview files

`engine/src/service/XlethSvcProxy.cpp`

```
proxy_getStatus()
proxy_getCodec()
proxy_setCodec('h264' | 'intra')
```

### Posters

`engine/src/service/XlethSvcPoster.cpp`

```
posterPrepass_getStatus(): read-only snapshot of the PER-CELL poster warm pass.
posterPrepass_skip()
```

### Source player

`engine/src/service/XlethSvcSource.cpp`

```
source_loadSource(filePath) → { success, duration }
source_playSource(startTime)
source_playRegionPreview(startTime, endTime)
source_pauseSource()
source_resumeSource()
source_seekSource(timeSeconds)
source_stopSource()
source_getPosition() → number (seconds)
source_isPlaying() → boolean
source_unloadSource()
video_openSource(sourceId) → { success, width, height, fps, duration }
video_closeSource(sourceId)
video_getFrame(sourceId, timeSeconds, [maxWidth], [maxHeight], [quality])
video_requestPreviewFrameAtTimelinePosition({ beat } | { ticks } | { seconds })
```

### Waveforms

`engine/src/service/XlethSvcWaveform.cpp`

```
waveform_getRegionPeaks(regionId, startTime, endTime, targetPixels, channel)
waveform_getRawSamples(regionId, startSample, endSample, channel)
waveform_getFilePeaks(filePath, startTime, endTime, targetPixels, channel)
waveform_getClipPeaks(clipId, startSec, endSec, numPeaks)
```

### Media jobs

`engine/src/service/XlethSvcMediaJobs.cpp`

```
media_start({ id, kind, path, timeoutMs, ... })
media_takeFinished() → [{ id, ok, error?, ... }]
```

These run beside everything else. Keep calling `media_takeFinished` while any is running, because that is also
what ends the ones past their limit. `kind` is `probe` (length and sound format), `still`, `cover`,
`frame` (`seek`), or `audio` (`output`, `start?`, `length?`), which writes a WAV. See `engine/src/MediaJobs.h`.

### Sample media: swap and external edit

`engine/src/service/XlethSvcRegionMedia.cpp`

```
audio_exportRegion(regionId) → { success, path, duration }
audio_swapRegionAudio(regionId, processedFilePath) → { success, swappedPath }
audio_loadRegionAudio(regionId) → sampleId
audio_probeAudioDuration(filePath) → number (seconds, 0 on failure)
audio_revertRegionAudio(regionId) → { success }
video_exportRegion(regionId) → { success, path, duration }
video_swapRegionVideo(regionId, replacementFilePath) → { success, swappedPath, durationMismatch }
video_revertRegionVideo(regionId) → { success }
audio_mapRegionToSample(regionId, sampleBankId)
audio_loadSourceRegion(filePath, startTime, endTime) → sampleId
```

### Export

`engine/src/service/XlethSvcExport.cpp`

```
audio_exportStart({ outputPath, format, sampleRate, bitDepth, mp3Bitrate, flacLevel, normalizationEnabled?, targetLufs?, maxDbtp?, allowUpwardGain? }) → bool
video_exportStart({ outputPath, videoCodec, hwEncoder, width, height, fpsNum, fpsDen, crf, videoBitrate, audioCodec, sampleRate, audioBitrate, startBeat?, endBeat?, useSourceMedia? }) → bool
video_computeDurationSeconds(startBeat, endBeat) → number
audio_exportGetProgress() → { running, percent, phase, outputPath, error }
audio_exportCancel() → bool
video_exportGetProgress() → { running, percentage, phase, currentFrame, totalFrames, speed, eta, error, complete, failed }
video_exportCancel() → bool
```

### MIDI

`engine/src/service/XlethSvcMidi.cpp`

```
midi_parseSummary(filePath: string) → object
midi_importFull(filePath: string, optionsJson: string) → { ..., binary notes }, for midi_executeImport
midi_executeImport(noteData: ArrayBuffer | Buffer | Uint8Array, optionsJson: string)
midi_getReimportTargets() → Array<{ trackId, name, visualOnly, patternId, patternCount, blockCount, regionId, eligible }>
```

### Sample Sandbox

`engine/src/service/XlethSvcSandbox.cpp`

```
sandbox_open(sourceRef: number, name?: string, source?: object)
sandbox_duplicateLayer(layerId: number, name?: string)
sandbox_close(layerId: number) → { success[, reason] }
sandbox_stackAdd(layerId: number, op: object, index?: number)
sandbox_stackRemove(layerId: number, opId: number) → { success[, reason] }
sandbox_stackReorder(layerId: number, fromIndex: number, toIndex: number)
sandbox_stackSetParam(layerId: number, opId: number, op: object)
sandbox_stackSetBypassed(layerId: number, opId: number, bypassed: boolean)
sandbox_render(layerId: number, trigger?: string) → { success, queued, pending }
sandbox_getRenderedBuffer(layerId: number)
sandbox_getSpectrogram(layerId: number)
sandbox_getPitchTrack(layerId: number)
sandbox_bake(layerId: number) → { success, numChannels, numSamples }
sandbox_copySelection(layerId: number, startSample: number, endSample: number)
sandbox_setLayerMix(layerId: number, gainDb: number, pan: number, offsetSamples: number)
sandbox_setLayerMuted(layerId: number, muted: boolean) → { success[, reason] }
sandbox_setLayerSoloed(layerId: number, soloed: boolean) → { success[, reason] }
sandbox_renderComposite()
sandbox_bakeComposite(name?: string)
sandbox_extractSelection(layerId: number, dabs: array, name?: string)
sandbox_swapIn(layerId: number, trackId: number, regionId: number, opts?: object)
sandbox_getWorkspace() → string (SandboxCore::toJson(), JSON-encoded)
sandbox_undo()
sandbox_redo()
sandbox_getHistory() → { canUndo, canRedo, undoDomain, redoDomain, undoDescription, redoDescription, sandboxUndoCount, undoCount, redoCount, undo: [{description, domain}], redo: [...] }
```

### Graphics card, encoders, diagnostics

`engine/src/service/XlethSvcGpuDiag.cpp`

```
preview_setEnabled(enabled: boolean) → undefined
gpu_setAdapter(index) → {success, name, vramMB}
diag_getVisualPreviewDiagnostic() → object, for bug reports and tests
diag_getSamplerState() → { playback: [...], preview: [...] }
diag_getBankStats() → { slots, live, mipmapEntries, retired }
diag_stallAudioDevice()
hwenc_refresh() → void
hwenc_getAvailableEncoders(codec: string) → [{name, displayName, isHardware, isAvailable}]
hwenc_getDefaultEncoder(codec: string) → string (encoder name)
gpu_getAvailableGpus() → [{name, vendor, vendorId, vramMB, isDiscrete, isDefault}]
```

### Audio performance

`engine/src/service/XlethSvcPerf.cpp`

```
audio_setRealtimeDiagnosticsEnabled(enabled) → boolean
getAudioPerformanceTelemetry() → plain object
startAudioPerformanceCapture(options) → { status, durationSeconds, startedAt }
audio_startAudioPerformanceCapture()
stopAudioPerformanceCapture() → report object
audio_stopAudioPerformanceCapture()
exportAudioPerformanceCaptureReport(options) → { jsonPath, markdownPath, report }
audio_exportAudioPerformanceCaptureReport()
captureAudioPerformanceReport(options) → { jsonPath, markdownPath, report }
audio_captureAudioPerformanceReport()
audio_setTestDeviceOutputLatencySamplesForDiagnostics(samples) → boolean
audio_getRealtimeDiagnostics() → JSON string
audio_getAudioPerformanceTelemetry()
```

Not for another process: `initFrameOutput` and `getFrameBuffer` share raw memory and only work inside Node.
