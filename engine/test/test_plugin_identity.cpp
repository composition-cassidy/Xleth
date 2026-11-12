// test_plugin_identity — cross-format plugin family key (P4, docs/PLUGIN_HOSTING_LOG.md).
//
// The SAME vectors are in ui/src/plugins/familyKey.test.js: the engine writes the
// family key into project files and the renderer computes it for the library, so
// the two implementations must agree byte-for-byte. Change both or neither.
//
// Pure std + Win32; no JUCE. Runs in Release, so checks never use assert().

#include "audio/PluginIdentity.h"

#include <cstdio>
#include <string>

using xleth::plugin_identity::familyKey;

static int g_failures = 0;
static int g_checks   = 0;

static void expectKey(const char* vendor, const char* name, const char* expected)
{
    ++g_checks;
    const auto got = familyKey(vendor, name);
    if (got != expected)
    {
        ++g_failures;
        std::fprintf(stderr, "FAIL familyKey(\"%s\", \"%s\") = \"%s\", expected \"%s\"\n",
                     vendor, name, got.c_str(), expected);
    }
}

static void expectSame(const char* v1, const char* n1, const char* v2, const char* n2, bool same)
{
    ++g_checks;
    const auto a = familyKey(v1, n1);
    const auto b = familyKey(v2, n2);
    if ((a == b) != same)
    {
        ++g_failures;
        std::fprintf(stderr, "FAIL \"%s\" vs \"%s\": expected %s\n", a.c_str(), b.c_str(),
                     same ? "same family" : "different families");
    }
}

int main()
{
    // ── Spec pairs: same family ──────────────────────────────────────────────
    expectSame("Valhalla DSP, LLC", "ValhallaDelay", "Valhalla DSP", "ValhallaDelay", true);
    expectSame("Kilohearts", "Carve EQ", "Kilohearts", "Carve EQ", true);   // VST3 vs VST
    expectSame("FabFilter", "Pro-Q 4", "FabFilter", "Pro-Q 4", true);       // across formats
    // ── Spec pairs: different families ───────────────────────────────────────
    expectSame("iZotope", "Ozone 11 Imager", "iZotope", "Ozone 11 Clarity", false);
    expectSame("Eventide", "H910 Harmonizer", "Eventide", "H910 Dual Harmonizer", false);
    expectSame("FabFilter", "Pro-C 2", "FabFilter", "Pro-C 3", false);

    // ── Exact keys (shared with familyKey.test.js) ───────────────────────────
    expectKey("Valhalla DSP, LLC", "ValhallaDelay", "valhalladsp::valhalladelay");
    expectKey("Kilohearts", "Carve EQ", "kilohearts::carveeq");
    expectKey("Kilohearts", "Carve EQ (x64)", "kilohearts::carveeq");
    expectKey("FabFilter", "Pro-Q 4", "fabfilter::proq4");
    expectKey("FabFilter", "Pro-Q 4 VST3", "fabfilter::proq4");
    expectKey("iZotope, Inc.", "Ozone 11 Imager", "izotope::ozone11imager");
    expectKey("Foo S.A.", "Bar_x64", "foo::bar");
    expectKey("Some Co., Ltd.", "Thing VST 64-bit", "some::thing");
    expectKey("Clap Audio", "Clap", "clapaudio::clap");            // never strips the last word
    expectKey("Inc", "VST", "inc::vst");
    expectKey("\xC3\x9Cn\xC3\xAF" "c\xC3\xB6" "d\xC3\xA9 \xC3\x84udio GmbH",   // Ünïcödé Äudio GmbH
              "Cr\xC3\xA8me Br\xC3\xBBl\xC3\xA9" "e 64-bit",                   // Crème Brûlée 64-bit
              "unicodeaudio::cremebrulee");
    expectKey("\xEF\xBC\xA6" "ab", "Pro\xE2\x80\x91Q\xC2\xB2",                // Ｆab, Pro‑Q²
              "fab::proq2");
    expectKey("", "", "::");
    expectKey("Echelon", "UniFlange", "echelon::uniflange");

    if (g_failures == 0)
    {
        std::printf("ALL TESTS PASSED (%d checks)\n", g_checks);
        return 0;
    }
    std::printf("%d of %d checks FAILED\n", g_failures, g_checks);
    return 1;
}
