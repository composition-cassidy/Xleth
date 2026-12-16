// test_uniflange.cpp — UniFlangeEffect (Flangus+ engine) tests
// Build: see engine/CMakeLists.txt target "test_uniflange"
// Run:   ctest --test-dir build -C Release -R test_uniflange
// Pass:  prints "ALL TESTS PASSED" and exits 0
// Fail:  prints "FAIL [<line>] <message>" and exits 1
//
// The engine is the Flangus+ model (audio/FlangusDsp.h). These tests pin the
// percent-to-slider mapping and the measured geometry with impulses (tap
// positions, wet level, cross, dry law), then check interpolation modes,
// dry/wet silence and passthrough, the scope buckets, and a bounds fuzz.

#include "audio/UniFlangeEffect.h"
#include "audio/viz/DynamicsVizFrame.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <random>
#include <string>
#include <vector>

// ─── Test harness ─────────────────────────────────────────────────────────────

static int g_passed = 0;
static int g_failed = 0;

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (cond) {                                                            \
            ++g_passed;                                                        \
        } else {                                                               \
            std::cerr << "  FAIL [" << __LINE__ << "] " << (msg) << "\n";      \
            ++g_failed;                                                        \
        }                                                                       \
    } while (0)

#define CHECK_NEAR(a, b, tol, msg) \
    CHECK(std::abs(static_cast<double>(a) - static_cast<double>(b)) < (tol), msg)

// ─── Buffer utilities ──────────────────────────────────────────────────────────

// Fills buf with a sine at freqHz, continuing phase across calls.
static void fillSine(juce::AudioBuffer<float>& buf, double freqHz, double amplitude,
                     double sampleRate, double& phase)
{
    const int ns = buf.getNumSamples();
    for (int s = 0; s < ns; ++s)
    {
        const float v = static_cast<float>(amplitude * std::sin(
            2.0 * juce::MathConstants<double>::pi * phase));
        buf.setSample(0, s, v);
        if (buf.getNumChannels() > 1)
            buf.setSample(1, s, v);
        phase += freqHz / sampleRate;
        if (phase >= 1.0) phase -= 1.0;
    }
}

static bool allFinite(const juce::AudioBuffer<float>& buf)
{
    for (int ch = 0; ch < buf.getNumChannels(); ++ch)
    {
        const float* p = buf.getReadPointer(ch);
        for (int s = 0; s < buf.getNumSamples(); ++s)
            if (!std::isfinite(p[s])) return false;
    }
    return true;
}

// ─── Engine anchors ──────────────────────────────────────────────────────────
// Everything below drives the effect with an impulse and reads where the
// Flangus+ engine puts the taps. depth=0 / speed=0 / spread=0 / order=1 pins the
// geometry: the left tap sits at the 8-sample minimum delay, the right one a
// half sweep later (the sweep floor is 20 samples at 44.1 kHz, so 8 + 20 = 28),
// and with delay=100 % the left tap moves to 100 ms = 4410 samples. The wet
// level for one voice and no cross is the measured 0.96936.

constexpr double kRate = 44100.0;

// Runs a stereo impulse through a freshly prepared effect and returns the result.
static juce::AudioBuffer<float> runImpulse(UniFlangeEffect& fx, int numSamples)
{
    fx.prepareToPlay(kRate, 512);
    juce::MidiBuffer midi;
    juce::AudioBuffer<float> out(2, numSamples);
    out.clear();
    for (int start = 0; start < numSamples; start += 512)
    {
        const int n = std::min(512, numSamples - start);
        juce::AudioBuffer<float> block(2, n);
        block.clear();
        if (start == 0)
        {
            block.setSample(0, 0, 1.0f);
            block.setSample(1, 0, 1.0f);
        }
        fx.processBlock(block, midi);
        for (int ch = 0; ch < 2; ++ch)
            out.copyFrom(ch, start, block, ch, 0, n);
    }
    return out;
}

static void setPinned(UniFlangeEffect& fx)
{
    fx.setParameterValue("order",  1.0f);
    fx.setParameterValue("depth",  0.0f);
    fx.setParameterValue("speed",  0.0f);
    fx.setParameterValue("delay",  0.0f);
    fx.setParameterValue("spread", 0.0f);
    fx.setParameterValue("cross",  0.0f);
    fx.setParameterValue("dry",    0.0f);
    fx.setParameterValue("wet",    100.0f);
    fx.setParameterValue("mode",   0.0f);
}

static int peakIndex(const juce::AudioBuffer<float>& b, int ch)
{
    int best = 0;
    for (int s = 1; s < b.getNumSamples(); ++s)
        if (std::abs(b.getSample(ch, s)) > std::abs(b.getSample(ch, best)))
            best = s;
    return best;
}

static void testTapPositionAndWetLevel()
{
    std::cout << "  [tap position and wet level]\n";
    UniFlangeEffect fx;
    setPinned(fx);
    const auto out = runImpulse(fx, 512);

    CHECK(peakIndex(out, 0) == 8,  "left tap should sit at the 8-sample minimum delay");
    CHECK(peakIndex(out, 1) == 28, "right tap should sit half a sweep (20 samples) later");
    CHECK_NEAR(out.getSample(0, 8),  0.96936, 1.0e-4, "one-voice wet level should be the measured 0.96936");
    CHECK_NEAR(out.getSample(1, 28), 0.96936, 1.0e-4, "right tap should have the same level");
    CHECK_NEAR(out.getSample(0, 9),  0.0, 1.0e-3, "interpolation should not smear the tap");
}

static void testDelayRange()
{
    std::cout << "  [delay 100 % = 100 ms]\n";
    UniFlangeEffect fx;
    setPinned(fx);
    fx.setParameterValue("delay", 100.0f);
    const auto out = runImpulse(fx, 4800);

    CHECK(peakIndex(out, 0) == 4410, "delay=100 % should put the left tap at 100 ms (4410 samples)");
    // The sweep has drifted a few hundredths of a sample by then, so the tap straddles two samples.
    CHECK_NEAR(out.getSample(0, 4410) + out.getSample(0, 4411), 0.96936, 1.0e-3, "tap level should not depend on delay");
}

static void testCrossMatrix()
{
    std::cout << "  [cross]\n";
    UniFlangeEffect fx;
    setPinned(fx);
    fx.setParameterValue("cross", -25.0f);
    const auto out = runImpulse(fx, 512);

    // Cross -25 % with one voice: out_L also gets -0.25 x the right tap. The
    // summed tap weight is 1.25, whose measured wet level is 0.93787.
    CHECK_NEAR(out.getSample(0, 8),  0.93787,         1.0e-4, "left tap level at weight 1.25");
    CHECK_NEAR(out.getSample(0, 28), -0.25 * 0.93787, 1.0e-4, "left should carry -25 % of the right tap");
    CHECK_NEAR(out.getSample(1, 8),  -0.25 * 0.93787, 1.0e-4, "right should carry -25 % of the left tap");
    CHECK_NEAR(out.getSample(1, 28), 0.93787,         1.0e-4, "right tap level at weight 1.25");
}

static void testDryLaw()
{
    std::cout << "  [dry/wet level law]\n";
    UniFlangeEffect fx;
    setPinned(fx);
    fx.setParameterValue("dry", 50.0f);
    fx.setParameterValue("wet", 0.0f);
    auto out = runImpulse(fx, 64);
    CHECK_NEAR(out.getSample(0, 0), (std::pow(11.0, 0.5) - 1.0) / 10.0, 1.0e-5, "dry 50 % should be (11^0.5 - 1) / 10");

    UniFlangeEffect inv;
    setPinned(inv);
    inv.setParameterValue("dry", -100.0f);
    inv.setParameterValue("wet", 0.0f);
    out = runImpulse(inv, 64);
    CHECK_NEAR(out.getSample(0, 0), -1.0, 1.0e-6, "dry -100 % should invert at unity");
}

// ─── Interpolation mode ──────────────────────────────────────────────────────
// A moving fractional tap reads between samples, so linear and cubic must
// differ, and both must stay finite.
static void testInterpModes()
{
    std::cout << "  [interpolation modes]\n";
    juce::AudioBuffer<float> results[2];
    for (int mode = 0; mode < 2; ++mode)
    {
        UniFlangeEffect fx;
        fx.setParameterValue("order",  4.0f);
        fx.setParameterValue("depth",  60.0f);
        fx.setParameterValue("speed",  80.0f);
        fx.setParameterValue("delay",  30.0f);
        fx.setParameterValue("spread", 100.0f);
        fx.setParameterValue("mode",   static_cast<float>(mode));
        fx.prepareToPlay(kRate, 512);

        juce::MidiBuffer midi;
        double phase = 0.0;
        results[mode].setSize(2, 512 * 8);
        for (int block = 0; block < 8; ++block)
        {
            juce::AudioBuffer<float> buf(2, 512);
            fillSine(buf, 3000.0, 0.5, kRate, phase);
            fx.processBlock(buf, midi);
            CHECK(allFinite(buf), "interpolated output should be finite");
            for (int ch = 0; ch < 2; ++ch)
                results[mode].copyFrom(ch, block * 512, buf, ch, 0, 512);
        }
    }

    double maxDiff = 0.0;
    for (int s = 0; s < results[0].getNumSamples(); ++s)
        maxDiff = std::max(maxDiff, static_cast<double>(std::abs(results[0].getSample(0, s) - results[1].getSample(0, s))));
    CHECK(maxDiff > 1.0e-4, "cubic and linear tap reads should differ on a high-frequency sweep");
}

// ─── Bounds fuzz ─────────────────────────────────────────────────────────────
// Random parameter jumps at every block, across sample rates, odd block sizes
// and a mono buffer: nothing may go non-finite or blow up.
static void testBoundsFuzz()
{
    std::cout << "  [bounds fuzz]\n";
    std::mt19937 rng(12345);
    std::uniform_real_distribution<float> pct(0.0f, 1.0f);

    for (double sr : {44100.0, 48000.0, 96000.0, 192000.0})
    {
        for (int channels : {2, 1})
        {
            UniFlangeEffect fx;
            fx.prepareToPlay(sr, 1024);
            juce::MidiBuffer midi;
            double phase = 0.0;
            bool finite = true;
            float peak = 0.0f;
            for (int block = 0; block < 120; ++block)
            {
                fx.setParameterValue("order",  1.0f + std::floor(pct(rng) * 7.99f));
                fx.setParameterValue("depth",  pct(rng) * 100.0f);
                fx.setParameterValue("speed",  pct(rng) * 100.0f);
                fx.setParameterValue("delay",  pct(rng) * 100.0f);
                fx.setParameterValue("spread", pct(rng) * 100.0f);
                fx.setParameterValue("cross",  pct(rng) * 200.0f - 100.0f);
                fx.setParameterValue("dry",    pct(rng) * 200.0f - 100.0f);
                fx.setParameterValue("wet",    pct(rng) * 200.0f - 100.0f);
                fx.setParameterValue("mode",   pct(rng) < 0.5f ? 0.0f : 1.0f);

                const int n = 1 + static_cast<int>(pct(rng) * 1023.0f);
                juce::AudioBuffer<float> buf(channels, n);
                fillSine(buf, 100.0 + pct(rng) * 8000.0, 0.9, sr, phase);
                fx.processBlock(buf, midi);
                finite = finite && allFinite(buf);
                peak = std::max(peak, buf.getMagnitude(0, n));
            }
            CHECK(finite, "fuzzed parameters must never produce NaN/Inf at sr=" + std::to_string(sr));
            CHECK(peak < 20.0f, "fuzzed output peak must stay bounded, got " + std::to_string(peak));
        }
    }
}

// ─── 6. Dry/Wet zero -> silence (regression probe) ───────────────────────────
// Reported bug: dry=0/wet=0 still passes the dry signal at full level. Drive a
// nonzero, non-impulse signal (a sine, so every sample in the measured window
// is nonzero) through the effect at dry=0/wet=0 and require digital silence;
// then at dry=100/wet=0 require bit-transparent passthrough.
static void testDryWetZeroSilence()
{
    std::cout << "  [dry/wet zero -> silence]\n";
    constexpr double kSR = 44100.0;
    constexpr int    kBS = 512;

    {
        UniFlangeEffect fx;
        fx.setParameterValue("order",  4.0f);
        fx.setParameterValue("depth",  50.0f);
        fx.setParameterValue("speed",  50.0f);
        fx.setParameterValue("delay",  0.0f);
        fx.setParameterValue("spread", 100.0f);
        fx.setParameterValue("cross",  0.0f);
        fx.setParameterValue("dry",    0.0f);
        fx.setParameterValue("wet",    0.0f);
        fx.setParameterValue("mode",   0.0f);
        fx.prepareToPlay(kSR, kBS);

        juce::MidiBuffer midi;
        double phase = 0.0;
        float maxAbs = 0.0f;
        // Several blocks so the presence envelope and smoothers are well past
        // their initial ramp -- a leaking dry signal must show up here.
        for (int block = 0; block < 20; ++block)
        {
            juce::AudioBuffer<float> buf(2, kBS);
            fillSine(buf, 500.0, 0.5, kSR, phase);
            fx.processBlock(buf, midi);
            for (int ch = 0; ch < 2; ++ch)
            {
                const float* p = buf.getReadPointer(ch);
                for (int s = 0; s < kBS; ++s)
                    maxAbs = std::max(maxAbs, std::abs(p[s]));
            }
        }
        CHECK(maxAbs < 1.0e-6f, "dry=0/wet=0 must produce digital silence, got peak " + std::to_string(maxAbs));
    }

    {
        UniFlangeEffect fx;
        fx.setParameterValue("order",  4.0f);
        fx.setParameterValue("depth",  50.0f);
        fx.setParameterValue("speed",  50.0f);
        fx.setParameterValue("delay",  0.0f);
        fx.setParameterValue("spread", 100.0f);
        fx.setParameterValue("cross",  0.0f);
        fx.setParameterValue("dry",    100.0f);
        fx.setParameterValue("wet",    0.0f);
        fx.setParameterValue("mode",   0.0f);
        fx.prepareToPlay(kSR, kBS);

        juce::MidiBuffer midi;
        double phase = 0.0;
        double maxDiff = 0.0;
        for (int block = 0; block < 20; ++block)
        {
            juce::AudioBuffer<float> input(2, kBS);
            fillSine(input, 500.0, 0.5, kSR, phase);
            juce::AudioBuffer<float> buf;
            buf.makeCopyOf(input);
            fx.processBlock(buf, midi);
            for (int ch = 0; ch < 2; ++ch)
            {
                const float* in  = input.getReadPointer(ch);
                const float* out = buf.getReadPointer(ch);
                for (int s = 0; s < kBS; ++s)
                    maxDiff = std::max(maxDiff, static_cast<double>(std::abs(out[s] - in[s])));
            }
        }
        CHECK(maxDiff < 1.0e-5, "dry=100/wet=0 must be bit-transparent passthrough, max diff " + std::to_string(maxDiff));
    }
}

// ─── Bonus: parameter layout sanity ──────────────────────────────────────────
// Not one of the five spec'd tests, but a cheap regression guard matching the
// convention in test_reverb.cpp's testReverbLayout().
static void testParameterLayout()
{
    std::cout << "  [parameter layout]\n";
    UniFlangeEffect fx;

    CHECK(fx.setParameterValue("order",  4.0f),   "order param should exist");
    CHECK(fx.setParameterValue("depth",  50.0f),  "depth param should exist");
    CHECK(fx.setParameterValue("speed",  50.0f),  "speed param should exist");
    CHECK(fx.setParameterValue("delay",  0.0f),   "delay param should exist");
    CHECK(fx.setParameterValue("spread", 100.0f), "spread param should exist");
    CHECK(fx.setParameterValue("cross",  -25.0f), "cross param should exist");
    CHECK(fx.setParameterValue("dry",    0.0f),   "dry param should exist");
    CHECK(fx.setParameterValue("wet",    100.0f), "wet param should exist");
    CHECK(fx.setParameterValue("mode",   1.0f),   "mode param should exist");
}

// ─── 8. Dry/wet visualization buckets ────────────────────────────────────────
// The dry/wet waveform previews in the UniFlange mixer panel are backed by
// the same per-effect DynamicsVizCollector pipeline used by Compressor /
// Limiter / Transient / Overdone / Resonance Suppressor (see
// engine/src/audio/viz/DynamicsVizFrame.h + DynamicsVizCollector.h). Unlike
// those, UniFlangeBucket carries SIGNED LINEAR min/max (not dB, not abs
// peak) for two taps: dry = pre-effect mono input, wet = post cross-mix
// ensemble (pre dry/wet gain blend). Verify: disabled emits nothing; enabled
// + non-silent input emits finite, correctly-ordered (min <= max) buckets
// with real (non-zero) excursion on both taps; disabling again stops new
// emissions.
static void testDryWetVisualization()
{
    std::cout << "  [dry/wet visualization buckets]\n";
    constexpr double kSR = 44100.0;
    constexpr int    kBS = 512;

    UniFlangeEffect fx;
    fx.setParameterValue("order",  4.0f);
    fx.setParameterValue("depth",  50.0f);
    fx.setParameterValue("speed",  50.0f);
    fx.setParameterValue("delay",  50.0f);
    fx.setParameterValue("spread", 100.0f);
    fx.setParameterValue("cross",  25.0f);
    fx.setParameterValue("dry",    50.0f);
    fx.setParameterValue("wet",    100.0f);
    fx.setParameterValue("mode",   0.0f);
    fx.prepareToPlay(kSR, kBS);

    CHECK(fx.getVisualizationType() == xleth::viz::kVizTypeUniFlange,
          "UniFlange viz type should be uniflange");
    CHECK(fx.getVisualizationSchemaVersion() == xleth::viz::kDynamicsVizSchemaVersion,
          "UniFlange viz schema should match DynamicsVizFrame");

    std::vector<std::uint8_t> drainBuffer(sizeof(xleth::viz::UniFlangeBucket) * 256);
    CHECK(fx.drainVizFrames(drainBuffer.data(), drainBuffer.size()) == 0,
          "UniFlange disabled visualization should drain no frames");

    juce::MidiBuffer midi;
    double phase = 0.0;

    fx.setVisualizationEnabled(true);

    int remaining = static_cast<int>(kSR); // 1 second, plenty of buckets
    while (remaining > 0)
    {
        const int n = std::min(kBS, remaining);
        juce::AudioBuffer<float> block(2, n);
        fillSine(block, 440.0, 0.3, kSR, phase);
        fx.processBlock(block, midi);
        CHECK(allFinite(block), "UniFlange visualization-enabled processing should keep audio finite");
        remaining -= n;
    }

    const std::size_t bytes = fx.drainVizFrames(drainBuffer.data(), drainBuffer.size());
    CHECK(bytes >= sizeof(xleth::viz::UniFlangeBucket),
          "UniFlange enabled visualization should emit at least one bucket");
    CHECK(bytes % sizeof(xleth::viz::UniFlangeBucket) == 0,
          "UniFlange viz drain should return complete buckets");

    const std::size_t count = bytes / sizeof(xleth::viz::UniFlangeBucket);
    bool allFiniteBuckets = true;
    bool allOrdered       = true;
    float maxDrySpan = 0.0f;
    float maxWetSpan = 0.0f;
    for (std::size_t i = 0; i < count; ++i)
    {
        xleth::viz::UniFlangeBucket b{};
        std::memcpy(&b, drainBuffer.data() + i * sizeof(b), sizeof(b));
        allFiniteBuckets = allFiniteBuckets
                        && std::isfinite(b.dryMin) && std::isfinite(b.dryMax)
                        && std::isfinite(b.wetMin) && std::isfinite(b.wetMax);
        allOrdered = allOrdered && b.dryMin <= b.dryMax && b.wetMin <= b.wetMax;
        maxDrySpan = std::max(maxDrySpan, b.dryMax - b.dryMin);
        maxWetSpan = std::max(maxWetSpan, b.wetMax - b.wetMin);
    }

    std::cout << "    viz bucket count / max dry span / max wet span: "
              << count << " / " << maxDrySpan << " / " << maxWetSpan << "\n";

    CHECK(allFiniteBuckets, "UniFlange viz buckets should be finite");
    CHECK(allOrdered, "UniFlange viz buckets should have min <= max for both taps");
    CHECK(maxDrySpan > 1.0e-4f, "UniFlange dry tap should show non-silent input activity");
    CHECK(maxWetSpan > 1.0e-4f, "UniFlange wet tap should show non-silent ensemble activity");

    while (fx.drainVizFrames(drainBuffer.data(), drainBuffer.size()) > 0) {}
    fx.setVisualizationEnabled(false);

    juce::AudioBuffer<float> tail(2, kBS);
    fillSine(tail, 440.0, 0.3, kSR, phase);
    fx.processBlock(tail, midi);
    CHECK(allFinite(tail), "UniFlange visualization-disabled processing should keep audio finite");
    CHECK(fx.drainVizFrames(drainBuffer.data(), drainBuffer.size()) == 0,
          "UniFlange disabled visualization should emit no new frames after drain");
}

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    std::cout << "=== test_uniflange ===\n";

    testParameterLayout();
    testTapPositionAndWetLevel();
    testDelayRange();
    testCrossMatrix();
    testDryLaw();
    testInterpModes();
    testBoundsFuzz();
    testDryWetZeroSilence();
    testDryWetVisualization();

    std::cout << "\nResults: " << g_passed << " passed, " << g_failed << " failed\n";
    if (g_failed > 0)
    {
        std::cerr << "FAILED\n";
        return 1;
    }
    std::cout << "ALL TESTS PASSED\n";
    return 0;
}
