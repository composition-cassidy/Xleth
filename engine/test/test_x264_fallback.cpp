// test_x264_fallback.cpp — libx264 is used when it is picked, in Software mode, and
// when no other H.264 encoder opens; its exports and proxies are real H.264 files
// that play.
//
// The other encoders are made to fail the way they do on a real PC:
//   NVENC            CUDA_VISIBLE_DEVICES=-1 hides the graphics card
//   Media Foundation MFTEnumEx finds nothing, as on a Windows N edition or Wine

#include "ProxyTranscoder.h"
#include "export/FFmpegMuxer.h"
#include "render/GpuDeviceManager.h"
#include "render/RenderVideoDecoder.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <process.h>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

static constexpr int W = 1280, H = 720, FPS = 30, FRAMES = 50, SR = 48000;

static int g_failed = 0;
static void check(bool ok, const std::string& what)
{
    std::printf("  %-4s %s\n", ok ? "ok" : "BAD", what.c_str());
    if (!ok) ++g_failed;
}

// Every frame has its own grey, far enough apart to tell which frame came back.
static int grey(int frame) { return 20 + 4 * frame; }

// "" when the settings could not be opened.
static std::string exportClip(const std::string& path, const std::string& savedEncoder,
                              ExportSettings::VideoMode mode, int frames,
                              ExportSettings::VideoCodec codec = ExportSettings::VideoCodec::H264)
{
    ExportSettings s;
    s.outputPath    = path;
    s.hwEncoderName = savedEncoder;
    s.videoMode     = mode;
    s.videoCodec    = codec;
    s.width = W; s.height = H; s.fpsNum = FPS;
    s.sampleRate    = SR;
    s.fragmentedMP4 = true;   // as OfflineRenderer does
    FFmpegMuxer mux;
    if (!mux.init(s)) return "";
    const std::string encoder = mux.videoEncoderName();

    std::vector<uint8_t> bgra(static_cast<size_t>(W) * H * 4);
    const std::vector<float> silence(SR / FPS, 0.0f);
    const float* ch[2] = { silence.data(), silence.data() };
    for (int f = 0; f < frames; ++f) {
        std::memset(bgra.data(), grey(f), bgra.size());
        // A moving strip along the top, so there is motion to encode.
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < W * 4; ++x) bgra[y * W * 4 + x] = static_cast<uint8_t>(x / 4 + y + f * 8);
        if (!mux.writeVideo(bgra.data(), W * 4, f) ||
            !mux.writeAudio(ch, SR / FPS, static_cast<int64_t>(f) * (SR / FPS))) return "";
    }
    return mux.finalize() ? encoder : "";
}

// x264 signs its streams.
static bool madeByX264(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    const std::string bytes{ std::istreambuf_iterator<char>(f), {} };
    return bytes.find("x264 - core") != std::string::npos;
}

// Decode the whole file in order, as a player does.
static void checkPlaysThrough(const std::string& name, const std::string& path)
{
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0
        || avformat_find_stream_info(fmt, nullptr) < 0) { check(false, name + " opens"); return; }
    const AVCodec* dec = nullptr;
    const int si = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &dec, 0);
    if (si < 0) { check(false, name + " has video"); avformat_close_input(&fmt); return; }
    const AVStream* st = fmt->streams[si];
    check(st->codecpar->codec_id == AV_CODEC_ID_H264, name + " is H.264");

    AVCodecContext* ctx = avcodec_alloc_context3(dec);
    avcodec_parameters_to_context(ctx, st->codecpar);
    ctx->pkt_timebase = st->time_base;
    avcodec_open2(ctx, dec, nullptr);
    AVPacket* pkt = av_packet_alloc();
    AVFrame*  frm = av_frame_alloc();
    int frames = 0, wrongPicture = 0, wrongTime = 0, errors = 0;
    auto take = [&] {
        while (avcodec_receive_frame(ctx, frm) >= 0) {
            const int y = frm->data[0][(frm->height / 2) * frm->linesize[0] + frm->width / 2];
            if (std::abs(y - (16.0 + grey(frames) * 219.0 / 255.0)) > 1.7) ++wrongPicture;
            const double t = frm->best_effort_timestamp * av_q2d(st->time_base);
            if (std::abs(t - frames / double(FPS)) > 0.002) ++wrongTime;
            if (frm->decode_error_flags) ++errors;
            ++frames;
            av_frame_unref(frm);
        }
    };
    while (av_read_frame(fmt, pkt) >= 0) {
        if (pkt->stream_index == si) { if (avcodec_send_packet(ctx, pkt) < 0) ++errors; take(); }
        av_packet_unref(pkt);
    }
    avcodec_send_packet(ctx, nullptr);
    take();
    av_frame_free(&frm);
    av_packet_free(&pkt);
    avcodec_free_context(&ctx);
    avformat_close_input(&fmt);

    check(frames == FRAMES && errors == 0, name + " decodes all " + std::to_string(FRAMES) + " frames (got "
          + std::to_string(frames) + ", " + std::to_string(errors) + " errors)");
    check(wrongPicture == 0, name + " shows the right picture (" + std::to_string(wrongPicture) + " wrong)");
    check(wrongTime == 0, name + " shows it at the right time (" + std::to_string(wrongTime) + " wrong)");
}

// Jump around the file with the decoder the preview and the export use.
static void checkSeeks(const std::string& name, const std::string& path, GpuDeviceManager& gpu)
{
    RenderVideoDecoder dec;
    dec.initHwDevice(gpu.getDevice(), gpu.getContext());
    bool ok = true;
    for (int f : { 0, 1, FRAMES - 1, 7, 30, 29 }) {
        const FrameCacheEntry e = dec.decode(path, f, gpu.getDevice(), gpu.getContext());
        int got = -1;
        if (e.texture) {
            D3D11_TEXTURE2D_DESC d = {};
            e.texture->GetDesc(&d);
            d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.MiscFlags = 0;
            d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ComPtr<ID3D11Texture2D> copy;
            D3D11_MAPPED_SUBRESOURCE m = {};
            if (SUCCEEDED(gpu.getDevice()->CreateTexture2D(&d, nullptr, &copy))) {
                gpu.getContext()->CopyResource(copy.Get(), e.texture.Get());
                if (SUCCEEDED(gpu.getContext()->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &m))) {
                    got = static_cast<const uint8_t*>(m.pData)[(d.Height / 2) * m.RowPitch + (d.Width / 2) * 4];
                    gpu.getContext()->Unmap(copy.Get(), 0);
                }
            }
        }
        if (std::abs(got - grey(f)) >= 2) {
            std::printf("       frame %d: grey %d, expected %d\n", f, got, grey(f));
            ok = false;
        }
    }
    dec.shutdown();
    check(ok, name + " seeks to the right frame in the app's decoder");
}

static void hideMediaFoundationEncoders()
{
    // Never freed: the patch has to survive FFmpeg unloading its own reference.
    HMODULE mf = LoadLibraryW(L"mfplat.dll");
    void* fn = mf ? reinterpret_cast<void*>(GetProcAddress(mf, "MFTEnumEx")) : nullptr;
    if (!fn) return;   // no Media Foundation at all: already failing
    const uint8_t returnFail[] = { 0xB8, 0x05, 0x40, 0x00, 0x80, 0xC3 };   // mov eax, E_FAIL; ret
    DWORD old = 0;
    VirtualProtect(fn, sizeof returnFail, PAGE_EXECUTE_READWRITE, &old);
    std::memcpy(fn, returnFail, sizeof returnFail);
    VirtualProtect(fn, sizeof returnFail, old, &old);
    FlushInstructionCache(GetCurrentProcess(), fn, sizeof returnFail);
}

int main()
{
    using Mode = ExportSettings::VideoMode;
    _putenv_s("CUDA_VISIBLE_DEVICES", "-1");   // before anything loads the NVIDIA driver

    const fs::path dir = fs::temp_directory_path() / ("xleth_test_x264_" + std::to_string(::_getpid()));
    fs::create_directories(dir);
    const std::string movie = (dir / "export.mp4").string();
    const std::string proxy = (dir / "proxy.h264.mov").string();
    const char* savedChoices[] = { "", "h264_nvenc", "libx264" };

    std::printf("Windows' encoder works: libx264 stays out of the way unless it is asked for\n");
    if (exportClip(movie, "", Mode::Auto, FRAMES) != "h264_mf") {
        std::printf("  SKIP: Media Foundation has no H.264 encoder on this PC\n");
    } else {
        for (const char* saved : { "", "h264_nvenc" })
            check(exportClip(movie, saved, Mode::Auto, 1) == "h264_mf", std::string("export, saved encoder '") + saved + "'");
        check(exportClip(movie, "", Mode::Auto, FRAMES) == "h264_mf"
              && ProxyTranscoder::transcodeSourcePreview(movie, proxy, 360, false, nullptr, ProxyCodec::H264)
              && !madeByX264(proxy), "proxy");
    }

    std::printf("libx264 is asked for\n");
    check(exportClip(movie, "libx264", Mode::Auto, FRAMES) == "libx264" && madeByX264(movie), "picked in the encoder menu");
    checkPlaysThrough("picked export", movie);
    for (const char* saved : savedChoices)
        check(exportClip(movie, saved, Mode::Software, FRAMES) == "libx264" && madeByX264(movie),
              std::string("Software mode, saved encoder '") + saved + "'");
    checkPlaysThrough("Software mode export", movie);
    check(exportClip(movie, "libx264", Mode::Hardware, 1) != "libx264", "never in Hardware mode");
    check(exportClip(movie, "libx264", Mode::Auto, 1, ExportSettings::VideoCodec::H265) != "libx264", "never for H.265");
    check(exportClip(movie, "libx264", Mode::Auto, 1, ExportSettings::VideoCodec::AV1) != "libx264", "never for AV1");

    std::printf("Neither NVENC nor Windows' encoder opens\n");
    hideMediaFoundationEncoders();
    for (const char* saved : savedChoices)
        check(exportClip(movie, saved, Mode::Auto, 1) == "libx264", std::string("export, saved encoder '") + saved + "'");
    check(exportClip(movie, "", Mode::Auto, FRAMES) == "libx264" && madeByX264(movie), "export is made by x264");
    check(ProxyTranscoder::preferredCodec() == ProxyCodec::H264, "new proxies are still H.264");
    check(ProxyTranscoder::transcodeSourcePreview(movie, proxy, 360, false, nullptr, ProxyCodec::H264)
          && madeByX264(proxy), "proxy is made by x264");
    checkPlaysThrough("export", movie);
    checkPlaysThrough("proxy", proxy);

    GpuDeviceManager gpu;
    gpu.detectAdapters();
    if (gpu.createDevice()) {
        checkSeeks("export", movie, gpu);
        checkSeeks("proxy", proxy, gpu);
    } else {
        std::printf("  SKIP: no D3D11 device for the app's decoder\n");
    }

    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("%s\n", g_failed ? "FAILED" : "ALL TESTS PASSED");
    std::fflush(stdout);
    std::_Exit(g_failed ? 1 : 0);   // no static teardown: see test_render_decoder
}
