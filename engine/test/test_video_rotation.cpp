// test_video_rotation.cpp: a picture filmed on its side comes out upright, once.
//
// One picture with four coloured corners is saved with each turn a phone writes
// (none, 90, 180, 270), then read back from the original and from every file made
// of it, with GPU decoding on and off. Saving, old projects and the pick of a file
// for a frame are checked too. Needs a D3D11 device and ffmpeg.

#include "FrameCache.h"
#include "ProxyTranscoder.h"
#include "VideoDecoder.h"
#include "model/Timeline.h"
#include "render/FrameCollector.h"
#include "render/GpuDeviceManager.h"
#include "render/RenderVideoDecoder.h"
#include "SyncManager.h"
#include "util/VideoRotation.h"
#include "video/FrameServer.h"
#include "video/GradeFrameSampler.h"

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

static int g_failed = 0, g_checked = 0;
static void ok(bool good, const std::string& what)
{
    ++g_checked;
    if (!good) ++g_failed;
    std::printf("  %s  %s\n", good ? "ok  " : "FAIL", what.c_str());
}

// Corners of the filmed picture, clockwise from the top left: red, green, white, blue.
// Turning it clockwise moves each one on.
static char colourOf(const uint8_t* p, bool bgr)
{
    const bool r = p[bgr ? 2 : 0] > 150, g = p[1] > 150, b = p[bgr ? 0 : 2] > 150;
    return r && g && b ? 'W' : r && !g && !b ? 'R' : g && !r && !b ? 'G' : b && !r && !g ? 'B' : '?';
}
static std::string corners(const uint8_t* px, int w, int h, int stride, int bpp, bool bgr)
{
    const auto at = [&](int qx, int qy) { return colourOf(px + (h * qy / 4) * stride + (w * qx / 4) * bpp, bgr); };
    return { at(1, 1), at(3, 1), at(3, 3), at(1, 3) };
}
static std::string upright(int rotation)
{
    std::string s = "RGWB";
    for (int i = 0; i < rotation; i += 90) s = s.back() + s.substr(0, 3);
    return s;
}

static std::vector<uint8_t> pixels(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* tex, int& w, int& h)
{
    D3D11_TEXTURE2D_DESC d = {};
    tex->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    D3D11_MAPPED_SUBRESOURCE m = {};
    w = static_cast<int>(d.Width); h = static_cast<int>(d.Height);
    std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4);
    if (FAILED(dev->CreateTexture2D(&d, nullptr, &staging))) return out;
    ctx->CopyResource(staging.Get(), tex);
    if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return out;
    for (int y = 0; y < h; ++y)
        std::memcpy(&out[static_cast<size_t>(y) * w * 4], static_cast<uint8_t*>(m.pData) + y * m.RowPitch, static_cast<size_t>(w) * 4);
    ctx->Unmap(staging.Get(), 0);
    return out;
}

// The turn itself, against the plain definition of it, on a size no tile fits.
static void checkPlanes()
{
    constexpr int w = 71, h = 37;
    std::vector<uint8_t> src(w * h * 2);
    for (int i = 0; i < w * h; ++i) { src[i * 2] = static_cast<uint8_t>(i); src[i * 2 + 1] = static_cast<uint8_t>(i >> 8); }
    for (int rotation : {0, 90, 180, 270})
        for (bool mirrored : {false, true}) {
            const bool q = rotation % 180 != 0;
            const int ow = q ? h : w, oh = q ? w : h;
            std::vector<uint8_t> dst(ow * oh * 2);
            xleth::turnPlane<2>(src.data(), w * 2, w, h, dst.data(), ow * 2, { rotation, mirrored });
            bool same = true;
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    const int mx = mirrored ? w - 1 - x : x;
                    const int dx = rotation == 0 ? mx : rotation == 90 ? h - 1 - y : rotation == 180 ? w - 1 - mx : y;
                    const int dy = rotation == 0 ? y : rotation == 90 ? mx : rotation == 180 ? h - 1 - y : w - 1 - mx;
                    same = same && std::memcmp(&dst[(dy * ow + dx) * 2], &src[(y * w + x) * 2], 2) == 0;
                }
            ok(same, "pixels turned " + std::to_string(rotation) + (mirrored ? " mirrored" : ""));
        }
}

static void checkSaving()
{
    Timeline tl(120.0, 48000.0);
    SourceMedia s;
    s.filePath = "phone.mp4"; s.hasVideo = true; s.width = 1080; s.height = 1920; s.rotation = 90;
    const int id = tl.addSource(s);
    SampleRegion r;
    r.sourceId = id; r.hasSwappedVideo = true; r.swappedVideoPath = "swap.mp4"; r.swappedVideoRotation = 270;
    const int rid = tl.addRegion(r);

    nlohmann::json saved = tl.toJSON();
    Timeline again;
    again.fromJSON(saved);
    ok(again.getSource(id)->rotation == 90 && again.getSource(id)->filmedWidth() == 1920
       && again.getSource(id)->filmedHeight() == 1080, "a source's turn is saved and loaded");
    ok(again.getRegion(rid)->swappedVideoRotation == 270, "a swapped video's turn is saved and loaded");

    nlohmann::json old = saved;
    for (auto& j : old["sources"]) { j.erase("rotation"); j["width"] = 1920; j["height"] = 1080; }
    for (auto& j : old["regions"]) j.erase("swappedVideoRotation");
    Timeline before;
    before.fromJSON(old);
    ok(before.getSource(id)->rotation == -1 && before.getSource(id)->turn() == 0
       && before.getSource(id)->filmedWidth() == 1920, "an old project's source is drawn as filmed");
    ok(before.getRegion(rid)->swappedVideoRotation == 0, "and so is its swapped video");
    ok(!before.toJSON()["sources"][0].contains("rotation"), "saving it again does not give it a turn");

    for (const nlohmann::json& bad : { nlohmann::json(45), nlohmann::json("90"), nlohmann::json(-90),
                                       nlohmann::json(nullptr), nlohmann::json(1e300), nlohmann::json::array({90}) }) {
        saved["sources"][0]["rotation"] = bad;
        again.fromJSON(saved);
        ok(again.getSource(id)->turn() == 0, "a saved turn of " + bad.dump() + " is no turn");
    }
}

// Which turn a frame is asked for with, whatever file it is read from.
static void checkPicks()
{
    const auto pick = [](int rotation, bool proxy, bool swapped) {
        Timeline tl(120.0, 48000.0);
        SourceMedia s;
        s.filePath = "original.mp4"; s.hasVideo = true; s.width = 1080; s.height = 1920; s.fps = 30.0;
        s.duration = 10.0; s.totalFrames = 300; s.rotation = rotation;
        s.previewProxyReady = proxy; s.previewProxyPath = "proxy.mov"; s.previewProxyHeight = 540;
        SampleRegion r;
        r.sourceId = tl.addSource(s); r.endTime = 10.0;
        r.hasSwappedVideo = swapped; r.swappedVideoPath = swapped ? "swap.mp4" : ""; r.swappedVideoRotation = 180;
        const int rid = tl.addRegion(r);
        TrackInfo t;
        const int tid = tl.addTrack(t);
        GridLayout gl;
        FullscreenLayer layer;
        layer.trackId = tid;
        gl.fullscreenLayers.push_back(layer);
        tl.setGridLayout(gl);
        VideoEvent ev{};
        ev.trackId = tid; ev.sourceId = r.sourceId; ev.regionId = rid; ev.durationBeats = 4.0;
        ev.sourceEndTime = 10.0; ev.opacity = 1.0f; ev.width = 1.0f; ev.height = 1.0f;
        FrameCollector collector;
        const auto requests = collector.collectRequests(0, tl, 48000, { 30, 1 }, { ev }, true, 0, false, nullptr, false);
        if (requests.size() != 1) return std::string("no request");
        return requests[0].sourcePath.str() + " " + std::to_string(requests[0].sourcePath.rotation());
    };
    for (const auto& [got, want] : std::vector<std::pair<std::string, std::string>>{
             { pick(90, false, false), "original.mp4 90" }, { pick(90, true, false), "proxy.mov 90" },
             { pick(-1, false, false), "original.mp4 0" },  { pick(-1, true, false), "proxy.mov 0" },
             { pick(90, true, true), "swap.mp4 180" } })
        ok(got == want, "a frame is read from " + want + (got == want ? "" : ", not " + got));
}

static std::string findFfmpeg()
{
    for (const char* c : {"vendor/ffmpeg/bin/ffmpeg.exe", "../vendor/ffmpeg/bin/ffmpeg.exe",
                          "../../vendor/ffmpeg/bin/ffmpeg.exe", "../../../vendor/ffmpeg/bin/ffmpeg.exe"})
        if (fs::exists(c)) return fs::absolute(c).string();
    return std::system("where ffmpeg >nul 2>nul") == 0 ? "ffmpeg" : "";
}

int main()
{
    checkPlanes();
    checkSaving();
    checkPicks();

    GpuDeviceManager gpu;
    gpu.detectAdapters();
    const std::string ffmpeg = findFfmpeg();
    if (!gpu.createDevice() || ffmpeg.empty()) {
        std::printf("SKIP: the rest needs a D3D11 device and ffmpeg\n");
        std::fflush(stdout);
        std::_Exit(g_failed ? 1 : 77);
    }
    ID3D11Device*        dev = gpu.getDevice();
    ID3D11DeviceContext* ctx = gpu.getContext();
    const fs::path dir = fs::temp_directory_path() / ("xleth_test_rotation_" + std::to_string(::_getpid()));
    fs::create_directories(dir);
    const auto file = [&](const std::string& name) { return (dir / name).string(); };
    const auto run = [&](const std::string& args) {
        return std::system(("\"\"" + ffmpeg + "\" -y -loglevel error " + args + "\"").c_str()) == 0;
    };
    // In a picture filter's words: red everywhere, then the other three corners over it.
    const std::string picture = "-f lavfi -i \"color=red:size=640x360:rate=30:duration=0.5,format=rgb24,"
        "drawbox=320:0:320:180:lime:fill,drawbox=320:180:320:180:white:fill,drawbox=0:180:320:180:blue:fill\" ";
    bool made = run(picture + "-pix_fmt yuv420p -c:v libx264 -crf 12 \"" + file("h264.mp4") + "\"")
             && run(picture + "-pix_fmt yuv420p10le -c:v libx265 -crf 12 -x265-params log-level=none -tag:v hvc1 \"" + file("hevc10.mp4") + "\"")
             && run(picture + "-frames:v 1 -q:v 2 \"" + file("photo.jpg") + "\"");
    if (!made) { std::printf("FAIL: ffmpeg could not make the clips\n"); std::_Exit(1); }

    // GPU decode + shader, GPU decode + CPU conversion, CPU decode.
    struct Route { const char* name; RenderVideoDecoder dec; } routes[3];
    routes[0].name = "GPU";
    routes[1].name = "GPU, converted on the CPU";
    routes[2].name = "CPU";
    routes[0].dec.initHwDevice(dev, ctx);
    _putenv_s("XLETH_HW_NV12_GPU", "0");
    routes[1].dec.initHwDevice(dev, ctx);
    _putenv_s("XLETH_HW_NV12_GPU", "");
    _putenv_s("XLETH_HW_D3D11VA", "0");
    routes[2].dec.initHwDevice(dev, ctx);
    _putenv_s("XLETH_HW_D3D11VA", "");

    // turn: the one the frame is asked for with. shown: the one the picture should then have.
    const auto check = [&](const std::string& what, const std::string& path, int turn, int shown, int w, int h) {
        for (Route& r : routes) {
            const FrameCacheEntry e = r.dec.decode({ path, turn }, path.ends_with(".jpg") ? 0 : 3, dev, ctx);
            int gw = 0, gh = 0;
            std::vector<uint8_t> px;
            if (e.texture) px = pixels(dev, ctx, e.texture.Get(), gw, gh);
            const std::string got = px.empty() ? "nothing" : corners(px.data(), gw, gh, gw * 4, 4, true);
            const bool quarter = shown % 180 != 0;
            const bool shape = gw == (quarter ? h : w) && gh == (quarter ? w : h) && e.width == gw && e.height == gh;
            ok(got == upright(shown) && shape, what + ", " + r.name + ": " + got + " " + std::to_string(gw) + "x"
               + std::to_string(gh) + (e.origin == FrameOrigin::HardwareGpu ? " [gpu]" : e.origin == FrameOrigin::HardwareTransfer ? " [transfer]" : " [cpu]"));
            r.dec.closeSource(path);
        }
    };

    FrameCache  cache;
    FrameServer stills(cache);
    int id = 0;
    for (const std::string codec : {"h264", "hevc10", "photo"})
        for (int rotation : {0, 90, 180, 270}) {
            const std::string name = codec + " " + std::to_string(rotation);
            const bool photo = codec == "photo";
            const std::string src = file(codec + std::to_string(rotation) + (photo ? ".jpg" : ".mov"));
            if (photo) {   // EXIF orientation, right after the start marker
                const char o = rotation == 90 ? 6 : rotation == 180 ? 3 : rotation == 270 ? 8 : 1;
                const char exif[] = { '\xFF','\xE1',0,34,'E','x','i','f',0,0,'M','M',0,42,0,0,0,8,0,1,1,18,0,3,0,0,0,1,0,o,0,0,0,0,0,0 };
                std::ifstream in(file("photo.jpg"), std::ios::binary);
                const std::string jpg((std::istreambuf_iterator<char>(in)), {});
                std::ofstream(src, std::ios::binary) << jpg.substr(0, 2) << std::string(exif, sizeof exif) << jpg.substr(2);
            } else if (!run("-display_rotation " + std::to_string((360 - rotation) % 360) + " -i \"" + file(codec + ".mp4") + "\" -c copy \"" + src + "\"")) {
                ok(false, name + ": ffmpeg could not write the turn");
                continue;
            }
            std::printf("%s\n", name.c_str());

            VideoDecoder import;
            const bool opened = import.openUpright(src);
            const bool quarter = rotation % 180 != 0;
            ok(opened && import.getRotation() == rotation && import.getWidth() == (quarter ? 360 : 640)
               && import.getHeight() == (quarter ? 640 : 360), "import reads the turn and the upright size");

            check("original", src, rotation, rotation, 640, 360);
            check("original in an old project", src, 0, 0, 640, 360);
            routes[0].dec.setMaxOutputSize(200, 200); routes[1].dec.setMaxOutputSize(200, 200); routes[2].dec.setMaxOutputSize(200, 200);
            check("original, small preview", src, rotation, rotation, 200, 113);
            for (Route& r : routes) r.dec.setMaxOutputSize(0, 0);

            if (!photo) {
                if (ProxyTranscoder::h264EncoderAvailable()
                    && ProxyTranscoder::transcodeSourcePreview(src, file("p264.mov"), 180, false, nullptr, ProxyCodec::H264))
                    check("H.264 proxy", file("p264.mov"), rotation, rotation, 320, 180);
                ok(ProxyTranscoder::transcodeSourcePreview(src, file("pintra.mov"), 180, false, nullptr, ProxyCodec::Intra), "intra proxy made");
                check("intra proxy", file("pintra.mov"), rotation, rotation, 320, 180);
                ok(ProxyTranscoder::transcodeRange(src, file("pregion.mov"), 0.0, 0.4, 320, 180, nullptr, ProxyCodec::Intra), "region proxy made");
                check("region proxy", file("pregion.mov"), rotation, rotation, 320, 180);

                // For other programs: upright by itself, and not turned again when it comes back.
                const std::string section = file("section.mov");
                ok(ProxyTranscoder::transcodeSectionHQX(src, section, 0.0, 0.4, rotation), "section exported");
                VideoDecoder back;
                ok(back.openUpright(section) && back.getRotation() == 0, "an exported section asks for no turn");
                back.close();
                check("exported section", section, 0, rotation, 640, 360);
            }
            ok(ProxyTranscoder::extractPoster(src, file("poster.jpg")), "poster made");
            check("poster", file("poster.jpg"), rotation, rotation, 640, 360);

            if (photo) continue;   // the engine cannot seek a photo, so it makes no still or sample of one

            if (stills.openSource(++id, src, "", rotation)) {
                const auto jpeg = stills.getFrameJPEG(id, 0.1, 160, 160, 95);
                std::ofstream(file("still.jpg"), std::ios::binary).write(reinterpret_cast<const char*>(jpeg.data()), static_cast<std::streamsize>(jpeg.size()));
                check("still", file("still.jpg"), 0, rotation, 160, 90);
            } else ok(false, "still");

            std::string error, graded;
            xleth::grade::sampleSourceFrames(src, rotation, 0.0, 0.4, 1, 160, 160, [&](const xleth::grade::SampledFrame& f) {
                graded = corners(f.rgb.data(), f.width, f.height, f.width * 3, 3, false) + " " + std::to_string(f.width) + "x" + std::to_string(f.height);
            }, error);
            ok(graded == upright(rotation) + (quarter ? " 90x160" : " 160x90"), "Color Grade sample: " + graded);
        }

    for (Route& r : routes) r.dec.shutdown();
    stills.closeAll();
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("\n%d checks, %d failed\n", g_checked, g_failed);
    std::fflush(stdout);
    std::_Exit(g_failed ? 1 : 0);   // no static teardown: see test_render_decoder
}
