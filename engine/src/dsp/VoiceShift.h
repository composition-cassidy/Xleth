#pragma once
#include <juce_audio_basics/juce_audio_basics.h>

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

} // namespace xleth::dsp
