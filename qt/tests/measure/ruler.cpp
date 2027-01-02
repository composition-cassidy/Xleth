// ruler <engine pid> <x> <y> <seconds> <out.json>
// Watches one running engine and the 960x540 screen pixels at x,y, where its preview is shown unscaled. Knows nothing about
// the app that draws it. Reports when each picture was finished in shared memory, when it reached the screen, and every
// screen picture that matches no engine frame bit for bit (torn, blended or changed colours).
// Direct3D is used only to read the screen back. The app under test has none.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "PreviewMemory.h"
#include <d3d11.h>
#include <dxgi1_2.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

constexpr int W = 960, H = 540;
constexpr size_t PIXELS = size_t(W) * H, BYTES = PIXELS * 4;
constexpr int KEEP = 48;  // frames to look back through: 0.8 s at 60 fps

static double ms(int64_t ticks) { static LARGE_INTEGER f = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return q; }(); return 1000.0 * double(ticks) / double(f.QuadPart); }
static int64_t now() { LARGE_INTEGER q; QueryPerformanceCounter(&q); return q.QuadPart; }
[[noreturn]] static void fail(const char *what, long code = 0) { std::fprintf(stderr, "ruler: %s (0x%lx)\n", what, (unsigned long)code); std::exit(1); }

struct Picture { int64_t id = -1; std::vector<uint32_t> px = std::vector<uint32_t>(PIXELS); };
static Picture ring[KEEP];
static std::mutex ringLock;
struct Seen { int64_t finished, shown = 0; };
static std::vector<Seen> seen;  // by id; only pictures that differ from the one before
static int64_t flips = 0, overtaken = 0;  // overtaken: pictures the engine replaced before the ruler had them

// Either kind of preview memory: which picture is the newest, and where it is.
static const xleth::preview::Header *header = nullptr;
static int64_t newest(const uint8_t *view)
{
    return header ? int64_t(header->newest.load(std::memory_order_acquire)) : reinterpret_cast<const std::atomic<int32_t> *>(view + 2 * BYTES)->load(std::memory_order_acquire);
}
static const uint8_t *pixels(const uint8_t *view, int64_t which) { return view + (header ? size_t(header->slot[which % 2].offset) : size_t(which) * BYTES); }

static void watchMemory(const uint8_t *view, std::atomic<bool> &stop)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    int64_t last = newest(view);
    std::vector<uint32_t> raw(PIXELS), copy(PIXELS), before(PIXELS);
    auto take = [&](int64_t half, int64_t at) {
        // Whole only if this half is still the finished one and still holds the same picture afterwards.
        if (header) {
            const auto &slot = header->slot[half % 2];
            const uint32_t sequence = slot.sequence.load(std::memory_order_acquire);
            const bool there = !(sequence & 1) && int64_t(slot.frame) == half;
            if (there) memcpy(raw.data(), pixels(view, half), BYTES);
            std::atomic_thread_fence(std::memory_order_acquire);
            if (!there || slot.sequence.load(std::memory_order_relaxed) != sequence) { if (half) ++overtaken; return; }
        } else {
            do { half = newest(view); memcpy(raw.data(), pixels(view, half), BYTES); } while (newest(view) != half || memcmp(raw.data(), pixels(view, half), BYTES));
        }
        copy = raw;
        for (auto &p : copy) p &= 0xFFFFFF;
        if (!seen.empty() && copy == before) return;
        before = copy;
        const std::lock_guard lock(ringLock);
        Picture &slot = ring[seen.size() % KEEP];
        slot.id = int64_t(seen.size());
        slot.px = copy;
        seen.push_back({at});
    };
    take(last, now());
    while (!stop) {
        LARGE_INTEGER due{.QuadPart = -5000};  // 0.5 ms
        SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
        WaitForSingleObject(timer, INFINITE);
        const int64_t half = newest(view);
        bool same = half == last;  // the flag is one bit: after two quick pictures only the pixels differ. Every 16th row will do
        for (int row = 0; same && !header && row < H; row += 16) same = memcmp(&raw[size_t(row) * W], view + half * BYTES + size_t(row) * W * 4, W * 4) == 0;
        if (same) continue;
        if (header && half > last + 2) overtaken += half - last - 2;
        if (header && half > last + 1) take(half - 1, now());  // two quick ones: the other slot still has the first
        last = half;
        ++flips;
        take(half, now());
    }
}

static std::string spread(std::vector<double> v)
{
    if (v.empty()) return "null";
    std::sort(v.begin(), v.end());
    auto at = [&](double q) { return v[std::min(v.size() - 1, size_t(q * double(v.size())))]; };
    char text[160];
    std::snprintf(text, sizeof text, "{\"n\":%zu,\"p50\":%.2f,\"p99\":%.2f,\"max\":%.2f}", v.size(), at(0.5), at(0.99), v.back());
    return text;
}

int main(int argc, char **argv)
{
    if (argc != 6) fail("usage: ruler <engine pid> <x> <y> <seconds> <out.json>");
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const int x = std::atoi(argv[2]), y = std::atoi(argv[3]);
    const double seconds = std::atof(argv[4]);

    HANDLE map = OpenFileMappingA(FILE_MAP_READ, FALSE, (std::string("XlethFrameBuffer-") + argv[1]).c_str());
    for (int n = 9; !map && n > 0; --n) map = OpenFileMappingA(FILE_MAP_READ, FALSE, (std::string("XlethPreview-") + argv[1] + "-" + std::to_string(n)).c_str());
    const auto *view = map ? static_cast<const uint8_t *>(MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0)) : nullptr;
    if (!view) fail("no preview memory for that engine", long(GetLastError()));
    if (const auto *h = reinterpret_cast<const xleth::preview::Header *>(view); h->magic == xleth::preview::kMagic) header = h;

    IDXGIFactory1 *factory = nullptr;
    CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    IDXGIAdapter1 *adapter = nullptr;
    IDXGIOutput *output = nullptr, *found = nullptr;
    IDXGIAdapter1 *owner = nullptr;
    DXGI_OUTPUT_DESC desc{};
    for (UINT a = 0; !found && factory->EnumAdapters1(a, &adapter) == S_OK; ++a)
        for (UINT o = 0; !found && adapter->EnumOutputs(o, &output) == S_OK; ++o) {
            output->GetDesc(&desc);
            const RECT &r = desc.DesktopCoordinates;
            if (x >= r.left && y >= r.top && x + W <= r.right && y + H <= r.bottom) { found = output; owner = adapter; }
        }
    if (!found) fail("the preview is not whole on one screen");
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    HRESULT hr = D3D11CreateDevice(owner, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context);
    if (FAILED(hr)) fail("no device", hr);
    IDXGIOutput1 *output1 = nullptr;
    found->QueryInterface(&output1);
    IDXGIOutputDuplication *screen = nullptr;
    if (FAILED(hr = output1->DuplicateOutput(device, &screen))) fail("cannot read the screen", hr);
    DXGI_OUTDUPL_DESC duplication{};
    screen->GetDesc(&duplication);
    if (duplication.ModeDesc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) fail("the screen is not 8 bits per colour, turn HDR off", duplication.ModeDesc.Format);
    D3D11_TEXTURE2D_DESC td{W, H, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
    ID3D11Texture2D *staging = nullptr;
    device->CreateTexture2D(&td, nullptr, &staging);

    std::atomic<bool> stop = false;
    std::thread watcher(watchMemory, view, std::ref(stop));
    std::vector<uint32_t> shot(PIXELS);
    std::vector<double> shownGaps, late, screenGaps;
    int64_t lastScreen = 0;
    int64_t current = -1, currentAt = 0, screens = 0, matched = 0, unmatched = 0, torn = 0, missed = 0;
    char note[80] = "";
    const int64_t begun = now();
    while (ms(now() - begun) < seconds * 1000) {
        DXGI_OUTDUPL_FRAME_INFO info{};
        IDXGIResource *resource = nullptr;
        hr = screen->AcquireNextFrame(50, &info, &resource);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) continue;
        if (FAILED(hr)) { stop = true; watcher.join(); fail("lost the screen", hr); }
        if (info.LastPresentTime.QuadPart == 0) { resource->Release(); screen->ReleaseFrame(); continue; }  // only the mouse moved
        if (lastScreen) screenGaps.push_back(ms(info.LastPresentTime.QuadPart - lastScreen));
        lastScreen = info.LastPresentTime.QuadPart;
        if (info.AccumulatedFrames > 1) missed += info.AccumulatedFrames - 1;
        ID3D11Texture2D *texture = nullptr;
        resource->QueryInterface(&texture);
        const D3D11_BOX box{UINT(x - desc.DesktopCoordinates.left), UINT(y - desc.DesktopCoordinates.top), 0,
                            UINT(x - desc.DesktopCoordinates.left + W), UINT(y - desc.DesktopCoordinates.top + H), 1};
        context->CopySubresourceRegion(staging, 0, 0, 0, 0, texture, 0, &box);
        D3D11_MAPPED_SUBRESOURCE m{};
        context->Map(staging, 0, D3D11_MAP_READ, 0, &m);
        for (int row = 0; row < H; ++row) memcpy(&shot[size_t(row) * W], static_cast<const char *>(m.pData) + row * m.RowPitch, W * 4);
        context->Unmap(staging, 0);
        texture->Release();
        resource->Release();
        screen->ReleaseFrame();
        for (auto &p : shot) p &= 0xFFFFFF;
        ++screens;

        int64_t match = -1;
        {
            const std::lock_guard lock(ringLock);
            for (int64_t id = int64_t(seen.size()) - 1, first = std::max<int64_t>(0, int64_t(seen.size()) - KEEP); id >= first && match < 0; --id)
                if (memcmp(ring[id % KEEP].px.data(), shot.data(), BYTES) == 0) match = id;
            if (match >= 0 && match != current) {
                if (!seen[match].shown) seen[match].shown = info.LastPresentTime.QuadPart;
                if (current >= 0) { shownGaps.push_back(ms(info.LastPresentTime.QuadPart - currentAt)); late.push_back(ms(info.LastPresentTime.QuadPart - seen[match].finished)); }
                current = match;
                currentAt = info.LastPresentTime.QuadPart;
            }
        }
        if (match >= 0) { ++matched; continue; }
        {   // Torn: every row is from some engine picture. Otherwise it is a picture the ruler did not catch, or changed colours.
            const std::lock_guard lock(ringLock);
            int rows = 0;
            for (int row = 0; row < H; ++row)
                for (const Picture &p : ring)
                    if (p.id >= 0 && memcmp(&p.px[size_t(row) * W], &shot[size_t(row) * W], W * 4) == 0) { ++rows; break; }
            torn += rows == H;
            std::snprintf(note, sizeof note, "%d of %d rows are in some engine picture", rows, H);
        }
        ++unmatched;
    }
    stop = true;
    watcher.join();

    // A picture with one after it on screen but never on screen itself was dropped.
    int64_t dropped = 0, first = -1;
    for (int64_t id = 0; id < current; ++id) {
        if (seen[id].shown && first < 0) first = id;
        if (first >= 0 && !seen[id].shown) ++dropped;
    }
    std::vector<double> finishedGaps;
    for (size_t i = 2; i < seen.size(); ++i) finishedGaps.push_back(ms(seen[i].finished - seen[i - 1].finished));
    std::string all;  // every gap, so that runs can be put together
    for (double g : shownGaps) { char t[16]; std::snprintf(t, sizeof t, all.empty() ? "%.1f" : ",%.1f", g); all += t; }
    FILE *out = std::fopen(argv[5], "wb");
    if (!out) fail("cannot write the results");
    std::fprintf(out, "{\"seconds\":%.1f,\"flips\":%lld,\"pictures\":%zu,\"dropped\":%lld,\"finishedGapMs\":%s,\"shownGapMs\":%s,\"finishedToScreenMs\":%s,"
                      "\"overtaken\":%lld,\"screenGapMs\":%s,\"screens\":%lld,\"exact\":%lld,\"unmatched\":%lld,\"torn\":%lld,\"lastUnmatched\":\"%s\",\"screensMissedByRuler\":%lld,\"shownGaps\":[%s]}\n",
                 seconds, flips, seen.size(), dropped, spread(finishedGaps).c_str(), spread(shownGaps).c_str(), spread(late).c_str(), overtaken, spread(screenGaps).c_str(), screens, matched, unmatched, torn, note, missed, all.c_str());
    std::fclose(out);
    return 0;
}
