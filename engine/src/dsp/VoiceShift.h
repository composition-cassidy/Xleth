#pragma once
#include <juce_audio_basics/juce_audio_basics.h>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace xleth::dsp {

// XLETH's time-domain voice engines (StretchMethod 6..9).
//   Mono        pitch-synchronous grains (TD-PSOLA style). Formants stay put. For one voice at a time.
//   Speech      splices whole periods to change length, then resamples. Formants move with pitch.
//               Copes with chords and noisy audio better than Mono.
//   MonoPlus    Mono with sub-sample grain placement, tracking down to ~40 Hz, flat-topped grains,
//               each grain morphed from the two source cycles either side (no repeat-and-jump),
//               and breaths/consonants passed through unshifted.
//   SpeechPlus  Speech with a long clean resampler, a continuous two-head blend in place of
//               splices (cycles morph into each other; noise gets short fades), attack-aware
//               timing, level-matched blends, and optional formant preservation.
// Mono and Speech are intentionally rough: their artefacts are part of the sound.
enum class VoiceShiftEngine : int { Mono = 0, Speech = 1, MonoPlus = 2, SpeechPlus = 3 };

struct VoiceShiftParams {
    double           sampleRate          = 44100.0;
    double           pitchShiftSemitones = 0.0;    // combined: semis + cents/100
    double           stretchRatio        = 1.0;    // >1 = longer output
    bool             formantPreserve     = false;  // SpeechPlus only; the others ignore it
    VoiceShiftEngine engine              = VoiceShiftEngine::Mono;
};

// Returns a new buffer: same channel count, length = round(input.getNumSamples() * stretchRatio).
// All channels share one set of decisions (made on their mix), so stereo stays phase-aligned.
// Offline: allocates. Safe to call from a non-audio thread; no shared mutable state.
juce::AudioBuffer<float> processVoiceShift(const juce::AudioBuffer<float>& input,
                                           const VoiceShiftParams& params);

// ─── Realtime (sampler) form ─────────────────────────────────────────────────
// The same four designs, run one output sample at a time so the pitch can move
// on every sample (portamento, slides, pitch LFOs). Splits into:
//   analyseVoice   offline, worker thread: pitch marks / periods / splice lags of one sample
//   VoiceShiftRT   audio thread, per note per layer: no allocation, no locks
// Differences from the offline render: cubic reads in place of the Kaiser
// resamplers, and Speech+ has no formant hold (it needs the whole buffer).
struct VoiceAnalysis {
    static constexpr int kHop = 128;          // source samples per table entry
    VoiceShiftEngine     engine = VoiceShiftEngine::Mono;
    double               k = 1.0;             // sampleRate / 44100: scales the engines' fixed sample thresholds
    std::vector<double>  marks;              // Mono/Mono+: one per pitch period, ascending
    std::vector<float>   period;              // per hop: pitch period (source samples)
    std::vector<float>   voiced;              // Mono+: per hop 0..1 (1 = pitched)
    std::vector<float>   lag;                 // Speech/Speech+: per hop splice distance
    std::vector<float>   match;               // Speech+: per hop 0..1 how well that splice matches
    std::vector<uint8_t> attack;              // Speech+: per hop, 1 = sudden energy jump
    bool usable() const {
        const bool mono = engine == VoiceShiftEngine::Mono || engine == VoiceShiftEngine::MonoPlus;
        return mono ? marks.size() >= 2 && !period.empty() : !lag.empty();
    }
};

// Analyses the mix of all channels at `sampleRate`. Slow (whole-buffer
// autocorrelation): call from a worker thread.
std::shared_ptr<const VoiceAnalysis> analyseVoice(const juce::AudioBuffer<float>& source,
                                                  double sampleRate, VoiceShiftEngine engine);

struct VoiceShiftRT {
    // Forget everything; the next render() starts fresh at its `pos`.
    void reset();
    // One output sample into out[0..1] (mono source is copied to both).
    //   pos       time head (source samples): where in the sample this output sample belongs
    //   vel       time head movement per output sample (source samples, signed)
    //   pitch     pitch ratio (1 = original pitch), may change every sample
    //   srRatio   source rate / output rate
    //   lo, hi    readable source range (the slot's trim window)
    void render(const juce::AudioBuffer<float>& src, const VoiceAnalysis& a,
                double pos, double vel, double pitch, double srRatio,
                double lo, double hi, float out[2]) noexcept;

    struct Grain { bool on = false; double src0 = 0, src1 = 0; float g1 = 0; double u = 0, start = 0, full = 0, flat = 0, end = 0; };
    std::array<Grain, 4> grains{};
    double untilGrain = 0;      // output samples to the next grain (Mono, Mono+)
    double rd = 0, off = 0;     // Speech: read head, second head offset while blending (0 = not blending)
    double f = 0, df = 0;       // Speech: blend progress and its step per source sample
    float  r = 1;               // Speech+: match of the current blend
    bool   started = false;
};

} // namespace xleth::dsp
