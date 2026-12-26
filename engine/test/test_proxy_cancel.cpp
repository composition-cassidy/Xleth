// Between ProxyManager::cancelAll() and resume() the old timeline is still live and
// the video thread keeps asking for its proxies. None of those may be queued: they
// would run beside the new project's jobs, encoding the same file twice or
// publishing into a new source that reuses the id.
#include "project/ProxyManager.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <thread>

static int failures = 0;
#define CHECK(cond, label) \
    do { const bool ok_ = (cond); std::printf("  %s  %s\n", ok_ ? "PASS" : "FAIL", label); if (!ok_) ++failures; } while (0)

static ProxyManager::Request regionReq(int id)
{
    ProxyManager::Request r;
    r.regionId = id; r.inputPath = "no-such-input.mp4"; r.outputPath = "no-such-dir/r.mov";
    r.endTime = 1.0; r.targetW = 64; r.targetH = 64;
    return r;
}
static ProxyManager::PosterRequest posterReq(int id)
{
    ProxyManager::PosterRequest r;
    r.sourceId = id; r.inputPath = "no-such-input.mp4"; r.outputPath = "no-such-dir/p.jpg";
    return r;
}
static ProxyManager::SourcePreviewRequest sourceReq(int id)
{
    ProxyManager::SourcePreviewRequest r;
    r.sourceId = id; r.inputPath = "no-such-input.mp4"; r.outputPath = "no-such-dir/s.mov";
    return r;
}
static size_t drained(ProxyManager& m)
{
    return m.drainResults().size() + m.drainPosterResults().size() + m.drainSourcePreviewResults().size();
}
static void enqueueAll(ProxyManager& m, int id)
{
    m.enqueue(regionReq(id)); m.enqueuePoster(posterReq(id)); m.enqueueSourcePreview(sourceReq(id));
}
static size_t waitForResults(ProxyManager& m, size_t n)
{
    size_t got = 0;
    for (int i = 0; i < 1000 && got < n; ++i) {
        got += drained(m);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return got;
}

int main()
{
    ProxyManager m;
    enqueueAll(m, 1);
    CHECK(waitForResults(m, 3) == 3, "control: each kind of job runs");

    m.cancelAll();
    enqueueAll(m, 1);
    CHECK(!m.hasActiveJobs() && m.getStatus().total == 0, "nothing is queued after cancelAll");

    // Files already on disk skip the queue, and must not reach the next project either.
    const auto dir = std::filesystem::temp_directory_path() / "xleth_test_proxy_cancel";
    std::filesystem::create_directories(dir);
    const auto file = dir / std::filesystem::path(u8"clip\uFF21.mov");
    std::ofstream(file) << "x";
    const auto u8 = file.u8string();
    const std::string onDisk(u8.begin(), u8.end());
    auto r = regionReq(1); r.outputPath = onDisk;
    auto p = posterReq(1); p.outputPath = onDisk;
    auto s = sourceReq(1); s.outputPath = onDisk;
    m.enqueue(r); m.enqueuePoster(p); m.enqueueSourcePreview(s);
    CHECK(drained(m) == 0, "nor is a result published for a file on disk");

    m.resume();
    m.enqueue(r); m.enqueuePoster(p); m.enqueueSourcePreview(s);
    CHECK(!m.hasActiveJobs() && drained(m) == 3, "a file with a non-English name counts as on disk");
    std::filesystem::remove_all(dir);

    enqueueAll(m, 1);
    CHECK(waitForResults(m, 3) == 3, "jobs run again after resume");

    // The real shape: another thread queues without pause while projects change.
    std::atomic<bool> stop { false };
    std::thread video([&] { for (int i = 0; !stop; ++i) enqueueAll(m, 1 + i % 50); });
    int leaked = 0;
    for (int i = 0; i < 100; ++i) {
        m.cancelAll();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (m.hasActiveJobs() || drained(m) != 0) ++leaked;
        m.resume();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    stop = true;
    video.join();
    std::printf("  leaked in %d of 100 project changes\n", leaked);
    CHECK(leaked == 0, "nothing slips past cancelAll from another thread");

    std::printf(failures ? "%d FAILED\n" : "ALL TESTS PASSED\n", failures);
    return failures ? 1 : 0;
}
