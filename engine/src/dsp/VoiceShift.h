#pragma once
#include <juce_audio_basics/juce_audio_basics.h>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace xleth::dsp {

// XLETH's own pitch and stretch engines (StretchMethod 6..13).
//   Mono        pitch-synchronous grains (TD-PSOLA style). Formants stay put. For one voice at a time.
//   Speech      splices whole periods to change length, then resamples. Formants move with pitch.
//               Copes with chords and noisy audio better than Mono.
//   MonoPlus    Mono with sub-sample grain placement, tracking down to ~40 Hz, flat-topped grains,
//               each grain morphed from the two source cycles either side (no repeat-and-jump),
//               and breaths/consonants passed through unshifted.
//   SpeechPlus  Speech with a long clean resampler, a continuous two-head blend in place of
//               splices (cycles morph into each other; noise gets short fades), attack-aware
//               timing, level-matched blends, and optional formant preservation.
//   Hybrid      two engines split at 1.8 kHz: a phase vocoder below, waveform splices above. For anything, chords included.
//   Spectral    one long-block phase vocoder. Smoothest on pads and chords; softens attacks.
//   HybridPlus  three block sizes (long for lows, short for highs) on one time line, attacks played untouched
//               and on time, frames lined up with the waveform (no phasiness), clean resampler.
//   SpectralPlus  the same with one long block for everything.
// Mono, Speech, Hybrid and Spectral are intentionally rough: their artefacts are part of the sound.
enum class VoiceShiftEngine : int { Mono = 0, Speech = 1, MonoPlus = 2, SpeechPlus = 3, Hybrid = 4, Spectral = 5, HybridPlus = 6, SpectralPlus = 7 };
constexpr bool isSpectralEngine(VoiceShiftEngine e) noexcept { return (int)e >= (int)VoiceShiftEngine::Hybrid; }

struct VoiceShiftParams {
    double           sampleRate          = 44100.0;
    double           pitchShiftSemitones = 0.0;    // combined: semis + cents/100
    double           stretchRatio        = 1.0;    // >1 = longer output
    bool             formantPreserve     = false;  // SpeechPlus, Hybrid, HybridPlus, SpectralPlus; the others ignore it
    VoiceShiftEngine engine              = VoiceShiftEngine::Mono;
};

// Returns a new buffer: same channel count, length = round(input.getNumSamples() * stretchRatio).
// All channels share one set of decisions (made on their mix), so stereo stays phase-aligned.
// Offline: allocates. Safe to call from a non-audio thread; no shared mutable state.
juce::AudioBuffer<float> processVoiceShift(const juce::AudioBuffer<float>& input,
                                           const VoiceShiftParams& params);

// ─── Realtime (sampler) form ─────────────────────────────────────────────────
// The same designs, run one output sample at a time so the pitch can move
// on every sample (portamento, slides, pitch LFOs). Splits into:
//   analyseVoice   offline, worker thread: pitch marks / periods / splice lags of one sample
//   VoiceShiftRT   audio thread, per note per layer: no allocation, no locks
// Differences from the offline render: cubic reads in place of the Kaiser
// resamplers, no formant hold (it needs the whole buffer), and Hybrid keeps its
// 1.8 kHz split at every stretch.
// The Hybrid / Spectral family needs block buffers: SpectralPool owns them, and
// render() borrows one set per note and layer.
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
    // Hybrid / Spectral family. They also fill lag/match, so a note that finds no free buffers plays as Speech.
    int                      scale = 1;       // block sizes are for 44.1 kHz; times this
    std::vector<int>         cuts;            // +: attack positions, first is 0, last is the sample's length
    bool                     startsHot = false;   // +: the sample opens on an attack
    std::vector<float>       mix, mixLow;     // +: channel mix, and the same at 1/(4 * scale) rate
    juce::AudioBuffer<float> low, high;       // Hybrid: the two halves
    std::vector<float>       highLag;         // Hybrid: per hop, how far to jump when splicing the highs
    bool usable() const {
        const bool mono = engine == VoiceShiftEngine::Mono || engine == VoiceShiftEngine::MonoPlus;
        return mono ? marks.size() >= 2 && !period.empty() : !lag.empty();
    }
};

// Analyses the mix of all channels at `sampleRate`. Slow (whole-buffer
// autocorrelation): call from a worker thread.
std::shared_ptr<const VoiceAnalysis> analyseVoice(const juce::AudioBuffer<float>& source,
                                                  double sampleRate, VoiceShiftEngine engine);

struct SpectralState;   // the block buffers of one note in one layer (about 0.3 MB at 44.1 kHz)
struct SpectralGiveBack { void operator()(SpectralState*) const noexcept; };   // returns the set to its pool, frees nothing
using SpectralLease = std::unique_ptr<SpectralState, SpectralGiveBack>;
// Fixed set of buffers for the notes of one sampler. Construct off the audio thread; borrow from one render thread.
// Must outlive every VoiceShiftRT that rendered with it.
class SpectralPool {
public:
    SpectralPool(int notes, int scale);
    ~SpectralPool();
    static int scaleFor(double sampleRate) noexcept;   // block size factor for samples at this rate
    int scale() const noexcept { return scale_; }
    SpectralLease take() noexcept;            // empty when all are in use
    struct Scratch;
private:
    int scale_;
    std::unique_ptr<Scratch> scratch_;
    std::vector<std::unique_ptr<SpectralState>> states_;
};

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
                double lo, double hi, float out[2], SpectralPool* pool = nullptr) noexcept;

    struct Grain { bool on = false; double src0 = 0, src1 = 0; float g1 = 0; double u = 0, start = 0, full = 0, flat = 0, end = 0; };
    std::array<Grain, 4> grains{};
    double untilGrain = 0;      // output samples to the next grain (Mono, Mono+)
    double rd = 0, off = 0;     // Speech: read head, second head offset while blending (0 = not blending)
    double f = 0, df = 0;       // Speech: blend progress and its step per source sample
    float  r = 1;               // Speech+: match of the current blend
    bool   started = false;
    SpectralLease spectral;     // Hybrid / Spectral family: borrowed on the first render, returned by reset()
};

} // namespace xleth::dsp
