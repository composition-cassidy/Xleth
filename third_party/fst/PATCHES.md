# Local changes to the vendored FST files

**None.** All five files are byte-identical to `FST-v0.177.0/` in the Debian orig tarball (hashes in `VERSION`).

FST 0.177.0 needs no MSVC patch, unlike the 0.115.0 attempt:
- its `#warning` lines became `FST_WARNING(x)`, which maps to `__pragma(message(...))` under MSVC;
- it sets `FST_DONT_DEPRECATE_UNKNOWN` itself for MSVC;
- it maps `_fstEffect` to `AEffect` when `FST2VST` is defined (which its own `aeffect.h`/`aeffectx.h` do), so JUCE's
  `namespace Vst2 { struct AEffect; ... }` forward declaration matches.

Placeholder values are NOT patched here. They are replaced from cited sources in
`third_party/fst-compat/xleth_vst2_sourced_values.h`, without editing FST.
