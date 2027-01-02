# XLETH Updates

A running, bulleted log of what changed in XLETH: new features, changes and bug
fixes. Newest first. Unreleased work sits in the top section until a build is cut,
then it moves under that build's heading. `CHANGELOG.md` keeps the longer
prose write-ups; this file is the quick list.

**How this file is kept current:** every commit that adds, changes or fixes
something a user or developer would notice gets a bullet under `Unreleased`
(Added / Changed / Fixed) in the same commit. Cutting a build means renaming
`Unreleased` to the build name and starting a new empty `Unreleased`.

Only code changes are listed: new features, updates and bug fixes. Audits,
verification reports, licences, design docs, benches and test-only changes are
left out.

Baseline: the 1.2.3-beta build (commit `e68d738`, 2026-09-20). There is no
`v1.2.3` git tag; the commit was found from the build's file time.

---

## Unreleased

### Added

- **The Qt app, first version.** `qt/` holds the app that will replace the Electron one. So far it is the bare
  frame: it opens a project, shows the live preview, plays, seeks, undoes and saves, asks about unsaved changes
  (also when Windows shuts down) and brings a stopped engine back. The timeline, mixer and browser are still
  empty. It is built with `qt\build.bat` and is not in the normal build or the installer.
- **Themes in the Qt app.** It starts in the theme chosen in the Electron app: one of the five shipped ones or your
  own file, unchanged, with the same colour for every one of the 643 names. A broken theme file gives the default
  theme and says what is wrong with it.
- **Knobs, faders, number boxes, sliders, buttons and text fields for the Qt app.** They look and behave as in the
  Electron app: fine drag, wheel, typing, reset, Escape, keyboard, one undo step per drag. Screen readers get each
  one's name and value. New: a fader's value can be typed after a double-click, and Ctrl+Z during a drag cancels it.
- **The engine tells its UI what changes.** `xleth-engine.exe` can now send play position, export, preview
  file and clip-render progress, unsaved state, plugin loading and engine errors by itself, so a UI no longer
  has to keep asking. A UI that falls behind gets only the newest value and cannot slow the engine down.
  XLETH's export progress uses it; the rest is for the coming Qt app.
- **An app on the engine needs fewer calls.** `engine_configure` takes all audio and preview settings at once, in any
  order. Seeking while stopped draws the new picture by itself. After an export, live audio and the preview come
  back even if nobody asks for its progress.
- **Preview pictures that say what they are.** `preview_openMemory` gives a UI shared memory that the engine
  creates and keeps the right size. Each picture carries its number, time, size and pixel format, and a UI can
  tell when it read one half-written (`engine/src/video/PreviewMemory.h`). XLETH's own preview still uses the
  older kind, which has not changed.
- **H.264 export and proxies on PCs with no working encoder.** When neither the graphics card nor Windows
  can encode H.264 (Windows N without the Media Feature Pack, some Wine setups), XLETH now uses its own
  libx264. Exports there used to come out as MPEG-4 and proxies as the large all-intra kind. PCs where an
  encoder works keep the one they had. The bundled FFmpeg libraries are now under the GPL.
- **Set a picture's opacity by hand.** PanCrop has an Opacity value for a clip, a sample on a track or one
  note, and you can key it. By default the picture still follows velocity and fades; a value you set
  replaces them just there, and Ctrl+click goes back to following. Versions before this one drop these
  values when they save the project.
- **Stop a whole track's picture following the sound.** Track Motion has "Follow velocity" and, on Clip
  tracks, "Follow fades". Both are on, as before.
- **Select clips and notes together in Motion view.** Click, Shift+click, Ctrl+click or drag a box over clips
  and Reel notes on any tracks. The Inspector then sets Zoom, Center and Opacity for all of them in one undo
  step.

### Changed

- **Autosave no longer needs the window.** The engine now saves by itself, so it goes on when the window freezes.
  The setting is the same, and it still never saves while you play or export. It also waits while you drag. A save
  that had to wait now comes a second or two after you stop, not at the next interval. Projects never saved
  still have no autosave.
- **Choosing "H.264 (x264)" for an export now uses it.** The choice used to be ignored. Software mode also
  makes H.264 with x264 instead of MPEG-4. Auto picks the same encoder as before.
- **A plain click moves the playhead.** With the Select tool, a click on empty space, a pattern block or an
  automation clip now does what a click on a clip did. Motion view does the same on empty space and clips.
  Snapped, or free with Alt; not while playing.
- **Reel and Clone rows moved to Motion view.** The Edit view now has only the rows you edit sound on.
  Right-click a track in Motion view for its track menu, including the clone actions.
- **XLETH no longer ships `ffmpeg.exe`.** The engine now reads file lengths, makes source thumbnails and writes
  the audio for external editing itself, on background threads and with the same time limits. That takes about
  100 MB off the installed app. Thumbnails of HD video also get the right colours now. A damaged file or a drive
  that stops answering fails on its own and does not hold up the engine.
- **The engine is now its own program, and XLETH no longer ships Node.** It runs as `xleth-engine.exe`,
  reached over a private named pipe only your Windows user can open. That takes about 90 MB off the
  installed app. `XLETH_ENGINE_HOST=node` still runs it under Node in a source build. Windows may reset
  a volume you set for XLETH in Volume Mixer, once.
- **The engine looks after itself.** Bringing audio back after the PC sleeps, publishing finished PREP
  bakes, freeing replaced samples and re-rendering clips that lost their cached audio only ran because
  the window kept polling the engine. The engine now does them on its own timer, so they no longer
  depend on which UI is attached.

### Fixed

- **The stopped preview shows the right picture after you open a project.** With poster frames on (the default),
  clips could show their video's general still instead of their own until you moved the playhead or played. The
  engine now redraws by itself as soon as it has a clip's own still.
- **The preview no longer stays black when a video export fails to start.**
- **Phone videos filmed on their side are upright.** The preview, exports, stills, Color Grade and "Export
  Video" now turn the picture the way the file says (90, 180 or 270 degrees), as the media browser already
  did. Videos already in a project stay as they were, because you may have turned those clips by hand. To
  get the upright picture there, import the file again.
- **Sample pictures are right after you open another project.** A sample could show a frame of the project
  that was open before it.
- **Sampler notes no longer click.** A mono note used to chop off the one before it, a stolen note stopped
  dead, and 0 ms attacks and releases cut straight into the wave. Old notes now fade out under the new
  one, and a sample cut mid-wave gets a 6 ms fade-in. A sample trimmed onto a real hit keeps its punch.
  Declick 0 turns the extra fade-in off.
- **Arpeggiated notes play on time.** They started at the edge of an audio block: up to 10 ms early while
  playing and about 84 ms early in an export, where they were also cut short and quieter.
- **Zoom/pan/rot shows its first keyframe on a note's first frame.** That frame could flash the plain
  picture before the movement began. Slide notes that bend the movement now follow the keyframes you drew.
- **An export says when its file cannot be created.** If Windows refuses the output file, the message gives
  the reason and asks for another folder. It used to blame the video encoder, or only say "Export failed".
- **A file name typed without a folder goes in the project folder.** It used to be looked up in XLETH's own
  install folder. If the file is already there, XLETH asks you to press Export again before replacing it.
  "Browse…" opens in the project folder, and the picker keeps the name you typed while you change folders.
- **Exported MP3s store the right length.** Players could show the wrong time for an MP3 made with
  Windows' own encoder.
- **If the interface breaks, XLETH says so instead of going blank.** The new screen offers "Reload", which
  brings the project back with its unsaved changes, and "Close XLETH". The error is written to `startup.log`.
- **Dragging a layer or an effect no longer blanks the window.** Letting go at the wrong moment while
  reordering the Layers list or an effect chain could take the whole interface down while audio kept playing.
- **A clip's edge can be dragged over the whole clip next to it.** It used to stop a 1/64 note short, so
  over a short piece of a split sample the left edge hardly moved and a long crossfade was out of reach.
  Trim and stretch now go on until the other clip would be covered completely.
- **A clear message when the engine cannot start.** If the engine is missing, fails to start, or stops
  while Welcome is open, XLETH says why and offers to restart. It used to leave a Welcome screen where
  nothing worked. The offer to reopen your project after a crash is unchanged.
- **`build.bat run` and `npm start` open the app again.** Both showed a black window unless a Vite dev
  server happened to be running. They now load the built UI in `ui/dist`.
- **Works without the Visual C++ Redistributable.** The build now ships the runtime DLLs beside the
  engine, the preview helper and stem separation, so they no longer depend on the PC already having them.
- **A failed save no longer destroys the project.** Saving (and autosave) emptied `project.json` first
  and then wrote it, so a crash or a full disk at that moment lost the project. The new file is now
  written beside the old one and swapped in, and the previous save stays as `project.json.bak`. If
  `project.json` cannot be read when you open a project, XLETH offers that backup and keeps the damaged
  file as `project.json.damaged`.
- **XLETH asks before it throws away unsaved changes.** Only New Project asked. Closing the window,
  quitting and opening another project now ask the same Save / Discard / Cancel question. If the
  engine or the window has stopped responding, a plain message box asks instead, so XLETH can still be
  closed. Windows shutdown does not ask yet.
- **Saving into a folder that already holds a project asks first.** Save As, and
  the first Save of a new project, used to replace that project without a word.
  The project's own folder still saves without a question.
- **The loop region and Tempo lock are saved in the project.** Reopening a project
  used to reset both. Changing Tempo lock now counts as an unsaved change, and the
  padlock follows the project you open. Older projects open with the defaults.
- **Every saved change now counts as unsaved work.** Importing media, swapping, reverting or relinking
  sample audio, motion blur, the global stretch method, "Remove all missing" and tweaks made in a
  plugin's own window did not, so autosave skipped them and closing threw them away without asking.
  Playback, automation and just opening a plugin's window still leave the project saved.
- **"Create project" on the Welcome screen asks before it replaces a project.** Using the name and folder
  of an existing project emptied it without a word. It now asks "Replace project?", as Save As does.

---

## 1.3.4-beta

### Changed

- **Smaller installer.** The bundled FFmpeg is now gyan.dev's "essentials" build of the same
  version, which takes about 31 MB off the download. AV1 files are now decoded by libaom
  instead of dav1d, so their thumbnails can take a little longer.

### Fixed

- **HD video keeps its right colours.** HD (BT.709) video was often converted as if it were SD
  (BT.601), which shifted reds, greens and purples in proxies, posters, stills and Color Grade,
  and in the preview without D3D11VA. The GPU and CPU now follow one rule: the file's own colour
  tags, or its size when it has none. Proxies rebuild the first time each project opens. Color
  grades and chroma keys set up on the old colours may need adjusting. "Clean up project"
  removes the old proxies.
- **AV1 videos show stills and no longer need a GPU that supports AV1.** Sample thumbnails and
  other still frames from AV1 files were blank. They now show the picture. Preview, proxies and
  export still decode AV1 on the GPU, and switch to the bundled dav1d decoder when the GPU can't.
  Set `XLETH_HW_D3D11VA=0` to turn GPU decoding off for testing.
- **More audio helper threads on mid-size PCs.** On PCs with 8 or more logical cores, track
  effect chains now get half the cores minus one helper threads, up to 4. An 8-thread laptop
  gets 3 instead of 1, to spread the load of busy projects.

---

## 1.3.3-beta

### Added

- **Transpose for pattern blocks.** Place one pattern several times at different pitches:
  select blocks and press + / - (Shift for an octave), or right-click > Transpose. The notes
  in the piano roll never change, it adds to the Pitch Shifter, and the block shows its
  value ("+1", "-2"). Selected clips move along in the same undo step.
- **Slip editing on clips.** Alt+drag the middle of a clip to shift what it plays while
  the clip stays put. Selected clips slip together as one undo step, and a readout shows
  the offset in ms. To move a clip without snapping, start dragging first, then hold Alt.
- **Version in the hint bar, and a welcome screen switch.** The running version sits at the
  bottom right; click it to copy it into a bug report. Settings > Appearance > Startup turns
  the welcome screen back on after it has been switched off.
- **Each clip has its own pan.** Set it in the Inspector under Playback, or right-click a
  selection for Left, Centre and Right on all its clips at once. It comes before the track's
  pan, works on every kind of clip (Pitch Shifter, Vibrato and Scratch included), and a panned
  clip shows a small chip such as `50% L`. Clips you leave centred sound exactly as before.
- **Text on the video.** The colour source dialog has a Text kind: font, size, bold, italic,
  alignment, colour, outline and shadow, on a transparent full-frame picture you drag onto a
  track like any still. Right-click or double-click it to edit; every clip follows. A text edit
  cannot be undone.
- **Elastic keyframes.** A new curve next to Bezier for PanCrop, Track Motion, mask, Sweep,
  Trail opacity, effect and Master effect keys: the value shoots past the next key and bounces into
  it. Amplitude sets how far it overshoots and Period the time between bounces, on one
  key or several at once. Preview and export match.
- **Four more XLETH pitch and stretch engines, for any sound.** XLETH Hybrid keeps lows smooth
  and highs crisp by treating them separately; XLETH Spectral is the smoothest on chords and
  pads, and softens attacks. Both keep their own character on purpose. XLETH Hybrid+ and
  XLETH Spectral+ are the clean versions: attacks stay sharp and on time, and voices do not
  sound phasey. Pick them wherever the other XLETH engines are, including the sampler's Engine
  menu, where they run live per note. All but Spectral can hold formants on clips.
- **Overlapping clips crossfade.** Where the end of one clip runs into the start of the
  next on a Clip track, the sound fades at equal power and the picture dissolves, in
  preview and export alike. A longer fade of your own still wins on its side. It
  comes from the clip positions only: nothing is saved, and your fades are untouched.
- **Exports can use NVIDIA's hardware encoder (NVENC).** The bundled FFmpeg was
  built without it, so H.264 always went through Windows' own encoder, H.265
  could fail and AV1 could not be exported at all. Needs an NVIDIA card and a
  recent driver; other PCs export as before.

### Changed

- **Stretch and pitch menus are grouped.** XLETH V2 (the + engines) comes first, then XLETH V1,
  then the open-source methods.
- **Removing media cleans up after itself, and Ctrl+Z brings it back.** When samples, clips or patterns
  use a video you remove from Media, a dialog counts them and offers Media only or Remove everything,
  which takes its samples and clips along. Patterns keep their notes and blocks. Either way it is one
  undo step, and picture and sound return without a reload. Files on disk are never touched.
- **Trimming shows the picture.** While you trim a clip that has video, its first or last frame is
  shown beside the edge you are dragging, right for reversed and stretched clips too.
- **Clips are dragged for real.** Moving, duplicating, trimming or stretching a clip shows the clip
  itself, with its waveform, title and crossfades, instead of a dashed box. Clips the drop would
  remove are dimmed and clips it would cut are already cut, so releasing changes nothing on
  screen. Esc cancels a drag.
- **Clip snapping pulls instead of forcing the grid.** Moving, duplicating, trimming, stretching
  and splitting clips, clicking a clip and seeking on the ruler now catch what is within 8 pixels:
  a grid line, another clip's edge or the playhead, with a line showing what caught. Out of reach
  the clip stays where the mouse is. Zoomed out (grid lines under 32 pixels apart) it still rounds
  to the grid. Clips trim down to 1/64 without Alt. Pattern blocks, automation, the Piano Roll and
  the Pencil snap as before.
- **Cutting a clip is click, S, drag.** A click on a clip moves the playhead there while stopped
  (snapped like the ruler, Alt for free). S cuts the selected clips under the playhead, or the
  focused track's clip when none are, and leaves the right half selected. Clip edges trim and
  stretch without selecting first, and the Split tool cuts as close to an edge as S does.
- **Moving a clip no longer deletes the neighbour it only partly covers.** Both stay
  and crossfade, shown as two crossing curves. A clip dropped inside a longer one
  cuts it, one that is covered completely is replaced, and three never overlap.
  The same goes for duplicating, pasting, dropping a sample and the Pencil, which
  no longer pushes the new clip to the next free spot. Trimming and stretching stop
  just before a neighbour would disappear. Pattern blocks work as before.
- **The engine functions of the old grid are gone.** Nothing in the app called the 17
  functions for snapshots, cues, cue transitions, Landings and placing a track in a
  grid cell. Free layers replaced them. Projects saved with a grid still open and
  convert as before.
- **AUTO loop no longer keeps a log.** It wrote every AUTO press and the next loop
  edit to `loop-telemetry.jsonl` in the app's data folder, for Loop Lab, which is
  gone. An existing log file is left where it is.
- **The Piano Roll has no end.** The pattern-end line and the dimmed area past
  it are gone, and you can scroll right as far as you like. A pattern is as long
  as its last note, rounded up to a whole bar.
- **Engine builds are about six times faster.** Every test program compiled its own
  copy of JUCE. They now use the one in the engine library, so a clean build took
  3.5 minutes instead of 22 on the development PC.

### Fixed

- **A crashed plugin no longer freezes XLETH.** It is bypassed, everything else keeps playing and a
  warning offers Reset. Saving keeps the plugin's last good settings instead of dropping them.
- **Splitting a looping pattern block keeps both halves looping.** The right half lost its loop
  and went silent past the end of the pattern.
- **Syllable clips stop at the end of their audio when you drag an edge out.** A clip cut
  from a syllable could be dragged past the end into silence, by as long as the syllable
  starts into its region.
- **Clips still drag after Ctrl+A or a box selection.** Page text could get highlighted, and the
  next drag picked up the text instead of the clips. Text outside text fields is no longer selectable.
- **The Sampler playhead moves smoothly while you play.** Every step of the line redrew the
  whole waveform and Sampler, and fast key presses kept restarting it, so it froze and jumped.
  Now only the line is redrawn.
- **Right-clicking a multi-selection on the timeline keeps it.** The selection shrank to the
  one clip or block under the pointer before its menu opened.
- **Relinking a source takes effect at once.** The preview, thumbnail and proxies switch to the
  new file, also while playing, and the project is marked as changed until you save.
- **Moved projects find their extra sampler layers and swapped videos.** Opening a project
  from another folder or PC relinked its main media, but not the audio of added sample slots
  or a sample's replacement video, so those kept pointing at the old place.
- **Trim pictures come back after reopening a project.** The pictures beside a trimmed
  edge could stay blank until the app was restarted.
- **A click on a fade handle or the volume pill is just a click.** It selects the clip and
  moves the playhead like a click on the clip, with no edit and no undo entry. Drag to
  change the value, double-click to reset it.
- **Fade handles and the volume pill no longer steal trims and moves.** A fade is now
  grabbed only on the little wedge you see (the pill only on the pill), so the rest of
  a clip's edge trims or stretches and the rest of its body moves.
- **Short clips can be dragged again.** The volume pill, which took the mouse before a move did,
  now shows only on clips 120px and wider (the gain line stays), and a fade handle grabs at most
  a quarter of the clip to each side.
- **A plain click replaces the whole arrangement selection.** An automation clip or envelope
  point selected earlier no longer gets cut or deleted along with the clip you just clicked.
  Ctrl/Shift-click, the rubber band and Ctrl+A still mix kinds.
- **The Zoom/Pan/Rotation viewport matches the picture.** It was drawn in the canvas
  shape with the whole video stretched into it. It now takes the layer's shape and
  shows the clip as PanCrop frames it. Saved values are not changed.
- **"Match Source Aspect" is gone from that viewport.** It zoomed in too far on
  most layers. PanCrop's Cover fit does its job.
- **H.265 export works without NVENC.** With Windows' own encoder every H.265 export
  stopped at frame 2. It now uses the graphics card's H.265 encoder through Windows.
  On a PC without one, the export stops at the start and says what to do.
- **A stuck plugin scan no longer keeps running.** A plugin that opened its own message
  box during a scan kept `xleth-plugin-scanner.exe` running after the scan ended, and
  even after XLETH closed. The scanner now always ends with its scan, also if XLETH
  crashes. Cancelling a scan works at once, even inside a stuck plugin. A box that the
  plugin asks Windows itself to show stays open until you close it.
- **Hardware encoders are no longer missed.** XLETH tested each video encoder with
  a 64x64 picture, which NVIDIA cards refuse, so NVENC would have shown as
  unavailable. The test also undid a Windows (COM) setting on the engine's main
  thread, the thread that plugin windows and audio devices use, and reported
  Windows' own H.264 encoder as missing.
- **Settings shows the hardware video encoder again.** Settings > Graphics asked for
  the encoder list under a name that does not exist, so the status never appeared.
- **Closing XLETH during a video export no longer crashes the engine.** Closing freed
  the audio engine while the export was still using it, and left a partial
  `.frag.mp4` file behind. Closing now stops the export first, the same way Cancel
  does. An audio performance capture is stopped the same way.
- **No more silent gap when you jump around quickly.** Two quick seeks or loop wraps
  could make a track with a Pitch Shifter go silent for up to 27 ms, because the
  effect was reset a second time without its prepared spare. Clearing effects after
  a jump now also waits for the gap between two audio blocks, so it no longer
  silences a block by chance.
- **Distortion and Waveshaper sound the same on every PC.** Their 10 Hz DC filter ran
  in 32-bit, which put its cutoff slightly off and added a slow drift that changed
  with the processor. It now runs in 64-bit. Existing projects change only in the
  deep bass, by about 1 % of full scale at most.
- **`build.bat bridge-clean` keeps the engine loadable.** It deleted the FFmpeg DLLs
  next to `xleth_native.node` and did not put them back, so 25 bridge tests could
  not load the addon until the DLLs were copied by hand.
- **Quick play / stop presses are no longer ignored.** A second press of Space or a
  transport button within a quarter of a second repeated the first command instead
  of reversing it.
- **Temporary folders of crashed sessions are cleaned up.** A crash with an
  unsaved project left its folder in TEMP for good. XLETH now deletes such a
  folder at startup once it is a week old and no running XLETH is using it.
- **Stop redraws the preview.** Stop, Rewind, Home and Space (in play / stop mode)
  moved the playhead but left the last played frame on screen, often black. The
  preview now shows the frame where the playhead lands.
- **After a crash, XLETH reopens the project you had open.** Projects opened from
  the File menu or first saved in the workspace never reached Recent projects, so
  crash recovery could name and reopen a different one. They are listed now, a
  crash in a project that was never saved says so, and the crash message no longer
  sometimes fails to appear.
- **A new project no longer previews the last one's video.** Unsaved projects
  shared one `proxies` folder and reused each other's files, so a new project
  could show the wrong video until its own proxy was built. Each unsaved project
  now has its own temporary folder. The first save copies it into the project;
  closing the project or quitting deletes it.
- **A failed Save As no longer changes which folder the project saves to**, and a
  save cut short by a full disk is reported as failed.
- **The XLETH logo is in the repository.** `ui/xleth.svg` was ignored by git, so
  a build from a fresh clone had no logo on the splash and Welcome screens.
- **The Resonance Suppressor's display works in Low latency.** It stayed on "No
  signal yet" in that mode, the default one; only High quality drew. It now shows
  the input spectrum, the focus curve and the cuts being made.
- **Project folders with unusual characters open again.** A name with a
  full-width colon (`：`), Cyrillic or Japanese reported "project.json not
  found", and New Project wrote into a garbled folder instead. A project made
  that way sits under the garbled name; open that folder or rename it.
- **The Preview's Import button is gone, because it reset your tempo.** It was a
  leftover drum demo: it set the project to 140 BPM with no undo and never added
  the video to the project. Import videos from the Media tab.

---

## 1.3.2-beta

Built 2026-12-26. Everything since 1.3.1-beta. Thanks to ctgsr for finding
several of the security problems; the ones reported in pull request #30 are
marked (#30). No code from that pull request is included.

### Security

- **Projects can no longer load DLLs**: a project could make XLETH load any DLL it named. Only plugins scanned on this PC load now.
- **Projects can no longer delete your files**: a project could name any file, and trimming a clip would delete it.
- **Crafted projects and waveform files** could crash XLETH or read and overwrite its memory.
- **No PowerShell through filenames**: a video's filename could run commands when its thumbnail was made. (#30)
- **FFmpeg only opens files**: a media path could make it connect to a server. (#30)
- **Windows stay inside the app**: an outside web page could load in one. Links open in your browser. (#30)
- **Network paths ask first**: a project pointing at another computer made Windows try to sign in there.
- **Export as ZIP packs media only.**
- **Stem separator**: model configs cannot run code, its token is off the command line, and the local server no longer reports folder paths.
- **Electron 41.1.1 to 41.10.7**, for its security fixes.

### Added

- **Sample Picker full screen**: a button next to Close, with a large video picture above the waveform.
- **In use filter** in the Samples tab: only the samples a clip or pattern plays.
- **Proxy size** in Settings, Graphics: 720p or 480p preview proxies, for slower computers. Exports are unaffected.
- **Performance report (developers)**: starting XLETH with `XLETH_PERF=1` and a project plays, seeks, scrolls and exports it by itself, writes one timing report to the Desktop and quits. Off by default; without the flag nothing is measured.
- **Clip mark in the transport bar**: after the master goes over 0 dBFS it says "Clip +10.6 dB", with the Mixer closed too, and its hint gives how many samples were cut flat. Click to reset; the loudness reset clears it as well. Nothing is limited.
- **Max sample peak** in the loudness dock, under Max true peak: dBFS and dBTP are now read apart.
- **Export says when it clipped**: the audio export result shows how many samples were cut flat at 0 dBFS.
- **Speaker and eye on each track**: turn a track's sound and its picture off separately, one undo step each. The mixer mute and solo work as before; older projects open unchanged.
- **Make unique from the Piano Roll**: a pattern used in several places shows ×N on its blocks, in the pattern list and in the roll's toolbar. Make unique gives the block you opened its own copy in one undo step, and the roll follows it.
- **The Preview says why it is empty**: no clips yet, nothing at the playhead (with a jump to the next picture), hidden layers, missing media, or a real preview failure.
- **Where keys go**: the active panel has a coloured top edge, the hint bar says "Keys: Piano Roll · 4 notes selected", and Edit > Delete names the panel it acts on.
- **PanCrop for several clips**: Fit, Zoom and Center for every selected clip. Values that differ show "—", and a change sets only that field.
- **Edit in External Editor**: right-click a sample to open its audio in your editor (Settings, Launchers). Save it or export a WAV beside it, then compare, listen, and Apply or Discard. The picture and root note stay.
- **Pin the Inspector**: a line at its top says what it follows; the lock holds it on one item.
- **Duplicate and delete patterns**: right-click a pattern in the list. One Ctrl+Z brings a deleted pattern and its blocks back.
- **Undo for the mixer and effects**: Ctrl+Z now covers volume, pan, width, sends, the master, and adding, deleting, moving, bypassing or adjusting any effect. A whole drag is one step, and a deleted effect comes back in place with its settings, automation and sidechain links.
- **Start from** in the Sampler: One-shot, Percussion, Vocal sustain, Pitched instrument, Loop until release, Stretch to note, Speech. One undo step; root, trim and loop points are not touched.
- **Notes and Reel blocks point at each other**: hover one and the other is outlined.
- **Loudness: Reset on play**, and separate Live, Since reset and Reference groups.
- **Free layers replace grid cells and fullscreen layers**: every video track is now one layer on the canvas. You place and size it with **Track Motion** (the new name for Roam) and frame the video inside it with **PanCrop** (the new name for Lens), like in a video editor. Drag a layer in the Preview or type Position X/Y, Width, Height and Opacity in the Inspector; all of them can be keyed in Motion view.
- **Auto-arrange**: the Layers tools lay your layers out as a collage (columns, rows, gap) in one undo step, either for the whole song or as Hold keys at the playhead, which is how you switch between arrangements now.
- **Snapping**: a magnet in the Preview header makes a dragged layer catch the canvas edges and centre, a snap grid and the other layers. Hold Alt to place it freely; grid spacing and rotation step are in the Layers tools.
- **PanCrop copy, paste and presets**: right-click a video clip for Copy PanCrop and Paste PanCrop (the paste goes to every selected clip, in one undo step). The PanCrop section has Copy and Paste buttons and a Look menu of ready-made framings (Close-up, Face, Left half, Mirrored, Tilted and more); with several clips selected, the Inspector applies a preset, a paste or a reset to all of them at once.
- **PanCrop tool in the viewer**: the PanCrop button in the Preview header swaps the picture for the selected layer's source with its framing box, large. Drag inside to move the frame, a corner to zoom; with the magnet on, it catches the source's edges, centre and the snap grid.
- **Master effects**: Blur, Pixelate, Glitch, Displace, Zoom and Dip to black can be put over the whole picture, each with an Intensity you key in Motion view under "Master video".

### Changed

- **Devices, Mixer, Piano Roll, Sampler and FX Graph are back in the top bar**: one button each beside the menus, like FL Studio. Their floating windows have no title bar: the window buttons sit in the panel's top row, with a grip to move it. The tab strip and header under the arrangement are gone; a closed dock now takes no room, and an open one shows pop out and full height in the panel's top row.
- **Faster video export, mostly on laptops**: on integrated graphics the export keeps more decoded frames in memory (a third of the free RAM, 512 MB to 2 GB) instead of decoding the same syllables again. Seeking skips H.264 frames that are never shown, in the preview too, and the export no longer waits for the GPU after every frame. The picture is unchanged.
- **The Master meter shows how far over**: it reads the level before the output's safety clip, so its max peak can say +10.6 dB instead of stopping at 0. The sound is unchanged.
- **PanCrop headings say what they change**: "for this clip", "for every note" or "for the selected notes", with a scope label; the selected-notes block has a cyan edge. Clip, Color and PanCrop sections fold and stay folded.
- **PanCrop note panel rebuilt**: a This note / Every note switch at the top, and the picture shows that note's result. Simple mode, "Edit hit curve" and "Revert to Follow" are gone.
- **Arrangement edits say what they did**: copy, cut, paste, duplicate and delete show a short message. Sample tiles badge swapped audio and video, and sample lengths read as time.
- **Devices rack**: each lane keeps its track, domain and a chip per device on screen while you scroll. Fold all, and new devices scroll into view.
- **Sample menu**: categories are one Move to submenu, and actions are grouped by audio and picture.
- **Replaced samples** say Edited, and their row length, waveform and preview are the audio that really plays.
- **Piano Roll**: selected notes stand out on the notes themselves, with a count; zoom follows the pointer; Escape cancels or deselects.
- **Sampler**: controls that do nothing in the current mode dim and say why. Trim and loop points move with Stretch.
- **Preview quality and project output** are labelled apart and link to each other.
- **Undo says what it took back** in the title bar.
- **Mixer strips show the track name instead of the FX list**: the insert list (and the gutter FX toggle) is gone; each strip prints its name on one line under its number, replacing the name written sideways along the meter. The chain is still in the Devices tab for the selected strip.
- **Old projects are converted when opened**: cells and fullscreen layers become layers at the same place, snapshots and cues become Hold keys, Landings become eased keys, and cue transitions become master-effect Intensity keys (or layer fades for crossfade, sweep, push and slide). Snapshots, the cue lane and automatic gap sizing are gone. Save the converted project under a new name if you want to keep the old file for an older version.

- **Xleth has its own cursors**: arrow, hand, crosshair, grab, resize and the rest are now a hard-edged set with an orange mark, drawn for 100, 150 and 200% Windows scaling. They stay sharp over remote desktop (Parsec), where the Windows cursors arrived as low-res bitmaps. Plain text in the interface now shows the arrow instead of the text beam; fields you can type in still show the beam.
- **Waveform list view in the Samples panel**: a third view-mode button shows each sample's waveform under its row, FL-browser style, in the label colour. Peaks load as rows scroll into view and share the grid tiles' cache.
- **Timeline waveforms redrawn**: one solid shape with full detail at every zoom, down to single samples.
- **Sampler note behaviour in one place**: Past the end (Stop, Loop, Stretch) and Key up replace the Loop toggle, Mode and Long notes. Auditions use the Piano Roll's note length.
- **One Tune box** in the Sampler for octave, semi, coarse and fine. Env 1 is drawn on the waveform and the Envelope tab is gone; the loop crossfade is drawn as audio and follows the knob.
- **Double-clicking a track header** with Devices open stays there and shows that track.
- **Unscanned plugins show as missing** until you scan them; a project can no longer point XLETH at the file itself.

### Fixed

- **Export as ZIP no longer zips itself**: saving into the project's `exports` folder (the default) grew the file until the disk filled. Older ZIPs are left out, the bar reaches 100% only when the file is finished, and a failed export keeps your previous ZIP.
- **Clicks at clip cuts**: each clip now crossfades 3 ms under the next. Projects with declick off or below 3 ms load at 3 ms.
- **XLETH Speech and Speech+** dropped to silence near the end of stretched clips.
- **Export waits for time stretching and voice analysis**: an export right after opening a project could miss them.
- **Normalize and Remove DC** now show on the Sampler waveform.
- **Blank or blocky waveforms**: some clips stayed blank until stretched, and zooming in showed coarse data.
- **Imported MIDI tracks** did not appear until something else refreshed the screen.
- **Third-party plugin windows showed wrong graphs**: they were fed audio the plugin had already processed. Sound and exports were not affected.
- **Rare engine freeze** when the CPU was very busy.
- **Preview videos encoded twice** when a project loaded.
- **No save question after mixer or effect changes**: closing a project could silently drop them. They now count as unsaved work.
- **Panels kept old track names and colours** after a rename, colour change or undo in the arrangement.
- **Devices edited the wrong track** when the mixer had not been opened: they now follow the selected track.
- **Undo left other panels behind**: the sample browser, Sampler and arrangement now always refresh.
- **Menus and windows ran off the screen**: menus stay inside the window and above the taskbar, and the Sampler opens fully visible.
- **Scrolling over a knob or fader changed it.**
- **Space** stopped working after clicking a checkbox, opened dropdowns while it played, and fluttered when held.
- **Escape in another panel closed the Sampler.**
- **Removing media in use** asks first and says how many samples lose their picture and sound.
- **Mixer faders kept the previous project's values** after loading another project.
- **Waveforms follow the sample's audio**: clips on the timeline and the Split Syllables window now redraw after an audio swap (Browser, Sampler, Sandbox or relinked media), a syllable move, a tempo change or an undo, instead of staying stale until the clip was edited. Pitched, stretched and reversed clips also kept playing the old sound after a swap to a file of the same length; they now re-render. Clip waveforms no longer show Sampler-only settings such as Normalize, which clips do not play.
- **Clips and pattern notes on the same tick now start on the same sample**: clips were converted to samples with floating-point maths that came out one sample early at about a quarter of positions at 44.1 kHz, while pattern notes were exact. Clips, pattern blocks, envelope gates, the metronome and export range edges now share one exact clock.
- **Metronome clicks sit on the note grid**: at tempos where a beat is not a whole number of samples (140 BPM at 48 kHz, for example) about half the clicks were one sample late.
- **WSOLA clips no longer play late**: every attack came out about 512 samples (12 ms) late and pitched or stretched content drifted by up to 28 ms. Timing is now within about 3 ms for ordinary shifts.

---

## 1.3.1-beta

Released 2026-12-16. Everything since 1.3.0-beta: this section and the
2026-12-04 test builds below it.

### Added

- **"+" in the Patterns list.** A plus under the last pattern makes a new one
  and opens it in the Piano Roll, without needing a pattern track.

- **Piano Roll sample list in order.** Swapped samples still come first; the
  rest now sit under their labels (Kick, Snare, HiHat, …) in the Samples tab's
  order, and names count up (Pitch 2 before Pitch 12).

- **Sampler pitch engines: formant-kept glides on pattern tracks.** Each sampler
  slot has a new Pitch > Engine choice: Resample (the classic sampler) or XLETH
  Mono / Speech / Mono+ / Speech+, run live per note. With an engine the sample
  keeps its own speed and the engine makes the pitch, so portamento, slides,
  legato and pitch modulation glide without the sample speeding up, and Mono /
  Mono+ keep its formants. A Long notes setting picks what a pattern note
  longer than the trimmed sample does: play the loop and its crossfade, or
  stretch the sample to the note's length.

- **Four XLETH voice engines for stretching and pitch-shifting.** XLETH Mono and
  XLETH Speech are classic time-domain voice shifters with their rough, twangy
  character kept on purpose. XLETH Mono+ and XLETH Speech+ are the cleaned-up
  versions: each pitch cycle morphs into the next instead of repeating or
  jumping, attacks are never doubled, and Speech+ can hold formants. Pick them
  in the clip stretch menu, the project's global stretch setting, the sampler's
  Prep algorithm and the Pitch Shifter's Clip Method. Existing projects keep
  their methods.

### Changed

- **Hold Last Frame starts off on fullscreen layers.** Making a track
  fullscreen (or switching grid snapshots) no longer turns it on for you.
  Saved projects keep their setting.

- **UniFlange now runs the Flangus+ engine.** The stacked flanger is rebuilt on
  a model fitted to black-box recordings: one delay line per channel with
  several modulated taps per side, the measured Order, Depth, Speed, Delay and
  Spread laws, the Cross matrix, and the automatic wet turn-down. The controls,
  ranges and presets are unchanged, so projects still load, but they sound
  different. Dry and Wet follow the measured level law (100% is unity). Mode
  switches the tap read between linear and cubic.

- **Smaller setup and portable builds.** The packages no longer carry a second
  copy of Node, `ffprobe.exe` (`ffmpeg.exe` reads durations now), the developer
  engine harness, unused Chromium languages, or npm and Python files the app
  never loads.

### Fixed

- **Packaging no longer fails at random on a locked FFmpeg DLL.** Two packaging
  rules copied the same DLLs to the same place at once.

---

## Earlier in 1.3.1-beta

The 2026-12-04 test builds (commit `4dbc14c`). One of them was misnamed
1.3.2-beta; it is part of 1.3.1-beta and is not the 1.3.2-beta above.

### Added

- **VST2 and CLAP plugins.** XLETH now scans and hosts VST2 (`.dll`) and CLAP
  plugins next to VST3, including their editor windows. This work sat on an
  unmerged branch, so 1.3.0-beta shipped with VST3 only.
- **Plugin browser and plugin manager.** One searchable popover adds stock and
  third-party effects, with favourites and most-used first. Settings > Plugins
  lists every plugin that failed to scan with the reason, and has a Retry button.
- **Restart after an engine crash.** If the audio engine dies while a project is
  open, XLETH says which plugin was loading and offers to restart straight back
  into that project. Before, every action failed until you relaunched by hand.
- **Delete key removes selected tracks.** With no clips, blocks or automation
  selected, Delete removes the selected tracks, with one confirmation and one
  undo step for the lot.
- **Open a project by its project.json, or by dropping it.** Open Project lists
  and accepts `project.json`, and dropping a project folder or its
  `project.json` on the window opens it.

### Changed

- **Shrinking the grid no longer asks first.** Placements that fall outside are
  kept, and the grid panel says how many are outside. Clear Layout and Delete
  Snapshot still confirm, now in an in-app dialog.
- **Settings > Plugins says what loads.** 64-bit VST3, VST2 and CLAP; 32-bit
  plugins are not supported.

- **Slow plugins get a second try at scan.** A plugin that does not answer in
  10 seconds is scanned again at the end with a 60 second limit, so instruments
  with licence checks or large libraries are no longer rejected.
- **Instruments are kept out of the effect list.** A VST instrument no longer
  shows up as an insert effect that then does nothing.

### Fixed

- **Plugin list empty after a restart.** The scanned list is read when the app
  starts. It used to load only when Settings > Plugins or the Devices panel was
  opened, so menus looked empty until then. It is also read again whenever a
  scan finishes, even if Settings was closed during the scan.
- **Preview frozen after a confirmation.** A change made while a confirm box was
  open (such as resizing the grid) now redraws the preview when the box closes.
- **New pattern opened the wrong pattern.** The new pattern is now selected
  after the pattern list refreshes, so it is the one that opens. The empty piano
  roll's New pattern button also works with no pitch sample in the project.
- **New project kept the old grid.** The grid panels reload their layout when a
  project is loaded.
- **Shortcuts on non-Latin keyboard layouts.** Ctrl+S and the other shortcuts
  work on Russian, Greek and similar layouts, and a rebound shortcut is stored
  by key, so it keeps working after switching layouts.
- **Same-named media showed each other's pictures.** Proxies, posters and
  thumbnails carry a short key from the file's name, size and date, so two
  `clip.mp4` files from different folders no longer share one. Existing files
  are renamed on load where the name was unambiguous; Clean Up Project removes
  the old ones.
- **Re-exporting a region kept the old audio.** Exporting to a name that already
  existed appended to the old WAV, and players still showed the old length.
- **Swap Audio overwrote another region's swap.** Two regions swapped from
  same-named files now each keep their own copy.
- **Deleting a track the engine refused.** The track no longer vanishes from the
  list while the engine still has it; a message says it could not be deleted.
- **Plugin editors that could not be reopened.** Some plugins (Eventide
  Blackhole, Youlean Loudness Meter, Goyo, Auto-Tune Pro) send their state back
  right after the editor opens, and applying it froze the engine's link to that
  editor. Closing the window was never noticed, so later clicks did nothing and
  knob moves stopped reaching the audio. The state is now applied on the
  engine's main thread.
- **Plugin editors reopen instantly.** Closing a plugin window hides it and
  keeps the plugin loaded for 10 minutes, so reopening takes about 40 ms. Before,
  every open loaded the plugin again from scratch (0.5 to 4 seconds).
- **Open editor on an editor that is already open.** The click now brings its
  window to the front. Before, it did nothing.
- **Engine frozen behind a plugin's error box.** A system error box raised by a
  plugin's copy protection while loading no longer blocks the engine.
- **VST2 plugins that crashed the scanner.** LABS, Scaler 3, KSHMR Essentials,
  TH-U, Addictive Drums 2 and others wrote past a too-small buffer on XLETH's
  side and were listed as crashed. They scan and load now.
- **Plugins quarantined for a crash they did not cause.** Stopping the engine
  from outside within 30 seconds of a plugin starting to load no longer blames
  that plugin. A real fault, or a load that had already hung, still does.

---

## 1.3.0-beta

Released 2026-11-22. This section is the work after the 2026-11-11 build (last
commit in it: `752aa00`); the first half of the release is the next section,
"Earlier in 1.3.0-beta". 106 commits plus the last uncommitted batch, 2026-11-11
to 2026-11-22.

### Added

- **Clones (Voice and Trail).** A Pattern Track can have clone tracks (spec
  `docs/XLETH_CLONE_SPEC.md`, schema v10). A Voice clone takes overlapping notes
  that would otherwise fight for one cell: voice *k* of the pattern routes to
  clone *k*, and a note can be pinned to a voice. A Trail clone follows its source
  at a delay, with its own opacity, an added Roam offset and a Tint. Clones show
  as lanes in the Edit view and the Reel, in the Motion view ("follows <source>"),
  in the piano roll (Voice select) and in the Inspector. Deleting a source removes
  its clones and rewrites the pins in the same undo step.
- **Landing.** A track can move into its slot in a cue's incoming snapshot and
  end on the cue pin (spec `docs/XLETH_LANDING_SPEC.md`). Per landing: lead-in
  in beats, From (where it starts), edge angle, a custom rectangle, From opacity
  and easing (Land / Glide / Linear, or a curve). It is drawn on top, carried over
  the transition, in preview and export. The cue inspector has a Landings section
  with Add landing and Reflow. Projects without landings write no new keys.
- **Szkrezh.** New stock effect (`szkrezh`): a transport-locked granular reverse
  pitch echo on `SzkrezhCore`, 31 parameters. Splices are a pure function of the
  transport position, so bounces and exports match playback. Pitch Source is Knob,
  Harmony (in-key intervals over the host track's notes) or Keys (notes played on
  another track). Freeze, Dual / Ping-pong / Mixed feedback, low and high cut in
  the loop, a gate or duck on the output, Vintage or Clean interpolation, seven
  factory presets, and a device with a staircase display.
- **Smart Balance v2.** Rewritten as a gentle four-band leveller (LR4 split at
  150 Hz / 800 Hz / 4 kHz) with a tonal and a dynamic stage per band, Preserve,
  a Warmth stage (tilt and saturation on Sub and Low-mid), and a loudness match
  (predicted plus measured BS.1770). v1 boosted every band to the full-band level
  (Air up 4 to 6 dB, about 3 LU louder, noise floor up about 3 dB); v2 does not.
- **Metronome.** A transport-bar button clicks on every beat, the first beat of
  each bar pitched up 3 semitones. It renders after the mix, so it never reaches
  export or the loudness meter. Engine-side it has three clicks (Bump, Hat, Rim)
  and a volume.
- **FL Studio project import (.flp).** Import or drop a `.flp` like a `.mid`.
  Notes are read from the playlist (one MIDI track per channel, muted clips and
  disabled playlist tracks skipped) and go through the usual MIDI import dialog,
  including sample auto-match and re-import. No MIDI export from FL needed.
- **Mixer routing, sends and track sidechain.** Every track routes to Master by
  default. Click a route arrow to add a send with its own level (up to 8),
  Ctrl+click to route to that track only, right-click to sidechain the selected
  track to it. Delay compensation is per route. New RPCs `timeline_setTrackRoutes`
  and `timeline_setTrackSendGain`.
- **Rebindable keyboard shortcuts.** Settings > Application > Shortcuts is a
  searchable table: click a row, press the new key, Reset per row or Reset all.
- **Session logs.** Settings > Application > Logs exports the session log as
  `.txt` or `.md`, can write a log file when XLETH closes (always after a crash)
  and opens the log folder.
- **Proxy codec.** Settings > Graphics > Proxy codec chooses H.264 (default) or
  All-intra for preview proxies. Older proxies are migrated when a project opens,
  with a "Rebuilding previews" badge in the Preview.
- **Regenerable-file cleanup.** A setting to delete regenerable files (proxies,
  posters, temp files) when a project closes, and File > Clean up project with a
  dry-run dialog. Proxies of offline sources are never deleted.
- **Interface motion.** Settings > Appearance: Flat, Smooth or Lively, plus
  "Follow the system setting" so Windows' reduced animation forces Flat.
- **Motion blur.** Settings > Project: a Lens and Roam motion blur toggle (off
  by default) and a shutter angle (180 by default, 1 to 360), used in preview and
  export.
- **Smart Hold for video gaps.** The track inspector's Hold gaps is Smart, All
  or Timed, with Fill set to Freeze or Keep playing. Smart holds short rests
  inside a phrase and leaves the long rests between phrases blank.
- **Play pattern in the piano roll.** Plays only the pattern through the pattern
  track's effect chain, with a Loop toggle (on by default), while the transport
  is stopped.
- **Piano roll keyboard.** Paint tool (B); Ctrl+B duplicate, Ctrl+X cut, Ctrl+D
  deselect; Shift+I invert, Shift+R random, Shift+O off-grid selection;
  Ctrl+Left/Right time selection; Ctrl+Insert/Delete insert or delete space;
  Shift+Left/Right move, Ctrl+Shift+Left/Right rotate, Alt+Left/Right nudge,
  Ctrl+Up/Down octave; Shift+D discard lengths; Ctrl+M import MIDI.
- **Sampler panel rework.** A slot tab strip with rename, named Patches (save
  and load whole sampler setups, one undo), copy and paste of slot settings, an
  audition bar that shows the computer-keyboard piano map, zero-crossing snap for
  trim and loop points, and Main, Playback and Modulation views.
- **Sample Sandbox rework.** Waveform zoom and pan (Ctrl+wheel, Shift+wheel), a
  seconds ruler, selections play bounded, layers audition without a composite
  render, a layer rail replaces the cards, and the Envelope tool can move and
  delete points as well as add them.
- **Sample Editor rebuild.** The Sample Picker sheet zooms to 20 ms, has an
  overview strip and a ruler, L loops the audition, and Shift+left-drag sweeps.
- **Loop to Edit Cursor.** Automation clip context menu: repeats the selected
  automation clips out to the edit cursor.
- **Plugin quarantine notice and Retry.** After a plugin crashes on load, one
  notice appears on the next start. The plugin stays in the project as a
  placeholder, and Retry in the Missing plugins dialog clears the quarantine.
- **Plugin loading screen.** Inserting a third-party plugin now shows a modal
  with the plugin's name, a step list and elapsed time, while the plugin loads
  and its editor window opens. Cancel (or Escape) while loading; Retry or Close if
  it fails. A second click while one plugin is loading is ignored. New RPC
  `audio_getPluginEditorStatus` (`opening`, `open`, `failed`, `closed`).
- **Piano Roll toolbar rebuilt.** One 32px row in four groups: a menu (Edit,
  Select, Space, View, Quick notation, MIDI import, each row printing its shortcut),
  the title selects, one tool rail (Pencil, Paint, Delete, Slice, Select), and
  grid and playback settings. Only the active tool is a bright chip.
  Scale is a toggle with a caret menu (Snap to scale, Root, Mode). The note-length
  control is gone: a new note is 1/16 until a touched or resized note sets the length.
  Tool buttons show their shortcut letter on hover or focus.
- **Collapsible velocity lane.** The Velocity header in the piano roll collapses
  the lane to one row and opens it again; the state is remembered.
- **Sample Selector follows the piano roll.** Hovering (or arrowing to) a sample
  in the piano roll's sample list scrolls the Sample Selector to that row and marks
  it, when the Selector is open.
- **Menu items can print a shortcut** (`shortcut` on the kit's `MenuItem`).

- **Images, GIFs and colour sources.** Import PNG, JPG, BMP, WebP and GIF files,
  or make a solid colour or gradient (with per-colour opacity) from the brush button
  in Media. Transparent pixels show the layers behind them in preview and export.
  Images and colours are stills: drag one onto a clip track for a 1-bar clip that
  holds its frame however long you stretch it; they never become samples. GIFs play
  as video.

- **Faster device reordering.** The Audio Devices chain has a strip of numbered chips
  beside the Audio tab: drag a chip to reorder (bypassed devices are struck through),
  click one to scroll to its device. The device menu gains Move to start / Move to end,
  and Alt+Left / Alt+Right moves the focused device one place.

- **Filter slopes on the stock EQ.** Low Pass and High Pass bands get a Slope
  selector: 6, 12 (the default, exactly the old filter), 18, 24, 36, 48, 72 and 96
  dB/oct, and a Brickwall (Chebyshev II, ~-94 dB by 1.3x the corner). Every slope
  has its -3 dB point on the band frequency, so a steeper slope is the same corner
  with a sharper wall; Q is the resonance at the corner. Old projects load at 12
  dB/oct (new `b{i}_slope` parameters, appended last). Steep slopes run as
  double-precision biquad cascades; design in `engine/src/dsp/EqSlopeDesign.h`.
  Reso (Spectral mode, both engines) on a Low / High Pass band now follows the
  slope instead of a bell, so the region lines up with the drawn curve and the
  Core display matches the engine exactly.

- **New XLETH app icon everywhere.** Window, taskbar, installer and shortcuts use
  the new icon (`ui/assets/icon.ico`, full PNG/SVG set in `ui/assets/icons/`). The
  audio engine worker now runs under a branded copy of Node
  (`vendor/node/xleth-host/node.exe`, made by `ui/scripts/brand-engine-host.cjs`),
  so Volume Mixer and Task Manager show "XLETH" with the XLETH icon instead of
  Node.js.

- **Lens + Roam.** Lens frames the content inside a video cell; Roam moves the
  cell itself. Built in phases P1 to P12 against `docs/XLETH_LENS_ROAM_SPEC.md`.
  - Engine model (schema v8): Lens params (fit, centre, zoom, rotation, flip),
    Roam params (offset, scale, rotation, bounds, layer), identity defaults,
    tolerant JSON, v7 to v8 migration and an immutable render snapshot.
  - Rendered in the compositor from that snapshot.
  - Edit commands with undo, a getter and the four-layer wiring through the bridge.
  - A static Lens panel, a Roam inspector and a viewer overlay canvas.
  - Per-note Lens overrides (Follow / Nudge / Own) with hit curves and presets.
  - A shared keyframe curve engine (`KeyCurve.h`): Hold / Linear / Ease out keys
    on event ticks, timeline ticks or note anchors (Head / Body / Tail zones).
  - Reel lane: a read-only video lane under Pattern tracks.
  - Advanced Lens editor: keyframe lanes, layer stack and hit curve.
  - Roam key lane with motion path and Auto-key. Click adds a key, drag moves it,
    right-click deletes, one commit on mouse-up, Escape cancels.
  - Sweep lane: a timeline-absolute Lens offset per Pattern Track for moves that
    span several notes.
- **Fedda stereo widener.** New stock effect on a shared `StereoizeCore`. Mono
  sum equals the input exactly, width 0 is a bit-exact passthrough, zero latency.
  Comb / Diffuse / Velvet decorrelators, low bypass, HF damp, transient guard,
  loudness match, 11 parameters, five factory presets, and a device with a live
  stereo-field and correlation display.
- **Plugin scan hardening (P1).** Per-format enumeration, a persisted failure
  list (`plugin-scan-failures.json`), incremental scans by file time, cancel that
  merges instead of wiping, atomic cache writes, and engine-owned search paths.
  New RPCs: `audio_cancelPluginScan`, `audio_get/setPluginSearchPaths`,
  `audio_retryFailedPlugins`.
- **Plugin host safety (P2).** A PE file inspector rejects non-64-bit, ARM64 and
  non-plugin binaries before the scanner is ever spawned. A load breadcrumb
  around every third-party load (insert, project load, resolve missing) turns a
  crash into a quarantine entry on the next start. Editor INIT v2.

### Changed

- **Packaged builds ship the FFmpeg runtime DLLs next to the engine addon.**
  `electron-builder.json` copies `avcodec`, `avformat`, `avutil`, `swresample` and
  `swscale` from the vcpkg tree into `resources/bridge`, so the packaged worker can
  load `xleth_native.node` without a hand copy.
- **Snapshots lane only when it is used.** The Snapshots header and the cue lane above
  the tracks now appear once a project has a second snapshot or any cue, instead of
  always. New snapshot in the Preview's Edit grid brings them back; until then the
  24px goes to the tracks.
- **Changed values stand out.** Knobs and number fields whose value is still at its
  default draw that value in a quieter grey; a value you changed draws in full white.
  This covers device knobs, the Sampler's top row and the mixer's dB readout, so a
  touched fader or knob is easy to spot.
- **Preview notes start at the next audio block.** Piano-roll and keyboard audition
  notes, and the all-notes-off sent on Stop and Pause, are now queued to the audio
  thread instead of changing a sampler's voices from the UI thread in the middle
  of a block. They land at most one buffer later (about 10 ms), and a preview key
  or a Stop can no longer tear a voice or leave a note stuck.
- **Compose is the default layout.** Preview sits at the top of the Browser's 304px
  column, there is no top row, and the Inspector docks right at 280 when opened.
  The old shell stays as "Tiled (preview row)". Arrangement chrome goes from 95
  to 83.
- **Wider dark neutral ramp** (23 to 35 steps): regions read by fill, bar lines
  clear 3:1, the Browser / Patterns / Devices / mixer bodies are g0 wells, and
  ink and accent colours were raised to keep their contrast floors.
- **Mixer strips name their inserts.** A number over a name, a five-row insert
  list naming the chain's devices (struck through when bypassed, "FX graph" for a
  graph track), signed gain (`+3.0 dB`), a ticks-only meter, and the insert list
  as tall as the longest chain on every strip.
- **Arrangement shows structure and content.** Track names get 124px (was 62),
  pattern blocks have no hatch (a title strip in the track colour over the mini
  piano roll), a neutral pattern lane tint, and alternating bar-group shading.
- **Dock tabs never dead-end.** Piano Roll and Sampler open on the last or first
  pattern instead of an empty state. The transport time and bars.beats readouts
  are 16px mono.
- **Brand font is Barlow (OFL)**, replacing Neuzeit for licensing reasons. Fonts
  are vendored in `ui/assets/fonts/Barlow`.
- **Video export reads a frozen timeline copy**, not the live one.
- **Dev-machine paths** are derived from the home directory instead of hardcoded.

### Fixed

- **A slow plugin editor no longer freezes the engine.** Opening a third-party
  plugin's editor waited up to 5 s for the editor host on the worker's only RPC
  thread, so every other engine call stalled and heavy plugins timed out. The
  open is now non-blocking and the UI follows `audio_getPluginEditorStatus`. The
  host's "ready" message used to be queued to a message loop the worker never
  runs; it is now handled directly, and a repeat click no longer starts a second
  editor host.
- **Export fixes.** 60 fps video exports could drop frames (`frameBoundsForBuffer`
  now tiles the frame sequence exactly). AAC audio started late against the
  picture (the MP4 muxer now uses `delay_moov`). HD exports are converted and
  tagged BT.709 from 720p up instead of BT.601. The audio stream ends where the
  audio ends. The Discord preset uses AAC audio.
- **TV Simulator redrawn.** Intensity 0 is an exact pass-through, the scanlines
  are measured in output lines (a small grid cell no longer collapses to a flat
  dim or moire), the picture no longer drifts upward over time, and the noise is
  the same in preview and export. Vibrato swirl is circular on wide cells.
- **Preview freezes and pacing.** The preview could freeze on a stale frame
  after a resolution-scale change; the shared-memory section is now sized once at
  100% capacity. Frame pacing follows a smoothed audio clock.
- **Faster project open.** Region audio is no longer decoded twice, and the
  workspace window opens hidden while the project loads.
- **Caches scale with the machine.** Pools and caches size themselves from RAM,
  cores and VRAM, proxy generation runs frames in parallel, and `.xlpeak` peak
  files are half the size (older ones are rewritten on load).
- **No false audio-device reopen at launch.** A slow laptop's launch-time
  starvation no longer triggers a device reopen (about a 4 s freeze), and the
  deadlines after a reopen come from a fresh clock so the reopen cannot repeat
  itself.
- **Timeline viewport and keys.** Zooming all the way out fits the whole song
  instead of stopping at about 22 bars; the zoom-out stammer is fixed; shortcuts
  work with Caps Lock and non-Latin keyboard layouts; Ctrl+Shift+Z redoes; undo
  and redo are project-wide.
- **Stem separation runs in packaged builds.** All three tiers run on ONNX
  Runtime with a bundled Python runtime; before, a packaged build reported
  missing Python packages. The model weights are still downloaded by the user.
- **Autosave says when it did not save.** `project_save` returning false is now
  logged as skipped or failed and retried, instead of being logged as saved.
- **A seek or Stop during playback is no longer lost.** If it landed while the
  audio thread was moving the playhead on by one block, that write put the old
  position back: the playhead carried on from where it was, or Stop left it
  there instead of at 0. With the loop on, a seek past the loop end could also be
  pulled back to the loop start. Position, playing state and the loop latch are
  now one atomic value, and the audio thread only moves the playhead if
  nothing changed since it read it.
- **Sweep-delete is one undo step.** Dragging the Delete tool over many clips
  removed them one engine call at a time, so Ctrl+Z brought back a single clip.
  The sweep now commits once on mouse-up (one `removeClipsBatch`, plus any swept
  pattern blocks in the same undo group): one Ctrl+Z restores everything swept.
- **Loading a project while playing no longer leaves the output silent.** The
  transport kept running but nothing was heard until Stop + Play. The load
  publishes the new timeline before it decodes the regions, so the first block
  skipped every clip under the playhead and never looked at them again. A
  region being mapped to its audio now makes the next block rescan the clips;
  this also fixes a clip added under the playhead staying silent once its
  audio finished decoding.
- **File → New no longer leaks memory.** Starting a blank project kept the
  closed project's decoded audio and waveform peaks until the next project
  load, so repeated File → New (with work in between) grew without bound. They
  are now released the same way a load releases them.
- **Memory no longer grows on every project load.** Opening a project kept the
  previous project's decoded audio and waveform peaks in memory, so each load
  of a project added its whole audio footprint again (about 220 MB per load
  for a project with ~115 MB of audio; ~12 MB for two 8 s tones). The old
  project's samples and peaks are now released on load, and a sample is only
  freed once nothing still playing or drawing it can read it, so loading
  while the transport runs is safe.
- **Placing a pattern block on top of an identical one no longer reports success.**
  The engine refuses a second block with the same track, pattern and position,
  but `timeline_addPatternBlock` answered with the id of the newest block on the
  timeline, so the timeline believed the add worked and a later move or delete
  could hit the wrong block. It now returns `-1` when the add is refused; the
  drop, pencil and split paths in the timeline check for it (a refused split puts
  the first half back at its old length).
- **Editing automation during playback no longer crashes.** After any effect
  chain change, a background thread rebuilt the automation plan from the live
  timeline while edits, undo/redo and project loads were freeing the lanes,
  clips and envelope points it was reading (a crash or hang in most runs of a
  stress test). It now builds from the timeline copy the audio already plays
  from, which also carries the automation. Publishing that copy costs about
  0.2 ms more (2.3 → 2.5 ms on a 5,000-clip, 50,000-note project with a full
  automation load).
- **Opening or reloading a project with automation clips no longer crashes.**
  For a few milliseconds after a load the audio callback could still run the
  old automation plan against the new effect chains, and when the new effect
  landed at the old one's address it wrote through a freed parameter
  (0xC0000005, about 1 in 9 runs of the automation bridge test). Each chain's
  graph now carries a serial that is never reused, and a plan only writes into
  the graph it was resolved against.
- **Undoing or editing during playback no longer crashes the audio engine.** The
  audio callback read the live timeline (tracks, clips, pattern blocks, notes)
  while undo/redo and edits freed the very nodes and note lists it was walking.
  It now plays from a copy published after every commit and pinned per block;
  old copies are freed off the audio thread. A clip gain/fade drag republishes
  only that clip's track (about 0.05 ms on a 5,000-clip project).
- **Web pages can no longer read files off the PC through the media server.** The
  local server behind `<video>`/`<audio>` previews served any path to anyone who
  found its port, with a wildcard CORS header. It now needs a per-session token,
  serves only files under the open project folder and its sources' folders
  (symlinks and `..` resolved first), sends no CORS header, and answers a bad
  `Range` with 416 instead of throwing.
- **Editing a sampler during playback no longer crashes or glitches the engine.**
  Sampler knobs, slot edits and undo/redo rebuilt the samplers in place while the
  audio callback was playing them, which could corrupt memory, and every edit cut
  every sounding note in the project. Samplers are now swapped in as one snapshot
  and freed only after the callback has let go of them, and a knob on one
  instrument leaves the others playing.
- **Sampler changes made outside the sampler panel reach the sound straight away.**
  Slot settings sent with a region edit, relinked or remapped region audio, and a
  deleted region all kept playing from the old sampler until the next Play (a
  deleted region's until the project was reloaded), and undo left the piano-roll
  preview on the undone settings. Every rebuild now replaces any sampler that no
  longer matches its region.
- **Switching Sample Picker sources while one is previewing no longer reads freed
  audio.** `unloadSource` freed the decoded buffer while the audio callback could
  still be mixing it, so clicking source B during A's preview could burst noise or
  crash the engine. The callback now pins the buffer it reads and the unload waits
  for that pin (at most one block's mix) before freeing; the audio thread never frees.
- **Renaming or relabelling a sample no longer wipes the rest of it.**
  `timeline_modifyRegion` replaced the stored region with a partly-parsed default,
  so a Browser rename dropped the swapped audio/video, proxy state, custom label and
  sampler settings, and the loss was saved into the project. It now patches onto the
  existing region.
- **Edits during a video export no longer leak into the output.** The export read
  the live timeline unlocked on its own thread; 6,324 clip moves plus note edits
  during a 412-frame export changed 83 frames. It now exports a frozen copy.
- **A crashing or hanging plugin is noticed much faster during a scan.** Crash
  detection went from 16.1 s to 4.1 s and a hang from 18.1 s to 10.1 s; a full
  rescan of 223 items still gives 218 ok and 5 failed.
- **Duplicate UniFlange entry in the plugin list.** A `.vst3` bundle is now one
  item.
- **A fresh clone can build.** `build.bat`, `build-portable.bat` and `push.bat`
  were gitignored although `CONTRIBUTING.md` and CI pointed at them. They are
  tracked now and pinned to CRLF so `cmd.exe` parses them.

### Motion view and Roam

- **Motion view.** A second view of the timeline for keyframing, switched with `` ` `` or Edit | Motion in the toolbar (spec `docs/XLETH_MOTION_VIEW_SPEC.md`, rulings in `docs/XLETH_MOTION_VIEW_DESIGN.md`).
  - Property tree per track (Lens, Roam, Masks, Sweep) with key toggles, the live value at the playhead (drag or type to edit), and previous / add / next key buttons. Collapsed rows summarise their keys; dimmed clips or notes show behind the rows for timing.
  - Key editing: box-select across tracks, drag with snapping to note-ons/offs, clip edges, keys and the grid, interpolation menu, delete, copy / paste, nudge. One undo step per gesture. Hit-curve keys are drawn under every note and editable; Ctrl+Alt writes a Nudge key on one note.
  - Graph editor in place (G): selected properties as curves with Bezier handles.
  - **Masks** on Roam (rectangle, ellipse, bezier path; feather, expansion, opacity, Add / Subtract / Intersect, invert, animated shapes), drawn and edited on the viewer, with a pen tool.
  - **Parent**: a track's cell can follow another track's Roam; Alt while choosing keeps it in place. Deleting a parent detaches its children in the same undo step.
  - The Roam and Sweep lanes left the Edit view; a diamond on a track header marks tracks with motion. View state is saved with the project (schema 9). Old projects render byte-identically.

- **Scale X and Scale Y are independent (Roam).** Roam gains Scale Y and a Link scale switch, in the inspector and as Motion rows (Scale X / Scale Y while unlinked). Linked, which is how every existing project loads, one Scale drives both axes and renders exactly as before; unlinking copies the current scale and its keys to Scale Y in one undo step. A parent passes the geometric mean of its two scales to its children.
- **Border crop (Roam).** Crop left / right / top / bottom trim the cell's edges without scaling the picture, so a video changes shape without squishing. Animatable, shown as Motion rows and in the Roam inspector, and drawn by the mask pass (an Intersect rectangle appended after the cell's own masks, so a track with all eight masks can still crop; the mask shader now has nine slots).
- **Video effect parameters animate in the Motion view.** Under each track, a "Video effects" group lists every chain effect with a stopwatch, keys and value cell per continuous parameter (Chroma key tolerance, Outline thickness, TV simulator, Drop shadow, Desaturation and so on; colours, choices and the Echo tap count stay static). Effects now carry a stable id that survives reorder, remove and undo; keys save with the track and old projects are untouched.

### Timeline responsiveness (2026-11-15)

- **Changed: drawing a clip no longer refetches the project.** Pencil clicks and
  sample / source drops add through `pasteClipsBatch` and splice in the clips
  the engine hands back. Measured in the app on a 3,133-clip project: about
  110 ms per clip down to about 2 ms.
- **Changed: every engine reply is built about twice as fast.** Reply values
  are moved into place instead of deep-copied at each nesting level, and large
  plain replies reach JavaScript through one `JSON.parse`. `timeline_getClips`
  on that project: 145 ms to 77 ms.
- **Changed: undo and redo read pattern blocks and automation once, not twice.**
- **Changed: the timeline no longer re-renders on every play and stop** (an
  unused piece of state), and unused handlers, imports and two retired canvas
  playhead painters are gone.

### Editing correctness (2026-11-15)

Found by driving the real engine with test projects.

- **Fixed: a bulk edit larger than the undo history could not be undone.**
  Pitch-shifting 150 clips, or deleting more than 100 pattern blocks, pushed one
  history entry per item into a 100-entry history; the rest stayed changed for
  good. The engine now groups a gesture into one entry (`undo.beginGroup` /
  `undo.endGroup`), and the timeline's own step counting is gone.
- **Fixed: Ctrl+Z after a multi-step edit could undo too much, or too little.**
  The same grouping: one press per gesture, always. Converting a track to
  Pattern, splitting a pattern block and dropping a source are one entry too.
- **Fixed: splitting or trimming a reversed clip scrambled it.** A reversed clip
  plays its source window backwards; splits handed each half the other's audio,
  and dragging either edge slid the sound instead of trimming that edge.
- **Fixed: a split changed the fades.** Both pieces kept both fades, which
  shortened the fade-in and put a dip at the cut. The fade-in now stays on the
  left piece and the fade-out on the right, at their old lengths.
- **Fixed: Auto-Trim cut into audio.** It measured silence from the start of the
  sample and added that to the clip's existing trim, so a second Auto-Trim (or
  one on a split or hand-trimmed clip) removed real sound. It now measures the
  clip's own window, and the correct end of it for a reversed clip.
- **Fixed: refused and no-op edits left undo entries.** Dropping a clip back
  where it was, renaming to the same name or re-entering the same tempo each
  added a Ctrl+Z that did nothing and wiped the redo history.
- **Fixed: values no edit should produce are refused.** A tempo of 0 turned
  stretch ratios into NaN and saved them; zero-length and negative-position
  clips were accepted.
- **Fixed: a rejected automation or batch edit read freed memory** when the
  engine reported its result.
- **Fixed: a tempo change moved where trimmed clips start.** Trims are stored in
  ticks, so changing the BPM (or importing MIDI with a tempo override) shifted
  every trimmed, split or auto-trimmed clip to a different point in its audio.
  The trim is now rescaled to the same source time; undo restores it exactly.
- **Fixed: Select All skipped pattern blocks.** Ctrl+A now selects them along
  with clips and automation clips.
- **Changed: one split implementation.** The Split tool and the S key both ask
  the engine (`model/ClipSplit.h`); split and Auto-Trim no longer refetch every
  clip.

### Factory presets (2026-11-16)

- **Added: factory presets for every stock effect.** 235 new presets across all
  27 effects (GLOSS lists the APEX set), named by what they are for: pitch
  samples, chorus samples, kick / snare / drum bus, bass, the base, SFX and the
  master. Each one writes the effect's whole state, so it sounds the same
  whatever was loaded before it.
- **Fixed: loading or undoing an EQ or Filter preset lost its on/off switches.**
  Band and slot `enabled` flags were sent as booleans, which the engine rejects.
- **Fixed: a saved Filter preset lost its modulation.** A lane's settings were
  written before its type, and choosing the type reset them.
- **Fixed: a Waveshaper preset could show one curve and play another.** A named
  shape now moves the drawn points with it; a custom curve survives a load over
  a named shape.
- **Fixed: Transient Proc's envelope mode was a flat volume change.** It read
  the raw sample against the threshold, so the gate closed at every zero
  crossing and restarted the attack stage; attack raised the whole sound and
  sustain did nothing. Hits are now found from the envelope (fast follower
  jumping +3 dB over the slow one), so each hit on a loop or bus gets its own
  attack, the body gets the sustain setting, and a steady tone never
  re-triggers. Hits are found within about 1.4 ms at any attack speed, and a hit
  landing during the previous hit's sustain cut gets its attack back at once.
  Measured on a drum loop: Kick Punch's attack on every hit, body at exactly its
  sustain value. Five Transient Proc presets now use envelope mode (two new: Drum
  Bus Punch, Drum Loop Snap); Kick Punch, Snare Crack and Chorus Sample Snap
  stay note-triggered for one-clip-per-hit sample tracks.
- **Changed: `bridge/verify_factory_presets.mjs`** loads every factory preset
  into the real engine and checks it reads back as written; `--levels` also
  renders each one and prints its level change.

### Color Grade (2026-11-16)

Built against `xleth-color-grade-spec.md`.

- **Added: Color Grade at four levels.** Source, Clip (a clip, or a sample on a
  Pattern Track), Layer (a track's cell) and Master (the finished frame), always
  applied in that order. A source's grade is stored once and shows on every
  clip, sample and pattern placement cut from it.
- **Added: the controls.** Exposure, contrast, saturation, vibrance,
  temperature, tint and hue; lift / gamma / gain wheels with a brightness each;
  a master curve plus red, green and blue curves with the picture's histogram
  behind them. The same panel at every level.
- **Added: Auto.** Looks at the whole footage and sets lift, gain, gamma and
  vibrance or saturation for washed-out, colour-cast or over-saturated video.
  It only moves ordinary controls, has a strength, and leaves balanced footage
  alone.
- **Added: bulk apply.** One source's grade, or Auto on each source separately,
  across any number of sources as one undo step. Sources that already have a
  grade are skipped unless you choose to replace them.
- **Added: LUT import (.cube) and scopes** (histogram, waveform, vectorscope).
- **Added: where a look comes from.** A mark on every graded source, sample,
  clip and track; a stack view of every level a picture passes through, with an
  on/off and a jump to each; hold-to-compare in the Preview header.
- **Changed: a grade drag moves the picture while you drag**, in playback and
  paused, and is one undo step on release. Grades save with the project; a
  project without grades renders bit-identically to before and writes no new
  keys.

---

## Earlier in 1.3.0-beta

Built 2026-11-11 and not released separately; it ships as the first half of
1.3.0-beta. 202 commits since 1.2.3-beta, 2026-09-22 to 2026-11-11.

### Added

- **Four character compressors on a shared `CompressorCore`:** Glue VCA ("glue",
  SSL-bus style), Opto ("opto", LA-2A lineage), FET ("fet", 1176 lineage) and
  Vari-Mu ("varimu", Fairchild lineage). Each has a device in the Devices tab.
- **Resonance Suppressor "New" HQ engine** on a new shared `ResonanceCore`:
  WOLA core, two-speed detector, three live-switchable frame tiers (Fast 512 /
  Normal 1024 / High 2048), aligned dry output, per-bin cut path below 400 Hz,
  engine selector and latency / reduction readouts on the device.
- **Parametric EQ Spectral bands on the same core**, with new `spectral_engine`
  and `spectral_quality` parameters and selectors on the EQ device.
- **UI kit:** Knob, NumberBox, Fader, Meter, Button, IconButton, Toggle,
  SegmentedControl, Select, Tabs, Toolbar, Dialog, Menu and EmptyState on one
  drag grammar, `formatValue`, a modulation ring on Knob and NumberBox, a 20-glyph
  Xleth icon set, and a dev-only gallery.
- **Shell and arrangement rebuild:** mandatory centre region, tabbed detail dock
  (Ctrl+Shift+D for focus mode), transport in the top bar, a bottom hint bar, a
  real selection-driven Inspector, one arrangement with a pinned Snapshots cue lane.
- **Every stock effect is a device** on one device frame (25 stock effects plus
  GLOSS and the video effects), with an Audio | Video switch on the Devices chain.
- **Themes and UI scale:** dark, light and high-contrast themes from one ramp
  table, a global UI scale of 100 to 200% in 10% steps, and a theme editor in
  Settings > Appearance.

### Changed

- **Audio device layer reports what the driver actually does.** Drivers are probed
  in order (ASIO, Windows Audio, Exclusive Mode), the real device type is
  reported, output latency is no longer double-counted, and telemetry is judged
  against the real deadline, which removes false overruns at small buffers.
- **The realtime audio callback no longer allocates, locks or logs.** Plain clip
  and pattern playback went from about 109 allocations per test run to 0, and
  effect `reset()` moved off the audio thread.
- **Effect latency changes reach chain PDC from any path**, so EQ Spectral mode,
  linear phase and oversampling changes move the chain latency.
- **One owner for sample / tick / beat conversion** (`RenderClock`).
- **Mixer, Browser, Sample Picker, Sampler, Piano Roll, Sample Sandbox, FX Graph,
  Settings, Export, MIDI import and all dialogs and menus** moved onto the kit.
- **Preview** placeholder shows only before the first frame, the picture always
  fits on a neutral surround, and the header keeps timecode, FPS while playing,
  a Poster chip and one View menu.
- **Selected rows are an accent tint**, not a side bar, and the accent stays off
  chrome.
- **Cleanup:** removed the workspace backdrop, the Loop Lab overlay UI, the Overdone,
  Transient and Distortion layouts, the Amp Stack ANALOG / MODERN skins, dozens of
  unreferenced components and thousands of lines of dead legacy CSS. The Plugin UI
  Designer is parked outside `src/`.

### Fixed

- **EQ Spectral rewinds its STFT stream** when it re-activates and on un-bypass.
- **EQ parameter snapshot and band clears run on the audio thread**, fixing an RPC
  locking problem; a writer mutex covers the EQ latency refresh.
- **Resonance Suppressor Low Latency no longer allocates in `processBlock`** (48
  allocations per stereo block before); output is bit-identical.
- **Piano Roll no longer asks the engine for a pattern it cannot have.**
- **FX Graph nodes take pointer events again** (drag, select, double-click, menu).
