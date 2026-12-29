// test_voice_shift.cpp — XLETH Mono / Speech / Hybrid / Spectral and their + versions (StretchMethod 6..13).
// Build: engine/CMakeLists.txt target "test_voice_shift"
// Pass:  prints "ALL TESTS PASSED" and exits 0
//
//   [1] DSP: pitch, length, stretch, identity, stereo lock, determinism, tiny and silent input
//   [2] Sampler: SlotBakeCache renders algorithm 6..9
//   [3] Project setting: Timeline accepts 6..9 as the global method, rejects 10
//   [4] Pitch Shifter device: clip_method choices 5..8 map to StretchMethod 6..9, old indices unchanged
//   [5] Timeline clip: a clip set to each engine renders through MixEngine at the right pitch
//   [7] Clicks: no silence when an engine runs out of input, crossfaded cuts, faded source ends
//   [6] Sampler pitch engine (realtime): pitch, length kept, formants kept, glide, long-note stretch, loop crossfade

#include "clip_fx_test_scenarios.h"
#include "audio/ClipRenderCache.h"
#include "audio/Sampler.h"
#include "audio/SlotBakeCache.h"
#include "audio/XlethPitchShifterEffect.h"
#include "dsp/VoiceShift.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>
#include <juce_dsp/juce_dsp.h>
#include <juce_events/juce_events.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <new>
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

static const char* kNames[] = { "XLETH Mono", "XLETH Speech", "XLETH Mono+", "XLETH Speech+",
                                "XLETH Hybrid", "XLETH Spectral", "XLETH Hybrid+", "XLETH Spectral+" };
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

    for (int e = 0; e < 8; ++e) {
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

    // Formant hold: brightness should stay nearer the source than without it.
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
    for (int e : { 3, 4, 6, 7 }) for (double sh : { -7.0, 7.0 }) {
        const double plain = std::abs(centroid(run(mono, e, sh)) / c0 - 1), held = std::abs(centroid(run(mono, e, sh, 1.0, true)) / c0 - 1);
        std::printf("    %s %+.0f st brightness shift: %.0f %% without formant hold, %.0f %% with\n", kNames[e], sh, 100 * plain, 100 * held);
        CHECK(held < plain * 0.6, kNames[e] << " " << sh << " st: formant hold did not hold formants (" << held << " vs " << plain << ")");
    }
}

// ─── [2] Sampler bake ───────────────────────────────────────────────────────
static void testSamplerBake()
{
    std::cout << "\n[2] Sampler bake (SlotBakeCache)\n";
    SlotBakeCache cache;
    const auto src = makeVoice(1, kSR, 1.0, kF0);
    for (int m = 6; m <= 13; ++m) {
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
    for (int m = 1; m <= 13; ++m) { t.setGlobalStretchMethod(m); CHECK(t.getGlobalStretchMethod() == m, "global method " << m << " not kept"); }
    t.setGlobalStretchMethod(14);
    CHECK(t.getGlobalStretchMethod() == static_cast<int>(StretchMethod::PSOLA), "global method 14 not rejected");
    MixEngine mix;
    for (int m = 6; m <= 13; ++m) { mix.setGlobalStretchMethod(m); CHECK(mix.getGlobalStretchMethod() == m, "MixEngine global " << m << " not kept"); }
    std::printf("    1..13 kept, 14 falls back to PSOLA\n");
}

// ─── [4] Pitch Shifter device ───────────────────────────────────────────────
static void testPitchShifterMapping()
{
    std::cout << "\n[4] Pitch Shifter Clip Method choices\n";
    XlethPitchShifterEffect fx;
    fx.prepareToPlay(kSR, 512);
    fx.setParameterValue("mode", 3.0f);
    fx.setParameterValue("clip_semitones", 7.0f);
    for (int idx = 0; idx <= 12; ++idx) {
        fx.setParameterValue("clip_method", static_cast<float>(idx));
        xleth::SourceTransform t;
        const bool on = fx.provideSourceTransform(t);
        CHECK(on && t.method == idx + 1, "clip_method " << idx << " gave method " << t.method);
    }
    std::printf("    choice 0..4 -> 1..5 (unchanged), 5..12 -> XLETH 6..13\n");
}

// ─── [5] Timeline clip through MixEngine ────────────────────────────────────
static void testTimelineClip()
{
    std::cout << "\n[5] Timeline clip render (MixEngine, same path as playback and export)\n";
    using namespace clipfx_test;
    const ReadyFn ready = [](MixEngine& e, int id) { return e.isClipCacheReady(id); };
    for (int m = 6; m <= 13; ++m) {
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

// ─── [6] Sampler pitch engine (realtime) ─────────────────────────────────────
static juce::AudioBuffer<float> playNote(Sampler& s, int note, double seconds, double noteLen = -1.0)
{
    const int n = static_cast<int>(seconds * kSR);
    juce::AudioBuffer<float> out(2, n);
    out.clear();
    s.noteOn(note, 1.0f, 0, noteLen);
    for (int pos = 0; pos < n; pos += 512) {
        const int k = std::min(512, n - pos);
        juce::AudioBuffer<float> slice(out.getArrayOfWritePointers(), 2, pos, k);
        s.processBlock(slice, k, kSR);
    }
    return out;
}

static double centroid(const juce::AudioBuffer<float>& b, int a)
{
    constexpr int order = 13, N = 1 << order;
    juce::dsp::FFT fft(order);
    std::vector<float> x(2 * N, 0.f);
    for (int i = 0; i < N && a + i < b.getNumSamples(); ++i)
        x[static_cast<size_t>(i)] = b.getSample(0, a + i) * (0.5f - 0.5f * std::cos(2.0f * juce::MathConstants<float>::pi * i / N));
    fft.performFrequencyOnlyForwardTransform(x.data());
    double num = 0, den = 0;
    for (int k = 1; k < N / 2; ++k) { num += k * kSR / N * x[static_cast<size_t>(k)]; den += x[static_cast<size_t>(k)]; }
    return den > 0 ? num / den : 0;
}

static void prepSampler(Sampler& s, const juce::AudioBuffer<float>& src, int method, int longNote = 0)
{
    s.loadSample(src, kSR, 60);
    s.setADSR(0, 0, 1.0f, 5);
    s.setCrossfadeMode(true);
    s.setSlotVoiceEngine(0, method, longNote);
    if (method) CHECK(s.debugWaitVoiceAnalysis(0, 20000), "analysis never landed for method " << method);
}

static void testSamplerEngine()
{
    std::cout << "\n[6] Sampler pitch engine (realtime)\n";
    const auto src = makeVoice(1, kSR, 1.0, kF0);
    const int seg = static_cast<int>(0.2 * kSR);
    const double c0 = centroid(src, seg);
    Sampler classic; prepSampler(classic, src, 0);
    const auto cl = playNote(classic, 67, 1.0);
    const double cClassic = centroid(cl, seg);
    for (int m = 6; m <= 13; ++m) {
        const char* name = kNames[m - 6];
        Sampler s; prepSampler(s, src, m);
        const auto up = playNote(s, 67, 1.0);   // +7 st
        const double c = centsOff(fundamental(up, seg, seg, kSR), kF0 * std::pow(2.0, 7.0 / 12));
        // The head moves at the sample's own speed: a 1 s sample still sounds at 0.8 s (classic +7 ends at 0.67 s).
        const double late = rms(up, static_cast<int>(0.8 * kSR), static_cast<int>(0.1 * kSR));
        const double cent = centroid(up, seg);
        std::printf("    %s: %.1f cents, rms@0.8s %.3f, centroid %.0f Hz (source %.0f, classic %.0f)\n", name, c, late, cent, c0, cClassic);
        CHECK(allFinite(up), name << ": non-finite output");
        CHECK(std::abs(c) < 25, name << ": pitch off by " << c << " cents");
        CHECK(late > 0.02, name << ": sample sped up (silent at 0.8 s)");
        if (m == 6 || m == 8)   // Mono / Mono+ keep the formants: the spectrum stays near the source
            CHECK(std::abs(std::log(cent / c0)) < 0.5 * std::abs(std::log(cClassic / c0)), name << ": formants moved");

        // Mono legato glide up an octave: finite, and lands on the target.
        Sampler g; prepSampler(g, src, m);
        g.setMonoMode(true); g.setLegato(true); g.setPortamento(true, 150.0f);
        const int n = static_cast<int>(0.9 * kSR);
        juce::AudioBuffer<float> out(2, n); out.clear();
        g.noteOn(60, 1.0f);
        for (int pos = 0; pos < n; pos += 512) {
            if (pos == 512 * 20) g.noteOn(72, 1.0f);
            juce::AudioBuffer<float> slice(out.getArrayOfWritePointers(), 2, pos, std::min(512, n - pos));
            g.processBlock(slice, slice.getNumSamples(), kSR);
        }
        const double cg = centsOff(fundamental(out, static_cast<int>(0.6 * kSR), static_cast<int>(0.2 * kSR), kSR), kF0 * 2.0);
        CHECK(allFinite(out) && std::abs(cg) < 30, name << ": glide landed " << cg << " cents off");
    }

    // Long-note stretch: a 0.3 s sample under a 0.9 s pattern note.
    const auto shortSrc = makeVoice(1, kSR, 0.3, kF0);
    for (int mode = 0; mode <= 1; ++mode) {
        Sampler s; prepSampler(s, shortSrc, 8, mode);
        const auto out = playNote(s, 60, 1.0, 0.9 * kSR);
        const double r = rms(out, static_cast<int>(0.75 * kSR), static_cast<int>(0.1 * kSR));
        std::printf("    long note, %s: rms@0.75s %.3f\n", mode ? "stretch" : "loop (none set)", r);
        CHECK(allFinite(out), "long note: non-finite");
        CHECK(mode ? r > 0.02 : r < 1e-4, (mode ? "stretch mode left a gap" : "loop mode without a loop should end"));
    }

    // Loop crossfade in engine mode: 0.3 s sample, loop with a crossfade, held 1 s.
    {
        Sampler s; prepSampler(s, shortSrc, 6);
        s.setSlotLoop(0, true, 2000, shortSrc.getNumSamples() - 1000, 3000);
        const auto out = playNote(s, 64, 1.0);
        const double r = rms(out, static_cast<int>(0.8 * kSR), static_cast<int>(0.1 * kSR));
        std::printf("    engine loop crossfade: rms@0.8s %.3f\n", r);
        CHECK(allFinite(out) && r > 0.02, "engine loop stopped sounding");
    }
}

// ─── [8] Live Hybrid / Spectral family ───────────────────────────────────────
static std::atomic<bool> gCountAllocs { false };
static std::atomic<int>  gAllocs { 0 };
void* operator new(std::size_t n) { if (gCountAllocs) ++gAllocs; if (void* p = std::malloc(n ? n : 1)) return p; throw std::bad_alloc(); }
void  operator delete(void* p) noexcept { std::free(p); }
void  operator delete(void* p, std::size_t) noexcept { std::free(p); }

static float maxStep(const juce::AudioBuffer<float>& y, int a, int b);
static void testLiveSpectral()
{
    std::cout << "\n[8] Live Hybrid / Spectral family\n";
    // A voice with two hits in it. Hits are 2 ms bursts, 0.25 and 0.6 s in.
    auto src = makeVoice(2, kSR, 1.0, kF0);
    src.applyGain(0.4f);
    for (double at : { 0.25, 0.6 }) for (int i = 0; i < 480; ++i) for (int c = 0; c < 2; ++c)
        src.addSample(c, static_cast<int>(at * kSR) + i, 0.8f * std::exp(-i / 96.0f) * std::sin(0.55f * i) * (c ? -0.5f : 1.0f));
    auto hitAt = [](const juce::AudioBuffer<float>& y, double about) {   // sharpest rise of the top band within 40 ms, in seconds
        const int a = static_cast<int>((about - 0.04) * kSR), n = static_cast<int>(0.08 * kSR); double best = -1, was = 0; int at = a;
        for (int i = a; i < a + n; i += 24) { double e = 0; for (int j = i; j < i + 48; ++j) { const double d = y.getSample(0, j + 1) - 2 * y.getSample(0, j) + y.getSample(0, j - 1); e += d * d; } if (e - was > best) { best = e - was; at = i; } was = e; }
        return at / kSR;
    };
    gAllocs = 0; gCountAllocs = true; { std::vector<int> probe(100); } gCountAllocs = false;
    CHECK(gAllocs > 0, "the allocation counter does not count");
    for (int m = 10; m <= 13; ++m) {
        const char* name = kNames[m - 6]; const bool plus = m >= 12;
        for (int st : { -12, -5, 0, 7, 12 }) {
            Sampler s; prepSampler(s, src, m);
            gAllocs = 0; gCountAllocs = true; const auto y = playNote(s, 60 + st, 1.0); gCountAllocs = false;
            const int allocs = gAllocs;
            const double level = 20 * std::log10(rms(y, 14400, 9600) / rms(src, 14400, 9600)), c = centsOff(fundamental(y, 14400, 9600, kSR), kF0 * std::pow(2.0, st / 12.0));
            const double e1 = 1000 * (hitAt(y, 0.25) - 0.25), e2 = 1000 * (hitAt(y, 0.6) - 0.6);
            std::printf("    %-16s %+3d st: %5.1f cents, level %+.1f dB, hits land %+.1f / %+.1f ms off, %d allocations\n", name, st, c, level, e1, e2, allocs);
            CHECK(allFinite(y) && std::abs(c) < 25 && std::abs(level) < 4, name << " " << st << " st: pitch or level wrong");
            CHECK(!plus || (std::abs(e1) < 3 && std::abs(e2) < 3), name << " " << st << " st: hits off by " << e1 << " / " << e2 << " ms");
            CHECK(allocs <= 0, name << " " << st << " st: " << allocs << " allocations while playing");
            double drift = 0; for (int i = 0; i < y.getNumSamples(); ++i) drift = std::max(drift, (double) std::abs(y.getSample(1, i) + 0.5f * y.getSample(0, i)));
            CHECK(drift < 1e-4, name << " " << st << " st: stereo channels drifted apart by " << drift);
        }
        // More notes than block buffers, twice over: all sound, and buffers come back.
        Sampler s; prepSampler(s, src, m);
        for (int round = 0; round < 2; ++round) {
            for (int k = 0; k < 32; ++k) s.noteOn(48 + k, 0.1f);
            juce::AudioBuffer<float> y(2, 4096); y.clear(); s.processBlock(y, 4096, kSR);
            CHECK(allFinite(y) && rms(y, 1024, 3072) > 1e-3, name << ": 32 notes at once, round " << round);
            for (int k = 0; k < 32; ++k) s.noteOff(48 + k);
            for (int b = 0; b < 8; ++b) { y.clear(); s.processBlock(y, 4096, kSR); }
        }
        // Samples at other rates than the project's.
        for (double sr : { 22050.0, 44100.0, 96000.0, 192000.0 }) {
            const auto x = makeVoice(1, sr, 1.0, kF0);
            Sampler r; r.loadSample(x, sr, 60); r.setADSR(0, 0, 1.0f, 5); r.setCrossfadeMode(true); r.setSlotVoiceEngine(0, m, 0);
            CHECK(r.debugWaitVoiceAnalysis(0, 20000), name << " at " << sr << " Hz: analysis never landed");
            const auto y = playNote(r, 67, 1.0);
            const double c = centsOff(fundamental(y, 14400, 9600, kSR), kF0 * std::pow(2.0, 7.0 / 12)), db = 20 * std::log10(rms(y, 14400, 9600) / rms(x, static_cast<int>(0.3 * sr), static_cast<int>(0.2 * sr)));
            CHECK(allFinite(y) && std::abs(c) < 25 && std::abs(db) < 4, name << " with a " << sr << " Hz sample: " << c << " cents, " << db << " dB");
        }
        // The slot's sample is swapped for a higher-rate one under held notes, then removed: no crash, new notes sound.
        {
            Sampler w; prepSampler(w, src, m);
            juce::AudioBuffer<float> y(2, 4096); auto block = [&] { y.clear(); w.processBlock(y, 4096, kSR); return allFinite(y); };
            for (int k = 0; k < 8; ++k) w.noteOn(55 + k, 0.2f);
            bool ok = block();
            w.loadSample(makeVoice(1, 96000.0, 1.0, kF0), 96000.0, 60); w.debugWaitVoiceAnalysis(0, 20000);
            ok = ok && block() && block();
            w.noteOn(60, 0.5f); ok = ok && block() && rms(y, 2048, 2048) > 1e-3;
            CHECK(ok, name << ": sample swapped under held notes");
        }
        // What a chord costs the block it starts in (printed, not checked: it depends on the machine).
        {
            Sampler h; prepSampler(h, src, m);
            for (int k = 0; k < 8; ++k) h.noteOn(56 + 2 * k, 0.1f);
            double worst = 0; juce::AudioBuffer<float> y(2, 128);
            for (int b = 0; b < 200; ++b) { y.clear(); const auto t0 = juce::Time::getHighResolutionTicks(); h.processBlock(y, 128, kSR); worst = std::max(worst, 1000 * juce::Time::highResolutionTicksToSeconds(juce::Time::getHighResolutionTicks() - t0)); }
            std::printf("    %-16s 8 notes at once: worst 128-sample block %.2f ms (%.2f ms long)\n", name, worst, 128000.0 / kSR);
        }
        // Loops that turn round and jump.
        for (int mode : { 0, 1, 2 }) {
            Sampler l; prepSampler(l, src, m); l.setSlotLoop(0, true, 9000, 20000, 0, mode, false);
            const auto y = playNote(l, 65, 1.5);
            CHECK(allFinite(y) && rms(y, 48000, 19200) > 0.02, name << " loop mode " << mode << ": went quiet");
            CHECK(maxStep(y, 24000, 72000) < 1.6f * maxStep(src, 0, 48000), name << " loop mode " << mode << ": click of " << maxStep(y, 24000, 72000));
        }
    }
}

// ─── [7] Clicks ─────────────────────────────────────────────────────────────
// Largest sample-to-sample jump of channel 0 over [a, b).
static float maxStep(const juce::AudioBuffer<float>& y, int a, int b)
{
    float m = 0; const float* x = y.getReadPointer(0);
    for (int i = std::max(a, 1); i < std::min(b, y.getNumSamples()); ++i) m = std::max(m, std::abs(x[i] - x[i - 1]));
    return m;
}

static void testNoClicks()
{
    std::cout << "\n[7] Clicks\n";
    xleth::dsp::DeclickEnvelope::initialize();

    // Engines: input cut mid-note used to leave holes of silence near the end.
    const auto voice = makeVoice(1, kSR, 0.3, kF0);
    const float natural = maxStep(voice, 0, voice.getNumSamples());
    for (int e = 0; e < 8; ++e)
        for (double sx : { 0.6, 0.8, 1.333, 1.5, 2.667, 4.0 }) {
            const auto y = run(voice, e, 0.0, sx);
            const int n = y.getNumSamples();
            int silent = 0, worst = 0;
            for (int i = n - n / 3; i < n; ++i) { silent = y.getSample(0, i) == 0.0f ? silent + 1 : 0; worst = std::max(worst, silent); }
            CHECK(worst < 24, kNames[e] << " stretch " << sx << ": " << worst << " silent samples in the last third");
            if (e == 1 || e == 3) CHECK(maxStep(y, n - n / 3, n) < 1.5f * natural, kNames[e] << " stretch " << sx << ": step " << maxStep(y, n - n / 3, n) << " vs " << natural);
        }

    // Timeline cuts, at the crossfade the app uses.
    const int fadeN = static_cast<int>(std::lround(xleth::dsp::DeclickEnvelope::kDefaultMs * 0.001 * kSR));
    const auto ready = [](MixEngine& e, int id) { return e.getClipProcessedBuffer(id) != nullptr; };
    clipfx_test::Scenario s;
    s.bakeRate = s.exportRate = kSR; s.srcSeconds = 2.0; s.clipBeats = 1.0;      // 120 BPM: one beat is 24000 samples
    const int start = 6000, cut = start + 24000;

    auto renderTwo = [&](double offsetBeats, int fade) {
        auto long2 = s; long2.tailSeconds = 0.7;
        auto rig = clipfx_test::buildRig(long2, ready);
        rig.engine->setClipBoundaryFadeSamples(fade);
        Clip c = *rig.timeline->getClip(rig.clipId);
        c.position = TickTime::fromBeats(1.25); c.regionOffset = TickTime::fromBeats(offsetBeats);
        rig.timeline->addClip(c);
        rig.engine->setTimeline(rig.timeline.get());   // publish the second clip
        return clipfx_test::renderRig(rig, long2);
    };
    auto whole = s; whole.clipBeats = 2.0; whole.tailSeconds = 0.2;
    auto wholeRig = clipfx_test::buildRig(whole, ready);
    wholeRig.engine->setClipBoundaryFadeSamples(fadeN);
    const auto unsplit = clipfx_test::renderRig(wholeRig, whole);
    const auto split   = renderTwo(1.0, fadeN);
    float err = 0;
    for (int i = 0; i < std::min(split.getNumSamples(), unsplit.getNumSamples()); ++i)
        err = std::max(err, std::abs(split.getSample(0, i) - unsplit.getSample(0, i)));
    CHECK(err < 1e-5f, "a split clip must play like the unsplit one, off by " << err);

    const float slope = maxStep(unsplit, start + 2000, cut - 2000);
    const float hard = maxStep(renderTwo(0.3037, 0), cut - 50, cut + 400), soft = maxStep(renderTwo(0.3037, fadeN), cut - 50, cut + 400);
    std::printf("    cut to another part of the sample: step %.3f without the crossfade, %.3f with (natural slope %.3f)\n", hard, soft, slope);
    CHECK(hard > 2 * slope, "the cut scenario has no click to remove");
    CHECK(soft < 1.5f * slope, "the crossfade left a step of " << soft);

    // The clip outlasts its source: raw, pitched and stretched.
    for (int mode = 0; mode < 3; ++mode) {
        auto sh = s; sh.srcSeconds = 0.2013; sh.warm = mode != 0;
        sh.pitchSemis = mode == 1 ? 3 : 0; sh.stretch = mode == 2 ? 1.5 : 1.0; sh.method = StretchMethod::XlethSpeechPlus;
        auto rig = clipfx_test::buildRig(sh, ready);
        rig.engine->setClipBoundaryFadeSamples(fadeN);
        const auto y = clipfx_test::renderRig(rig, sh);
        CHECK(maxStep(y, start + 500, y.getNumSamples()) < 1.7f * slope, "source end, mode " << mode << ": step " << maxStep(y, start + 500, y.getNumSamples()));
        CHECK(rms(y, start, 8000) > 0.1, "source end, mode " << mode << ": clip is silent");
    }

    // A reversed clip still starts on its last source sample, and runs on past its end into the audio before it.
    auto rev = s; rev.reversed = true; rev.warm = true; rev.regionOffsetBeats = 0.5;
    const auto src = clipfx_test::makeTone(2, kSR, 2.0, rev.srcFreq, rev.srcAm);
    auto rig = clipfx_test::buildRig(rev, ready);
    const auto buf = rig.engine->getClipProcessedBuffer(rig.clipId);
    CHECK(buf != nullptr && buf->getNumSamples() == 24000 + ClipRenderCache::tailSamples(kSR), "reversed render length");
    if (buf) {
        bool same = true;
        for (int i = 0; i < buf->getNumSamples(); ++i) same = same && buf->getSample(0, i) == src.getSample(0, 12000 + 24000 - 1 - i);
        CHECK(same, "reversed clip does not read its source backwards from its end");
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
    testSamplerEngine();
    testNoClicks();
    testLiveSpectral();
    std::cout << "\n" << g_passed << " passed, " << g_failed << " failed\n";
    if (g_failed == 0) std::cout << "ALL TESTS PASSED\n";
    return g_failed == 0 ? 0 : 1;
}
