#pragma once

/**
 * ClipCrossfade — the automatic crossfade between two overlapping clips.
 *
 * A pair of clips on one Clip track crossfades when, and only when,
 *
 *     earlier.start < later.start < earlier.end < later.end
 *
 * and no third clip touches the overlap. The crossfade is as long as the
 * overlap. Every other overlap (nested, same start, a pile of three) plays as
 * it always has: both clips at full gain, the later one on top.
 *
 * It is DERIVED from the clip positions and never stored: pulling the clips
 * apart removes it and leaves the user's own fades as they were. Audio
 * (MixEngine's timeline snapshot) and video (VideoEventBuilder) both read it
 * from here, so they cannot disagree about where a crossfade is.
 */

#include "model/TimelineTypes.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <vector>

namespace xleth {

struct ClipCrossfade
{
    int64_t inTicks  = 0;       // overlap with the clip before (0 = none)
    int64_t outTicks = 0;       // overlap with the clip after (0 = none)
    // The user's own fade on that side is longer than the overlap, so it plays
    // there instead of the automatic one.
    bool userFadeIn  = false;
    bool userFadeOut = false;

    // Length of the fade that is actually automatic on each side.
    int64_t autoInTicks()  const noexcept { return userFadeIn  ? 0 : inTicks; }
    int64_t autoOutTicks() const noexcept { return userFadeOut ? 0 : outTicks; }

    bool operator==(const ClipCrossfade& o) const noexcept
    {
        return inTicks == o.inTicks && outTicks == o.outTicks
            && userFadeIn == o.userFadeIn && userFadeOut == o.userFadeOut;
    }
    bool operator!=(const ClipCrossfade& o) const noexcept { return !(*this == o); }
};

// Equal-power audio gains; t runs 0..1 across the overlap.
inline float crossfadeInGain(double t) noexcept  { return static_cast<float>(std::sin(t * 1.5707963267948966)); }
inline float crossfadeOutGain(double t) noexcept { return static_cast<float>(std::cos(t * 1.5707963267948966)); }

/**
 * The crossfades of every clip in `clips` (any order, any mix of tracks), one
 * result per clip in the same order. Allocates: message thread only.
 */
inline std::vector<ClipCrossfade> computeClipCrossfades(const std::vector<const Clip*>& clips)
{
    std::vector<ClipCrossfade> out(clips.size());

    std::vector<std::size_t> order(clips.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    order.erase(std::remove_if(order.begin(), order.end(), [&](std::size_t i) {
        return clips[i] == nullptr || clips[i]->duration.ticks <= 0;
    }), order.end());
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        const Clip& x = *clips[a];
        const Clip& y = *clips[b];
        if (x.trackId != y.trackId) return x.trackId < y.trackId;
        if (x.position.ticks != y.position.ticks) return x.position.ticks < y.position.ticks;
        return x.id < y.id;
    });

    const auto startOf = [&](std::size_t i) { return clips[i]->position.ticks; };
    const auto endOf   = [&](std::size_t i) { return clips[i]->position.ticks + clips[i]->duration.ticks; };

    // Walking one track by start: the clip that ends last so far, and the
    // second-latest end. A clip starting before BOTH ends sits in a pile of three.
    std::size_t latest = 0;
    int64_t secondEnd = 0;
    for (std::size_t k = 0; k < order.size(); ++k)
    {
        const std::size_t cur = order[k];
        if (k == 0 || clips[order[k - 1]]->trackId != clips[cur]->trackId)
        {
            latest = cur;
            secondEnd = INT64_MIN;
            continue;
        }

        const bool nextTouches = k + 1 < order.size()
            && clips[order[k + 1]]->trackId == clips[cur]->trackId
            && startOf(order[k + 1]) < endOf(latest);
        if (startOf(latest) < startOf(cur) && startOf(cur) < endOf(latest)
            && endOf(latest) < endOf(cur)
            && secondEnd <= startOf(cur) && !nextTouches)
        {
            const int64_t overlap = endOf(latest) - startOf(cur);
            out[latest].outTicks = overlap;
            out[cur].inTicks     = overlap;
        }

        if (endOf(cur) > endOf(latest)) { secondEnd = endOf(latest); latest = cur; }
        else                            { secondEnd = std::max(secondEnd, endOf(cur)); }
    }

    for (std::size_t i = 0; i < clips.size(); ++i)
    {
        ClipCrossfade& x = out[i];
        if (x.inTicks == 0 && x.outTicks == 0) continue;
        float inPct  = clips[i]->fadeInPercent;
        float outPct = clips[i]->fadeOutPercent;
        normalizeClipFadePercents(inPct, outPct);
        const double len = static_cast<double>(clips[i]->duration.ticks);
        x.userFadeIn  = x.inTicks  > 0 && std::llround(len * inPct  / 100.0) > x.inTicks;
        x.userFadeOut = x.outTicks > 0 && std::llround(len * outPct / 100.0) > x.outTicks;
    }
    return out;
}

} // namespace xleth
