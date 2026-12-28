// test_master_fx.cpp — direct D3D11 validation of the master video channel.

#include "render/GridCompositor.h"
#include "render/GpuDeviceManager.h"
#include "render/FrameCache.h"
#include "render/MasterFxRenderer.h"

// Force assert even in Release builds (NDEBUG is defined).
#undef NDEBUG
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {

struct Color {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
};

constexpr int kWidth = 64;
constexpr int kHeight = 32;

void fillTarget(ID3D11DeviceContext* context,
                ID3D11RenderTargetView* rtv,
                const Color& color)
{
    ID3D11RenderTargetView* target = rtv;
    context->OMSetRenderTargets(1, &target, nullptr);
    const float clear[4] = {
        static_cast<float>(color.r) / 255.0f,
        static_cast<float>(color.g) / 255.0f,
        static_cast<float>(color.b) / 255.0f,
        static_cast<float>(color.a) / 255.0f,
    };
    context->ClearRenderTargetView(rtv, clear);
}

Color pixelAt(const ReadbackBuffer& buffer, int x, int y)
{
    assert(buffer.valid);
    assert(x >= 0 && x < buffer.width);
    assert(y >= 0 && y < buffer.height);
    const uint8_t* bgra = buffer.pixels.data()
        + static_cast<size_t>(y) * buffer.stride
        + static_cast<size_t>(x) * 4;
    return { bgra[2], bgra[1], bgra[0], bgra[3] };
}

bool channelNear(uint8_t actual, uint8_t expected, int tolerance)
{
    return std::abs(static_cast<int>(actual) - static_cast<int>(expected)) <= tolerance;
}

bool colorNear(const Color& actual, const Color& expected, int tolerance)
{
    return channelNear(actual.r, expected.r, tolerance)
        && channelNear(actual.g, expected.g, tolerance)
        && channelNear(actual.b, expected.b, tolerance)
        && channelNear(actual.a, expected.a, tolerance);
}

void assertEveryPixel(const ReadbackBuffer& buffer,
                      const Color& expected,
                      int tolerance)
{
    assert(buffer.valid);
    assert(buffer.width == kWidth && buffer.height == kHeight);
    for (int y = 0; y < buffer.height; ++y) {
        for (int x = 0; x < buffer.width; ++x) {
            const Color actual = pixelAt(buffer, x, y);
            if (!colorNear(actual, expected, tolerance)) {
                std::fprintf(stderr,
                    "[TEST:MasterFx] pixel (%d,%d) = (%u,%u,%u,%u), "
                    "expected (%u,%u,%u,%u) +/- %d\n",
                    x, y, actual.r, actual.g, actual.b, actual.a,
                    expected.r, expected.g, expected.b, expected.a, tolerance);
                assert(false && "output pixel mismatch");
            }
        }
    }
}

Color channelAverage(const Color& a, const Color& b)
{
    return {
        static_cast<uint8_t>((static_cast<int>(a.r) + b.r + 1) / 2),
        static_cast<uint8_t>((static_cast<int>(a.g) + b.g + 1) / 2),
        static_cast<uint8_t>((static_cast<int>(a.b) + b.b + 1) / 2),
        static_cast<uint8_t>((static_cast<int>(a.a) + b.a + 1) / 2),
    };
}

FrameCacheEntry makePatternEntry(ID3D11Device* device, int w, int h)
{
    constexpr Color colors[] = {
        {240, 30, 30, 255}, {30, 220, 60, 255},
        {30, 80, 230, 255}, {230, 210, 30, 255},
    };
    std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 4);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const Color& c = colors[std::min(3, x * 4 / w)];
            const size_t i = (static_cast<size_t>(y) * w + x) * 4;
            pixels[i + 0] = c.b;
            pixels[i + 1] = c.g;
            pixels[i + 2] = c.r;
            pixels[i + 3] = c.a;
        }
    }
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = (UINT)w; desc.Height = (UINT)h;
    desc.MipLevels = 1; desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init = {};
    init.pSysMem = pixels.data();
    init.SysMemPitch = (UINT)(w * 4);

    FrameCacheEntry entry;
    assert(SUCCEEDED(device->CreateTexture2D(&desc, &init, &entry.texture)));
    assert(SUCCEEDED(device->CreateShaderResourceView(entry.texture.Get(), nullptr, &entry.srv)));
    entry.width = w; entry.height = h;
    entry.memorySizeBytes = static_cast<size_t>(w) * h * 4;
    return entry;
}

// FNV-1a over the tightly-packed pixel region (ignore stride padding so two
// readbacks from the same target hash identically iff their content matches).
uint64_t hashBuffer(const ReadbackBuffer& b)
{
    assert(b.valid);
    uint64_t h = 1469598103934665603ULL;
    for (int y = 0; y < b.height; ++y) {
        const uint8_t* row = b.pixels.data() + static_cast<size_t>(y) * b.stride;
        for (int x = 0; x < b.width * 4; ++x) {
            h ^= row[x];
            h *= 1099511628211ULL;
        }
    }
    return h;
}

} // namespace

int main()
{
    std::fprintf(stderr, "[TEST:MasterFx] Starting GPU test\n");

    GpuDeviceManager gpu;
    if (!gpu.detectAdapters()) {
        std::fprintf(stderr, "[TEST:MasterFx] SKIP: no DXGI adapter\n");
        return 77;  // ctest: Skipped
    }
    if (!gpu.createDevice()) {
        std::fprintf(stderr, "[TEST:MasterFx] SKIP: D3D11 device creation failed\n");
        return 77;  // ctest: Skipped
    }

    ID3D11Device* device = gpu.getDevice();
    ID3D11DeviceContext* context = gpu.getContext();
    assert(device && context);

    GridCompositor compositor;
    assert(compositor.init(device, context, kWidth, kHeight));

    RTPool::RTPair& targets = compositor.acquireMasterFxTargets();
    assert(targets.rtvA && targets.rtvB && targets.srvA && targets.srvB);
    assert(targets.width == kWidth && targets.height == kHeight);

    constexpr Color colorA{ 40, 80, 200, 255 };
    constexpr Color colorB{ 220, 160, 20, 255 };
    static_assert(colorA.r != colorB.r && colorA.g != colorB.g && colorA.b != colorB.b);

    fillTarget(context, targets.rtvA.Get(), colorA);
    fillTarget(context, targets.rtvB.Get(), colorB);

    compositor.masterFxPass(targets.srvA.Get(), targets.srvB.Get(), 0, 0.0f);
    assertEveryPixel(compositor.readback(), colorA, 0);

    compositor.masterFxPass(targets.srvA.Get(), targets.srvB.Get(), 0, 1.0f);
    assertEveryPixel(compositor.readback(), colorB, 0);

    compositor.masterFxPass(targets.srvA.Get(), targets.srvB.Get(), 0, 0.5f);
    assertEveryPixel(compositor.readback(), channelAverage(colorA, colorB), 1);

    // Master video channel: an effect drawn over the frame already in the
    // readback target, by its keyed Intensity. Dip to black: 0 = untouched,
    // 0.5 = half way to black, 1 = black.
    {
        MasterFx dip;
        dip.params.type = SnapshotTransition::Type::OutThenIn;
        FxKey k0, k1;
        k0.pos = 0.0;    k0.value = 0.0;  k0.interp = xleth::keycurve::Interp::Linear;
        k1.pos = 960.0;  k1.value = 1.0;  k1.interp = xleth::keycurve::Interp::Hold;
        dip.keys = { k0, k1 };
        compileMasterFx(dip);
        const std::vector<MasterFx> channel{ dip };
        const auto frameA = [&] {
            fillTarget(context, targets.rtvA.Get(), colorA);
            compositor.masterFxPass(targets.srvA.Get(), targets.srvB.Get(), 0, 0.0f);
        };
        assert(xleth::resolveMasterFx(channel, 0.0).empty());
        frameA();
        xleth::renderMasterFx(xleth::resolveMasterFx(channel, 0.0), compositor);
        assertEveryPixel(compositor.readback(), colorA, 0);
        frameA();
        xleth::renderMasterFx(xleth::resolveMasterFx(channel, 480.0), compositor);
        assertEveryPixel(compositor.readback(), Color{ 20, 40, 100, 255 }, 1);
        frameA();
        xleth::renderMasterFx(xleth::resolveMasterFx(channel, 960.0), compositor);
        assertEveryPixel(compositor.readback(), Color{ 0, 0, 0, 255 }, 0);
        std::vector<MasterFx> off = channel;
        off[0].enabled = false;
        assert(xleth::resolveMasterFx(off, 960.0).empty());
        fillTarget(context, targets.rtvA.Get(), colorA);   // the pass used A as its scratch
        std::fprintf(stderr, "[TEST:MasterFx] master video channel OK\n");
    }

    constexpr float kPi = 3.14159265358979323846f;
    auto pass = [&](ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b,
                    int mode, float progress, float angle = 0.0f, float zoom = 0.12f,
                    int pixelateBlock = 32, float glitch = 0.65f,
                    int glitchBlock = 24, float blur = 16.0f,
                    float displacement = 0.06f, float displacementScale = 6.0f,
                    int seed = 0) {
        compositor.masterFxPass(a, b, mode, progress, angle, zoom,
                                pixelateBlock, glitch, glitchBlock,
                                blur, displacement, displacementScale, seed);
        return compositor.readback();
    };

    // Every mode has byte-exact shoulders.
    for (int mode : { 0, 4, 6, 8, 9, 10, 11 }) {
        assertEveryPixel(pass(targets.srvA.Get(), targets.srvB.Get(), mode, 0.0f), colorA, 0);
        assertEveryPixel(pass(targets.srvA.Get(), targets.srvB.Get(), mode, 1.0f), colorB, 0);
    }

    FrameCacheEntry patternA = makePatternEntry(device, kWidth, kHeight);

    // Zoom amount changes geometry when the source contains spatial detail.
    const uint64_t nativeZoomHash = hashBuffer(pass(
        patternA.srv.Get(), patternA.srv.Get(), 4, 0.5f, 0.0f, 0.0f));
    const uint64_t strongZoomHash = hashBuffer(pass(
        patternA.srv.Get(), patternA.srv.Get(), 4, 0.5f, 0.0f, 0.30f));
    assert(nativeZoomHash != strongZoomHash && "Zoom amount must alter patterned geometry");

    // Out-Then-In lands on exact opaque black at the fixed pin.
    constexpr Color opaqueBlack{0, 0, 0, 255};
    assertEveryPixel(pass(targets.srvA.Get(), targets.srvB.Get(), 6, 0.5f), opaqueBlack, 0);

    // Pixelate, blur, glitch, and displacement all alter patterned geometry.
    const uint64_t unmodifiedPatternHash = hashBuffer(pass(
        patternA.srv.Get(), patternA.srv.Get(), 0, 0.5f));
    const uint64_t pixelatedHash = hashBuffer(pass(
        patternA.srv.Get(), patternA.srv.Get(), 8, 0.5f,
        0.0f, 0.12f, 48));
    assert(pixelatedHash != unmodifiedPatternHash && "Pixelate must quantize patterned UVs");

    const uint64_t glitchHash1 = hashBuffer(pass(
        patternA.srv.Get(), patternA.srv.Get(), 9, 0.5f,
        0.0f, 0.12f, 32, 0.9f, 16, 16.0f,
        0.06f, 6.0f, 7));
    const uint64_t glitchHash2 = hashBuffer(pass(
        patternA.srv.Get(), patternA.srv.Get(), 9, 0.5f,
        0.0f, 0.12f, 32, 0.9f, 16, 16.0f,
        0.06f, 6.0f, 7));
    const uint64_t alternateGlitchHash = hashBuffer(pass(
        patternA.srv.Get(), patternA.srv.Get(), 9, 0.5f,
        0.0f, 0.12f, 32, 0.9f, 16, 16.0f,
        0.06f, 6.0f, 91));
    assert(glitchHash1 == glitchHash2 && "Glitch must be deterministic for a fixed seed");
    assert(glitchHash1 != alternateGlitchHash && "Glitch seed must change its pattern");

    const uint64_t blurredHash = hashBuffer(pass(
        patternA.srv.Get(), patternA.srv.Get(), 10, 0.5f,
        kPi / 4.0f, 0.12f, 32, 0.65f, 24, 32.0f));
    assert(blurredHash != unmodifiedPatternHash && "Blur Through must blur spatial detail");

    const uint64_t displacementHash1 = hashBuffer(pass(
        patternA.srv.Get(), patternA.srv.Get(), 11, 0.5f,
        0.0f, 0.12f, 32, 0.65f, 24, 16.0f,
        0.15f, 8.0f, 3));
    const uint64_t displacementHash2 = hashBuffer(pass(
        patternA.srv.Get(), patternA.srv.Get(), 11, 0.5f,
        0.0f, 0.12f, 32, 0.65f, 24, 16.0f,
        0.15f, 8.0f, 3));
    assert(displacementHash1 == displacementHash2
           && displacementHash1 != unmodifiedPatternHash
           && "Displacement must be stable and alter patterned geometry");

    compositor.shutdown();
    std::fprintf(stderr, "[TEST:MasterFx] ALL TESTS PASSED\n");
    return EXIT_SUCCESS;
}
