# The Qt app: how it is built

XLETH's new window lives in `qt/`. It replaces the Electron app when every box in `QT_PARITY.md` is ticked. Until
then Electron ships and stays as it is. `ENGINE_API.md` says what the engine can do, `QT_PARITY.md` what the app must
do, and this file how the Qt code is put together. If code and file disagree, fix one of them in the same commit.
Written 2027-01-02, approved by Krasen the same day with changes, which are in here. **Status: the bare app of section 10, the themes and the value controls are built.**

## 1. The parts

```
 panels (QML for layout, C++ for logic and drawing)
    │ read lists and values            │ ask for edits
    ▼                                  ▼
 Project  ── the one model. Knows what is open, selected, playing and unsaved.
    │
 Engine   ── the one client. Starts xleth-engine.exe, sends commands, hears events.
    │ named pipe                       ▲ shared memory (preview pictures)
    ▼                                  │
 xleth-engine.exe
```

| Part | Job | Who may use it |
|---|---|---|
| `Engine` | Process, pipe, replies, events, timeouts | `Project` only |
| `Project` | The open project, every edit, undo, save, play position, shared selection | Every panel |
| `Theme` | Colours, sizes and motion from a theme file | Every panel |
| `Settings` | This computer's settings. Section 7 | `Project`, `Theme`, the Settings panel |
| `Keys` | Decides which panel gets a key, and tells `Project` when a drag begins and ends. Section 4 | Panels register their keys with it |
| `App` | Questions, messages, opening and closing, Windows shutdown | The window |
| `Preview`, `Frames` | Reads the engine's picture from shared memory and draws it | The Preview panel |

**Panels never talk to the engine.** `Engine` is not visible to QML, and panel code does not include its
header. A test checks the second part. This is what makes sections 2 and 3 possible: one place sees every edit.
**Panels never talk to each other.** Clicking a clip sets the selection in `Project`, and the Inspector reads it there.

### Rules for the code

- **QML places things. C++ decides things.** In QML: layout, colours, `enabled: project.canUndo`, one-line
  calls. An `if`, a loop, a calculation or remembered state belongs in C++. No `.js` files and no `function`
  blocks in QML.
- **No web view. Heavy drawing is C++ too:** the timeline, piano roll, waveforms, curves and meters use Canvas
  Painter, the preview `QQuickRhiItem`. Both pick the graphics system. No Direct3D or other direct graphics calls.
- **Canvas Painter needs care.** A clip-by-clip copy of today's drawing ran at 38 frames a second in the test
  app. Draw a whole track in steps (bodies, then waveforms, then names), smooth only slanted edges, keep
  waveform shapes on the graphics card, skip tracks off screen. Overlapping clips need their own pass.
- **Knobs, faders, buttons and text fields are ours** (`src/controls`), each drawn by its own `paint()`. Stock
  ones break XLETH's drag rules. Typing itself is Qt's. **Menus and dialogs** build on Qt Quick Controls "Basic".
- **Qt 6.12.1, MSVC 2022, C++20.** Both test apps were measured on it. Canvas Painter is GPLv3, which fits
  XLETH's AGPL licence. A closed-source XLETH would need Qt's paid licence.

### Folder

```
qt/
  CMakeLists.txt   its own project. Neither the root CMakeLists.txt nor build.bat knows about it
  build.bat        builds into qt/build, runs the tests when asked. Uses the engine in bridge/build/Release
  src/             the parts above, and main
  ui/              Main.qml and, later, one folder per panel
  tests/           run.ps1 is all tests. measure/ compares the preview with the Electron app
```

## 2. Staying correct without an edit event

The engine does not announce edits. What it does promise: **commands run one at a time, in the order sent.**

### After an edit

A panel never sends a command. It calls a function such as `project.moveClips(...)`, and `Project`:

1. sends the edit;
2. directly behind it asks again for the lists that the edit can change;
3. tells every panel when the new lists arrive.

Because of the order, the answer to 2 always includes the edit.

- **Which lists?** One table says what each command changes: moving a clip changes the clips. **A command that
  is not in the table reloads everything in use.** Forgetting one is slow, never wrong.
- **Only lists in use are loaded.** The first panel that needs the patterns makes `Project` load them.
- **An edit that fails** reloads the same lists, so the panel goes back to what is true, and says why.

### After undo or redo

It can change anything, in any panel, also one that is hidden. So everything in use is loaded again: loop
region, tempo and folders too. (Today the loop bar stays wrong after an undo.)

### Late replies

- **An answer asked for before the latest edit to that list is thrown away.** A newer one is on its way.
- Long lists (the timeline's clips) are taken apart on a thread of their own, so the window does not stutter.
- At most one request per list is on its way. Further edits meanwhile cause one more request after it, not ten.
- Opening another project or restarting the engine starts a new session. Answers from the old one are dropped.
- Answers about "the selected clip" carry the clip's id. If another is selected by then, they are dropped.

### While something is dragged

- The panel draws the drag itself, on top of the model. The model does not change.
- On release it sends one edit and **keeps drawing the new position until the new list arrives**, so a clip does
  not jump back for a moment.
- If the list changes during the drag and the dragged item is gone, the drag ends and nothing is sent.
- Knobs and faders are heard while they move. They send at most one value per screen refresh, never a second
  before the first is answered, and always the last one.

### Playing, and live values

The button and playhead change at once, and the next `transport` event confirms or corrects them. Between
events the playhead runs on the computer's clock. A difference under 30 ms is ignored, as today. Meters, loudness, spectrum and
sampler positions have no events yet. `Project` asks for them once per tick, only while a visible panel shows them.

## 3. Undo

**One history for the whole app, and it lives in the engine.** Qt keeps none of its own (`QUndoStack` is not
used). The FX Graph and APEX have a second, separate history today, and the two can disagree. They lose it. Each undo
and redo says what it did, such as "Undo: move clip", because it may have happened in a panel that is hidden.

**One drag is one step.** One listener for the whole app, not each panel, tells the engine:

| Moment | Sent |
|---|---|
| A mouse button or pen goes down, anywhere in any XLETH window | `undo_setGesture(true)` |
| It comes up, **after** the panel has sent its last value | `undo_setGesture(false)` |
| XLETH loses focus | The drag is cancelled, as with Escape, then `undo_setGesture(false)` |

The order in the second row matters. Told too early, the engine can record the last value as a second step
when the mouse was held still for over a second. The same signal holds autosave back during a drag.

**One action with several commands** (delete 3 clips and 2 pattern blocks) goes through
`project.edit("Delete selection", [...])`, which puts one group around them. Other edits wait until the group
is closed, so they cannot slip into it. A click that changes nothing sends nothing.

Undo during a drag cancels the drag first. Ctrl+Z in a text field undoes typing and nothing else. Open: after Escape
in a drag the engine keeps one undo step that changes nothing, because the start value is sent as an edit.

## 4. Who gets the keyboard

The first one in this list that wants the key gets it, **and nobody else does**:

1. The text field being typed in.
2. An open menu or dialog. Nothing behind it reacts, except to Space.
3. A running drag: Escape cancels it.
4. The panel **under the mouse**.
5. The panel clicked last.
6. The whole app: Space, Home, Ctrl+Z, Ctrl+S and so on.

4 to 6 are as today. New is that one key does one thing. Today, by the code, M plays a note and also toggles the
mixer while the Sampler is open, and shortcuts work behind open dialogs.

- All shortcuts are in one table, and Settings, menus and hints read it. Rebound keys come from the existing
  `keyboardShortcuts` setting. It uses browser names (`ArrowLeft`), which are translated on reading.
- Letters match what is printed on the key. For Cyrillic, Greek and similar layouts the position counts.
- **Space always plays and stops,** also with a dialog open or a button focused, except while typing in a text
  field. Enter presses buttons. The Sample Picker and the Sandbox play their own sound with Space today: ask Krasen
  when they are built.

## 5. Themes and size

**A user's theme file works unchanged.** The Qt app reads the same JSON with the same steps, and never writes
into the Electron app's theme folder:

1. check the file as today. A broken one means the default theme, now with a message;
2. bring old files up to date in memory only;
3. pick the grey ramp (dark, light or high contrast) and the base colours;
4. work out the derived colours, except those the theme sets itself;
5. apply the theme's own values, then follow references such as `var(--theme-accent)`.

- **The list of 643 colour names is generated** from `ui/src/theming/tokens/catalog.ts` by a script, not typed
  again. So are the ramps. The colour formulas are rewritten in C++.
- **How we know it is right:** a script runs today's JavaScript over the five shipped themes, the three old
  files in its tests and made-up edge cases, and saves every result. The C++ must give the same value for every
  name. Krasen's own themes get the same check on his computer but are not put in the repository.
- **Web-only values.** Shadows are written as CSS. Colour, offset, blur, spread and "inset" are understood,
  which covers every shadow in the shipped themes. Anything else gives the default and a log line.
- One signal, "theme changed", repaints everything at once. Today many meters and curves keep old colours.
- No colour is written into panel code. A missing name is an error in the tests.

**UI scale (100 to 200 %) without a restart.** A small test on 2027-01-02 shows Qt can do this, sharp at 110 % and
150 %. So it is one function in one place, and panels do not think about it. It uses a Qt function without a compatibility promise, so a test covers it. Two monitors with different scaling
were not tried. Fallback: a restart.

## 6. The engine's own maths

Today the UI has its own copies of engine formulas: key curves, clip overlap, masks, EQ curves. When one side
changes, the screen shows one thing and the export does another. In Qt, take the first that fits:

1. **Ask the engine** when the answer depends on the open project or a live effect.
2. **Compile the engine's own file into the app** when it has to follow the mouse. Much of it is plain C++
   without audio or graphics libraries: `KeyCurve.h`, `BezierEase.h`, `ClipCrossfade.h`, `ClipFade.h`,
   `ClipSplit.h`, `ClipPan.h`, `ParentMath`, `MaskMath.h`, `LensRoamMath.h`, `EqSlopeDesign.h`, `ApexDsp.h`, and the
   rest of `XlethEngineModel`. `PreviewMemory.h` is used this way already.
3. **Move it first** when the formula sits inside a larger engine class, as the filter's response does. Cut it
   out into a plain file, use it from the engine and prove the sound has not changed. Only then use it in Qt.

Typing a formula again is not on the list.

## 7. Settings and files

**The Qt app never writes to `%APPDATA%\xleth-ui`, the Electron app's folder.** It has its own,
`%APPDATA%\xleth-qt`.

- **Reading a setting:** the Qt app's own value, else the Electron app's, else the default.
- **Changing a setting:** only the Qt app's own file. From then on that setting is separate.
- **Themes, effect presets, FX chains:** both folders are listed. New ones are saved in the Qt folder. Editing
  one from the Electron folder saves a copy, which then hides the original.
- Files are written whole and then swapped in (`QSaveFile`). Unreadable settings are kept aside, not wiped.
- **When Electron goes,** the Qt app copies everything it still reads from there over once: settings, themes,
  presets, chains, favourites, recent projects. After that nothing depends on the old folder.
- **Out of reach:** about 20 small things in the browser's own storage, such as custom sample labels. Qt cannot
  read it. Before Electron goes, its last version must write them to a file.

**Shared, and meant to be:** `%APPDATA%\Xleth` holds the plugin scan results and the list of plugins that
crashed. The **engine** writes those, so both apps see the same plugins. The one file there written by the
Electron app, `plugin-library.json` (favourites), is only read.

**Projects** are the same folders and `project.json`, written by the same engine. Development and tests use copies
only: the tests refuse a folder without the marker file that the copying script leaves.

## 8. When something goes wrong

| What happens | What the app does |
|---|---|
| The engine stops | The window stays and shows the last picture with "XLETH's engine stopped". If a plugin was loading, it is named. "Restart the engine" opens the project from its last save, at the same position |
| The engine does not answer for 30 s | Says so, and offers "Wait" or "Restart the engine". Opening a project may take 90 s |
| The engine cannot start | Says why, with the same button |
| A save or autosave fails | A message that stays until clicked. Today a failed autosave says nothing |
| The app closes or opens another project with unsaved work | "Save", "Discard", "Cancel". It asks the engine at that moment, so an edit made just before counts |
| Windows shuts down with unsaved work | Windows is asked to wait, then the same question. Today the work is lost |
| A project uses files on another computer | Asks before the engine opens it, as today |

Edits since the last save or autosave are lost when the engine stops, as today. The message says so.

**Autosave is the engine's job.** The app has no timer. It passes on the interval (`autosaveInterval`), reports drags
(section 3) and shows a failed autosave. The engine saves only projects that have a folder.

**So New Project makes the folder first.** Name and place are filled in, so Enter is enough. It never overwrites:
if "Untitled" exists, it offers "Untitled 2". Today it makes a project without a folder and so without autosave.

## 9. Testing a panel and ticking it off

A panel is one or more lines of the checklist in `QT_PARITY.md`. For each line:

1. **Read** its section in Part 3 and the rules in Part 2. Write down what will differ on purpose. The faults
   under "Problems to decide on first" and in Part 4 are **fixed, not copied**, when their panel is built.
   **Ask Krasen first** if a fix changes how a saved project looks, sounds or exports.
2. **Test the logic alone,** without an engine: drag rules, snapping, key tables. Today's test cases are the list
   to work from.
3. **Test it against the real engine** on a copy of a project. For every row in the section's "Actions" table:
   - the engine has the expected result, in the number of undo steps we want;
   - undo and redo bring back exactly what was there, and
     **`Project` holds the same as a fresh load of everything.** This finds a wrong entry in the table of section 2.
4. **Look at it** beside Electron, same project, at 100 % and 150 % Windows scaling, in the default, light and
   high contrast themes.
5. **Measure it** if it draws a lot: BFB 4 and BFB 5, playing and scrolling. The budget is the one in
   `QT_PARITY.md`: 95 of 100 frames within 17 ms and under 1 in 100 over 25 ms. The preview gap may be at most one
   screen refresh longer than Electron's.
6. **Keyboard and screen reader:** every control can be reached and has a name.
7. **Krasen tries it.**

Then tick it in the same commit as the last fix, with its test and what is different. Made-up example:
`- [x] Transport bar. Qt: test_transport. Different: Tempo lock hint corrected`

A line is ticked only when all of it works. Tests run with `qt\build.bat test`, use Qt Test and need no mouse.

**After the bare app:** themes, value controls (both done), then menus and dialogs, because every panel stands on
them. `xleth-qt-gallery` shows every control in every state. Then panels, tabs and the keyboard. Then the timeline.

## 10. Step 2: the bare app

In: start the engine, open a project, live preview, play, pause, stop, seek, undo, redo, save, the
unsaved-changes question (closing, opening another, Windows shutdown), the question about other computers, and
recovery from a stopped or silent engine. Four areas with names: Preview works, and **Timeline**, **Mixer** and
**Browser** are empty. A plain strip under the preview stands in for the timeline, to click for seeking.

It reads the Electron app's settings, so sound device, preview quality and the Space key behave as set there.
Left out on purpose:
- Every panel. New Project, Save As, Import, Export, Welcome, splash and recent projects.
- "Delete regenerable files when closing", because it deletes files. The setting is ignored.
- UI scale, rebound keys and the frameless title bar. It has a normal Windows title bar for now.
- Offering `project.json.bak` for a damaged project. It says the project cannot be read and points to the backup.

**Done when:**
- the tests pass, including: kill the engine while playing and while stopped, restart, same place, same picture;
  Save, Discard and Cancel on every way out; an undo right after an edit;
- everything is sharp and in place at 100 % and 150 %, and the preview is bit for bit the engine's picture;
- while playing, the preview is no worse than the laptop baseline below by more than one screen refresh;
- no file in `%APPDATA%\xleth-ui` has changed.

**Baseline:** the first Qt test against Electron 1.4.0-dev on Krasen's laptop (Ryzen 5 7520U, 60 Hz), two runs each,
from `XLETH Laptop Test\qt-preview\results`. "First open" is its `busy` folder: preview files are still being made.
Worst 1 % while playing, in ms, Qt / Electron:

| | BFB 4 | BFB 5 | BFB 4, first open | BFB 5, first open |
|---|---|---|---|---|
| Gap between pictures on screen | 83.1 / 75.9 | 133.6 / 133.4 | 67.1 / 109.2 | 115.7 / 116.6 |
| Gap between window frames | 19.2 / 27.1 | 18.4 / 18.5 | 20.3 / 29.3 | 35.0 / 22.6 |
| Finished picture to screen, middle | 24.0 / 28.2 | 19.8 / 27.0 | 25.2 / 90.8 | 34.5 / 76.1 |

**The bare app on the desktop PC** (144 Hz, one refresh is 6.9 ms), 2027-01-02, same order: pictures 55.5 / 48.7,
138.7 / 132.1, 55.8 / 55.7, 104.8 / 104.2. Window 7.6 / 8, 7.5 / 8, 11.5 / 11, 14.6 / 15.1. To screen 8.6 / 10.1,
9.7 / 9.8, 10.3 / 29.1, 17.2 / 38.1. Not yet run on the laptop. Measure again when there is a timeline. The 6.9 ms in the
first two are no delay: it is the 16th longest of 1,600 gaps, and they only come in steps of one refresh.
