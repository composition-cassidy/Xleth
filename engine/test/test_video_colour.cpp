// test_video_colour.cpp — BT.601 / BT.709 colour bars through every decoder.
//
// RGB bars of known values are encoded with a known matrix, range and tag, then
// read back from the original and from every proxy, with D3D11VA on and off. The
// pixel values must be the ones that went in. Posters, stills and the Color Grade
// sampler are checked the same way.
//
//   test_video_colour            checks, exits 1 on a wrong colour
//   test_video_colour --report   prints every number and always exits 0

#include "FrameCache.h"
#include "ProxyTranscoder.h"
#include "VideoDecoder.h"
#include "render/GpuDeviceManager.h"
#include "render/RenderVideoDecoder.h"
#include "video/FrameServer.h"
#include "video/GradeFrameSampler.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <process.h>
#include <string>
#include <vector>

namespace fs = std::filesystem;

// 75 % bars plus a skin tone and an orange, where a wrong matrix is easiest to see.
static const uint8_t kBars[8][3] = {
    {191, 191, 191}, {191, 191, 0}, {0, 191, 191}, {0, 191, 0},
    {191, 0, 191},   {191, 0, 0},   {0, 0, 191},   {224, 172, 140},
};

// Two lossy encodes and an 8-bit round trip stay within 6. The wrong matrix is
// off by 20 or more, the wrong range by 14 or more.
static constexpr double kTolerance = 7.0;

static bool g_report = false;
static int  g_failed = 0, g_checked = 0;

static void verdict(const std::string& what, double err)
{
    const bool ok = err >= 0.0 && err <= kTolerance;
    ++g_checked;
    if (!ok) ++g_failed;
    std::printf("  %-4s %-58s max error %6.1f\n", ok ? "ok" : "BAD", what.c_str(), err);
}

// Largest channel error over the middle of each bar.
static double barError(const uint8_t* px, int w, int h, int stride, int bpp, bool bgr)
{
    double worst = 0.0;
    for (int b = 0; b < 8; ++b) {
        const int cx = (2 * b + 1) * w / 16, cy = h / 2;
        double sum[3] = {};
        for (int y = cy - 2; y <= cy + 2; ++y)
            for (int x = cx - 2; x <= cx + 2; ++x)
                for (int c = 0; c < 3; ++c)
                    sum[c] += px[y * stride + x * bpp + (bgr ? 2 - c : c)];
        for (int c = 0; c < 3; ++c)
            worst = std::max(worst, std::abs(sum[c] / 25.0 - kBars[b][c]));
    }
    return worst;
}

static double textureError(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* tex)
{
    D3D11_TEXTURE2D_DESC d = {};
    tex->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags = 0;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    if (FAILED(dev->CreateTexture2D(&d, nullptr, &staging))) return -1.0;
    ctx->CopyResource(staging.Get(), tex);
    D3D11_MAPPED_SUBRESOURCE m = {};
    if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return -1.0;
    const double e = barError(static_cast<const uint8_t*>(m.pData), d.Width, d.Height, m.RowPitch, 4, true);
    ctx->Unmap(staging.Get(), 0);
    return e;
}

struct Case {
    const char* name;
    int         w, h;
    const char* matrix;      // what the pixels really are
    const char* range;       // tv | pc
    int         tag;         // H.273 matrix number written to the file, 0 = leave untagged
    const char* codecArgs;   // encoder and pixel format
    bool        tenBit;
};

static const Case kCases[] = {
    {"1080p BT.709 tagged",            1920, 1080, "bt709",  "tv", 1, "-pix_fmt yuv420p -c:v libx264 -crf 12", false},
    {"1080p BT.709 untagged",          1920, 1080, "bt709",  "tv", 0, "-pix_fmt yuv420p -c:v libx264 -crf 12", false},
    {"1080p BT.601 tagged",            1920, 1080, "bt601",  "tv", 6, "-pix_fmt yuv420p -c:v libx264 -crf 12", false},
    {"480p BT.601 tagged",              854,  480, "bt601",  "tv", 6, "-pix_fmt yuv420p -c:v libx264 -crf 12", false},
    {"480p BT.601 untagged",            854,  480, "bt601",  "tv", 0, "-pix_fmt yuv420p -c:v libx264 -crf 12", false},
    {"480p BT.709 tagged",              854,  480, "bt709",  "tv", 1, "-pix_fmt yuv420p -c:v libx264 -crf 12", false},
    {"1080p BT.709 full range",        1920, 1080, "bt709",  "pc", 1, "-pix_fmt yuvj420p -c:v libx264 -crf 12", false},
    {"1080p BT.709 10-bit HEVC",       1920, 1080, "bt709",  "tv", 1, "-pix_fmt yuv420p10le -c:v libx265 -crf 12 -x265-params log-level=none", true},
    {"480p BT.601 10-bit HEVC",         854,  480, "bt601",  "tv", 6, "-pix_fmt yuv420p10le -c:v libx265 -crf 12 -x265-params log-level=none", true},
    {"1080p BT.2020 10-bit HEVC",      1920, 1080, "bt2020", "tv", 9, "-pix_fmt yuv420p10le -c:v libx265 -crf 12 -x265-params log-level=none", true},
};

static bool makeFixture(const std::string& ffmpeg, const std::string& bars, const std::string& out, const Case& c)
{
    const bool hevc = c.tenBit;
    const std::string prim  = std::to_string(c.tag == 0 ? 2 : c.tag);
    const std::string bsf   = std::string(hevc ? "hevc" : "h264") + "_metadata=colour_primaries=" + prim
        + ":transfer_characteristics=" + (c.tag == 9 ? "14" : prim) + ":matrix_coefficients=" + prim
        + ":video_full_range_flag=" + (std::strcmp(c.range, "pc") == 0 ? "1" : "0");
    const std::string cmd = "\"\"" + ffmpeg + "\" -y -loglevel error -loop 1 -framerate 24 -t 0.5 -i \"" + bars
        + "\" -vf scale=" + std::to_string(c.w) + ":" + std::to_string(c.h)
        + ":flags=neighbor+accurate_rnd+full_chroma_int:in_range=pc:out_color_matrix=" + c.matrix
        + ":out_range=" + c.range + ",setparams=colorspace=unknown:color_primaries=unknown:color_trc=unknown "
        + c.codecArgs + " -bsf:v " + bsf + " \"" + out + "\"\"";
    return std::system(cmd.c_str()) == 0 && fs::exists(out);
}

static std::string findFfmpeg()
{
    for (const char* c : {"vendor/ffmpeg/bin/ffmpeg.exe", "../vendor/ffmpeg/bin/ffmpeg.exe",
                          "../../vendor/ffmpeg/bin/ffmpeg.exe", "../../../vendor/ffmpeg/bin/ffmpeg.exe"})
        if (fs::exists(c)) return fs::absolute(c).string();
    return std::system("where ffmpeg >nul 2>nul") == 0 ? "ffmpeg" : "";
}

int main(int argc, char** argv)
{
    g_report = argc > 1 && std::strcmp(argv[1], "--report") == 0;

    GpuDeviceManager gpu;
    gpu.detectAdapters();
    if (!gpu.createDevice()) { std::printf("SKIP: no D3D11 device\n"); return 77; }
    ID3D11Device*        dev = gpu.getDevice();
    ID3D11DeviceContext* ctx = gpu.getContext();

    const std::string ffmpeg = findFfmpeg();
    if (ffmpeg.empty()) { std::printf("SKIP: no ffmpeg to make the colour bars with\n"); return 77; }

    const fs::path dir = fs::temp_directory_path() / ("xleth_test_colour_" + std::to_string(::_getpid()));
    fs::create_directories(dir);
    const std::string bars = (dir / "bars.ppm").string();
    {
        std::ofstream f(bars, std::ios::binary);
        f << "P6\n8 1\n255\n";
        f.write(reinterpret_cast<const char*>(kBars), sizeof kBars);
    }

    // The three ways a frame reaches a texture: GPU decode + shader, GPU decode +
    // CPU conversion, and D3D11VA off.
    struct Route { const char* name; RenderVideoDecoder dec; } routes[3];
    routes[0].name = "D3D11VA on";
    routes[1].name = "D3D11VA on, CPU convert";
    routes[2].name = "D3D11VA off";
    const bool hw = routes[0].dec.initHwDevice(dev, ctx);
    _putenv_s("XLETH_HW_NV12_GPU", "0");
    routes[1].dec.initHwDevice(dev, ctx);
    _putenv_s("XLETH_HW_NV12_GPU", "");
    _putenv_s("XLETH_HW_D3D11VA", "0");
    routes[2].dec.initHwDevice(dev, ctx);
    _putenv_s("XLETH_HW_D3D11VA", "");
    if (!hw) std::printf("note: no D3D11VA on this PC, every route decodes on the CPU\n");

    auto checkVideo = [&](const std::string& what, const std::string& path) {
        for (Route& r : routes) {
            const FrameCacheEntry e = r.dec.decode(path, 5, dev, ctx);
            const char* origin = !e.texture ? "no frame"
                : e.origin == FrameOrigin::HardwareGpu      ? "GPU"
                : e.origin == FrameOrigin::HardwareTransfer ? "GPU->CPU" : "CPU";
            verdict(what + ", " + r.name + " [" + origin + "]",
                    e.texture ? textureError(dev, ctx, e.texture.Get()) : -1.0);
            r.dec.closeSource(path);
        }
    };

    FrameCache  stillCache;
    FrameServer stills(stillCache);
    int made = 0;
    for (const Case& c : kCases) {
        std::printf("\n%s\n", c.name);
        const std::string stem = "c" + std::to_string(made);
        const std::string src  = (dir / (stem + ".mp4")).string();
        if (!makeFixture(ffmpeg, bars, src, c)) { std::printf("  BAD  ffmpeg could not make the clip\n"); ++g_failed; continue; }
        ++made;

        checkVideo("original", src);

        // Proxies, all below HD so nothing can be guessed from their size.
        const std::string h264  = (dir / (stem + ".h264.mov")).string();
        const std::string mjpeg = (dir / (stem + ".mjpeg.mov")).string();
        const std::string dnx   = (dir / (stem + ".dnx.mov")).string();
        const std::string deep  = (dir / (stem + ".p10.mov")).string();
        if (ProxyTranscoder::h264EncoderAvailable()) {
            if (ProxyTranscoder::transcodeSourcePreview(src, h264, 360, false, nullptr, ProxyCodec::H264))
                checkVideo("H.264 proxy", h264);
            else verdict("H.264 proxy", -1.0);
        } else std::printf("  note: no H.264 encoder on this PC\n");
        if (ProxyTranscoder::transcodeSourcePreview(src, mjpeg, 360, false, nullptr, ProxyCodec::Intra))
            checkVideo("intra proxy", mjpeg);
        else verdict("intra proxy", -1.0);
        if (ProxyTranscoder::transcodeRange(src, dnx, 0.0, 0.5, 640, 360, nullptr, ProxyCodec::Intra))
            checkVideo("intra region proxy", dnx);
        else verdict("intra region proxy", -1.0);
        const std::string section = (dir / (stem + ".hqx.mov")).string();   // sample "Export Video"
        if (ProxyTranscoder::transcodeSectionHQX(src, section, 0.0, 0.5))
            checkVideo("exported section", section);
        else verdict("exported section", -1.0);
        if (c.tenBit) {
            // 480: unchanged size for the 480p case, which swscale handles differently.
            if (ProxyTranscoder::transcodeSourcePreview(src, deep, 480, true))
                checkVideo("10-bit proxy", deep);
            else verdict("10-bit proxy", -1.0);
        }

        // Poster, still and Color Grade frames.
        const std::string poster = (dir / (stem + ".jpg")).string();
        if (ProxyTranscoder::extractPoster(src, poster)) {
            const FrameCacheEntry e = routes[2].dec.decode(poster, 0, dev, ctx);
            verdict("poster", e.texture ? textureError(dev, ctx, e.texture.Get()) : -1.0);
        } else verdict("poster", -1.0);

        double stillErr = -1.0;
        if (stills.openSource(made, src)) {
            const auto jpeg = stills.getFrameJPEG(made, 0.2, 640, 360, 95);
            const std::string p = (dir / (stem + ".still.jpg")).string();
            { std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(jpeg.data()), jpeg.size()); }
            const FrameCacheEntry e = routes[2].dec.decode(p, 0, dev, ctx);
            if (e.texture) stillErr = textureError(dev, ctx, e.texture.Get());
        }
        verdict("still", stillErr);

        double gradeErr = -1.0;
        std::string error;
        xleth::grade::sampleSourceFrames(src, 0, 0.0, 0.4, 1, 320, 180, [&](const xleth::grade::SampledFrame& f) {
            gradeErr = barError(f.rgb.data(), f.width, f.height, f.width * 3, 3, false);
        }, error);
        verdict("Color Grade sample", gradeErr);
    }

    for (Route& r : routes) r.dec.shutdown();
    stills.closeAll();
    std::error_code ec;
    fs::remove_all(dir, ec);

    std::printf("\n%d checks, %d wrong\n", g_checked, g_failed);
    std::fflush(stdout);
    std::_Exit(g_report || g_failed == 0 ? 0 : 1);   // no static teardown: see test_render_decoder
}
