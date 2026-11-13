#pragma once
#include <juce_audio_basics/juce_audio_basics.h>

#include <functional>

namespace xleth::dsp {

struct WORLDParams {
    double sampleRate          = 44100.0;
    double pitchShiftSemitones = 0.0;
    double stretchRatio        = 1.0;
    bool   formantPreserve     = false; // currently no-op: WORLD is formant-aware by construction

    // Optional cooperative cancel, polled at every stage boundary of every
    // channel (Harvest / CheapTrick / D4C / Synthesis). WORLD is by far the
    // slowest renderer — seconds per clip — and its stages are monolithic
    // library calls, so this is the finest point it can stop at without
    // changing the output (CheapTrick carries one random state across all
    // frames, so splitting frames would). A worker passes its pool job's
    // shouldExit() here so a shutdown can join it instead of force-killing it.
    std::function<bool()> shouldAbort;
};

// True when processWORLD gave up because shouldAbort() fired. A finished call
// never returns an empty buffer (output length is at least 1), so an empty
// result means aborted — and must never be cached or published.
inline bool worldWasAborted(const juce::AudioBuffer<float>& out) noexcept
{
    return out.getNumSamples() == 0;
}

// Offline pitch/time stretch using WORLD: Harvest (F0) → CheapTrick (spectral
// envelope) → D4C (aperiodicity) → modify f0/time axis → Synthesis. Each
// channel is processed independently (WORLD is monophonic). Caller-side
// resampling between clip and engine sample rates is the dispatcher's
// responsibility — this function works at params.sampleRate.
//
// Output length = round(input.getNumSamples() * stretchRatio), and the time
// map is exact: output sample n is input sample n / stretchRatio. Callers may
// therefore pad the input with context and crop the output at padding * ratio.
// Safe to call from a non-audio worker thread; allocates internally.
// Returns an EMPTY buffer if params.shouldAbort fired (see worldWasAborted).
juce::AudioBuffer<float> processWORLD(
    const juce::AudioBuffer<float>& input,
    const WORLDParams& params);

} // namespace xleth::dsp
