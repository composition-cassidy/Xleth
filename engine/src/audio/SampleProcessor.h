#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <vector>

// Precomputed sample effects — applied destructively to an AudioBuffer copy
// before the Sampler consumes it. The SampleBank's stored buffer stays
// pristine; MixEngine re-applies active flags on every rebuild, so toggling
// a flag off naturally restores the original.
class SampleProcessor {
public:
    static void removeDCOffset(juce::AudioBuffer<float>& buffer);
    static void normalize(juce::AudioBuffer<float>& buffer, float targetPeak = 1.0f);
    static void reversePolarity(juce::AudioBuffer<float>& buffer);
    static void reverse(juce::AudioBuffer<float>& buffer);

    struct Flags {
        bool dcOffsetRemoved  = false;
        bool normalized       = false;
        bool polarityReversed = false;
        bool reversed         = false;
    };

    // Apply active flags in canonical order: DC → normalize → polarity → reverse.
    static void applyFlags(juce::AudioBuffer<float>& buffer, const Flags& f);

    // The whole-buffer numbers Remove DC and Normalize take their offset and
    // gain from, so peaks of the raw buffer can be drawn as the processed audio.
    struct LevelStats {
        std::vector<float> means;   // per channel
        float peakRaw = 0.0f;       // max |x|
        float peakDc  = 0.0f;       // max |x - means[ch]|
    };
    static LevelStats measureLevels(const juce::AudioBuffer<float>& buffer);

    // Remove DC then Normalize, as applyFlags does them, on one channel's
    // [min, max, rms] peak columns. Polarity and reverse are left to the caller.
    static void applyLevelFlagsToPeaks(float* peaks, int numCols, int channel,
                                       const LevelStats& st, const Flags& f);
};
