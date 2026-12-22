#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// PerfProbe — the engine half of the XLETH_PERF baseline (docs/PERF_BASELINE.md).
//
// Fixed-size histograms of relaxed atomics: a writer on ANY thread, the audio
// callback included, never allocates, locks or logs. The RPC thread drains them
// from Diag_GetVisualPreviewDiagnostic. With XLETH_PERF unset every probe is one
// test of a constant bool, and none of them reads the clock.
// ─────────────────────────────────────────────────────────────────────────────
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace xleth::perf {

using Clock = std::chrono::steady_clock;

// Read once while the module loads, so no thread ever hits a static-init guard.
inline const bool kEnabled = [] {
    const char* v = std::getenv("XLETH_PERF");
    return v != nullptr && *v != '\0' && std::strcmp(v, "0") != 0;
}();

inline Clock::time_point now() noexcept
{
    return kEnabled ? Clock::now() : Clock::time_point{};
}

class Hist
{
public:
    // 16 buckets per power of two, so a percentile is at most 1/16 above the truth.
    static constexpr int kBuckets = 28 * 16 + 16;

    struct Summary
    {
        uint64_t count = 0, over = 0;
        int64_t  sum = 0, p50 = 0, p95 = 0, p99 = 0, max = 0;
    };

    // `value` is µs, or a plain count. A negative value keeps its sign in the
    // sum and counts by magnitude in the percentiles. `limit` > 0 also counts
    // the values above it.
    void add(int64_t value, int64_t limit = 0) noexcept
    {
        if (kEnabled) record(value, limit);
    }
    void addSpan(Clock::time_point start, Clock::time_point end, int64_t limit = 0) noexcept
    {
        if (kEnabled)
            record(std::chrono::duration_cast<std::chrono::microseconds>(end - start).count(),
                   limit);
    }

    void record(int64_t value, int64_t limit = 0) noexcept
    {
        constexpr auto relaxed = std::memory_order_relaxed;
        const uint32_t mag = static_cast<uint32_t>(
            std::min<int64_t>(value < 0 ? -value : value, UINT32_MAX));
        buckets_[static_cast<size_t>(bucketOf(mag))].fetch_add(1, relaxed);
        sum_.fetch_add(value, relaxed);
        if (limit > 0 && value > limit) over_.fetch_add(1, relaxed);
        uint32_t seen = max_.load(relaxed);
        while (mag > seen && !max_.compare_exchange_weak(seen, mag, relaxed)) {}
    }

    // Summarise and zero. Samples landing mid-drain may be split between two
    // drains; a phase of thousands of samples does not notice.
    Summary take() noexcept
    {
        constexpr auto relaxed = std::memory_order_relaxed;
        std::array<uint32_t, kBuckets> n;
        Summary s;
        for (int i = 0; i < kBuckets; ++i)
            s.count += n[static_cast<size_t>(i)] =
                buckets_[static_cast<size_t>(i)].exchange(0, relaxed);
        s.sum  = sum_.exchange(0, relaxed);
        s.over = over_.exchange(0, relaxed);
        s.max  = max_.exchange(0, relaxed);
        const auto percentile = [&](uint64_t pct) -> int64_t {
            const uint64_t rank = (s.count * pct + 99) / 100;
            uint64_t cumulative = 0;
            for (int i = 0; i < kBuckets; ++i) {
                cumulative += n[static_cast<size_t>(i)];
                if (cumulative >= rank)
                    return std::min(bucketTop(i), s.max);
            }
            return s.max;
        };
        if (s.count > 0) {
            s.p50 = percentile(50);
            s.p95 = percentile(95);
            s.p99 = percentile(99);
        }
        return s;
    }

private:
    static constexpr int bucketOf(uint32_t v) noexcept
    {
        const int shift = std::max(0, static_cast<int>(std::bit_width(v)) - 5);
        return shift * 16 + static_cast<int>(v >> shift);
    }
    static constexpr int64_t bucketTop(int i) noexcept
    {
        if (i < 32) return i;
        const int shift = i / 16 - 1;
        return ((static_cast<int64_t>(i % 16 + 17)) << shift) - 1;
    }

    std::array<std::atomic<uint32_t>, kBuckets> buckets_{};
    std::atomic<int64_t>  sum_{0};
    std::atomic<uint64_t> over_{0};
    std::atomic<uint32_t> max_{0};
};

// Times its own scope into a histogram.
class Scope
{
public:
    explicit Scope(Hist& h) noexcept : hist_(h), start_(now()) {}
    ~Scope() { hist_.addSpan(start_, now()); }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    Hist& hist_;
    Clock::time_point start_;
};

struct Probes
{
    // Audio thread. audioCallback: over = missed the device deadline.
    // audioGap: callback start to start, over = more than two periods apart,
    // the nearest thing to a dropout count (JUCE reports no output xruns on WASAPI).
    Hist audioCallback, audioGap;

    // Video thread, one entry per composited preview tick.
    Hist tick, collect, selfHeal, resolve, decode, composite, readback;
    Hist frameInterval;            // published frame to published frame, playing
    Hist avOffset;                 // audio presented minus frame time, signed
    Hist cacheKeys, cacheMisses;   // decoded frames needed / not in the cache

    // RenderVideoDecoder, whichever of preview and export is running.
    Hist decodeOpen, decodeSeek, decodeForward, decodeExtract;
    Hist framesPerSeek;            // codec frames walked to reach a sought frame

    // Export. Convert, encode and mux run on the muxer's thread and overlap the rest.
    Hist exportMix, exportAudioEncode, exportCollect, exportDecode, exportComposite,
         exportReadback, exportSubmit, exportConvert, exportEncode, exportFinalize;
};
inline Probes g;

struct NamedHist { const char* name; Hist& hist; };
inline const NamedHist kAllHists[] = {
    {"audioCallback", g.audioCallback},     {"audioGap", g.audioGap},
    {"tick", g.tick},                       {"collect", g.collect},
    {"selfHeal", g.selfHeal},               {"resolve", g.resolve},
    {"decode", g.decode},                   {"composite", g.composite},
    {"readback", g.readback},
    {"frameInterval", g.frameInterval},     {"avOffset", g.avOffset},
    {"cacheKeys", g.cacheKeys},             {"cacheMisses", g.cacheMisses},
    {"decodeOpen", g.decodeOpen},           {"decodeSeek", g.decodeSeek},
    {"decodeForward", g.decodeForward},     {"decodeExtract", g.decodeExtract},
    {"framesPerSeek", g.framesPerSeek},     {"exportMix", g.exportMix},
    {"exportAudioEncode", g.exportAudioEncode}, {"exportCollect", g.exportCollect},
    {"exportDecode", g.exportDecode},       {"exportComposite", g.exportComposite},
    {"exportReadback", g.exportReadback},   {"exportSubmit", g.exportSubmit},
    {"exportConvert", g.exportConvert},     {"exportEncode", g.exportEncode},
    {"exportFinalize", g.exportFinalize},
};

} // namespace xleth::perf
