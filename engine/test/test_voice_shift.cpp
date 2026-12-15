// test_voice_shift.cpp — XLETH Mono / Speech / Mono+ / Speech+ (StretchMethod 6..9).
// Build: engine/CMakeLists.txt target "test_voice_shift"
// Pass:  prints "ALL TESTS PASSED" and exits 0
//
//   [1] DSP: pitch, length, stretch, identity, stereo lock, determinism, tiny and silent input
//   [2] Sampler: SlotBakeCache renders algorithm 6..9
//   [3] Project setting: Timeline accepts 6..9 as the global method, rejects 10
//   [4] Pitch Shifter device: clip_method choices 5..8 map to StretchMethod 6..9, old indices unchanged
//   [5] Timeline clip: a clip set to each engine renders through MixEngine at the right pitch

#include "clip_fx_test_scenarios.h"
#include "audio/ClipRenderCache.h"
#include "audio/SlotBakeCache.h"
#include "audio/XlethPitchShifterEffect.h"
#include "dsp/VoiceShift.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <cmath>
#include <cstdio>
#include <iostream>
#include <vector>

static int g_passed = 0;
static int g_failed = 0;

#define CHECK(cond, msg)                                                                  \
    do {                                                                                  \
        if (cond) { ++g_passed; }                                                         \
        else { std::cerr << "  FAIL [" << __LINE__ << "] " << msg << "\n"; ++g_failed; } \
    } while (0)

using xleth::dsp::VoiceShiftEngine;
using xleth::dsp::VoiceShiftParams;
using xleth::dsp::processVoiceShift;
using xleth::audio::BakeKey;
using xleth::audio::SlotBakeCache;

static const char* kNames[] = { "XLETH Mono", "XLETH Speech", "XLETH Mono+", "XLETH Speech+" };
static constexpr double kSR = 48000.0;
static constexpr double kF0 = 147.0;

// Pulse-rich voice: 40 harmonics shaped by three formants. Gives the engines real pitch periods.
static juce::AudioBuffer<float> makeVoice(int channels, double sr, double seconds, double f0)
{
    const int n = static_cast<int>(std::lround(sr * seconds));
    juce::AudioBuffer<float> b(channels, n);
    std::vector<double> x(static_cast<size_t>(n), 0.0);
    const double twoPi = 2.0 * juce::MathConstants<double>::pi;
    for (int h = 1; h <= 40 && h * f0 < 0.45 * sr; ++h) {
        const double f = h * f0;
        auto res = [f](double c, double bw, double g) { return g / std::sqrt(1.0 + ((f - c) / bw) * ((f - c) / bw)); };
        const double a = (res(600, 80, 1.0) + res(1500, 120, 0.5) + res(2800, 200, 0.3)) / std::pow(h, 0.3);
        for (int i = 0; i < n; ++i) x[static_cast<size_t>(i)] += a * std::cos(twoPi * f * i / sr + h * 0.1);
    }
    double peak = 1e-9;
    for (double v : x) peak = std::max(peak, std::abs(v));
    for (int c = 0; c < channels; ++c)
        for (int i = 0; i < n; ++i)
            b.setSample(c, i, static_cast<float>(0.4 * x[static_cast<size_t>(i)] / peak * (c == 0 ? 1.0 : -0.5)));
    return b;
}

// Fundamental by normalised autocorrelation over [a, a+len) of channel 0: first peak within 90 % of the best.
static double fundamental(const juce::AudioBuffer<float>& b, int a, int len, double sr)
{
    const float* x = b.getReadPointer(0);
    len = std::min(len, b.getNumSamples() - a);
    const int lo = static_cast<int>(sr / 1000), hi = static_cast<int>(sr / 50);
    if (len <= 2 * hi) return 0.0;
    std::vector<double> r(static_cast<size_t>(hi + 2), 0.0);
    double best = 0.0;
    for (int lag = lo; lag <= hi + 1; ++lag) {
        double c = 0, e1 = 0, e2 = 0;
        for (int i = a; i + lag < a + len; ++i) { c += x[i] * x[i + lag]; e1 += x[i] * x[i]; e2 += x[i + lag] * x[i + lag]; }
        r[static_cast<size_t>(lag)] = c / std::sqrt(e1 * e2 + 1e-12);
        if (lag <= hi) best = std::max(best, r[static_cast<size_t>(lag)]);
    }
    for (int lag = lo + 1; lag <= hi; ++lag) {
        const double p = r[lag - 1], q = r[lag], s = r[lag + 1];
        if (q >= 0.9 * best && q >= p && q >= s) {
            const double d = (p - 2 * q + s) < 0 ? 0.5 * (p - s) / (p - 2 * q + s) : 0.0;
            return sr / (lag + d);
        }
    }
    return 0.0;
}

static double centsOff(double got, double want) { return got > 0 ? 1200.0 * std::log2(got / want) : 9999.0; }

static bool allFinite(const juce::AudioBuffer<float>& b)
{
    for (int c = 0; c < b.getNumChannels(); ++c)
        for (int i = 0; i < b.getNumSamples(); ++i)
            if (!std::isfinite(b.getSample(c, i))) return false;
    return true;
}

static double rms(const juce::AudioBuffer<float>& b, int a, int len)
{
    double s = 0; const float* x = b.getReadPointer(0); len = std::min(len, b.getNumSamples() - a);
    for (int i = a; i < a + len; ++i) s += x[i] * x[i];
    return std::sqrt(s / std::max(len, 1));
}

static juce::AudioBuffer<float> run(const juce::AudioBuffer<float>& in, int engine, double semis, double stretch = 1.0,
                                    bool formants = false, double sr = kSR)
{
    VoiceShiftParams p;
    p.sampleRate = sr; p.pitchShiftSemitones = semis; p.stretchRatio = stretch; p.formantPreserve = formants;
    p.engine = static_cast<VoiceShiftEngine>(engine);
    return processVoiceShift(in, p);
}

// ─── [1] DSP ────────────────────────────────────────────────────────────────
static void testDsp()
{
    std::cout << "\n[1] DSP\n";
    const auto mono = makeVoice(1, kSR, 1.2, kF0);
    const int n = mono.getNumSamples(), mid = n / 4, win = n / 2;
    const double srcRms = rms(mono, mid, win);

    for (int e = 0; e < 4; ++e) {
        double worst = 0;
        for (double st : { -12.0, -7.0, 7.0, 12.0 }) {
            const auto y = run(mono, e, st);
            const double want = kF0 * std::pow(2.0, st / 12.0), c = centsOff(fundamental(y, mid, win, kSR), want);
            worst = std::max(worst, std::abs(c));
            CHECK(y.getNumSamples() == n, kNames[e] << " " << st << " st: length " << y.getNumSamples() << " != " << n);
            CHECK(allFinite(y), kNames[e] << " " << st << " st: non-finite output");
            CHECK(std::abs(c) < 20.0, kNames[e] << " " << st << " st: pitch off by " << c << " cents");
            const double db = 20 * std::log10(rms(y, mid, win) / srcRms + 1e-12);
            CHECK(db > -12 && db < 6, kNames[e] << " " << st << " st: level changed by " << db << " dB");
        }
        std::printf("    %-14s worst pitch error over -12/-7/+7/+12: %.1f cents\n", kNames[e], worst);

        // Stretch keeps pitch, level and length, shortening as well as lengthening.
        for (double sx : { 0.5, 1.5, 3.0 }) {
            const auto s = run(mono, e, 0.0, sx);
            const int want = static_cast<int>(std::llround(n * sx));
            CHECK(s.getNumSamples() == want && allFinite(s), kNames[e] << " stretch " << sx << ": length " << s.getNumSamples() << " != " << want);
            const double cs = centsOff(fundamental(s, want / 4, want / 2, kSR), kF0);
            CHECK(std::abs(cs) < 20.0, kNames[e] << " stretch " << sx << ": pitch moved " << cs << " cents");
            const double db = 20 * std::log10(rms(s, want / 4, want / 2) / srcRms + 1e-12);
            CHECK(db > -6 && db < 6, kNames[e] << " stretch " << sx << ": level changed by " << db << " dB");
        }

        // No shift, no stretch: untouched.
        const auto id = run(mono, e, 0.0);
        bool same = id.getNumSamples() == n;
        for (int i = 0; same && i < n; ++i) same = id.getSample(0, i) == mono.getSample(0, i);
        CHECK(same, kNames[e] << ": zero shift is not a pass-through");

        // Determinism (the caches key on parameters, so a re-render must match).
        const auto a = run(mono, e, 5.0, 1.0, true), b = run(mono, e, 5.0, 1.0, true);
        bool det = a.getNumSamples() == b.getNumSamples();
        for (int i = 0; det && i < a.getNumSamples(); ++i) det = a.getSample(0, i) == b.getSample(0, i);
        CHECK(det, kNames[e] << ": two renders differ");

        // Stereo: channel 1 is -0.5 x channel 0 in, so it must stay exactly that out.
        const auto st = run(makeVoice(2, kSR, 1.2, kF0), e, 4.0);
        double err = 0;
        for (int i = 0; i < st.getNumSamples(); ++i) err = std::max(err, (double) std::abs(st.getSample(1, i) + 0.5f * st.getSample(0, i)));
        CHECK(st.getNumChannels() == 2 && err < 1e-6, kNames[e] << ": stereo channels drifted apart by " << err);

        // Tiny and silent inputs, odd rates, extreme shifts.
        for (int len : { 1, 2, 10, 100, 700, 3000 })
            for (bool silent : { false, true })
                for (double sh : { -36.0, -5.0, 9.0, 36.0 }) {
                    juce::AudioBuffer<float> t(1, len);
                    for (int i = 0; i < len; ++i) t.setSample(0, i, silent ? 0.0f : mono.getSample(0, 5000 + i));
                    const auto o = run(t, e, sh, 1.0, true, len == 700 ? 22050.0 : kSR);
                    CHECK(o.getNumSamples() == len && allFinite(o), kNames[e] << " len " << len << " shift " << sh << ": bad output");
                }
    }

    // Speech+ formant hold: brightness should stay nearer the source than plain Speech+.
    auto centroid = [](const juce::AudioBuffer<float>& b) {
        juce::dsp::FFT fft(15); std::vector<float> d(1 << 16, 0.0f);
        for (int i = 0; i < (1 << 15) && i < b.getNumSamples(); ++i)
            d[static_cast<size_t>(i)] = b.getSample(0, i) * (0.5f - 0.5f * std::cos(2.0f * juce::MathConstants<float>::pi * i / (1 << 15)));
        fft.performFrequencyOnlyForwardTransform(d.data());
        double num = 0, den = 0;
        for (int k = 1; k < (1 << 14); ++k) { const double f = k * kSR / (1 << 15); if (f > 5000) break; num += f * d[k] * d[k]; den += d[k] * d[k]; }
        return num / den;
    };
    const double c0 = centroid(mono);
    for (double sh : { -7.0, 7.0 }) {
        const double plain = std::abs(centroid(run(mono, 3, sh)) / c0 - 1), held = std::abs(centroid(run(mono, 3, sh, 1.0, true)) / c0 - 1);
        std::printf("    Speech+ %+.0f st brightness shift: %.0f %% without formant hold, %.0f %% with\n", sh, 100 * plain, 100 * held);
        CHECK(held < plain * 0.6, "Speech+ " << sh << " st: formant hold did not hold formants (" << held << " vs " << plain << ")");
    }
}

// ─── [2] Sampler bake ───────────────────────────────────────────────────────
static void testSamplerBake()
{
    std::cout << "\n[2] Sampler bake (SlotBakeCache)\n";
    SlotBakeCache cache;
    const auto src = makeVoice(1, kSR, 1.0, kF0);
    for (int m = 6; m <= 9; ++m) {
        BakeKey k;
        k.sourceHash = SlotBakeCache::hashPCM(src); k.algorithm = m; k.stretchMilli = 1000;
        k.shiftCents = 700; k.sampleRateHz = static_cast<int32_t>(kSR); k.numChannels = 1;
        const auto out = cache.getOrCompute(k, src);
        const double c = out ? centsOff(fundamental(*out, src.getNumSamples() / 4, src.getNumSamples() / 2, kSR), kF0 * std::pow(2.0, 7.0 / 12)) : 9999;
        std::printf("    algorithm %d (%s): %s, %.1f cents\n", m, kNames[m - 6], out ? "rendered" : "MISSING", c);
        CHECK(out && out->getNumSamples() == src.getNumSamples() && std::abs(c) < 20, "bake algorithm " << m << " wrong");
    }
}

// ─── [3] Project setting ────────────────────────────────────────────────────
static void testProjectSetting()
{
    std::cout << "\n[3] Project global stretch method\n";
    Timeline t(120.0, kSR);
    for (int m = 1; m <= 9; ++m) { t.setGlobalStretchMethod(m); CHECK(t.getGlobalStretchMethod() == m, "global method " << m << " not kept"); }
    t.setGlobalStretchMethod(10);
    CHECK(t.getGlobalStretchMethod() == static_cast<int>(StretchMethod::PSOLA), "global method 10 not rejected");
    MixEngine mix;
    for (int m = 6; m <= 9; ++m) { mix.setGlobalStretchMethod(m); CHECK(mix.getGlobalStretchMethod() == m, "MixEngine global " << m << " not kept"); }
    std::printf("    1..9 kept, 10 falls back to PSOLA\n");
}

// ─── [4] Pitch Shifter device ───────────────────────────────────────────────
static void testPitchShifterMapping()
{
    std::cout << "\n[4] Pitch Shifter Clip Method choices\n";
    XlethPitchShifterEffect fx;
    fx.prepareToPlay(kSR, 512);
    fx.setParameterValue("mode", 3.0f);
    fx.setParameterValue("clip_semitones", 7.0f);
    for (int idx = 0; idx <= 8; ++idx) {
        fx.setParameterValue("clip_method", static_cast<float>(idx));
        xleth::SourceTransform t;
        const bool on = fx.provideSourceTransform(t);
        CHECK(on && t.method == idx + 1, "clip_method " << idx << " gave method " << t.method);
    }
    std::printf("    choice 0..4 -> 1..5 (unchanged), 5..8 -> XLETH 6..9\n");
}

// ─── [5] Timeline clip through MixEngine ────────────────────────────────────
static void testTimelineClip()
{
    std::cout << "\n[5] Timeline clip render (MixEngine, same path as playback and export)\n";
    using namespace clipfx_test;
    const ReadyFn ready = [](MixEngine& e, int id) { return e.isClipCacheReady(id); };
    for (int m = 6; m <= 9; ++m) {
        Scenario s;
        s.srcChannels = 2; s.srcSeconds = 1.5; s.srcFreq = 220.0f; s.srcAm = false;
        s.clipBeats = 2.0; s.pitchSemis = 7; s.method = static_cast<StretchMethod>(m); s.warm = true;
        auto rig = buildRig(s, ready);
        const bool warmed = rig.engine->isClipCacheReady(rig.clipId);
        const auto out = renderRig(rig, s);
        const double secPerBeat = 60.0 / s.bpm;
        const int a = static_cast<int>((s.clipStartBeats + 0.3) * secPerBeat * s.exportRate);
        const int len = static_cast<int>(1.2 * secPerBeat * s.exportRate);
        const double c = centsOff(fundamental(out, a, len, s.exportRate), 220.0 * std::pow(2.0, 7.0 / 12));
        std::printf("    clip method %d (%s): cache %s, %.1f cents, rms %.3f\n", m, kNames[m - 6], warmed ? "ready" : "NOT READY", c, rms(out, a, len));
        CHECK(warmed, "clip method " << m << ": render never became ready");
        CHECK(std::abs(c) < 20 && rms(out, a, len) > 0.05, "clip method " << m << ": wrong pitch or silent");
    }
}

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    testDsp();
    testSamplerBake();
    testProjectSetting();
    testPitchShifterMapping();
    testTimelineClip();
    std::cout << "\n" << g_passed << " passed, " << g_failed << " failed\n";
    if (g_failed == 0) std::cout << "ALL TESTS PASSED\n";
    return g_failed == 0 ? 0 : 1;
}
