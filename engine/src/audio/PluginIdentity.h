#pragma once

#include <string>

// ─── PluginIdentity (P4, docs/PLUGIN_HOSTING_LOG.md) ─────────────────────────
// The cross-format "family" identity of a third-party plugin: the same product
// shipped as VST3, VST2 and (later) CLAP shares one family key.
//
//   familyKey(vendor, name) = norm(vendor) + "::" + norm(name)
//
// norm(), in order:
//   1. NFKD, drop combining marks (U+0300-036F, U+1AB0-1AFF, U+1DC0-1DFF,
//      U+20D0-20FF, U+FE20-FE2F), lower-case.
//   2. Split into words on every non-letter/non-digit character.
//   3. Drop trailing format/bitness words while more than one word remains:
//      vst3, vst2, vst, clap, x64, 64bit, and the pair "64" "bit"
//      (so "Foo (x64)", "Foo VST3", "Foo 64-bit" all reduce to "foo").
//   4. Vendor only: '.' is removed before the split (so "S.A." -> "sa",
//      "Inc." -> "inc"), then trailing corporate suffixes are dropped the same
//      way: llc, inc, ltd, gmbh, co, corp, sa, ab, oy, bv, srl, pty.
//   5. Concatenate the remaining words (every non-alphanumeric is gone).
//
// THIS MUST STAY IN LOCK-STEP WITH ui/src/plugins/familyKey.js — the renderer
// computes the same key for the library view, the engine writes it into the
// project file. Both sides are pinned by the same test vectors
// (engine/test/test_plugin_identity.cpp, ui/src/plugins/familyKey.test.js).
//
// Pure std + Win32 (NormalizeString / LCMapStringEx / GetStringTypeW), no JUCE,
// so a unit test links it without the engine. UTF-8 in, UTF-8 out.
// Known divergence from the JS side: characters outside the BMP (surrogate
// pairs) are classified as separators here, while JS \p{L}\p{N} may keep them.

namespace xleth::plugin_identity
{
    std::string normaliseName(const std::string& utf8);
    std::string normaliseVendor(const std::string& utf8);
    std::string familyKey(const std::string& vendorUtf8, const std::string& nameUtf8);
}
