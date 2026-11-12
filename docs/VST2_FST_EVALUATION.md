# VST2 via FST 0.177.0 — evaluation (P3 retry)

> **Superseded (2026-11-12, later the same day):** the owner approved vst-rs as an additional cited source for the
> two pin flags, and VST2 hosting was implemented on this branch. See `docs/PLUGIN_HOSTING_LOG.md`, "P3 — VST2 via
> FST 0.177.0". The analysis below is unchanged.

**Result: VST2 NOT VIABLE under the stated sourcing rules.** Two CRITICAL names that JUCE 8.0.6 uses on every
VST2 plugin's bus-layout query, `kVstPinIsStereo` and `kVstPinUseSpeaker`, have no real value in FST 0.177.0
(FST leaves them as `FST_FLAG_UNKNOWN`, i.e. `0`) and are not defined anywhere in Carla. Nothing was changed in
CMake or the engine. This file is the only change on `feat/vst2-fst`.

Date: 2026-11-12. Worktree: `C:\Users\Krasen\Desktop\XLETH-vst2`, branch `feat/vst2-fst` (from `6029eab`).

---

## 1. FST 0.177.0

| | |
|---|---|
| Tarball | http://deb.debian.org/debian/pool/main/f/fst/fst_0.177.0.orig.tar.bz2 (Debian orig = unmodified upstream) |
| MD5 | `ee2456253226c78e8ffc37288d46e89e` — **matches** the required value exactly |
| SHA-256 | `580fdfb93789a3842c913ab6ec63b0539271758e1b05470a116ba36fdfd5a300` |
| Size | 102,943 bytes; top directory `FST-v0.177.0/` |
| Version | `fst/fst.h`: `FST_MAJOR/MINOR/MICRO_VERSION` = 0 / 177 / 0 |
| License | GPL-3.0-or-later: README "LICENSING" section ("GNU General Public License (version 3 or later)") and the `fst/fst.h` header ("either version 3 of the License, or (at your option) any later version"), Copyright © 2019 IOhannes m zmölnig, IEM |

What changed since the 0.115.0 attempt, as far as building goes:

- **No local patch is needed.** 0.177.0 replaced its `#warning` lines with an `FST_WARNING(x)` macro that maps to
  `__pragma(message(...))` under MSVC, and it sets `FST_DONT_DEPRECATE_UNKNOWN` itself for MSVC.
- **No `_fstEffect → AEffect` alias is needed.** `fst.h` now does `#ifdef FST2VST / #define _fstEffect AEffect`, and
  FST's own `fst/aeffect.h` / `aeffectx.h` define `FST2VST`.
- Proof: `cl /c /std:c++17` of a TU that does exactly what JUCE does (`namespace Vst2 { struct AEffect;
  #include <pluginterfaces/vst2.x/aeffect.h> #include <pluginterfaces/vst2.x/aeffectx.h> }`, through a
  forwarding shim) compiles with **exit 0**. The only diagnostics are FST's own `warning: document origin of …`
  messages and three C4200 (zero-sized array) warnings.

## 2. Method

1. Preprocess that TU with MSVC (`cl /EP`) → every identifier FST defines.
2. Collect every `Vst2::<name>` in JUCE 8.0.6's `juce_VSTPluginFormat.cpp` plus the two headers it compiles in
   (`juce_VSTCommon.h`, `juce_VSTMidiEventList.h`), from the fetched JUCE at `build/_deps/juce-src`.
3. **MISSING** = used by JUCE, not defined by FST. **PLACEHOLDER** = defined by FST only as a dummy: an enumerator
   whose preprocessed value is `(100000 + __LINE__)` (`FST_*_UNKNOWN`), or a flag declared with `FST_FLAG_UNKNOWN`
   (value `0`).
4. Each remaining name looked up in Carla, pinned to commit
   **`falkTX/Carla@97a9e0740baf6df2df942495c02532a624c44682`** (branch `main`, fetched 2026-11-12), in
   `source/includes/vestige/vestige.h` (VeSTige, © 2006 Javier Serrano Polo, GPL-2.0-or-later) and
   `source/utils/CarlaVst2Utils.hpp`. `CarlaPluginVST2.cpp`, `carla-vst.{cpp,hpp}` and `carla-vst-export.cpp` were
   also searched for the two pin flags. They are not there.
5. Conflict check: for every JUCE-used name that has a **real** value in FST and is also defined in Carla, compare.

## 3. Counts

| | FST 0.115.0 (previous attempt) | FST 0.177.0 |
|---|---|---|
| Distinct `Vst2::` names JUCE uses | 206 | 206 |
| MISSING | 5 | **0** (all 5 resolved: `MidiKeyName`, `effGetMidiKeyName`, `kVstMaxNameLen`, `VstSmpteFrameRate`, `kPlugCategMaxCount`) |
| PLACEHOLDER | 92 | **40** (52 of the 92 now have real values; all 40 remaining were already placeholders in 0.115.0) |
| Real value in both FST and Carla | — | 80 names, **80 agree, 0 conflicts** |

FST also marks 43 of the JUCE-used names `EXPERIMENTAL`: a concrete value the FST authors are not fully sure of.
They are not placeholders and are not counted above. All of them that Carla also defines are among the 80
agreeing values.

## 4. The 40 PLACEHOLDER names

JUCE line numbers are in `juce_audio_processors/format_types/juce_VSTPluginFormat.cpp` (JUCE 8.0.6). FST line
numbers are in `fst/fst.h` (0.177.0). Carla paths are relative to the Carla commit above.

### CRITICAL (JUCE sends or answers it on a normal 64-bit stereo effect's path)

| Name | Why CRITICAL (JUCE line) | FST 0.177.0 | Carla value (file:line) | Resolved? |
|---|---|---|---|---|
| `kVstPinIsStereo` | Bus-layout discovery on every plugin open: `layout = (pinProps.flags & kVstPinIsStereo) ? stereo : mono` (2253) and `channels = … ? 2 : 1` (2305); also `isInput/OutputChannelStereoPair` (1538, 1562) | `FST_FLAG_UNKNOWN(PinIsStereo)` → `0` (443) | **not defined** | **NO** |
| `kVstPinUseSpeaker` | Same bus-layout discovery: `if (pinProps.flags & kVstPinUseSpeaker)` (2244, 2302) | `FST_FLAG_UNKNOWN(PinUseSpeaker)` → `0` (442) | **not defined** | **NO** |
| `effSetBypass` | Sent by the bypass parameter's `setValue` (2024) | placeholder (306) | `44` — `source/utils/CarlaVst2Utils.hpp:61` | yes |
| `audioMasterIdle` | Answered: `handleIdle()` (1651) | placeholder (193) | `3` — `source/includes/vestige/vestige.h:54` | yes |
| `audioMasterIOChanged` | Answered: `setLatencySamples(initialDelay)` — latency/PDC (1654) | placeholder (195) | `13` — `vestige.h:64` | yes |
| `audioMasterPinConnected` | Answered: `isValidChannel(...) ? 0 : 1` (1681) | placeholder (196) | `4` — `vestige.h:55` | yes |
| `audioMasterGetAutomationState` | Answered (1663 plugin callback, 1721 general callback) | placeholder (175) | `24` — `vestige.h:75` | yes |
| `audioMasterGetNumAutomatableParameters` | Answered with `0` in the general callback (1720). Tagged CRITICAL conservatively; the answer equals the unmatched default. | placeholder (174) | `11` — `vestige.h:62` | yes |
| `audioMasterSetOutputSampleRate` | Answered with `0` in the general callback (1729). Tagged CRITICAL conservatively, same reason. | placeholder (198) | `30` — `vestige.h:81` | yes |
| `kVstAutomationWriting` | Sent in `VstTimeInfo.flags` on every `audioMasterGetTime` (1372) | `FST_FLAG_UNKNOWN` → `0` (412) | `(1 << 6)` — `vestige.h:156` | yes |
| `kVstAutomationReading` | Same (1373) | `FST_FLAG_UNKNOWN` → `0` (411) | `(1 << 7)` — `vestige.h:157` | yes |

### PERIPHERAL

| Name | Why PERIPHERAL (JUCE line) | Carla value (file:line) |
|---|---|---|
| `effEditTop` | Only inside `#if JUCE_MAC` (3073); never compiled on Windows | `20` — `vestige.h:120` |
| `audioMasterSetTime` | JUCE's explicit "none of these are handled (yet)" list → `break`, returns 0 (1685) | `9` — `vestige.h:60` |
| `audioMasterGetParameterQuantization` | same list (1686) | `12` — `vestige.h:63` |
| `audioMasterGetInputLatency` | same list (1687) | `18` — `vestige.h:69` |
| `audioMasterGetOutputLatency` | same list (1688) | `19` — `vestige.h:70` |
| `audioMasterGetPreviousPlug` | same list (1689) | `20` — `vestige.h:71` |
| `audioMasterGetNextPlug` | same list (1690) | `21` — `vestige.h:72` |
| `audioMasterWillReplaceOrAccumulate` | same list (1691) | `22` — `vestige.h:73` |
| `audioMasterOfflineStart` | same list; offline processing (1692) | `25` — `vestige.h:76` |
| `audioMasterOfflineRead` | same (1693) | `26` — `vestige.h:77` |
| `audioMasterOfflineWrite` | same (1694) | `27` — `vestige.h:78` |
| `audioMasterOfflineGetCurrentPass` | same (1695) | `28` — `vestige.h:79` |
| `audioMasterOfflineGetCurrentMetaPass` | same (1696) | `29` — `vestige.h:80` |
| `audioMasterGetOutputSpeakerArrangement` | same list; surround (1697) | alias `audioMasterGetSpeakerArrangement` (`CarlaVst2Utils.hpp:31`) = `31` — `vestige.h:83` (Carla comments it "deprecated in 2.4?") |
| `audioMasterVendorSpecific` | same list (1698) | `35` — `vestige.h:87` |
| `audioMasterSetIcon` | same list (1699) | `36` — `vestige.h:88` |
| `audioMasterGetLanguage` | same list (1700) | `38` — `vestige.h:90` |
| `audioMasterOpenWindow` | same list (1701) | `39` — `vestige.h:91` |
| `audioMasterCloseWindow` | same list (1702) | `40` — `vestige.h:92` |
| `kVstSmpte239fps`, `kVstSmpte24fps`, `kVstSmpte249fps`, `kVstSmpte25fps`, `kVstSmpte2997dfps`, `kVstSmpte2997fps`, `kVstSmpte30dfps`, `kVstSmpte30fps`, `kVstSmpte599fps`, `kVstSmpte60fps` | SMPTE frame rates in `VstTimeInfo`, only when the playhead reports a frame rate (2422-2426) | **not defined** (Carla has only `kVstSmpteValid`, `vestige.h:165`) |

Every PERIPHERAL name except the ten SMPTE rates has a cited Carla value. The SMPTE rates would qualify for
the allowed compile-only stub, but that question is moot while the two CRITICAL names are open.

## 5. Why the two pin flags matter

FST 0.177.0 itself documents the field they live in as unknown (`fst.h:580`:
`FST_UNKNOWN(int) flags; /* ? kVstPinIsActive | kVstPinUseSpeaker | kVstPinIsStereo */`). With both flags equal
to `0`, every `pinProps.flags & flag` test in JUCE is false:

- `kVstPinUseSpeaker` is never seen, so JUCE never builds a bus from the pin's speaker arrangement.
- `kVstPinIsStereo` is never seen, so each pin a plugin reports is treated as **mono** (2253). A stereo effect that
  answers `effGetInput/OutputProperties` without speaker-arrangement support is advertised as separate mono buses
  instead of one stereo bus, and `pluginHasDefaultChannelLayouts` steps one channel at a time (2305).

That is the normal stereo-effect path, so the rules put it in CRITICAL, and no permitted source supplies the
values.

## 6. Options for the owner (not decided here)

1. **Allow one more cited GPL-compatible source for exactly these two flags.** Other reverse-engineered VST2
   headers exist in GPL projects. None was consulted, because the rules allow only FST and Carla. Widening the
   rule is the owner's call. The rest of the plan stays as-is: every other CRITICAL value is already sourced
   from Carla with no conflicts.
2. **Wait for FST.** Report the two flags upstream (git.iem.at/zmoelnig/FST issues), since FST already lists them
   as unknown.
3. **Stop P3.** VST3-only hosting stays as it is.

What was NOT done: no files vendored into the worktree, no CMake or define change, no engine code change, no
test fixtures. The old FST 0.115.0 copy in the main folder's untracked `third_party/` was not touched.
