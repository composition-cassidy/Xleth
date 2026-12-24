# XLETH on Linux

This fork runs XLETH natively on Linux, x86-64. NixOS is the system it is built and
tested on.

## NixOS, or any system with nix

```sh
./build.sh        # npm packages, engine, helper programs, interface
./build.sh run    # start XLETH
```

`shell.nix` brings every dependency, pinned sources included (`nix/sources.nix`), so
CMake and npm download no binaries. `./build.sh --help` lists the other commands.
The first engine build takes a while and up to 2 GB of memory per job; `-j N` lowers
the number of jobs.

## Other distributions

Not tested. Install: a C++20 compiler, CMake 3.28+, Ninja, pkg-config, Node.js 24 with
headers, Electron (a maintained release), the ffmpeg program, and the development
packages of FFmpeg 7, DXVK native 2.7 (`dxvk-d3d11`, `dxvk-dxgi`), SDL3, nlohmann-json,
utf8proc, ALSA, JACK, FreeType, Fontconfig, X11 (Xext, Xinerama, Xrandr, Xcursor,
Xrender). Then use `build.sh` the same way; CMake fetches JUCE, Rubber Band, WORLD and
xxHash.

## How the port works

| Windows | Linux |
| --- | --- |
| Direct3D 11 compositor | the same code and shaders on DXVK native (D3D11 on Vulkan) |
| Windows' DXGI adapters | the same through Vulkan; SDL3 (`offscreen` driver, no window) is what DXVK needs to start |
| ASIO, WASAPI | ALSA (PipeWire and PulseAudio through its default device), JACK |
| D3D11VA video decoding | FFmpeg software decoding |
| Named file mappings | POSIX shared memory (`engine/src/platform/PosixShm.h`) |
| VST3, VST2 (.dll), CLAP | the native Linux versions: VST3 bundles, VST2 `.so`, CLAP |
| Plugin faults caught with SEH | caught with signal handlers (`PluginCrashGuard.h`) |
| Plugin windows in their own process | the same, as X11 windows |
| Requests to the engine over Node's IPC channel | over a pipe of their own (`ui/worker-request-pipe.js`): maintained Electron versions write a format Node cannot read |

`cmake/XlethPlatform.cmake` holds the build differences. Windows builds are meant to
work as before.

- **Display.** `build.sh run` starts XLETH as an X11 program, through XWayland on a
  Wayland desktop. Plugin editors are X11 windows and can only stay attached to an X11
  main window. `XLETH_OZONE=wayland` gives a native Wayland window instead.
- **Plugins** are looked for in `~/.vst3`, `/usr/lib/vst3`, `~/.clap`, `/usr/lib/clap`,
  JUCE's VST2 folders, and the folders in `VST3_PATH`, `CLAP_PATH`, `VST_PATH` and
  `LXVST_PATH`. Windows plugins need a bridge such as yabridge.
- **Files.** Settings, plugin lists and logs are in `~/.config/Xleth` and `~/.config/xleth-ui`.
  Nothing is written next to the program.

## Tests

`./build.sh test` runs everything. These fail here without anything being wrong with
the port:

- On Windows too (`engine/known-ctest-failures.json`): `test_flip_orientation_golden`,
  `test_xlethfilter_analog`, `test_frame_collector`, `test_real_render`.
- Compared bit for bit with numbers recorded from the Windows compiler and maths
  library: `test_effects` (distortion, EQ), `test_sampler_modulation` (TUBE).
- Speed limits, depending on the CPU: `test_varimu_compressor`,
  `test_sample_bank_lifetime`.
- Sample files that are not in the repository: the bridge tests `test_auto_loop_smoke`,
  `test_fedda_bridge` and `test_sandbox_bridge`, and `hiResFetchIntegration` in `ui/`.

The bridge tests play through the default audio device.

## Known limits

- No hardware video decoding. The "Hardware" video mode in Settings reports an error;
  Auto and Software work.
- Source separation needs a Python environment: the runtime bundled on Windows is not
  built here. Set `XLETH_PYTHON` to one that has
  `tools/separation_sidecar/requirements.txt` installed.
- There is no installable package yet: XLETH runs from the source folder.
