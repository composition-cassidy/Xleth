#pragma once

#include <array>
#include <cmath>
#include <cstdint>

// The pan of one timeline clip, applied on top of its gain and before the
// track's own pan. Same law as the Sampler's slot pan: constant power, scaled
// so that centre is unity.

namespace xleth::audio {

struct ClipPanGains { float l = 1.0f; float r = 1.0f; };

inline ClipPanGains clipPanGains(float pan) noexcept
{
    if (pan == 0.0f) return {};
    constexpr float kSqrt2     = 1.41421356237f;
    constexpr float kQuarterPi = 0.78539816340f;
    const float angle = (pan + 1.0f) * kQuarterPi;
    return { kSqrt2 * std::cos(angle), kSqrt2 * std::sin(angle) };
}

// One clip's pan over one block. Inactive = centred: the caller then uses the
// plain gain, so an unpanned clip renders exactly as it did without pan.
struct ClipPanRamp
{
    bool         active = false;
    ClipPanGains start;
    float        stepL = 0.0f;
    float        stepR = 0.0f;

    float left(int s)  const noexcept { return start.l + stepL * static_cast<float>(s + 1); }
    float right(int s) const noexcept { return start.r + stepR * static_cast<float>(s + 1); }
};

// Remembers where each playing clip's pan was, so a change made while it plays
// glides instead of clicking. A clip that was not playing in the previous block
// starts at its own pan. Audio thread only; no locks, no allocation.
class ClipPanSmoother
{
public:
    void reset() noexcept { states_.fill({}); }

    ClipPanRamp next(int clipId, float pan, int64_t bufStart, int numSamples, double sampleRate) noexcept
    {
        const ClipPanGains target = clipPanGains(pan);
        State& st = states_[static_cast<unsigned>(clipId) % kSlots];
        const ClipPanGains from =
            (st.clipId == clipId && st.nextSample == bufStart) ? st.gains : target;

        // Full travel takes kGlideSeconds, over several blocks if they are short.
        const float maxMove = static_cast<float>(1.41421356237 * numSamples / (kGlideSeconds * sampleRate));
        const ClipPanGains to { glide(from.l, target.l, maxMove), glide(from.r, target.r, maxMove) };
        st = { clipId, bufStart + numSamples, to };

        ClipPanRamp ramp;
        ramp.active = pan != 0.0f || from.l != 1.0f || from.r != 1.0f;
        ramp.start  = from;
        ramp.stepL  = (to.l - from.l) / static_cast<float>(numSamples);
        ramp.stepR  = (to.r - from.r) / static_cast<float>(numSamples);
        return ramp;
    }

private:
    // Lands on `to` exactly, so a clip put back to the centre leaves the maths again.
    static float glide(float from, float to, float maxMove) noexcept
    {
        return std::abs(to - from) <= maxMove ? to : from + std::copysign(maxMove, to - from);
    }

    static constexpr double   kGlideSeconds = 0.010;
    // shortcut: two clips playing at once whose ids differ by a multiple of 1024
    // share a slot and change pan without the glide; raise it if that is ever heard.
    static constexpr unsigned kSlots = 1024;

    struct State
    {
        int          clipId     = -1;
        int64_t      nextSample = -1;
        ClipPanGains gains;
    };
    std::array<State, kSlots> states_{};
};

} // namespace xleth::audio
