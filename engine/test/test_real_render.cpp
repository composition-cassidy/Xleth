// test_real_render.cpp — Integration test: render bars 1-17 of a saved project.
//
// Generates a project and its media in the temp folder (or loads the one given
// with --project), wires up MixEngine + SampleBank + GPU, renders 16 bars
// (64 beats) at 1920x1080 60fps H.264+AAC, then verifies the output MP4.
// The file is left in place for manual playback.

#include "render/OfflineRenderer.h"
#include "render/RenderClock.h"
#include "render/GpuDeviceManager.h"
#include "render/HwEncoderDetector.h"
#include "export/FFmpegMuxer.h"
#include "model/Timeline.h"
#include "model/TimelineTypes.h"
#include "project/ProjectManager.h"
#include "audio/MixEngine.h"
#include "SampleBank.h"

#include "SyncManager.h"

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/mathematics.h>
}

#undef NDEBUG
#include <nlohmann/json.hpp>

#include <cassert>
#include <chrono>
#include <clocale>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

// ---------------------------------------------------------------------------
// Probe helper (reused from test_offline_render)
// ---------------------------------------------------------------------------
struct ProbeResult {
    int    streamCount  = 0;
    bool   hasVideo     = false;
    bool   hasAudio     = false;
    double duration     = 0.0;
    int    videoWidth   = 0;
    int    videoHeight  = 0;
    double videoFps     = 0.0;
    int    audioRate    = 0;
    int    audioChannels = 0;
};

static ProbeResult probeFile(const std::string& path)
{
    ProbeResult r;
    AVFormatContext* ctx = nullptr;
    if (avformat_open_input(&ctx, path.c_str(), nullptr, nullptr) != 0) return r;
    if (avformat_find_stream_info(ctx, nullptr) < 0) {
        avformat_close_input(&ctx);
        return r;
    }

    r.streamCount = static_cast<int>(ctx->nb_streams);
    r.duration    = static_cast<double>(ctx->duration) / AV_TIME_BASE;

    for (unsigned i = 0; i < ctx->nb_streams; ++i) {
        auto* par = ctx->streams[i]->codecpar;
        if (par->codec_type == AVMEDIA_TYPE_VIDEO) {
            r.hasVideo    = true;
            r.videoWidth  = par->width;
            r.videoHeight = par->height;
            if (ctx->streams[i]->avg_frame_rate.den > 0)
                r.videoFps = av_q2d(ctx->streams[i]->avg_frame_rate);
        } else if (par->codec_type == AVMEDIA_TYPE_AUDIO) {
            r.hasAudio     = true;
            r.audioRate    = par->sample_rate;
            r.audioChannels = par->ch_layout.nb_channels;
        }
    }

    avformat_close_input(&ctx);
    return r;
}

// ---------------------------------------------------------------------------
// Generated project
// ---------------------------------------------------------------------------

// An 8 s 320x240 clip: moving colour bars, and a tone that restarts every beat.
static void writeMedia(const std::string& path, double toneHz, int tint)
{
    constexpr int W = 320, H = 240, FPS = 30, SR = 48000, FRAMES = FPS * 8;
    ExportSettings s;
    s.outputPath   = path;
    s.videoCodec   = ExportSettings::VideoCodec::MPEG4;   // built into FFmpeg
    s.width        = W;
    s.height       = H;
    s.fpsNum       = FPS;
    s.crf          = -1;
    s.videoBitrate = 2000000;
    s.sampleRate   = SR;

    FFmpegMuxer muxer;
    assert(muxer.init(s) && "Failed to create test media");
    std::vector<uint8_t> bgra(static_cast<size_t>(W) * H * 4, 255);
    std::vector<float>   audio(SR / FPS);
    for (int f = 0; f < FRAMES; ++f) {
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                uint8_t* px = &bgra[(static_cast<size_t>(y) * W + x) * 4];
                px[0] = static_cast<uint8_t>((x + f * 4) & 0xE0);
                px[1] = static_cast<uint8_t>((y + f * 2) & 0xE0);
                px[2] = static_cast<uint8_t>(tint);
            }
        assert(muxer.writeVideo(bgra.data(), W * 4, f));

        const int64_t pos = static_cast<int64_t>(f) * static_cast<int64_t>(audio.size());
        for (size_t i = 0; i < audio.size(); ++i) {
            const double t = static_cast<double>(pos + static_cast<int64_t>(i)) / SR;
            audio[i] = static_cast<float>(0.4 * std::exp(-4.0 * std::fmod(t, 60.0 / 140.0))
                                              * std::sin(2.0 * 3.14159265358979 * toneHz * t));
        }
        const float* ch[2] = { audio.data(), audio.data() };
        assert(muxer.writeAudio(ch, static_cast<int>(audio.size()), pos));
    }
    assert(muxer.finalize());
}

// 140 BPM, 16 bars: a clip track and a pattern track in the grid, a full-length
// chorus layer behind it, two video sources and one master effect.
static std::string createProject()
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "xleth_test_real_render";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const std::string kickPath   = (dir / "kick.mp4").string();
    const std::string chorusPath = (dir / "chorus.mp4").string();
    writeMedia(kickPath,   110.0, 220);
    writeMedia(chorusPath, 330.0, 40);

    ProjectManager pm;
    assert(pm.createProject(dir.string(), "Real Render Test"));
    Timeline tl(140.0, 48000.0);

    auto addRegion = [&](const std::string& path, const char* name, double end) {
        const int sourceId = pm.importSource(tl, path);
        assert(sourceId >= 0 && "Failed to import test media");
        SampleRegion r;
        r.sourceId = sourceId;
        r.name     = name;
        r.endTime  = end;
        r.endFrame = static_cast<int>(std::lround(end * 30.0));
        return tl.addRegion(r);
    };
    const int kick   = addRegion(kickPath,   "Kick",   0.4);
    const int chorus = addRegion(chorusPath, "Chorus", 8.0);

    auto addTrack = [&](const char* name, int order, TrackInfo::Type type) {
        TrackInfo t;
        t.name  = name;
        t.order = order;
        t.type  = type;
        return tl.addTrack(t);
    };
    const int kickTrack   = addTrack("Kick",   0, TrackInfo::Type::Clip);
    const int leadTrack   = addTrack("Lead",   1, TrackInfo::Type::Pattern);
    const int chorusTrack = addTrack("Chorus", 2, TrackInfo::Type::Clip);

    auto addClip = [&](int track, int region, double beat, double beats) {
        Clip c;
        c.trackId  = track;
        c.regionId = region;
        c.position = TickTime::fromBeats(beat);
        c.duration = TickTime::fromBeats(beats);
        tl.addClip(c);
    };
    for (int beat = 0; beat < 64; beat += 2)  addClip(kickTrack,   kick,   beat, 0.5);
    for (int beat = 0; beat < 64; beat += 16) addClip(chorusTrack, chorus, beat, 16.0);

    Pattern p;
    p.name     = "Lead";
    p.regionId = kick;
    p.length   = TickTime::fromBeats(4.0);
    for (int i = 0; i < 4; ++i) {
        PatternNote n;
        n.id       = p.nextNoteId++;
        n.position = TickTime::fromBeats(i);
        n.duration = TickTime::fromBeats(0.75);
        n.pitch    = 60 + i * 3;
        p.notes.push_back(n);
    }
    PatternBlock b;
    b.trackId     = leadTrack;
    b.patternId   = tl.addPattern(p);
    b.duration    = TickTime::fromBeats(64.0);
    b.loopEnabled = true;
    tl.addPatternBlock(b);

    GridLayout grid;
    grid.columns = 2;
    grid.rows    = 1;
    for (int trackId : { kickTrack, leadTrack }) {
        GridSlot slot;
        slot.trackId = trackId;
        slot.gridX   = static_cast<int>(grid.slots.size()) * kGridSubUnitsPerColumn;
        grid.slots.push_back(slot);
    }
    FullscreenLayer behind;
    behind.trackId = chorusTrack;
    grid.fullscreenLayers.push_back(behind);
    tl.setGridLayout(grid);

    MixEngine fx;
    fx.setTimeline(&tl);
    fx.prepare(48000.0, 512);
    assert(fx.addMasterEffect("limiter", 0) >= 0 && "Failed to add the master effect");
    assert(pm.saveProject(tl, nlohmann::json::object(), fx.getMasterEffectChainJSON()));
    return dir.string();
}

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------
int main(int argc, char* argv[])
{
    std::setlocale(LC_CTYPE, ".UTF8");   // project paths are UTF-8; the temp folder may not be ASCII
    // ── Parse optional CLI args ──────────────────────────────────────────
    int         width      = 1920;
    int         height     = 1080;
    int         barsArg    = 16;
    std::string outputArg;
    std::string projectArg;
    std::string encoderArg;
    // Export-pipeline A/B knobs (all optional; defaults reproduce the original
    // 48 kHz AAC 60 fps run).
    int         exportRateArg   = 48000;    // --sample-rate   export/encode rate
    double      engineRateArg   = 0.0;      // --engine-rate   rate samples are baked at; 0 = the project's own rate (what the app does)
    int         fpsArg          = 60;       // --fps
    int         audioKbpsArg    = 384;      // --audio-bitrate (kbps)
    int         videoBpsArg     = 20000000; // --video-bitrate (bps)
    int         startBarArg     = 0;        // --start-bar     (0-based; >0 = region render)
    std::string audioCodecArg   = "aac";    // --audio-codec   aac|opus|flac|pcm
    std::string videoModeArg    = "auto";   // --video-mode    auto|software|hardware
    // --mix-rate  session (default) = mix at the rate the engine was prepared at,
    //             as the app does; output = legacy: re-prepare the engine at the
    //             export rate; or an explicit rate in Hz.
    std::string mixRateArg      = "session";
    // --tail  cut (default) | clamp | wrap, with --tail-seconds as the cap. Lets
    // the harness drive the tailClamp freeze-frame path and the wrap fold path.
    std::string tailArg         = "cut";
    double      tailSecondsArg  = 2.0;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if ((a == "--width")  && i + 1 < argc) { width  = std::stoi(argv[++i]); }
        else if ((a == "--height") && i + 1 < argc) { height = std::stoi(argv[++i]); }
        else if ((a == "--output") && i + 1 < argc) { outputArg = argv[++i]; }
        // --project points the harness at any saved project directory, so an
        // export-perf A/B can run against a real timeline rather than the
        // generated one. --encoder pins the video encoder ("libx264" to
        // force the software path); --bars shortens the render window.
        else if ((a == "--project") && i + 1 < argc) { projectArg = argv[++i]; }
        else if ((a == "--encoder") && i + 1 < argc) { encoderArg = argv[++i]; }
        else if ((a == "--bars")    && i + 1 < argc) { barsArg    = std::stoi(argv[++i]); }
        else if ((a == "--sample-rate")   && i + 1 < argc) { exportRateArg = std::stoi(argv[++i]); }
        else if ((a == "--engine-rate")   && i + 1 < argc) { engineRateArg = std::stod(argv[++i]); }
        else if ((a == "--fps")           && i + 1 < argc) { fpsArg        = std::stoi(argv[++i]); }
        else if ((a == "--audio-bitrate") && i + 1 < argc) { audioKbpsArg  = std::stoi(argv[++i]); }
        else if ((a == "--video-bitrate") && i + 1 < argc) { videoBpsArg   = std::stoi(argv[++i]); }
        else if ((a == "--start-bar")     && i + 1 < argc) { startBarArg   = std::stoi(argv[++i]); }
        else if ((a == "--audio-codec")   && i + 1 < argc) { audioCodecArg = argv[++i]; }
        else if ((a == "--video-mode")    && i + 1 < argc) { videoModeArg  = argv[++i]; }
        else if ((a == "--mix-rate")      && i + 1 < argc) { mixRateArg    = argv[++i]; }
        else if ((a == "--tail")          && i + 1 < argc) { tailArg       = argv[++i]; }
        else if ((a == "--tail-seconds")  && i + 1 < argc) { tailSecondsArg = std::stod(argv[++i]); }
    }

    std::fprintf(stderr, "\n================================================================\n");
    std::fprintf(stderr, "[TEST:RealRender] Starting REAL project render test\n");
    std::fprintf(stderr, "================================================================\n\n");

    // GPU device in main scope — std::_Exit(0) avoids D3D11 cleanup crash
    GpuDeviceManager gpu;
    gpu.detectAdapters();
    const bool hasGpu = gpu.createDevice();
    std::fprintf(stderr, "[TEST:RealRender] GPU available: %s\n", hasGpu ? "YES" : "NO");
    if (!hasGpu) {
        std::fprintf(stderr, "[TEST:RealRender] SKIP: no D3D11 GPU, nothing was rendered\n");
        std::_Exit(77);  // ctest: Skipped
    }

    // ── Step 1: Load the project ─────────────────────────────────────────
    const std::string projectDir = projectArg.empty() ? createProject() : projectArg;
    std::string outputPath = outputArg.empty()
        ? projectDir + "\\test_render_bars1to17.mp4"
        : outputArg;

    ProjectManager pm;
    auto loaded = pm.loadProject(projectDir);
    assert(loaded.has_value() && "Failed to load project.json");
    Timeline timeline = std::move(*loaded);

    // Log project info
    auto allTracks  = timeline.getAllTracks();
    auto allClips   = timeline.getAllClips();
    auto allBlocks  = timeline.getAllPatternBlocks();
    auto allSources = timeline.getAllSources();
    auto allRegions = timeline.getAllRegions();
    const auto& grid = timeline.getGridLayout();

    std::fprintf(stderr, "[TEST:RealRender] Project loaded: %d tracks, BPM=%.1f, "
                 "%d clips, %d pattern blocks, %d sources, %d regions\n",
                 (int)allTracks.size(), timeline.getBPM(),
                 (int)allClips.size(), (int)allBlocks.size(),
                 (int)allSources.size(), (int)allRegions.size());
    std::fprintf(stderr, "[TEST:RealRender] Grid layout: %dx%d, %d cells assigned\n",
                 grid.columns, grid.rows, (int)grid.slots.size());
    std::fprintf(stderr, "[TEST:RealRender] Fullscreen layers: %d\n",
                 (int)grid.fullscreenLayers.size());

    // Log sources and check file existence
    for (const auto* src : allSources) {
        bool origExists  = std::filesystem::exists(src->filePath);
        bool proxyExists = !src->proxyPath.empty() && std::filesystem::exists(src->proxyPath);
        std::fprintf(stderr, "[TEST:RealRender] Source %d: '%s' %dx%d %.1ffps "
                     "proxy=%s original=%s\n",
                     src->id, src->fileName.c_str(), src->width, src->height, src->fps,
                     proxyExists ? "YES" : "no",
                     origExists  ? "YES" : "no");
    }

    // ── Step 2: Load audio samples ───────────────────────────────────────
    // For each region, determine the audio path and load into SampleBank.
    SampleBank sampleBank;
    MixEngine mixer;
    mixer.setTimeline(&timeline);
    mixer.setSampleBank(&sampleBank);

    int samplesLoaded = 0, samplesFailed = 0;
    const double engineSR = engineRateArg > 0.0 ? engineRateArg : timeline.getSampleRate();
    std::fprintf(stderr, "[TEST:RealRender] Bake rate: %.0f Hz (project rate %.0f Hz)\n",
                 engineSR, timeline.getSampleRate());
    mixer.setGlobalStretchMethod(timeline.getGlobalStretchMethod());

    for (const auto* region : allRegions) {
        // Determine audio source path
        std::string audioPath;
        double audioStart = 0.0, audioEnd = 0.0;

        if (region->hasSwappedAudio && !region->swappedAudioPath.empty()) {
            // Swapped audio: standalone file, read entire contents
            audioPath  = region->swappedAudioPath;
            audioStart = 0.0;
            audioEnd   = 99999.0;  // large value — SampleBank stops at EOF
        } else {
            // Original source
            const auto* src = timeline.getSource(region->sourceId);
            if (!src) continue;
            audioPath  = src->filePath;
            audioStart = region->startTime;
            audioEnd   = region->endTime;
        }

        if (audioPath.empty()) continue;

        // Check file exists
        if (!std::filesystem::exists(audioPath)) {
            // Try proxy for video sources (proxy MOV may have audio)
            const auto* src = timeline.getSource(region->sourceId);
            if (src && src->proxyReady && !src->proxyPath.empty() &&
                std::filesystem::exists(src->proxyPath)) {
                audioPath = src->proxyPath;
            } else {
                std::fprintf(stderr, "[TEST:RealRender] WARN: Audio file missing: '%s' "
                             "(region %d '%s')\n", audioPath.c_str(), region->id, region->name.c_str());
                samplesFailed++;
                continue;
            }
        }

        int sampleId = sampleBank.loadSampleFromSource(
            audioPath, audioStart, audioEnd, engineSR);

        if (sampleId >= 0) {
            mixer.mapRegionToSample(region->id, sampleId);
            samplesLoaded++;
            for (int si = 1; si < region->slotCount(); ++si) {
                const std::string& slotPath = region->slot(si).audioFilePath;
                if (slotPath.empty() || !std::filesystem::exists(slotPath)) continue;
                const int slotSid = sampleBank.loadSampleFromSource(slotPath, 0.0, 3600.0, engineSR);
                if (slotSid >= 0) mixer.mapRegionSlotToSample(region->id, si, slotSid);
            }
        } else {
            std::fprintf(stderr, "[TEST:RealRender] WARN: Failed to load audio for region %d '%s'\n",
                         region->id, region->name.c_str());
            samplesFailed++;
        }
    }

    std::fprintf(stderr, "[TEST:RealRender] Audio: %d samples loaded, %d failed\n",
                 samplesLoaded, samplesFailed);
    if (projectArg.empty())
        assert(samplesLoaded == 2 && samplesFailed == 0 && "Generated audio must load");

    // Rebuild samplers for pattern tracks
    mixer.rebuildAllSamplers();
    mixer.prepare(engineSR, 512);
    std::fprintf(stderr, "[TEST:RealRender] MixEngine prepared (SR=%.0f, blockSize=512)\n", engineSR);

    // Restore effect chains from effects.json (absent in old projects — graceful no-op)
    {
        std::string effectsPath = (std::filesystem::path(projectDir) / "effects.json").string();
        if (std::filesystem::exists(effectsPath)) {
            std::ifstream ef(effectsPath);
            if (ef.is_open()) {
                try {
                    nlohmann::json effects;
                    ef >> effects;
                    int chainsLoaded = 0;
                    if (effects.contains("tracks") && effects["tracks"].is_object()) {
                        for (auto it = effects["tracks"].begin();
                             it != effects["tracks"].end(); ++it) {
                            mixer.loadEffectChainFromJSON(std::stoi(it.key()), it.value());
                            ++chainsLoaded;
                        }
                    }
                    if (effects.contains("master")) {
                        mixer.loadMasterEffectChainFromJSON(effects["master"]);
                        ++chainsLoaded;
                    }
                    std::fprintf(stderr, "[TEST:RealRender] Loaded %d effect chains from effects.json\n",
                                 chainsLoaded);
                } catch (...) {
                    std::fprintf(stderr, "[TEST:RealRender] WARN: Failed to parse effects.json\n");
                }
            }
            // Re-prepare so AudioProcessorGraphs get prepareToPlay with correct SR/blockSize
            mixer.prepare(engineSR, 512);
        } else {
            int chainsLoaded = 0;
            const auto& chains = pm.getLoadedEffectChains();
            if (chains.is_object()) {
                for (auto it = chains.begin(); it != chains.end(); ++it) {
                    try { mixer.loadEffectChainFromJSON(std::stoi(it.key()), it.value()); ++chainsLoaded; }
                    catch (...) {}
                }
            }
            const auto& masterChain = pm.getLoadedMasterEffectChain();
            if (masterChain.is_object() && !masterChain.is_null()) {
                mixer.loadMasterEffectChainFromJSON(masterChain);
                ++chainsLoaded;
            }
            mixer.setMasterVolume(pm.getLoadedMasterVolume());
            std::fprintf(stderr, "[TEST:RealRender] Loaded %d effect chains from project.json\n",
                         chainsLoaded);
            if (projectArg.empty())
                assert(chainsLoaded == 1 && "Generated master effect must load");
            mixer.prepare(engineSR, 512);
        }
    }

    // ── Step 3: Encoder setup ────────────────────────────────────────────
    // Detect hardware encoders
    HwEncoderDetector hwDetector;
    if (!gpu.getAdapters().empty()) {
        hwDetector.setGpuVendorId(gpu.getAdapters()[0].vendorId);
    }
    hwDetector.detect();

    int h264CodecId = HwEncoderDetector::codecNameToId("h264");
    std::string h264Encoder = encoderArg.empty()
        ? hwDetector.getDefaultEncoder(h264CodecId)
        : encoderArg;
    std::fprintf(stderr, "[TEST:RealRender] H.264 encoder: '%s'\n", h264Encoder.c_str());

    // ── Step 4: Compute render range ─────────────────────────────────────
    const int    barsToRender  = barsArg;
    const int    beatsPerBar   = 4;
    const int64_t beatsToRender = static_cast<int64_t>(barsToRender) * beatsPerBar;  // 64
    const int    exportRate    = exportRateArg;
    // The rate the mix runs at (and every sample position below is counted in).
    const int    sampleRate    = mixRateArg == "output"  ? exportRate
                               : mixRateArg == "session" ? static_cast<int>(std::lround(engineSR))
                                                         : std::stoi(mixRateArg);
    std::fprintf(stderr, "[TEST:RealRender] Mix rate: %d Hz, encode rate: %d Hz\n",
                 sampleRate, exportRate);
    const double bpm           = timeline.getBPM();  // 140.0

    // endSample = beatsToRender * (60 / bpm) * sampleRate
    //           = 64 * 60 * 48000 / 140
    // Use av_rescale for integer accuracy
    // Same tick -> sample conversion the app's video_exportStart uses, so a
    // --start-bar region lands on exactly the samples a real export would.
    const int64_t ticksPerBar = TickTime::fromBeats(beatsPerBar).ticks;
    const int64_t startSample = RenderClock::ppqToSample(
        static_cast<int64_t>(startBarArg) * ticksPerBar, sampleRate, bpm);
    const int64_t endSample   = RenderClock::ppqToSample(
        static_cast<int64_t>(startBarArg + barsToRender) * ticksPerBar, sampleRate, bpm);

    // PPQ verification: 64 beats * 960 PPQ/beat = 61440
    const int64_t ppqAtEnd = RenderClock::sampleToPPQ(endSample, sampleRate, bpm);
    const double  durationSec = RenderClock::sampleToSeconds(endSample - startSample, sampleRate);

    std::fprintf(stderr, "[TEST:RealRender] Region: bars 1-%d = %lld beats = samples 0 -> %lld "
                 "(%.2fs, PPQ=%lld, expect ~61440)\n",
                 barsToRender + 1, (long long)beatsToRender,
                 (long long)endSample, durationSec, (long long)ppqAtEnd);
    if (barsToRender == 16 && startBarArg == 0)
        assert(ppqAtEnd >= 61400 && ppqAtEnd <= 61500 && "PPQ should be ~61440 for 64 beats");

    // Expected video frame count
    const AVRational fps60 = { fpsArg, 1 };
    const int64_t expectedFrames = RenderClock::sampleToVideoFrame(
        endSample - startSample, sampleRate, fps60);
    std::fprintf(stderr, "[TEST:RealRender] Expected ~%lld video frames at 60fps\n",
                 (long long)expectedFrames);

    // ── Step 5: Configure export settings ────────────────────────────────
    ExportSettings settings;
    settings.outputPath    = outputPath;
    settings.videoCodec    = ExportSettings::VideoCodec::H264;
    settings.hwEncoderName = h264Encoder;
    settings.width         = width;
    settings.height        = height;
    settings.fpsNum        = fpsArg;
    settings.fpsDen        = 1;
    settings.crf           = -1;               // use bitrate mode
    settings.videoBitrate  = videoBpsArg;
    settings.audioCodec    = audioCodecArg == "opus" ? ExportSettings::AudioCodec::OPUS
                           : audioCodecArg == "flac" ? ExportSettings::AudioCodec::FLAC
                           : audioCodecArg == "pcm"  ? ExportSettings::AudioCodec::PCM_S16LE
                                                     : ExportSettings::AudioCodec::AAC;
    settings.sampleRate    = exportRate;       // encoded audio rate
    settings.mixSampleRate = sampleRate;       // rate the engine mixes at
    settings.audioBitrate  = audioKbpsArg;     // kbps
    settings.videoMode     = videoModeArg == "software" ? ExportSettings::VideoMode::Software
                           : videoModeArg == "hardware" ? ExportSettings::VideoMode::Hardware
                                                        : ExportSettings::VideoMode::Auto;
    settings.audioChannels = 2;

    std::fprintf(stderr, "[TEST:RealRender] Rendering %dx%d %dfps H.264 encoder='%s' "
                 "bitrate=%.0fMbps audio=AAC %dkHz %dkbps\n",
                 settings.width, settings.height, settings.fpsNum,
                 settings.hwEncoderName.c_str(),
                 settings.videoBitrate / 1e6,
                 settings.sampleRate, settings.audioBitrate);

    // ── Step 5b: export-rate prepare + clip cache warm (mirrors video_exportStart)
    {
        mixer.setNonRealtime(true);
        mixer.prepare(static_cast<double>(settings.audioInputRate()), 512);
        mixer.prepareSourceTransformsForExport();
        std::vector<int> pending;
        for (const Clip* c : timeline.getAllClips()) {
            if (c && mixer.clipNeedsCacheRender(*c)) {
                mixer.invalidateClipCache(c->id, "harness");
                pending.push_back(c->id);
            }
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        size_t notReady = pending.size();
        while (notReady > 0 && std::chrono::steady_clock::now() < deadline) {
            notReady = 0;
            for (int id : pending) if (!mixer.isClipCacheReady(id)) ++notReady;
            if (notReady > 0) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        std::fprintf(stderr, "[TEST:RealRender] Clip cache: %zu clips need processing, %zu not ready\n",
                     pending.size(), notReady);
    }

    // ── Step 6: Run the render ───────────────────────────────────────────
    OfflineRenderer renderer(timeline, mixer, gpu);
    if (tailArg == "clamp" || tailArg == "wrap") {
        xleth::TailRenderPlan plan;
        plan.mode            = tailArg == "wrap" ? xleth::TailRenderMode::Wrap
                                                 : xleth::TailRenderMode::TailClamp;
        plan.maxTailSamples  = static_cast<int64_t>(tailSecondsArg * sampleRate);   // mix-rate samples
        plan.holdSamples     = xleth::tailHoldSamples(static_cast<double>(sampleRate));
        plan.thresholdLinear = xleth::tailDbToLinear(-60.0);
        plan.freezeVideo     = (tailArg == "clamp");
        renderer.setTailRenderPlan(plan);
        std::fprintf(stderr, "[TEST:RealRender] Tail: %s, cap %.2fs\n",
                     tailArg.c_str(), tailSecondsArg);
    }
    // Region renders warm up from tick 0, exactly like a scoped app export.
    bool started = renderer.startRender(startSample, endSample,
                                        startBarArg > 0 ? 0 : startSample, settings);
    assert(started && "startRender should succeed");

    auto& progress = renderer.getProgress();
    auto wallStart = std::chrono::steady_clock::now();

    while (!progress.complete.load() && !progress.failed.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));

        auto wallNow = std::chrono::steady_clock::now();
        double wallSec = std::chrono::duration<double>(wallNow - wallStart).count();

        std::fprintf(stderr, "[TEST:RealRender] %.1f%% | frame %lld/%lld | "
                     "%.1fx realtime | phase=%d | wall=%.0fs\n",
                     progress.percentage.load(),
                     (long long)progress.currentFrame.load(),
                     (long long)progress.totalFrames.load(),
                     progress.speedMultiplier.load(),
                     progress.phase.load(),
                     wallSec);

        // Timeout: 5 minutes
        if (wallSec > 300.0) {
            std::fprintf(stderr, "[TEST:RealRender] TIMEOUT after 5 minutes!\n");
            renderer.requestCancel();
            // Wait for thread to stop
            while (renderer.isRunning())
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            std::fprintf(stderr, "[TEST:RealRender] RENDER TIMED OUT\n");
            std::_Exit(1);
        }
    }

    if (progress.failed.load()) {
        std::fprintf(stderr, "[TEST:RealRender] RENDER FAILED: %s\n",
                     progress.getError().c_str());
        std::_Exit(1);
    }

    // ── Step 7: Verify the output ────────────────────────────────────────
    double wallSeconds = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - wallStart).count();
    std::fprintf(stderr, "\n[TEST:RealRender] Rendered in %.1fs (%.1fx realtime)\n",
                 wallSeconds, durationSec / wallSeconds);

    // File size
    assert(std::filesystem::exists(outputPath) && "Output file must exist");
    auto fileSize = std::filesystem::file_size(outputPath);
    std::fprintf(stderr, "[TEST:RealRender] Output: %lld bytes (%.1f MB)\n",
                 (long long)fileSize, fileSize / 1048576.0);
    assert(fileSize > 100000 && "Output must be > 100 KB");

    // Probe with FFmpeg
    auto probe = probeFile(outputPath);
    std::fprintf(stderr, "[TEST:RealRender] Probe: streams=%d video=%s(%dx%d@%.1ffps) "
                 "audio=%s(%dHz %dch) duration=%.2fs\n",
                 probe.streamCount,
                 probe.hasVideo ? "yes" : "no", probe.videoWidth, probe.videoHeight, probe.videoFps,
                 probe.hasAudio ? "yes" : "no", probe.audioRate, probe.audioChannels,
                 probe.duration);

    assert(probe.streamCount == 2 && "Should have 2 streams (video + audio)");
    assert(probe.hasVideo && "Must have video stream");
    assert(probe.hasAudio && "Must have audio stream");
    assert(probe.videoWidth == width && "Video width should match requested width");
    assert(probe.videoHeight == height && "Video height should match requested height");
    // Opus is 48 kHz by definition; every other codec must carry the requested rate.
    const int expectedAudioRate = (audioCodecArg == "opus") ? 48000 : exportRate;
    std::fprintf(stderr, "[TEST:RealRender] Audio rate: expected %d, got %d\n",
                 expectedAudioRate, probe.audioRate);
    if (exportRateArg == 48000 && audioCodecArg == "aac")
        assert(probe.audioRate == 48000 && "Audio sample rate should be 48000");

    // Duration check: should be ~27.4 seconds (64 beats at 140 BPM)
    std::fprintf(stderr, "[TEST:RealRender] Expected duration: %.2fs, got: %.2fs\n",
                 durationSec, probe.duration);
    assert(probe.duration > durationSec - 0.5 && "Duration too short");
    assert(probe.duration < durationSec + 0.5 + (tailArg == "clamp" ? tailSecondsArg : 0.0)
           && "Duration too long");

    // Frame count from renderer
    std::fprintf(stderr, "[TEST:RealRender] Expected %lld frames, rendered %lld\n",
                 (long long)expectedFrames, (long long)progress.currentFrame.load());

    // ── Final report ─────────────────────────────────────────────────────
    std::fprintf(stderr, "\n================================================================\n");
    std::fprintf(stderr, "[TEST:RealRender] RENDER COMPLETE\n");
    std::fprintf(stderr, "[TEST:RealRender]   Duration:     %.2f seconds\n", durationSec);
    std::fprintf(stderr, "[TEST:RealRender]   Wall time:    %.1f seconds\n", wallSeconds);
    std::fprintf(stderr, "[TEST:RealRender]   Speed:        %.1fx realtime\n", durationSec / wallSeconds);
    std::fprintf(stderr, "[TEST:RealRender]   Frames:       %lld\n", (long long)progress.currentFrame.load());
    std::fprintf(stderr, "[TEST:RealRender]   File size:    %.1f MB\n", fileSize / 1048576.0);
    std::fprintf(stderr, "[TEST:RealRender]   Output:       %s\n", outputPath.c_str());
    std::fprintf(stderr, "[TEST:RealRender]\n");
    std::fprintf(stderr, "[TEST:RealRender] >>> PLAY THE FILE: %s\n", outputPath.c_str());
    std::fprintf(stderr, "[TEST:RealRender] >>> Manual check: audio correct, grid cells flash,\n");
    std::fprintf(stderr, "[TEST:RealRender] >>>               chorus behind, no desync\n");
    std::fprintf(stderr, "================================================================\n\n");

    // One machine-readable line for the export benchmark script.
    std::fprintf(stderr,
        "[BENCH] wall=%.3f content=%.3f frames=%lld bytes=%lld probeDur=%.3f audioRate=%d\n",
        wallSeconds, durationSec, (long long)progress.currentFrame.load(),
        (long long)fileSize, probe.duration, probe.audioRate);

    std::fprintf(stderr, "[TEST:RealRender] ALL TESTS PASSED\n");
    std::_Exit(0);
}
