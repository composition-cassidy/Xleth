// A UI reading the preview memory (video/PreviewMemory.h) while the engine writes it.

#include "video/FrameOutput.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

namespace pv = xleth::preview;

static int failures = 0;
static void check(bool ok, const char* what)
{
    std::printf("  %s  %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++failures;
}

// What the UI does: open the name, map it.
struct Mapping
{
    explicit Mapping(const FrameOutput& out) : bytes(out.getSharedMemorySize())
    {
        handle = OpenFileMappingA(FILE_MAP_READ, FALSE, out.getSharedMemoryName().c_str());
        view = handle ? MapViewOfFile(handle, FILE_MAP_READ, 0, 0, bytes) : nullptr;
    }
    ~Mapping() { if (view) UnmapViewOfFile(view); if (handle) CloseHandle(handle); }
    HANDLE handle = nullptr;
    void*  view = nullptr;
    size_t bytes;
};

// One number in every pixel, which is also the time the picture says it shows.
static void draw(FrameOutput& out, std::uint32_t value)
{
    auto* p = reinterpret_cast<std::uint32_t*>(out.getBackBuffer());
    const int n = out.getWidth() * out.getHeight();
    for (int i = 0; i < n; ++i) p[i] = value;
    out.swapBuffers(value);
}

int main()
{
    FrameOutput out;
    check(out.openPreviewMemory(320, 180, 960, 540), "the engine creates the memory");
    Mapping ui(out);
    check(ui.view != nullptr, "a UI opens it by name");
    if (!ui.view) return 1;
    std::vector<std::uint32_t> to(960 * 540);
    const size_t room = to.size() * 4;
    pv::Picture picture;
    const auto read = [&](std::uint64_t shown) { return pv::read(ui.view, ui.bytes, shown, to.data(), room, picture); };

    check(read(0) == pv::Read::Nothing, "nothing to show before the first picture");
    draw(out, 7);
    check(read(0) == pv::Read::New && picture.width == 320 && picture.height == 180 && picture.stride == 1280
              && picture.format == pv::kFormatBgra8 && picture.seconds == 7 && picture.publishedNs > 0
              && to[0] == 7 && to[320 * 180 - 1] == 7, "the first picture, with its details");
    check(read(picture.frame) == pv::Read::Nothing, "the same picture is not new twice");
    const auto first = picture.frame;
    draw(out, 8); draw(out, 9);
    check(read(first) == pv::Read::New && to[0] == 9, "two pictures between two looks are noticed");

    out.getBackBuffer();   // a picture that is being written, or was given up
    check(read(0) == pv::Read::New && to[0] == 9, "the finished picture stays readable while the next is drawn");

    // Exactly what a size change does to a UI that is not ready for it.
    const auto before = picture.frame;
    const auto name = out.getSharedMemoryName();
    check(out.openPreviewMemory(960, 540, 960, 540) && out.getSharedMemoryName() == name, "a new size, the same memory");
    check(read(0) == pv::Read::Torn, "the old picture is gone, and says so");
    draw(out, 10);
    check(read(before) == pv::Read::New && picture.frame > before && picture.width == 960 && to[960 * 540 - 1] == 10,
          "the first picture of the new size");
    check(pv::read(ui.view, ui.bytes, 0, to.data(), 100, picture) == pv::Read::NotPreviewMemory, "too little room is refused");
    check(pv::read(ui.view, pv::kHeaderBytes, 0, to.data(), room, picture) == pv::Read::NotPreviewMemory,
          "a picture outside the mapping is refused");

    check(out.openPreviewMemory(1920, 1080, 960, 540) && out.getSharedMemoryName() != name, "too big for it: other memory");
    draw(out, 11);
    check(read(0) == pv::Read::New && to[0] == 10, "whoever has the old memory open can still read it");

    // The layout initVideoSharedMemory() promises is unchanged.
    check(out.initSharedMemory("XlethPreviewMemoryTest", 320, 180, 960, 540)
              && out.getSharedMemorySize() == 960 * 540 * 4 * 2 + 64 && !out.hasPreviewMemory(), "the older kind has no header");
    draw(out, 12);
    check(out.getCurrentBufferIndex() == 1 && reinterpret_cast<const std::uint32_t*>(out.getBufferB())[0] == 12,
          "and still says which half is finished");

    // Full speed on both sides, with the size changing under the reader.
    check(out.openPreviewMemory(960, 540, 960, 540), "the engine's own memory again");
    Mapping live(out);
    std::atomic<bool> stop{ false };
    std::thread engine([&] {
        for (std::uint32_t n = 1; !stop; ++n) {
            if (n % 50 == 0) out.openPreviewMemory(n % 100 ? 960 : 480, n % 100 ? 540 : 270, 960, 540);
            draw(out, n);
        }
    });
    long taken = 0, torn = 0, wrong = 0, backwards = 0;
    std::uint64_t shown = 0;
    for (const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(4); std::chrono::steady_clock::now() < end;) {
        const auto got = pv::read(live.view, live.bytes, shown, to.data(), room, picture);
        if (got == pv::Read::Torn) { ++torn; continue; }
        if (got != pv::Read::New) { if (got == pv::Read::NotPreviewMemory) ++wrong; continue; }
        ++taken;
        if (picture.frame <= shown) ++backwards;
        shown = picture.frame;
        const auto n = static_cast<std::uint32_t>(picture.seconds);
        if (picture.width * 540 != picture.height * 960) ++wrong;
        for (std::uint32_t i = 0; i < picture.width * picture.height; ++i)
            if (to[i] != n) { ++wrong; break; }
    }
    stop = true;
    engine.join();
    std::printf("  %ld pictures taken, %ld refused as torn\n", taken, torn);
    check(taken > 100 && wrong == 0 && backwards == 0, "every picture taken is one whole picture");
    check(torn > 0, "the test did provoke torn reads");

    std::printf(failures ? "\n%d FAILED\n" : "\nALL PASS\n", failures);
    return failures ? 1 : 0;
}
