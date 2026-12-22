// test_perf_probe.cpp — the histogram behind the XLETH_PERF baseline.
// Build: see engine/CMakeLists.txt target "test_perf_probe"
// Pass:  prints "ALL TESTS PASSED" and exits 0
#undef NDEBUG

#include "util/PerfProbe.h"

#include <cassert>
#include <iostream>
#include <memory>
#include <thread>

using xleth::perf::Hist;

// Percentiles come from buckets a sixteenth wide and are never below the truth.
static void expectNear(int64_t got, int64_t want)
{
    assert(got >= want && got <= want + want / 16 + 1);
}

int main()
{
    auto h = std::make_unique<Hist>();

    // 1..1000: known percentiles, exact count / sum / max / over.
    for (int v = 1; v <= 1000; ++v) h->record(v, 990);
    auto s = h->take();
    assert(s.count == 1000 && s.sum == 500500 && s.max == 1000 && s.over == 10);
    expectNear(s.p50, 500);
    expectNear(s.p95, 950);
    expectNear(s.p99, 990);

    // take() zeroes.
    s = h->take();
    assert(s.count == 0 && s.sum == 0 && s.max == 0 && s.over == 0 && s.p99 == 0);

    // One sample at every magnitude, up to the clamp, lands in a valid bucket
    // and reads back as itself (the bucket top is capped at the true maximum).
    for (int64_t v : { int64_t{0}, int64_t{1}, int64_t{15}, int64_t{16}, int64_t{31}, int64_t{32},
                       int64_t{33}, int64_t{1000000}, int64_t{UINT32_MAX} }) {
        h->record(v);
        s = h->take();
        assert(s.count == 1 && s.max == v && s.p50 == v && s.p99 == v);
    }
    h->record(int64_t{UINT32_MAX} * 8);
    assert(h->take().max == int64_t{UINT32_MAX});

    // Signed values: the sum keeps the sign, the percentiles take the magnitude.
    h->record(-100);
    h->record(40);
    s = h->take();
    assert(s.sum == -60 && s.max == 100);

    // Concurrent writers lose nothing.
    auto work = [&] { for (int i = 0; i < 100000; ++i) h->record(i % 5000); };
    std::thread a(work), b(work);
    a.join();
    b.join();
    s = h->take();
    assert(s.count == 200000 && s.max == 4999);

    // Without XLETH_PERF in the environment the gated entry points record nothing.
    if (!xleth::perf::kEnabled) {
        h->add(123);
        h->addSpan({}, xleth::perf::Clock::now());
        { xleth::perf::Scope t(*h); }
        assert(h->take().count == 0);
    }

    std::cout << "ALL TESTS PASSED\n";
    return 0;
}
