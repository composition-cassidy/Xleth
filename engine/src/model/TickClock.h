#pragma once

#include <cmath>
#include <cstdint>

// The one tick -> sample conversion for audio scheduling (960 ticks per beat).
// Exact integer math, truncated toward zero: bit-identical to
// RenderClock::ppqToSample(AV_ROUND_ZERO), which schedules pattern notes.
// Clips, block bounds, envelope gates, the metronome and export bounds all go
// through here, so two things on the same tick always land on the same sample.
// (Double math came out a sample low wherever the true answer was whole.)
inline int64_t tickToSampleExact(int64_t ticks, double bpm, double sampleRate)
{
    if (!(bpm > 0.0) || !(sampleRate > 0.0)) return 0;
    const int64_t bpmMicro = std::llround(bpm * 1.0e6);
    if (bpmMicro <= 0) return 0;
    const int64_t a = ticks * std::llround(sampleRate);
    // a * 62500 / bpmMicro (62500 = 60e6 / 960), split so it cannot overflow.
    return (a / bpmMicro) * 62500 + ((a % bpmMicro) * 62500) / bpmMicro;
}
