// XlethAddon.cpp — Node-API bridge for the Xleth engine  (Phase 1)
//
// Uses node-addon-api (C++ wrapper around raw host bridge).
// HOST_BRIDGE_DISABLE_CPP_EXCEPTIONS is defined via CMake; functions that can fail
// call JsonApi::Error::New(env, msg).ThrowAsJavaScriptException() and return early.
//
// Threading model:
//   Node.js main thread  — all host bridge exported functions
//   JUCE audio RT thread — AudioEngine callback (no host bridge calls)
//   Video thread         — preview frame pacing at ~60 Hz (no host bridge calls)
//
// Phase 1 additions:
//   • Timeline data model (tracks, clips, regions, sources)
//   • UndoManager — ALL mutations go through execute(Command)
//   • ProjectManager — create / save / load project
//   • MixEngine wired to Timeline + peak meters
//   • Transport seek

// Engine headers — XlethEngineCore only (no GLFW/GLEW/OpenGL anywhere in the tree)
#include "AudioEngine.h"
#include "util/MediaInput.h"
#include "FrameCache.h"
#include "ProxyTranscoder.h"
#include "SampleBank.h"
#include "audio/SampleProcessor.h"
#include "audio/MangleDsp.h"          // MANGLE mode-id validation for jsPatchSlot
#include "SyncManager.h"
#include "render/ArpVideoExpander.h"
#include "render/VideoFlipApplier.h"
#include "render/VideoEventBuilder.h"
#include "Transport.h"
#include "VideoDecoder.h"
#include "video/FrameOutput.h"
#include "video/FrameServer.h"

// Phase 1 — model, commands, project
#include "midi/MidiImporter.h"
#include "model/Timeline.h"
#include "model/TimelineTypes.h"
#include "model/Track.h"
#include "model/ClipSourceAnchor.h"
#include "model/ClipSplit.h"
#include "audio/TrackRouting.h"
#include "util/PerfProbe.h"
#include "commands/ImportMidiCommand.h"
#include "commands/UndoManager.h"
#include "commands/TimelineCommands.h"
#include "model/LensHitPresets.h"
#include "model/ParentMath.h"
#include "commands/QuantizeClipsBatchCommand.h"
#include "commands/AddNotesBatchCommand.h"
#include "commands/AddClipsBatchCommand.h"
#include "commands/ClipBatchCommands.h"
#include "commands/PatternBlockBatchCommands.h"
#include "commands/AutomationBatchCommands.h"
#include "commands/EffectChainCommands.h"
#include "commands/LiveEditCommand.h"
#include "commands/ColorGradeCommands.h"
#include "model/ColorGrade.h"
#include "video/GradeFrameSampler.h"
#include "sandbox/SandboxCore.h"
#include "sandbox/SandboxRenderer.h"
#include "sandbox/SandboxSpectrogram.h"
#include "sandbox/SandboxPitchTrack.h"
#include "import/FscScoreParser.h"
#include "project/ProjectManager.h"
#include "project/ProxyManager.h"
#include "project/RegenerableFiles.h"
#include "export/AudioExporter.h"
#include "audio/WaveformMipmap.h"
#include "dsp/AutoLoopPolicy.h"          // selection-first AUTO loop policy (policy v2 port)
#include "audio/XlethApexEffect.h"
#include "audio/XlethEQEffect.h"
#include "audio/XlethFilterEffect.h"
#include "audio/XlethWaveshaperEffect.h"
#include "audio/SmartBalanceEffect.h"
#include "audio/PluginRegistry.h"
#include "audio/viz/DynamicsVizFrame.h"
#include "audio/viz/DynamicsVizCollector.h"
#include "render/GpuDeviceManager.h"
#include "render/HwEncoderDetector.h"
#include "render/OfflineRenderer.h"
#include "model/TimelineSnapshot.h"
#include "render/RenderScope.h"
// [PreviewUnify] GPU compositor pipeline for unified preview
#include "render/GridCompositor.h"
#include "render/MixEngineDelayResolver.h"
#include "render/VisualFrameDiagnostics.h"  // opt-in pixel-content instrumentation
#include "render/CanvasFit.h"
#include "render/PresentationClockSmoother.h"
#include <algorithm>
#include <optional>
#include "render/FrameCollector.h"
#include "render/FrameCache.h"          // RenderFrameCache
#include "HardwareTier.h"              // preview cache / pool sizing by machine tier
#include "render/SnapshotTransitionRenderer.h"  // snapshot transition preview seam (Slice 3b)
#include "render/LandingRenderer.h"             // landing carry, shared with the export seam
#include "render/RenderVideoDecoder.h"
#include "render/AnimationManager.h"
#include "render/RenderClock.h"
#include "export/FFmpegMuxer.h"       // ExportSettings

#include "export/ExportNaming.h"
#include "XlethDebug.h"

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <psapi.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "XlethEngineService.h"
#include "XlethServiceJsonApi.h"

#include <nlohmann/json.hpp>

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/log.h>
#include <libavutil/pixfmt.h>
#include <libavutil/channel_layout.h>
}

// Shared state and the pieces every handler needs. Must follow the engine and
// Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcHelpers.h"
#include "service/XlethSvcSandbox.h"
#include "service/XlethSvcWaveform.h"
#include "service/XlethSvcAutomation.h"
#include "service/XlethSvcGpuDiag.h"
#include "service/XlethSvcMidi.h"
#include "service/XlethSvcPerf.h"
#include "service/XlethSvcMixer.h"
#include "service/XlethSvcEffects.h"
#include "service/XlethSvcEqWs.h"

using namespace xleth::svc;

// Forward declaration — defined near the plugin scanner code below.
static juce::File getThisModuleDir();

namespace {

// Builds the "pitchTracks" block embedded as a sibling of SandboxCore's own
// "layers" key in the sandboxWorkspace JSON (see Project_Save/Project_SaveAs
// below) so reopening a session does not re-run NSDF analysis. Entries are
// keyed by LAYER id, not sourceBufferId — SampleBank mints a fresh
// sourceBufferId on every real project load (see the sandbox load path's
// three-step rebind note), so a cache keyed by the old id would never hit;
// layerId round-trips verbatim through SandboxCore::fromJson and is what the
// load path re-keys against once each layer's new sourceBufferId is known.
// Defined here, ahead of Project_Save, because this file calls it before the
// anonymous namespace of small sandbox helpers further down is declared.
nlohmann::json buildSandboxPitchTracksJson() {
    nlohmann::json j = nlohmann::json::object();
    j["pitchTrackVersion"] = 1;
    nlohmann::json arr = nlohmann::json::array();
    if (g_sandboxCore && g_sandboxPitchTrack) {
        for (const auto& layer : g_sandboxCore->layers()) {
            if (layer.sourceBufferId < 0) continue;
            const xleth::sandbox::SandboxPitchTrackResult cached =
                g_sandboxPitchTrack->lookup(layer.sourceBufferId);
            if (!cached.valid()) continue;
            nlohmann::json entry = nlohmann::json::object();
            entry["layerId"] = layer.id;
            entry["track"]   = cached.track->toJson();
            arr.push_back(std::move(entry));
        }
    }
    j["tracks"] = std::move(arr);
    return j;
}

// The drag preview writes the live model outside UndoManager, so it publishes
// the audio thread's timeline copy itself (see MixEngine::refreshTimelineSnapshot).
// While an export owns MixEngine the live model is not what it plays.
static void publishLiveTimelineEdit(int onlyClipId = -1)
{
    if (!audioEngine || g_mixOnExportTimeline) return;
    if (onlyClipId >= 0) audioEngine->getMixEngine().refreshTimelineSnapshotForClip(onlyClipId);
    else                 audioEngine->getMixEngine().refreshTimelineSnapshot();
}

} // namespace

// Used by the mixer and effect handlers ("Undo for mixer and effect edits") and the sends.
std::string mixOwnerName(int trackId)
{
    const TrackInfo* t = (trackId >= 0 && g_timeline) ? g_timeline->getTrack(trackId) : nullptr;
    return t ? t->name : std::string("Master");
}

// A fader, pan, width or send: one float, already written.
void recordMixValue(const std::string& key, const std::string& label, float before,
                           std::function<float()> read, std::function<void(const float&)> write)
{
    if (!g_undoManager || read() == before || g_undoManager->continuesLiveEdit(key)) return;
    g_undoManager->recordApplied(std::make_unique<LiveEditCommand<float>>(
        label, before, std::move(read), std::move(write)), key);
}

namespace {

// Roll one session's clip back to the values captured when it opened.
static void restoreClipControlEditSession(const ClipControlEditSession& edit)
{
    if (!g_timeline) return;
    if (Clip* clip = g_timeline->getClipMutable(edit.clipId)) {
        clip->velocity = edit.initialVelocity;
        clip->fadeInPercent = edit.initialFadeInPercent;
        clip->fadeOutPercent = edit.initialFadeOutPercent;
        publishLiveTimelineEdit(edit.clipId);
    }
}

// Abandon EVERY in-flight session, restoring each clip. Used by the paths that
// invalidate the whole timeline underneath a drag (project load, undo/redo,
// clip removal), where no session can still be meaningful.
static void restoreAndClearClipControlEdit()
{
    for (const auto& [sessionId, edit] : g_clipControlEdits)
        restoreClipControlEditSession(edit);
    g_clipControlEdits.clear();
}

// Abandon just the sessions targeting `clipId`. Keeps re-grabbing one clip
// mid-drag behaving exactly as it did when only one session could exist.
static void restoreAndClearClipControlEditsForClip(int clipId)
{
    for (auto it = g_clipControlEdits.begin(); it != g_clipControlEdits.end(); ) {
        if (it->second.clipId == clipId) {
            restoreClipControlEditSession(it->second);
            it = g_clipControlEdits.erase(it);
        } else {
            ++it;
        }
    }
}

// ── CPU YUV420P → RGBA conversion + compositing ─────────────────────────

} // namespace

// Output canvas size (fixed)
constexpr int CANVAS_W = 960;
constexpr int CANVAS_H = 540;

namespace {

static constexpr float kPreviewScaleLevels[4] = {0.25f, 0.50f, 0.75f, 1.00f};

static int previewScaleLevelIndex(float scale)
{
    int best = 0;
    float bestDiff = std::fabs(kPreviewScaleLevels[0] - scale);
    for (int i = 1; i < 4; ++i) {
        const float diff = std::fabs(kPreviewScaleLevels[i] - scale);
        if (diff < bestDiff) { bestDiff = diff; best = i; }
    }
    return best;
}

// Re-initialises the preview compositor at CANVAS_W/H * scale. Shared by the
// manual Timeline_SetPreviewResolutionScale RPC and the governor below —
// callers must NOT already hold g_previewCompositorMutex.
static void applyPreviewResolutionScaleInternal(float scale)
{
    if (scale <= 0.30f)       scale = 0.25f;
    else if (scale <= 0.625f) scale = 0.50f;
    else if (scale <= 0.875f) scale = 0.75f;
    else                      scale = 1.00f;

    if (g_previewResolutionScale == scale) {
        g_previewDirty = true;
        return;
    }
    g_previewResolutionScale = scale;

    // Re-initialise compositor at new scaled resolution
    if (g_previewCompositor && g_gpuDevice && g_gpuDevice->hasDevice()) {
        const int sw = std::max(1, static_cast<int>(CANVAS_W * scale));
        const int sh = std::max(1, static_cast<int>(CANVAS_H * scale));
        auto* device = g_gpuDevice->getDevice();
        auto* devCtx = g_gpuDevice->getContext();
        std::lock_guard<std::mutex> lk(g_previewCompositorMutex);
        g_previewCompositorReady = false;
        g_previewCompositor->shutdown();
        if (g_previewCompositor->init(device, devCtx, sw, sh)) {
            if (g_previewEffectsBypass)
                g_previewCompositor->setEffectsBypass(true);
            g_previewCompositorReady = true;
            g_previewCompositor->setReadbackPolicy(ReadbackPolicy::FastImmediate);
            g_previewDiag.readbackPolicyActive.store(0, std::memory_order_relaxed);
            std::fprintf(stderr, "[Preview] Resolution scale %.2f -> compositor %dx%d readback=FastImmediate\n",
                         scale, sw, sh);
        } else {
            std::fprintf(stderr, "[Preview] ERROR: compositor re-init at %dx%d failed\n", sw, sh);
        }
    }
    g_previewDirty = true;
}

// The height a source's preview proxy should have: min(target, srcHeight), even,
// >=2. Never upscales.
static int previewProxyHeightFor(const SourceMedia& src) {
    return std::max(2, std::min(g_previewProxyTargetHeight, src.height) & ~1);
}

} // anonymous namespace

// Abandon every in-flight Color Grade drag, restoring each owner's grade: the
// grade counterpart of restoreAndClearClipControlEdit, called at the same
// moments. Defined with the grade snapshot further down.
static void restoreAndClearColorGradeEdits();

// ─────────────────────────────────────────────────────────────────────────────
// Helpers
// ─────────────────────────────────────────────────────────────────────────────

// Push the committed LoopRegion (ticks) into the live transport (samples). Must
// run after every loop mutation, undo/redo, project load, and BPM change so the
// audio-thread playback trap always matches the model. Message-thread only.
// Defined below near the loop-region handlers; forward-declared here so the
// earlier project-load path can call it.
static void syncTransportLoopFromTimeline();

// ─────────────────────────────────────────────────────────────────────────────
// Audio-health diagnostic trace (read-only instrumentation)
// ─────────────────────────────────────────────────────────────────────────────
// Lock-free counters live on the audio/RT threads; everything here runs on the
// JUCE message thread (start/stop) or a dedicated background sampler thread
// (1s reads). NOTHING here touches the audio thread or chainsMutex_. Enabled
// only when XLETH_AUDIO_TRACE is set, so default builds are unaffected.
void XlethEngineService::audioTrace(const std::string& line)
{
    std::lock_guard<std::mutex> lk(g_audioTraceMutex);
    if (!g_audioTraceInit) {
        g_audioTraceInit = true;
        const char* env = std::getenv("XLETH_AUDIO_TRACE");
        if (env != nullptr && env[0] != '\0') {
            std::string path = (std::strcmp(env, "1") == 0)
                ? (std::filesystem::temp_directory_path() / "xleth-audio-trace.log").string()
                : std::string(env);
            g_audioTraceFile.open(path, std::ios::out | std::ios::trunc);
            std::fprintf(stderr, "[AudioTrace] writing trace file: %s\n", path.c_str());
        }
    }
    std::fprintf(stderr, "%s\n", line.c_str());
    if (g_audioTraceFile.is_open()) {
        g_audioTraceFile << line << '\n';
        g_audioTraceFile.flush();
    }
}

bool XlethEngineService::audioTraceEnabled()
{
    const char* env = std::getenv("XLETH_AUDIO_TRACE");
    return env != nullptr && env[0] != '\0';
}

namespace {

// 1s background sampler. Reads only lock-free atomics + JUCE device-load
// estimate; deltas are reported per second. Emits two grep-able lines per tick:
//   [XRun]     hardware x-runs, CPU load, audio-callback/process overruns
//   [Underrun] clip-render-cache misses, effect-chain try_lock misses
void audioHealthLoop()
{
    int      sec        = 0;
    bool     first      = true;
    int      prevXRun   = -1;
    uint64_t prevChain  = 0;
    uint64_t prevClip   = 0;
    uint64_t prevOver   = 0;
    uint64_t prevCbOver = 0;
    uint64_t prevMismatch = 0;

    while (!g_audioHealthStop.load(std::memory_order_relaxed)) {
        // Sleep ~1s in short steps so shutdown stays responsive.
        for (int i = 0; i < 10 && !g_audioHealthStop.load(std::memory_order_relaxed); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (g_audioHealthStop.load(std::memory_order_relaxed)) break;
        if (!isInitialised()) continue;
        ++sec;

        auto&    mix       = audioEngine->getMixEngine();
        // Re-assert realtime diagnostics each tick so a UI toggle can't silence
        // the chain-lock / overrun counters mid-capture. Idempotent + cheap.
        mix.setRealtimeDiagnosticsEnabled(true);
        const int      xr        = audioEngine->getDeviceXRunCount();
        const double   cpu       = audioEngine->getDeviceCpuUsage();
        const uint64_t chainMiss = mix.getChainLockMissCount();
        const uint64_t clipMiss  = mix.getClipCacheMissCount();
        const uint64_t mismatch  = mix.getClipKeyMismatchCount();
        const uint64_t overrun   = mix.getOverrunBlockCount();
        const uint64_t cbOverrun = mix.getAudioCallbackOverrunCount();
        const bool     playing   = audioEngine->getTransport().isPlaying();
        const int      xrDelta   = (!first && prevXRun >= 0 && xr >= 0) ? (xr - prevXRun) : 0;

        if (!first) {
            char buf[512];
            std::snprintf(buf, sizeof(buf),
                "[XRun] t=%d playing=%d xrun/s=%d xrunTotal=%d cpu=%.1f%% "
                "overrunBlk/s=%llu cbOverrun/s=%llu",
                sec, playing ? 1 : 0, xrDelta, xr, cpu * 100.0,
                (unsigned long long)(overrun - prevOver),
                (unsigned long long)(cbOverrun - prevCbOver));
            XlethEngineService::audioTrace(buf);

            std::snprintf(buf, sizeof(buf),
                "[Underrun] t=%d clipCacheMiss/s=%llu chainLockMiss/s=%llu "
                "clipCacheMissTotal=%llu chainLockMissTotal=%llu",
                sec,
                (unsigned long long)(clipMiss - prevClip),
                (unsigned long long)(chainMiss - prevChain),
                (unsigned long long)clipMiss,
                (unsigned long long)chainMiss);
            XlethEngineService::audioTrace(buf);

            // [StreamUnder] Split clipCacheMiss into genuine render/stream
            // starvation (notReady) vs stale-key churn (keyMismatch). A high
            // keyMismatch/s also means the audio thread is hitting the non-gated
            // MISMATCH fprintf in ClipRenderCache::getProcessedBuffer every block.
            const uint64_t mismatchDelta = mismatch - prevMismatch;
            const uint64_t clipMissDelta = clipMiss - prevClip;
            const uint64_t notReadyDelta = clipMissDelta >= mismatchDelta
                                         ? clipMissDelta - mismatchDelta : 0;
            std::snprintf(buf, sizeof(buf),
                "[StreamUnder] t=%d notReady/s=%llu keyMismatch/s=%llu "
                "keyMismatchTotal=%llu",
                sec,
                (unsigned long long)notReadyDelta,
                (unsigned long long)mismatchDelta,
                (unsigned long long)mismatch);
            XlethEngineService::audioTrace(buf);
        }

        prevXRun     = xr;
        prevChain    = chainMiss;
        prevClip     = clipMiss;
        prevOver     = overrun;
        prevCbOver   = cbOverrun;
        prevMismatch = mismatch;
        first        = false;
    }
}

// Called on the message thread from Initialize(). Enables realtime diagnostics
// (so chainLockMiss/overrun counters advance) and starts the sampler thread.
void startAudioHealthSampler()
{
    if (!XlethEngineService::audioTraceEnabled()) return;
    if (g_audioHealthThread.joinable()) return;  // already running
    if (isInitialised())
        audioEngine->getMixEngine().setRealtimeDiagnosticsEnabled(true);
    g_audioHealthStop.store(false, std::memory_order_relaxed);
    g_audioHealthThread = std::thread(audioHealthLoop);
    XlethEngineService::audioTrace("[AudioTrace] health sampler started (1s cadence)");
}

// Called on the message thread from Shutdown(), before audioEngine is destroyed.
void stopAudioHealthSampler()
{
    if (!g_audioHealthThread.joinable()) return;
    g_audioHealthStop.store(true, std::memory_order_relaxed);
    g_audioHealthThread.join();
    XlethEngineService::audioTrace("[AudioTrace] health sampler stopped");
}

} // namespace

// Refresh every sampler pair using this region, plus the region's preview
// sampler. Called after region settings (ADSR/loop/root) change so every
// block sharing the region picks up the new settings.
void refreshSamplerForRegion(int regionId)
{
    if (!audioEngine || !g_timeline) return;
    auto& mix = audioEngine->getMixEngine();

    // Preview sampler (piano roll audition path).
    const SampleRegion* r = g_timeline->getRegion(regionId);
    if (r) mix.ensurePreviewSampler(regionId);
    else   mix.unloadPreviewSampler(regionId);

    // Reload every {trackId, regionId} sampler pair that uses this region —
    // settings are re-read from the region in the process. Stale pairs are
    // pruned and missing ones built across the whole timeline, but samplers of
    // other regions are left playing: a knob on one instrument used to cut
    // every sounding note in the project.
    mix.rebuildAllSamplers(regionId);
}

// Point the per-slot PREP bake cache at the active project's audio cache dir.
// Called wherever the project directory can change (create / load / save-as /
// reset-to-blank). An empty dir — an untitled project — leaves the cache
// memory-only, so nothing is written outside a real project folder.
static void syncSlotBakeCacheDir()
{
    if (!audioEngine || !g_projectManager) return;
    audioEngine->getMixEngine().setSlotBakeCacheDir(
        g_projectManager->getAudioCacheDir());
}

// Call when a project was closed and its decoders and jobs are gone. A running
// export can still read the closed project's files; the next close retries.
static void deleteClosedUnsavedDirs()
{
    if (g_videoRenderer && g_videoRenderer->isRunning()) return;
    g_projectManager->deleteClosedUnsavedDirs();
}

// Full snapshot of a region's current sampler state as a SamplerSettings, so a
// command that means to change only a few fields still round-trips the rest
// unchanged. Mirrors the field-by-field copy at the head of
// Timeline_UpdateSamplerSettings; used by handlers (e.g. AUTO loop) that compute
// a partial change and want the same undoable path.
static SamplerSettings samplerSettingsFromRegion(const SampleRegion& r)
{
    SamplerSettings s;
    s.slots            = r.slots;
    s.crossfadeEnabled = r.crossfadeEnabled;
    s.monoEnabled       = r.monoEnabled;
    s.portamentoEnabled = r.portamentoEnabled;
    s.portamentoTimeMs  = r.portamentoTimeMs;
    s.portamentoMode    = r.portamentoMode;
    s.portamentoCurve   = r.portamentoCurve;
    s.legatoEnabled     = r.legatoEnabled;
    s.voiceCount        = r.voiceCount;
    s.arpEnabled        = r.arpEnabled;
    s.arpTempoSync      = r.arpTempoSync;
    s.arpDivision       = r.arpDivision;
    s.arpFreeTimeMs     = r.arpFreeTimeMs;
    s.arpGate           = r.arpGate;
    s.arpRange          = r.arpRange;
    s.arpDirection      = r.arpDirection;
    s.modulation            = r.modulation;
    return s;
}

// Look up a pattern's region and refresh every sampler pair bound to it.
// Used after pattern-level mutations (including Pattern.regionId changes).
static void refreshSamplerForPattern(int patternId)
{
    if (!audioEngine || !g_timeline) return;
    const Pattern* p = g_timeline->getPattern(patternId);
    if (p == nullptr) return;
    refreshSamplerForRegion(p->regionId);
}

// Unload every sampler pair bound to this region, plus its preview sampler.
// Used when a region is deleted outright.
static void unloadSamplersForRegion(int regionId)
{
    if (!audioEngine || !g_timeline) return;
    auto& mix = audioEngine->getMixEngine();
    mix.unloadPreviewSampler(regionId);
    mix.unloadSamplersForRegion(regionId);
}

// Rebuild every pattern's Sampler. Used after project_load, undo, redo.
void rebuildAllSamplers()
{
    if (!audioEngine) return;
    audioEngine->getMixEngine().rebuildAllSamplers();
}

// Rebuild only the samplers that no longer match their region — its settings
// or its audio changed underneath them — and drop those whose region is gone.
// For edits that MAY have touched what a sampler is built from (a region
// patch, an audio remap, a region removal): everything else keeps playing, and
// no preview sampler is created that was not already there.
static void refreshStaleSamplers()
{
    if (!audioEngine || !g_timeline) return;
    audioEngine->getMixEngine().refreshStaleSamplers();
}

void syncMixerTrackSlots(bool snapVolumeSmoothers)
{
    if (!audioEngine) return;
    audioEngine->getMixEngine().syncTrackSlotsFromTimeline(snapVolumeSmoothers);
}

// The decode request for a region's own audio — the ONE definition, shared by
// project_load and audio_loadRegionAudio so the two can never disagree about
// what a region's audio is. Swapped audio is the whole file; otherwise the
// region's range of its source. Returns false when there is nothing to decode.
static bool regionAudioOriginFor(const SampleRegion& region, double sampleRate, RegionAudioOrigin& out)
{
    out = RegionAudioOrigin{};
    out.sampleRate = sampleRate;
    if (region.hasSwappedAudio && !region.swappedAudioPath.empty()) {
        out.path = region.swappedAudioPath;
        out.toContainerEnd = true;
        return true;
    }
    const SourceMedia* source = g_timeline ? g_timeline->getSource(region.sourceId) : nullptr;
    if (!source || source->filePath.empty()) return false;
    out.path         = source->filePath;
    out.startTimeSec = region.startTime;
    out.endTimeSec   = region.endTime;
    return out.startTimeSec < out.endTimeSec;
}

// Invalidate and re-submit render cache for every clip that needs processing.
// Call after project_load, undo, redo, or any clip-params change.
static void refreshAllClipCaches()
{
    if (!audioEngine || !g_timeline) return;
    auto& mix = audioEngine->getMixEngine();
    // One batch call, one log line. The per-clip form wrote three flushed
    // stderr lines per clip into the pipe the Electron main process drains —
    // thousands of lines on a real project, on every load / undo / redo.
    std::vector<int> ids;
    for (const Clip* c : g_timeline->getAllClips()) {
        if (!c) continue;
        // Own processing OR a Clip-mode Pitch Shifter on the clip's track.
        if (mix.clipNeedsCacheRender(*c))
            ids.push_back(c->id);
    }
    if (!ids.empty())
        mix.invalidateClipCaches(ids, "refreshAllClipCaches");
}

// Block until every processing-needing clip's render cache is published, or
// until timeoutMs elapses. Call AFTER refreshAllClipCaches() (which submits the
// jobs) and AFTER prepare(exportSR) so the cache keys are built at the export
// rate. Returns the number of clips still not ready (0 = all warmed).
//
// Cross-rate export fix: export prepares the MixEngine at the export sample rate
// but does not otherwise re-warm the clip cache, so cache entries warmed live at
// the device rate have mismatched keys and pitched clips silently fall through to
// the rate-corrected (but pitchless) raw fallback. Re-submitting + awaiting here
// makes the export render hit the cache, so the cache job applies pitch.
static int waitForClipCachesReady(int timeoutMs)
{
    if (!audioEngine || !g_timeline) return 0;
    auto& mix = audioEngine->getMixEngine();
    std::vector<int> pending;
    for (const Clip* c : g_timeline->getAllClips()) {
        if (!c) continue;
        if (mix.clipNeedsCacheRender(*c)) pending.push_back(c->id);
    }
    const auto deadline = std::chrono::steady_clock::now()
                        + std::chrono::milliseconds(timeoutMs);
    size_t notReady = pending.size();
    while (notReady > 0 && std::chrono::steady_clock::now() < deadline) {
        notReady = 0;
        // Ready = every render the clip needs: its original AND, on a Clip-mode
        // track, its shifted render. A clip still missing one after the timeout
        // plays the same fallback as today's unfinished pitched clip.
        for (int id : pending)
            if (!mix.isClipCacheReady(id)) ++notReady;
        if (notReady > 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
#ifdef XLETH_DEBUG
    fprintf(stderr, "[ClipSR] waitForClipCachesReady: %zu clips, %zu not ready "
            "after %dms\n", pending.size(), notReady, timeoutMs);
#endif
    return static_cast<int>(notReady);
}

// Sampler state that lands asynchronously and changes what a note sounds like:
// PREP bakes (buildSamplerForRegion loads the RAW audio and queues the bake) and
// the XLETH voice-engine analysis (a slot plays classic resample until it
// lands). Settle both so an export's output never depends on how far those
// background jobs got. Bakes first: publishing a baked buffer starts a fresh
// analysis of it. Message thread, before the render thread spawns.
static void settleSamplersForExport()
{
    if (!audioEngine) return;
    auto& mix = audioEngine->getMixEngine();
    const int bakesPending = mix.settleSlotBakes(15000);
    if (bakesPending > 0)
        std::fprintf(stderr, "[SlotBake] export: %d PREP slot bake(s) still pending "
                     "after 15000ms - those slots render RAW\n", bakesPending);
    const int analysesPending = mix.settleVoiceAnalyses(15000);
    if (analysesPending > 0)
        std::fprintf(stderr, "[VoiceEngine] export: %d slot analysis(es) still pending "
                     "after 15000ms - those slots render classic resample until they land\n",
                     analysesPending);
}

// ── WORLD processing indicator ───────────────────────────────────────────────

// cache_getWorldActiveJobs() → number[]
// Returns the clip IDs currently being processed by a WORLD render job.
// Called by the main-process poll (100ms interval) to drive the UI spinner.
JsonApi::Value Cache_GetWorldActiveJobIds(const JsonApi::CallbackInfo& info)
{
    auto env = info.Env();
    if (!audioEngine) return JsonApi::Array::New(env, 0);
    // Piggyback the per-track source transform table on this poll's cadence:
    // it already runs on this thread for the whole session, fast while clip
    // renders are in flight and 1 Hz otherwise. A poll with no chain/parameter
    // change is an allocation-free walk that publishes nothing.
    audioEngine->getMixEngine().pollSourceTransformTable();
    // Same cadence: free samplers a rebuild replaced mid-block, and sample-bank
    // tables (with the buffers only they still held) an unload retired mid-block.
    audioEngine->getMixEngine().reclaimRetiredSamplers();
    if (sampleBank) sampleBank->reclaim();
    // Same cadence: resubmit clips the audio thread reported as missing a
    // render (evicted, or a key that went stale), and flush a due Clip-mode
    // settle queue in case the settle timer has not fired yet.
    audioEngine->getMixEngine().serviceClipRenderCache();
    const auto ids = audioEngine->getMixEngine().getWorldActiveJobIds();
    auto arr = JsonApi::Array::New(env, ids.size());
    for (size_t i = 0; i < ids.size(); ++i)
        arr.Set(static_cast<uint32_t>(i), JsonApi::Number::New(env, ids[i]));
    return arr;
}

// ── Per-slot PREP bake indicator ─────────────────────────────────────────────

// Main-thread pump for the bake pipeline: publish every completed PREP bake into
// the live samplers. Called from getTransportState (the always-on UI poll) and
// from timeline_getSlotBakeStatus (the editor's poll). Before the transport poll
// pumped it, only the editor did, so with the editor closed a bake that landed
// after Play()'s rebuild played RAW until the next Play. Cheap when idle:
// drainSlotBakes() returns on an empty pending map or an unchanged epoch.
//
// Skipped while an export owns the MixEngine: the export settled every bake
// before it started, and swapping a buffer in mid-render would make the output
// depend on when a late bake happened to finish. The post-export restore
// rebuilds the samplers, which picks up anything that landed meanwhile.
static void pumpSlotBakes()
{
    if (!audioEngine) return;
    if (g_exportRunning.load() || g_audioSuspendedForExport.load()) return;
    audioEngine->getMixEngine().drainSlotBakes();
}

// timeline_getSlotBakeStatus(regionId?: number)
//   → { pending: [{regionId, slotIndex}], analysing: [slotIndex], changed: boolean }
//
// Pumps the bake pipeline (pumpSlotBakes) and reports. `changed` means a baked
// buffer was swapped in since the previous status call - by this pump or by the
// transport poll's - so the caller can refetch the waveform and the (now
// baked-length) sample bounds. `analysing` (only with a regionId) lists that
// region's slots whose XLETH voice-engine analysis is still running: they play
// classic resample until it lands.
//
// Omit regionId to report every pending bake; pass one to filter.
JsonApi::Value Timeline_GetSlotBakeStatus(const JsonApi::CallbackInfo& info)
{
    auto env = info.Env();
    JsonApi::Object out = JsonApi::Object::New(env);
    if (!audioEngine) {
        out.Set("pending", JsonApi::Array::New(env, 0));
        out.Set("changed", JsonApi::Boolean::New(env, false));
        return out;
    }

    const int filterRegion = (info.Length() >= 1 && info[0].IsNumber())
                           ? info[0].As<JsonApi::Number>().Int32Value() : -1;

    auto& mix = audioEngine->getMixEngine();
    pumpSlotBakes();
    // Sticky: the transport poll may have done the publishing since our last call.
    const bool changed = mix.consumeSlotBakeChange();

    const auto jobs = mix.getPendingSlotBakes();
    JsonApi::Array arr = JsonApi::Array::New(env);
    uint32_t n = 0;
    for (const auto& j : jobs) {
        if (filterRegion >= 0 && j.regionId != filterRegion) continue;
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("regionId",  JsonApi::Number::New(env, j.regionId));
        o.Set("slotIndex", JsonApi::Number::New(env, j.slotIndex));
        arr.Set(n++, o);
    }
    out.Set("pending", arr);
    JsonApi::Array analysing = JsonApi::Array::New(env);
    if (filterRegion >= 0) {
        uint32_t k = 0;
        for (int slot = 0; slot < MAX_SAMPLE_SLOTS; ++slot)
            if (mix.isVoiceAnalysisPending(filterRegion, slot))
                analysing.Set(k++, JsonApi::Number::New(env, slot));
    }
    out.Set("analysing", analysing);
    out.Set("changed", JsonApi::Boolean::New(env, changed));
    return out;
}

// timeline_getSamplerPlayPositions(regionId) -> { positions: number[] }
//
// Where each of a region's slots is currently reading from, in SOURCE samples,
// or -1 for a slot that is not sounding. Drives the playhead on the sampler
// editor's waveform.
//
// Reads the PREVIEW sampler, not a track's playback sampler: the editor's
// audition (timeline_previewNote, which the panel's keyboard drives) is exactly
// what plays through that instance, so this reports the notes the user is
// actually auditioning rather than whatever the arrangement happens to be
// doing on the same region.
//
// A poll, not a push: the value is advisory UI telemetry published once per
// audio block, and the panel only asks for it while a note is held.
JsonApi::Value Timeline_GetSamplerPlayPositions(const JsonApi::CallbackInfo& info)
{
    auto env = info.Env();
    JsonApi::Object out = JsonApi::Object::New(env);
    JsonApi::Array arr = JsonApi::Array::New(env);

    if (!audioEngine || info.Length() < 1 || !info[0].IsNumber()) {
        out.Set("positions", arr);
        return out;
    }

    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    Sampler* s = audioEngine->getMixEngine().getPreviewSamplerPtr(regionId);
    if (s == nullptr) {
        // No preview sampler for this region yet (nothing auditioned since it
        // was opened). An empty array, not an error — the panel treats that as
        // "no playhead", which is the truth.
        out.Set("positions", arr);
        return out;
    }

    for (int i = 0; i < MAX_SAMPLE_SLOTS; ++i) {
        arr.Set(static_cast<uint32_t>(i),
                JsonApi::Number::New(env, static_cast<double>(s->playPositionForSlot(i))));
    }
    out.Set("positions", arr);
    return out;
}

// ── Global clip-processing defaults bridge functions ─────────────────────────

// engine_setGlobalStretchMethod(method: number) — 1=PSOLA, 2=Rubber, 3=WSOLA, 4=PhaseVocoder, 5=WORLD,
//   6=XLETH Mono, 7=XLETH Speech, 8=XLETH Mono+, 9=XLETH Speech+
void Engine_SetGlobalStretchMethod(const JsonApi::CallbackInfo& info)
{
    if (!audioEngine) return;
    int m = (info.Length() > 0 && info[0].IsNumber())
            ? info[0].As<JsonApi::Number>().Int32Value() : 1;
    audioEngine->getMixEngine().setGlobalStretchMethod(m);
    audioEngine->getMixEngine().invalidateAllGlobalMethodClips();
}

// engine_getGlobalStretchMethod() → number
JsonApi::Value Engine_GetGlobalStretchMethod(const JsonApi::CallbackInfo& info)
{
    if (!audioEngine)
        return JsonApi::Number::New(info.Env(), 1);
    return JsonApi::Number::New(info.Env(),
        audioEngine->getMixEngine().getGlobalStretchMethod());
}

// engine_setGlobalFormantPreserve(enabled: boolean)
void Engine_SetGlobalFormantPreserve(const JsonApi::CallbackInfo& info)
{
    if (!audioEngine) return;
    bool v = (info.Length() > 0 && info[0].IsBoolean())
             && info[0].As<JsonApi::Boolean>().Value();
    audioEngine->getMixEngine().setGlobalFormantPreserve(v);
    audioEngine->getMixEngine().invalidateAllGlobalMethodClips();
}

// engine_getGlobalFormantPreserve() → boolean
JsonApi::Value Engine_GetGlobalFormantPreserve(const JsonApi::CallbackInfo& info)
{
    if (!audioEngine)
        return JsonApi::Boolean::New(info.Env(), false);
    return JsonApi::Boolean::New(info.Env(),
        audioEngine->getMixEngine().getGlobalFormantPreserve());
}

// Sync Timeline's declickMs → MixEngine clip boundary fade samples.
// Uses transport sample rate (authoritative live rate; may differ from
// timeline's serialised m_sampleRate if audio device opened at a different rate).
static void syncClipFadeToMixEngine()
{
    if (!g_timeline || !audioEngine) return;
    const double sr = audioEngine->getTransport().getSampleRate();
    const int n = static_cast<int>(std::round(g_timeline->getDeclickMs() * sr / 1000.0));
    audioEngine->getMixEngine().setClipBoundaryFadeSamples(n);
}

// Take proxies the preview decoder could not OPEN out of service.
//
// `paths` are files RenderVideoDecoder just failed to open (not merely failed
// to decode a frame from — a seek past the end must not cost a region its
// proxy). Any region proxy or whole-source preview proxy at one of those paths
// is marked not-ready, so the collector's ladder falls through to the next
// file — the other proxy, or the original — on the very next frame. Without
// this a truncated or deleted proxy leaves its cells dark for the session:
// the collector keeps picking it and the decoder keeps refusing it.
//
// Called at the top of the video tick with the previous tick's failures, with
// no other lock held. Takes syncEventsMutex itself.
static void demoteUnopenableProxies(const std::vector<std::string>& paths) {
    if (paths.empty() || !g_timeline) return;

    std::lock_guard<std::recursive_mutex> lk(syncEventsMutex);
    bool any = false;
    for (const std::string& path : paths) {
        g_unopenableProxyPaths.insert(path);
        for (const SampleRegion* constRegion : g_timeline->getAllRegions()) {
            if (!constRegion || constRegion->proxyPath != path) continue;
            SampleRegion* region = g_timeline->getRegionMutable(constRegion->id);
            if (!region) continue;
            region->proxyPath.clear();
            region->proxyReady     = false;
            region->proxyStartTime = 0.0;
            region->proxyEndTime   = 0.0;
            any = true;
            std::cerr << "[Proxy] region=" << region->id << " proxy would not open ("
                      << path << ") — taken out of service for this session\n";
        }
        for (const SourceMedia* constSource : g_timeline->getAllSources()) {
            if (!constSource || constSource->previewProxyPath != path) continue;
            SourceMedia* source = g_timeline->getSourceMutable(constSource->id);
            if (!source) continue;
            source->previewProxyPath.clear();
            source->previewProxyReady = false;
            any = true;
            std::cerr << "[SourceProxy] source=" << source->id << " preview proxy would not open ("
                      << path << ") — taken out of service for this session\n";
        }
    }
    if (any) g_previewDirty = true;
}

// Rebuild SyncManager's VideoEvent list from the timeline and publish it.
//
// The list itself comes from xleth::videoevents::build — the same function
// OfflineRenderer uses — so the preview and an export of the same project see
// the same events by construction. This function used to carry its own copy of
// the clip and pattern loops; see render/VideoEventBuilder.h for how the two
// copies had drifted.
//
// It also used to drop every event whose source had no legacy VideoDecoder open.
// Export had no such gate, and the gate made a source whose
// original file is offline vanish from the preview even when a ready proxy
// could have shown it. A source that genuinely cannot be opened is now handled
// where the open happens: the preview decoder backs off instead of retrying
// every frame (RenderVideoDecoder::setOpenFailureBackoff).
//
// Called from Play() and, whenever g_videoEventsDirty is set, from the top of
// the video tick. Takes syncEventsMutex itself; safe from either thread.
static void rebuildVideoEventsFromClips() {
    if (!g_timeline || !audioEngine || !syncManager) return;

    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);

    Transport& transport = audioEngine->getTransport();
    auto built = xleth::videoevents::build(
        *g_timeline, transport.getBPM(), transport.getSampleRate());
    const xleth::videoevents::BuildStats stats = built.stats;
    syncManager->setEvents(std::move(built.events), std::move(built.slideEvents));

    // One line, and only on request: this now runs after every edit, not just
    // on Play, and the worker's stdout is a pipe.
    XLETH_RENDER_LOG(std::fprintf(stderr,
        "[Bridge] Rebuilt video events: %d clip(s), %d note(s), %d slide(s); "
        "%d clip(s) / %d block(s) skipped\n",
        stats.clipEvents, stats.noteEvents, stats.slideEvents,
        stats.clipsSkipped, stats.blocksSkipped));
    (void)stats;
}

// ─── Lens + Roam snapshot (model/LensRoam.h) ─────────────────────────────────
// The render thread never reads Lens/Roam from the Timeline. It reads this
// immutable snapshot of resolved values, which FrameCollector copies into each
// cell's request as plain PODs (two binary searches, no allocation, no lock of
// its own).
//
// MESSAGE THREAD ONLY. Built and swapped here under syncEventsMutex, the lock
// the video tick already holds around collectRequests, so the swap can never
// land mid-collect. The previous snapshot is released at the end of this
// function, on this thread: the video thread never drops the last reference,
// so it never frees one.
//
// Published after every UndoManager mutation (post-mutation hook) and wherever
// the whole timeline is replaced without one (init, new project, load).
static void publishLensRoamSnapshot(const char* reason) {
    if (!g_timeline) return;
    std::shared_ptr<const LensRoamSnapshot> retired;
    LensRoamSnapshot::Counts c;
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        std::shared_ptr<const LensRoamSnapshot> snap = buildLensRoamSnapshot(*g_timeline);
        c = snap->counts();
        retired = std::move(g_lensRoamSnapshot);
        g_lensRoamSnapshot = snap;
        if (g_previewCollector) g_previewCollector->setLensRoamSnapshot(std::move(snap));
    }
    retired.reset();

    // One line per CHANGE, not per edit: this runs after every command.
    if (g_lensRoamEverLogged && c == g_lensRoamLoggedCounts) return;
    g_lensRoamLoggedCounts = c;
    g_lensRoamEverLogged = true;
    std::fprintf(stderr,
        "[Lens] snapshot (%s): %d clip lens(es), %d non-identity; "
        "%d pattern source lens(es), %d non-identity; note overrides %d Nudge, %d Own\n",
        reason, c.clips, c.clipLensNonIdentity, c.sources, c.sourceLensNonIdentity,
        c.noteNudge, c.noteOwn);
    std::fprintf(stderr,
        "[Roam] snapshot (%s): %d track(s), %d non-identity; %d mask(s) on %d track(s); "
        "%d parented track(s)\n",
        reason, c.tracks, c.roamNonIdentity, c.masks, c.maskTracks, c.parentedTracks);
}

// ─── Color Grade snapshot (model/ColorGrade.h) ───────────────────────────────
// The render thread never reads a ColorGrade from the Timeline. It reads this
// immutable snapshot of BAKED grades; FrameCollector hands each cell shared
// pointers to the ones it needs. Same life cycle as the Lens/Roam snapshot
// above: built and swapped on the message thread under syncEventsMutex,
// published after every UndoManager mutation and wherever the whole timeline
// is replaced, the previous one released here and never by the video thread.
//
// Only what changed is re-baked: buildColorGradeSnapshot reuses the previous
// snapshot's entry for every owner whose grade is the same.
static void publishColorGradeSnapshot() {
    if (!g_timeline) return;
    std::shared_ptr<const xleth::grade::ColorGradeSnapshot> retired;
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        std::shared_ptr<const xleth::grade::ColorGradeSnapshot> snap =
            xleth::grade::buildColorGradeSnapshot(*g_timeline, g_colorGradeSnapshot.get(),
                                                  &g_gradeLuts);
        retired = std::move(g_colorGradeSnapshot);
        g_colorGradeSnapshot = snap;
        if (g_previewCollector) g_previewCollector->setColorGradeSnapshot(std::move(snap));
    }
    retired.reset();
}

static int findColorGradeEdit(xleth::grade::Level level, int id) {
    for (size_t i = 0; i < g_colorGradeEdits.size(); ++i) {
        const auto& e = g_colorGradeEdits[i];
        if (e.level == level && (level == xleth::grade::Level::Master || e.id == id))
            return static_cast<int>(i);
    }
    return -1;
}

// Roll one session back and forget it. Returns the baseline it restored.
static bool restoreColorGradeEdit(xleth::grade::Level level, int id, ColorGrade* baselineOut = nullptr) {
    const int idx = findColorGradeEdit(level, id);
    if (idx < 0) return false;
    const ColorGradeEditSession edit = g_colorGradeEdits[static_cast<size_t>(idx)];
    g_colorGradeEdits.erase(g_colorGradeEdits.begin() + idx);
    if (g_timeline) {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_timeline->setColorGrade(edit.level, edit.id, edit.baseline);
    }
    if (baselineOut) *baselineOut = edit.baseline;
    return true;
}

// While one of these is alive, the timeline holds every dragged owner's
// PRE-DRAG grade; its destructor puts the previewed values back. Used around a
// project save: a half-finished drag must never be what gets written, and a
// save (an autosave, most of all) must neither be refused because a drag is
// open nor end that drag under the user's hand. The published snapshot is not
// touched, so the picture does not flicker.
struct ColorGradeEditsSuspended {
    std::vector<ColorGrade> previewed;
    ColorGradeEditsSuspended() {
        if (!g_timeline || g_colorGradeEdits.empty()) return;
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        previewed.reserve(g_colorGradeEdits.size());
        for (const auto& e : g_colorGradeEdits) {
            const ColorGrade* current = g_timeline->getColorGrade(e.level, e.id);
            previewed.push_back(current ? *current : e.baseline);
            g_timeline->setColorGrade(e.level, e.id, e.baseline);
        }
    }
    ~ColorGradeEditsSuspended() {
        if (!g_timeline || previewed.size() != g_colorGradeEdits.size()) return;
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        for (size_t i = 0; i < previewed.size(); ++i)
            g_timeline->setColorGrade(g_colorGradeEdits[i].level, g_colorGradeEdits[i].id, previewed[i]);
    }
    ColorGradeEditsSuspended(const ColorGradeEditsSuspended&) = delete;
    ColorGradeEditsSuspended& operator=(const ColorGradeEditsSuspended&) = delete;
};

// Abandon EVERY in-flight grade drag, restoring each owner. Called by the
// paths that replace or rewind the timeline underneath one (undo, redo, load,
// new project): a drag must not survive into a timeline it was not started on.
// (A save does not abandon a drag; see ColorGradeEditsSuspended.)
static void restoreAndClearColorGradeEdits() {
    if (g_colorGradeEdits.empty()) return;
    if (g_timeline) {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        for (const auto& e : g_colorGradeEdits)
            g_timeline->setColorGrade(e.level, e.id, e.baseline);
    }
    g_colorGradeEdits.clear();
    publishColorGradeSnapshot();
    g_previewDirty = true;
}

// The whole timeline was replaced (new project, project load).
static void resetColorGradeState() {
    g_colorGradeEdits.clear();
    g_gradeAnalysisBySource.clear();
    g_gradeCompare.store(false, std::memory_order_release);
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    g_gradeLuts.clear();
}

// ─── Region proxy triggers ───────────────────────────────────────────────────
// Called from Timeline_AddClip / Timeline_AssignTrackToGrid / Timeline_ModifyRegion
// to schedule a per-region proxy (H.264 or legacy intra, per the proxy-codec
// setting — see ProxyCodec) when a quote region lands on a normal
// (non-Chorus/non-Crash) grid cell.

// ── Superseded-proxy retirement ──────────────────────────────────────────────
// When an H.264 proxy replaces a legacy intra one (codec migration), the old file
// is dead weight — often gigabytes. It cannot always be deleted right away: the
// live-preview decoder or an export may still hold it open, and on Windows an
// open FFmpeg handle (no FILE_SHARE_DELETE) makes the delete fail. So: close the
// preview decoder's context for it, try to delete, and if that still fails park
// the path here for sweepRetiredProxies() to retry. Anything still parked when
// the app exits is caught by the next project open (the H.264 file then wins the
// lookup and the leftover legacy file is retired again).
//
// Only ever called with no other engine lock held (it takes the compositor
// mutex): the top of the video loop, or the RPC thread outside syncEventsMutex.
static bool tryDeleteProxyFile(const std::string& path) {
    {
        std::lock_guard<std::mutex> compLock(g_previewCompositorMutex);
        if (g_previewRenderDecoder) g_previewRenderDecoder->closeSource(path);
    }
    return ProxyTranscoder::removeFileUtf8(path);
}

static void retireSupersededProxy(const std::string& path) {
    if (path.empty() || !ProxyTranscoder::fileExistsUtf8(path)) return;
    if (tryDeleteProxyFile(path)) {
        std::cout << "[ProxyMigration] retired superseded proxy " << path << "\n";
        return;
    }
    std::lock_guard<std::mutex> lk(g_retiredProxyMtx);
    if (std::find(g_retiredProxyPending.begin(), g_retiredProxyPending.end(), path)
            == g_retiredProxyPending.end()) {
        g_retiredProxyPending.push_back(path);
        std::cout << "[ProxyMigration] superseded proxy still in use, will retry: "
                  << path << "\n";
    }
}

// Retry parked deletions. Called every video tick; does real work at most every
// few seconds and only while something is parked.
static void sweepRetiredProxies() {
    static auto nextSweep = std::chrono::steady_clock::time_point{};
    const auto now = std::chrono::steady_clock::now();
    if (now < nextSweep) return;
    nextSweep = now + std::chrono::seconds(5);

    std::vector<std::string> pending;
    {
        std::lock_guard<std::mutex> lk(g_retiredProxyMtx);
        if (g_retiredProxyPending.empty()) return;
        pending.swap(g_retiredProxyPending);
    }
    std::vector<std::string> stillBusy;
    for (const std::string& path : pending) {
        if (tryDeleteProxyFile(path))
            std::cout << "[ProxyMigration] retired superseded proxy " << path << "\n";
        else
            stillBusy.push_back(path);
    }
    if (!stillBusy.empty()) {
        std::lock_guard<std::mutex> lk(g_retiredProxyMtx);
        g_retiredProxyPending.insert(g_retiredProxyPending.end(),
                                     stillBusy.begin(), stillBusy.end());
    }
}

// Drop the current proxies for a region: close the decoder, delete the files,
// clear the metadata. Caller may re-enqueue afterwards if appropriate.
// Takes syncEventsMutex internally for the decoder map mutation.
static void invalidateRegionProxy(int regionId) {
    if (!g_timeline) return;
    SampleRegion* r = g_timeline->getRegionMutable(regionId);
    if (!r) return;

    {
        std::lock_guard<std::recursive_mutex> lk(syncEventsMutex);
        g_unopenableProxyPaths.erase(r->proxyPath);
        r->proxyPath.clear();
        r->proxyReady     = false;
        r->proxyStartTime = 0.0;
        r->proxyEndTime   = 0.0;
    }
    // Delete by the names XLETH generates, never by r->proxyPath: that string is
    // loaded from project.json. Both codecs' names, because an H.264 migration can
    // sit beside its legacy intra predecessor. A file that survives is silently
    // reused forever (ProxyManager::enqueue short-circuits on an existing output),
    // hence tryDeleteProxyFile, which first releases the preview decoder's handle,
    // and the warning.
    if (g_projectManager) {
        const std::string dir = g_projectManager->getProxiesDir();
        for (ProxyCodec c : { ProxyCodec::H264, ProxyCodec::Intra }) {
            const std::string proxy = ProxyTranscoder::getRegionProxyPath(dir, regionId, c);
            if (!ProxyTranscoder::fileExistsUtf8(proxy)) continue;
            if (!tryDeleteProxyFile(proxy))
                std::cerr << "[Proxy] WARNING: could not delete stale proxy '" << proxy
                          << "' — it will be re-validated on next enqueue\n";
        }
    }
}

// Failed-generation backoff helpers (defined further below; forward-declared so
// the proxy enqueue/drain above can consult and feed the per-source failure cap).
static bool genDisabled(int sourceId);
static void noteGenFailure(int sourceId);
static void noteGenSuccess(int sourceId);

// Request a proxy transcode for a region that just landed on a
// non-Chorus/non-Crash cell. No-op if:
//   • region has no video source
//   • a usable proxy file is already on disk
// Does NOT take syncEventsMutex — reads region data lock-free and delegates
// the actual enqueue to ProxyManager (which has its own internal mutex).
// forceRetranscode: set when the region's INPUT video changed (swap/revert) so
// an existing region proxy — which then holds the PREVIOUS video — is
// re-transcoded instead of being accepted as an already-good proxy.
//
// allowMigration: set only by the project-open pass (enqueueAllRegionProxies).
// When the proxy-codec setting is H.264 and the region's proxy on disk is a
// legacy intra one, the legacy proxy stays engaged and an H.264 re-encode is
// queued beside it; drainProxyResults swaps to it and retires the old file.
static void maybeEnqueueRegionProxy(int regionId, int trackId,
                                    bool forceRetranscode = false,
                                    bool allowMigration   = false) {
    if (!g_proxyManager || !g_timeline || !g_projectManager) return;

    // Reads the region and may clear its proxy path — a std::string the video
    // thread reads when it picks a cell's file. RPC handlers call this with no
    // lock held; the video thread calls it already holding the (recursive) lock.
    std::lock_guard<std::recursive_mutex> modelLock(syncEventsMutex);

    SampleRegion* r = g_timeline->getRegionMutable(regionId);
    if (!r) return;

    // Stop churning proxy jobs for a source that already failed too many times.
    if (genDisabled(r->sourceId)) return;

    const std::string proxiesDir = g_projectManager->getProxiesDir();
    const std::string h264Path   =
        ProxyTranscoder::getRegionProxyPath(proxiesDir, regionId, ProxyCodec::H264);
    const std::string intraPath  =
        ProxyTranscoder::getRegionProxyPath(proxiesDir, regionId, ProxyCodec::Intra);
    // Setting-level preference; refined by target size further down.
    ProxyCodec        wantCodec  = ProxyTranscoder::preferredCodec();

    // If the region already claims a ready proxy but the file is gone (swept
    // away, project folder moved, etc.), treat as not-ready and re-enqueue.
    // A ready proxy that IS on disk is good — unless this is the open-time pass
    // and it is a legacy intra proxy due for migration (handled below).
    bool alreadyEngaged = false;
    if (r->proxyReady && !r->proxyPath.empty()) {
        if (ProxyTranscoder::fileExistsUtf8(r->proxyPath)) {
            const bool migratable = allowMigration && !forceRetranscode
                                 && wantCodec == ProxyCodec::H264
                                 && r->proxyPath != h264Path;
            if (!migratable) return;   // already good
            alreadyEngaged = true;
        } else {
            r->proxyReady = false;
            r->proxyPath.clear();
        }
    }

    const SourceMedia* src = g_timeline->getSource(r->sourceId);
    if (!src || !src->hasVideo) return;

    // Swapped-video regions transcode from the SWAPPED file, not the original
    // source, and use its own probed dimensions (the replacement may not match
    // the original source's resolution). [inputStart, inputEnd) below are
    // offsets into that INPUT file (0-based for the swap file), which is a
    // different coordinate space from proxyStartTime/proxyEndTime — see the
    // install step in drainProxyResults for how the two are reconciled.
    const bool useSwap = r->hasSwappedVideo && !r->swappedVideoPath.empty();
    const std::string& inputPath = useSwap ? r->swappedVideoPath : src->filePath;
    const int inputW = useSwap ? r->swappedVideoWidth  : src->width;
    const int inputH = useSwap ? r->swappedVideoHeight : src->height;
    if (inputW <= 0 || inputH <= 0) return;

    double inputStart = r->startTime;
    double inputEnd   = r->endTime;
    if (useSwap) {
        inputStart = 0.0;
        // Duration rule: clamp to the ORIGINAL region duration when the
        // replacement's own duration differs by more than one frame.
        inputEnd = r->swappedVideoDurationMismatch
                 ? r->getDuration()
                 : r->swappedVideoDurationSec;
    }

    if ((inputW & 1) || (inputH & 1)) {
        std::cerr << "[Proxy] WARNING: source " << src->id
                  << " has odd dimensions " << inputW << "x" << inputH
                  << " — forcing even target size\n";
    }

    ProxyManager::Request req;
    req.regionId   = regionId;
    req.inputPath  = inputPath;
    req.startTime  = inputStart;
    req.endTime    = inputEnd;
    req.targetW    = (inputW / 2) & ~1;   // even dims required by yuv422p/420p
    req.targetH    = (inputH / 2) & ~1;
    req.force      = forceRetranscode;

    // Tiny proxies stay intra (see codecForTargetSize) — and are not migrated.
    wantCodec = ProxyTranscoder::codecForTargetSize(req.targetW, req.targetH);
    if (alreadyEngaged && wantCodec != ProxyCodec::H264) return;

    // Which file to engage / build. Preference: an existing H.264 proxy, then an
    // existing legacy intra proxy (ProxyManager short-circuits both to an instant
    // "ready"), else a fresh build in the current codec setting. A forced
    // re-transcode always builds in the current setting (invalidateRegionProxy
    // already deleted both codecs' stale files).
    const bool haveH264  = !forceRetranscode && ProxyTranscoder::fileExistsUtf8(h264Path);
    const bool haveIntra = !forceRetranscode && ProxyTranscoder::fileExistsUtf8(intraPath);
    bool migrate = false;
    if (haveH264) {
        req.codec = ProxyCodec::H264;
        req.outputPath = h264Path;
    } else if (haveIntra) {
        req.codec = ProxyCodec::Intra;
        req.outputPath = intraPath;
        migrate = allowMigration && wantCodec == ProxyCodec::H264;
    } else {
        req.codec = wantCodec;
        req.outputPath = (wantCodec == ProxyCodec::H264) ? h264Path : intraPath;
        // allowMigration is set only by the project-open pass, so reaching a
        // fresh build there means the proxy was MISSING when the project opened
        // (purged, never built, or deleted while the app was closed). Count it in
        // the rebuild batch — unless its input media is offline, in which case
        // there is nothing to rebuild from and the job could only fail.
        if (allowMigration && !forceRetranscode) {
            if (!ProxyTranscoder::fileExistsUtf8(inputPath)) {
                std::cerr << "[Rebuild] region=" << regionId << " input media missing ("
                          << inputPath << ") — proxy cannot be rebuilt until it is relinked\n";
                return;
            }
            req.rebuild = true;
        }
    }
    if (alreadyEngaged && !haveH264) {
        migrate = true;        // keep the engaged legacy proxy; re-encode beside it
    } else {
        // Fresh engage/build — or an engaged legacy proxy whose H.264 replacement
        // already exists (short-circuits straight to it; the drain retires the
        // legacy file).
        g_proxyManager->enqueue(req);
    }

    if (!migrate) return;

    // Migration re-encodes from the proxy's INPUT media. If that is gone, the
    // legacy proxy is the only copy of these pixels — leave it alone.
    if (!ProxyTranscoder::fileExistsUtf8(inputPath)) {
        std::cerr << "[ProxyMigration] region=" << regionId
                  << " source media missing (" << inputPath
                  << ") — keeping the existing intra proxy, not migrating\n";
        return;
    }
    ProxyManager::Request mig = req;
    mig.codec      = ProxyCodec::H264;
    mig.outputPath = h264Path;
    mig.force      = false;
    mig.migration  = true;
    std::cout << "[ProxyMigration] region=" << regionId
              << " intra proxy -> H.264 re-encode queued (" << h264Path << ")\n";
    g_proxyManager->enqueue(mig);
}

// Front-load proxy transcodes for EVERY unique region currently on the timeline.
// Called on the main thread right after a project load or a source import so the
// proxies start building the moment the project opens, instead of lazily on the
// first Play (which forces the first play(s) to decode the slow original source).
//
// Same batch pattern used by Timeline_AssignTrackToGrid, minus the per-track
// filter — here we want every region, grid and fullscreen alike.
// maybeEnqueueRegionProxy is idempotent (skips chorus/crash layers and regions
// whose proxy is already on disk) and reads region data lock-free (it does
// NOT take syncEventsMutex), so this is safe to call from the main thread
// without blocking audio/video. The lazy video-tick trigger remains as a
// fallback for clips added afterward.
//
// allowMigration=true only from project open: see maybeEnqueueRegionProxy.
static void enqueueAllRegionProxies(bool allowMigration = false) {
    if (!g_timeline) return;
    std::unordered_set<int> seenRegions;
    for (const Clip* c : g_timeline->getAllClips()) {
        if (!c) continue;
        if (!seenRegions.insert(c->regionId).second) continue;
        maybeEnqueueRegionProxy(c->regionId, c->trackId,
                                /*forceRetranscode=*/false, allowMigration);
    }
}

// Install finished region proxies: record the file on its SampleRegion so the
// collector starts picking it.
//
// This used to open a legacy VideoDecoder on each finished file first — on this,
// the video thread — and park it in a map nothing read. What that open actually
// contributed was a check that the file is usable, and that check now happens
// where it matters: if the preview decoder cannot open a proxy, the tick
// reports the path and demoteUnopenableProxies() takes the proxy out of
// service, so the cell falls back to the next file in the ladder instead of
// staying dark. Here only existence is checked, exactly as the whole-source
// preview proxy has always been installed (drainSourcePreviewResults).
static void drainProxyResults() {
    if (!g_proxyManager) return;

    // Swap the finished-results vector out under ProxyManager's internal mutex
    // (independent of syncEventsMutex — no contention).
    std::vector<ProxyManager::Result> results = g_proxyManager->drainResults();
    if (results.empty()) return;

    struct Ready {
        int         regionId;
        bool        ok;
        std::string outputPath;
        double      startTime;
        double      endTime;
        bool        migration;
    };
    std::vector<Ready> ready;
    ready.reserve(results.size());

    for (auto& r : results) {
        Ready out{ r.regionId, r.ok, r.outputPath, r.startTime, r.endTime, r.migration };
        if (r.ok && (r.outputPath.empty() || !ProxyTranscoder::fileExistsUtf8(r.outputPath))) {
            std::cerr << "[Proxy] region=" << r.regionId
                      << " — reported OK but file missing: " << r.outputPath << "\n";
            out.ok = false;
        }
        ready.push_back(std::move(out));
    }

    // Install under syncEventsMutex — pure in-memory metadata mutation.
    // Legacy intra files superseded by an installed H.264 migration are deleted
    // AFTER the lock is released (retireSupersededProxy takes the compositor
    // mutex and does file I/O).
    std::vector<std::string> superseded;
    {
    std::lock_guard<std::recursive_mutex> lk(syncEventsMutex);
    for (auto& r : ready) {
        SampleRegion* region = g_timeline ? g_timeline->getRegionMutable(r.regionId) : nullptr;
        if (!region) continue;

        // A failed codec migration must not touch the region: its legacy intra
        // proxy is still valid and engaged. Only log it.
        if (!r.ok && r.migration) {
            std::cerr << "[ProxyMigration] region=" << r.regionId
                      << " H.264 re-encode FAILED — keeping the existing intra proxy\n";
            continue;
        }

        // A file the decoder already refused this session stays out of
        // service — see g_unopenableProxyPaths.
        if (r.ok && g_unopenableProxyPaths.count(r.outputPath) > 0) continue;

        if (!r.ok) {
            region->proxyPath.clear();
            region->proxyReady     = false;
            region->proxyStartTime = 0.0;
            region->proxyEndTime   = 0.0;
            noteGenFailure(region->sourceId);   // feed the per-source backoff
            std::cerr << "[Proxy] region=" << r.regionId
                      << " FAILED — will stream from original\n";
            continue;
        }

        region->proxyPath      = r.outputPath;
        region->proxyReady     = true;
        if (region->hasSwappedVideo && !region->swappedVideoPath.empty()) {
            // r.startTime/r.endTime are 0-based offsets into the SWAPPED file
            // (the transcode's input-file coordinate space). Seek math
            // elsewhere (FrameCollector/SyncManager) compares proxyStartTime/
            // proxyEndTime against sourceTime in the region's ORIGINAL-source
            // coordinate space (region->startTime..endTime), so re-anchor:
            // proxy-file time 0 == region->startTime in that space.
            region->proxyStartTime = region->startTime;
            region->proxyEndTime   = region->startTime + (r.endTime - r.startTime);
        } else {
            region->proxyStartTime = r.startTime;
            region->proxyEndTime   = r.endTime;
        }
        noteGenSuccess(region->sourceId);       // reset the failure streak

        std::cout << "[Proxy] region=" << r.regionId
                  << (r.migration ? " migrated to H.264 -> " : " ready -> ")
                  << r.outputPath << "\n";

        // Now engaged on the H.264 file: its legacy intra predecessor is
        // superseded.
        if (g_projectManager) {
            const std::string dir = g_projectManager->getProxiesDir();
            if (r.outputPath == ProxyTranscoder::getRegionProxyPath(dir, r.regionId, ProxyCodec::H264))
                superseded.push_back(
                    ProxyTranscoder::getRegionProxyPath(dir, r.regionId, ProxyCodec::Intra));
        }
    }
    }
    for (const std::string& path : superseded)
        retireSupersededProxy(path);
}

static constexpr int kGenMaxFailures = 2;

static inline long long thumbKey(int sourceId, int bucket) {
    return (static_cast<long long>(sourceId) << 32)
         | static_cast<unsigned int>(bucket + 1);
}

// True if generation is disabled for this source (hit the failure cap).
static bool genDisabled(int sourceId) {
    return g_genDisabled.count(sourceId) > 0;
}

// Record a generation failure; disable the source after kGenMaxFailures and log
// once. Caller must hold syncEventsMutex.
static void noteGenFailure(int sourceId) {
    if (g_genDisabled.count(sourceId) > 0) return;
    const int c = ++g_genFailCount[sourceId];
    if (c >= kGenMaxFailures) {
        g_genDisabled.insert(sourceId);
        std::cerr << "[Gen] generation disabled for source=" << sourceId
                  << ": " << c << " consecutive failures — poster/proxy/thumbnail "
                     "jobs stopped this session; preview uses live decode\n";
    }
}

// Any successful generation clears the streak. Caller must hold syncEventsMutex.
static void noteGenSuccess(int sourceId) {
    g_genFailCount.erase(sourceId);
}

// UTF-8-safe file existence check. std::filesystem on Windows interprets a
// narrow std::string as the ANSI codepage, so a poster sidecar whose name has
// non-ANSI Unicode (e.g. the fullwidth colon in "BFDIA 7： Intruder Alert
// .xlposter.jpg") is reported MISSING even when present. That false-missing was
// silently failing the poster install below, leaving posterReady=false and the
// preview stuck on slow live decode. Convert to a wide path on Windows so the
// lookup matches what the generator (and FFmpeg) actually wrote.
static bool posterFileExists(const std::string& path) {
#if defined(_WIN32) || defined(_WIN64)
    if (path.empty()) return false;
    int n = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    if (n <= 0) { std::error_code ec; return std::filesystem::exists(path, ec); }
    std::wstring w(static_cast<size_t>(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, w.data(), n);
    std::error_code ec;
    return std::filesystem::exists(std::filesystem::path(w), ec);
#else
    std::error_code ec;
    return std::filesystem::exists(path, ec);
#endif
}

// Enqueue a one-shot background poster extraction for a grid source that lacks
// a ready poster. This is the self-heal path for projects imported before
// poster support existed (or where import-time extraction failed): such sources
// load with posterReady=false and would otherwise live-decode the long-GOP
// original forever in poster mode. enqueuePoster() is non-blocking and
// de-duplicated, and ProxyTranscoder::extractPoster runs on a worker thread, so
// the audio/video threads never block on ffmpeg. The result installs on a later
// drainSourcePosterResults() pass. Generation is PREVIEW-ONLY and writes to the
// same project-relative proxies/ dir that posterExists()/the load-time
// re-validation read from — so write and read paths can never diverge.
// MUST be called while holding syncEventsMutex (reads timeline source data and
// the g_posterEnqueued guard set).
static void maybeEnqueueSourcePoster(int sourceId) {
    if (!g_proxyManager || !g_timeline || !g_projectManager) return;

    SourceMedia* src = g_timeline->getSourceMutable(sourceId);
    if (!src || !src->hasVideo) return;

    // FAST PATH (perf-critical): once a poster is engaged in memory this session,
    // there is nothing to do — skip the per-tick filesystem stat below. This block
    // runs for every active event on EVERY preview tick in poster mode, and the
    // posterExists() call underneath is up to three fs::exists/last_write_time
    // syscalls per source. With a full grid that stat storm throttled poster
    // preview to ~1/4 of live FPS. The on-disk sidecar is validated once at
    // import / project-load / prepass; re-validating every frame buys nothing. A
    // re-imported or edited source resets posterReady (see import path), so this
    // early-out can never serve a stale poster.
    if (src->posterReady && !src->posterPath.empty()) return;

    // Per-session attempt guards BEFORE any filesystem stat. This function runs
    // for every active event on EVERY poster-mode tick under syncEventsMutex, and
    // the posterExists() probe below is up to three fs::exists/last_write_time
    // syscalls. Once we have either given up on a source (genDisabled) or already
    // enqueued an extraction this session (g_posterEnqueued), a per-tick disk stat
    // tells us nothing drainSourcePosterResults() won't — so short-circuit here.
    // Combined with the posterReady fast-path above, this bounds posterExists() to
    // AT MOST ONE call per source per session (the first tick we see a not-yet-
    // ready, not-yet-attempted source). The previous ordering ran posterExists()
    // every tick for any source whose poster was still building or had failed
    // generation — that stat storm throttled poster preview to ~1/4 of live FPS.
    if (genDisabled(sourceId)) return;                  // failed too many times
    if (g_posterEnqueued.count(sourceId) > 0) return;   // one attempt per session

    const std::string proxiesDir = g_projectManager->getProxiesDir();

    // First sighting of an unready source this session: ONE disk check for a
    // VALID sidecar (newer than the source) from a prior session. Use
    // ProxyTranscoder::posterExists rather than std::filesystem::exists on
    // posterPath: the latter mis-resolves non-ANSI Unicode filenames on Windows
    // (e.g. the fullwidth colon in "BFDIA 7： Intruder Alert.xlposter.jpg"),
    // reporting a present poster as missing and triggering a needless
    // regeneration that could clobber the good sidecar. If the in-memory flags
    // didn't reflect the on-disk poster (json said false / path empty), engage
    // it now so the next collectRequests binds the poster instead of live
    // decoding — and do NOT enqueue self-heal generation.
    if (ProxyTranscoder::posterExists(src->filePath, proxiesDir)) {
        const std::string poster =
            ProxyTranscoder::getPosterPath(src->filePath, proxiesDir);
        if (!src->posterReady || src->posterPath != poster) {
            src->posterReady = true;
            src->posterPath  = poster;
            std::cout << "[Poster] valid sidecar engaged for source=" << sourceId
                      << " -> " << poster << " (no regeneration)\n";
        }
        return;
    }

    g_posterEnqueued.insert(sourceId);

    ProxyManager::PosterRequest req;
    req.sourceId   = sourceId;
    req.inputPath  = src->filePath;
    req.outputPath = ProxyTranscoder::getPosterPath(src->filePath, proxiesDir);

    std::cout << "[Poster] lazy self-heal enqueue source=" << sourceId
              << " proxiesDir=" << proxiesDir
              << " -> " << req.outputPath << "\n";
    g_proxyManager->enqueuePoster(req);
}

// ── Poster prepass (Option B — PER-CELL) ────────────────────────────────────────
// Warm every PER-CELL poster thumbnail used anywhere on the timeline up-front, so
// poster preview plays from a fully resident cache instead of decoding frames
// lazily mid-playback. Poster mode shows each grid cell its OWN representative
// frame at that cell's source time-offset, so the warm set is every DISTINCT
// (sourceId, bucket) referenced by ANY note across the WHOLE song — not one frame
// per source. (bucket = floor(sourceStartTime), 1s granularity.)
//
// The full set comes from syncManager->getEvents(): rebuildVideoEventsFromClips()
// expands every clip/note into that list (it is the whole-timeline event set, not
// just the active-tick events the video loop renders), so iterating it here covers
// the entire timeline. For each distinct source we also ensure its base poster
// exists as a per-cell FALLBACK (shown until a cell's own thumbnail lands); base
// posters are NOT part of the per-cell hold set.
//
// Thumbnails/posters already on disk are engaged in memory immediately (no
// regeneration, no enqueue); the rest are enqueued on the ProxyManager pool. Only
// freshly-enqueued cell thumbnails are added to the hold set, so the Play gate
// waits for exactly the work this run started and a result that already drained
// can never leave the hold stuck. At most ONE filesystem check per (source,bucket)
// per session (g_thumbnailEnqueued / g_posterEnqueued gates) — the stat-storm
// discipline. Idempotent and non-blocking: a project whose thumbnails are all on
// disk enqueues nothing and leaves g_posterPrepassActive=false (Play stays
// instant). Only call when no prepass is active (callers guard on
// !g_posterPrepassActive). Takes syncEventsMutex (reads timeline + the enqueue
// guard sets + syncManager events), then briefly g_posterPrepassMtx — that order.
static void buildPosterPrepass() {
    if (!g_proxyManager || !g_timeline || !g_projectManager) return;

    std::lock_guard<std::recursive_mutex> lk(syncEventsMutex);
    const std::string proxiesDir = g_projectManager->getProxiesDir();

    // ── Enumerate every distinct source and every distinct (source,bucket) cell
    //    referenced by ANY note across the whole timeline. atTime keeps the actual
    //    source offset of the first note in each bucket so the decode matches the
    //    per-tick maybeEnqueueCellThumbnail path exactly.
    struct CellKey { int sourceId; int bucket; double atTime; };
    std::unordered_set<int>       distinctSources;
    std::unordered_set<long long> seenCells;
    std::vector<CellKey>          distinctCells;
    if (syncManager) {
        for (const VideoEvent& ev : syncManager->getEvents()) {
            const SourceMedia* cs = g_timeline->getSource(ev.sourceId);
            if (!cs || !cs->hasVideo) continue;
            distinctSources.insert(ev.sourceId);
            const double atTime = std::max(0.0, ev.sourceStartTime);
            const int    bucket = static_cast<int>(std::floor(atTime));
            const long long key = thumbKey(ev.sourceId, bucket);
            if (seenCells.insert(key).second)
                distinctCells.push_back({ ev.sourceId, bucket, atTime });
        }
    }

    // ── Base posters (per-source FALLBACK; NOT part of the hold set) ─────────────
    for (int sourceId : distinctSources) {
        SourceMedia* src = g_timeline->getSourceMutable(sourceId);
        if (!src) continue;
        if (src->posterReady && !src->posterPath.empty()) continue;     // engaged
        if (ProxyTranscoder::posterExists(src->filePath, proxiesDir)) { // on disk
            src->posterPath  = ProxyTranscoder::getPosterPath(src->filePath, proxiesDir);
            src->posterReady = true;
            continue;
        }
        if (genDisabled(sourceId)) continue;                 // failed too many times
        if (g_posterEnqueued.count(sourceId) > 0) continue;  // already in flight
        g_posterEnqueued.insert(sourceId);
        ProxyManager::PosterRequest req;
        req.sourceId   = sourceId;
        req.inputPath  = src->filePath;
        req.outputPath = ProxyTranscoder::getPosterPath(src->filePath, proxiesDir);
        // Base poster (atTimeSec<0, frameBucket=-1): one representative frame for
        // the whole source, shared as a fallback by every cell that references it.
        g_proxyManager->enqueuePoster(req);
    }

    // ── Per-cell thumbnails (the warm-up HOLD set) ──────────────────────────────
    std::vector<long long> pendingKeys;
    for (const CellKey& c : distinctCells) {
        SourceMedia* src = g_timeline->getSourceMutable(c.sourceId);
        if (!src) continue;
        if (src->thumbnailPaths.count(c.bucket) > 0) continue;  // already in memory
        if (genDisabled(c.sourceId)) continue;                  // falls back to base
        const long long key = thumbKey(c.sourceId, c.bucket);
        if (g_thumbnailEnqueued.count(key) > 0) continue;       // already attempted
        g_thumbnailEnqueued.insert(key);

        const std::string outPath =
            ProxyTranscoder::getThumbnailPath(src->filePath, proxiesDir, c.bucket);
        // Already on disk from a prior session → engage now, no regeneration.
        if (posterFileExists(outPath)) {
            src->thumbnailPaths[c.bucket] = outPath;
            continue;
        }

        ProxyManager::PosterRequest req;
        req.sourceId    = c.sourceId;
        req.inputPath   = src->filePath;
        req.outputPath  = outPath;
        req.atTimeSec   = c.atTime;     // decode at this cell's source time-offset
        req.frameBucket = c.bucket;     // >=0 marks a per-cell thumbnail result
        g_proxyManager->enqueuePoster(req);
        pendingKeys.push_back(key);
    }

    {
        std::lock_guard<std::mutex> pk(g_posterPrepassMtx);
        g_posterPrepassPending.clear();
        g_posterPrepassPending.insert(pendingKeys.begin(), pendingKeys.end());
        g_posterPrepassTotal     = static_cast<int>(g_posterPrepassPending.size());
        g_posterPrepassCompleted = 0;
        g_posterPrepassActive.store(g_posterPrepassTotal > 0, std::memory_order_relaxed);
    }
    if (!pendingKeys.empty()) g_previewDirty = true;
    std::fprintf(stderr,
                 "[PosterPrepass] armed: %d cell thumbnails to build across %d sources\n",
                 static_cast<int>(pendingKeys.size()),
                 static_cast<int>(distinctSources.size()));
}

// Enqueue a per-offset thumbnail (Fix 2) for a grid/backdrop cell whose source
// time falls in `bucket` (1-second granularity). One attempt per (source,bucket)
// per session; skipped if generation is disabled for the source, the thumbnail
// is already cached in memory, or already on disk. The result installs into
// SourceMedia.thumbnailPaths on a later drainSourcePosterResults() pass, and the
// next collectRequests binds it for that cell. MUST hold syncEventsMutex.
static void maybeEnqueueCellThumbnail(int sourceId, double sourceStartTime) {
    if (!g_proxyManager || !g_timeline || !g_projectManager) return;
    if (genDisabled(sourceId)) return;

    SourceMedia* src = g_timeline->getSourceMutable(sourceId);
    if (!src || !src->hasVideo) return;

    const int bucket = static_cast<int>(std::floor(std::max(0.0, sourceStartTime)));

    // Already cached in memory for this bucket.
    if (src->thumbnailPaths.count(bucket) > 0) return;

    const long long key = thumbKey(sourceId, bucket);
    if (g_thumbnailEnqueued.count(key) > 0) return;   // one attempt per session
    g_thumbnailEnqueued.insert(key);

    const std::string proxiesDir = g_projectManager->getProxiesDir();
    const std::string outPath =
        ProxyTranscoder::getThumbnailPath(src->filePath, proxiesDir, bucket);

    // Already on disk from a prior session → install in memory now, no regen.
    // (posterFileExists is UTF-8-safe; the thumbnail filename carries the source
    // stem, which may contain non-ANSI characters.)
    if (posterFileExists(outPath)) {
        src->thumbnailPaths[bucket] = outPath;
        std::cout << "[Poster] thumbnail reused from disk source=" << sourceId
                  << " bucket=" << bucket << " -> " << outPath << "\n";
        return;
    }

    ProxyManager::PosterRequest req;
    req.sourceId    = sourceId;
    req.inputPath   = src->filePath;
    req.outputPath  = outPath;
    req.atTimeSec   = std::max(0.0, sourceStartTime);   // decode at this cell's time
    req.frameBucket = bucket;

    std::cout << "[Poster] thumbnail enqueue source=" << sourceId
              << " bucket=" << bucket << " t=" << req.atTimeSec
              << " -> " << outPath << "\n";
    g_proxyManager->enqueuePoster(req);
}

// Install finished poster extractions: flip SourceMedia.posterReady/posterPath
// so the next collectRequests binds the poster instead of live-decoding. Mirror
// of drainProxyResults() for source-keyed posters. Takes syncEventsMutex
// internally (pure in-memory metadata mutation — no blocking I/O), so it must
// be called WITHOUT the lock already held (top of the video loop).
static void drainSourcePosterResults() {
    if (!g_proxyManager) return;

    std::vector<ProxyManager::PosterResult> results =
        g_proxyManager->drainPosterResults();
    if (results.empty()) return;

    std::lock_guard<std::recursive_mutex> lk(syncEventsMutex);
    bool anyInstalled = false;
    for (auto& r : results) {
        SourceMedia* src = g_timeline ? g_timeline->getSourceMutable(r.sourceId) : nullptr;
        if (!src) continue;

        const bool ok = r.ok && !r.outputPath.empty() && posterFileExists(r.outputPath);

        if (r.frameBucket >= 0) {
            // ── Per-cell thumbnail (Fix 2) ────────────────────────────────────
            if (ok) {
                src->thumbnailPaths[r.frameBucket] = r.outputPath;
                anyInstalled = true;
                noteGenSuccess(r.sourceId);
                std::cout << "[Poster] thumbnail ready source=" << r.sourceId
                          << " bucket=" << r.frameBucket << " -> " << r.outputPath << "\n";
            } else {
                // Cell keeps falling back to the base poster; count the failure.
                noteGenFailure(r.sourceId);
                std::cerr << "[Poster] thumbnail FAILED source=" << r.sourceId
                          << " bucket=" << r.frameBucket
                          << " — cell falls back to base poster\n";
            }

            // ── Per-cell prepass accounting ───────────────────────────────────
            // The warm-up hold set tracks DISTINCT (source,bucket) cell thumbnails
            // (thumbKey). Erase this cell's key on BOTH success and failure: a
            // failed thumbnail must still leave the set (the cell falls back to the
            // base poster) or the Play gate would hold video forever. Release the
            // video hold the moment the last cell thumbnail resolves.
            if (g_posterPrepassActive.load(std::memory_order_relaxed)) {
                std::lock_guard<std::mutex> pk(g_posterPrepassMtx);
                if (g_posterPrepassPending.erase(thumbKey(r.sourceId, r.frameBucket)) > 0) {
                    ++g_posterPrepassCompleted;
                    if (g_posterPrepassPending.empty()) {
                        g_posterPrepassActive.store(false, std::memory_order_relaxed);
                        g_previewPauseForPosterLoad.store(false);  // resume video
                        g_previewDirty = true;
                    }
                }
            }
            continue;
        }

        // ── Base poster ──────────────────────────────────────────────────────
        if (ok) {
            src->posterPath  = r.outputPath;
            src->posterReady = true;
            anyInstalled = true;
            noteGenSuccess(r.sourceId);
            std::cout << "[Poster] source=" << r.sourceId
                      << " ready -> " << r.outputPath << "\n";
        } else {
            // Leave posterReady=false → poster mode keeps using live frames for
            // this source. g_posterEnqueued still holds the id, so we don't spin.
            noteGenFailure(r.sourceId);
            std::cerr << "[Poster] source=" << r.sourceId
                      << " extraction failed — poster preview uses live frames\n";
        }
        // NOTE: base posters are a per-source FALLBACK and are intentionally NOT
        // tracked by the prepass hold set — only per-cell thumbnails gate the video
        // hold (see the frameBucket>=0 branch above).
    }
    // Force a re-render so a stopped preview reflects the newly-bound poster.
    if (anyInstalled) g_previewDirty = true;
}

// ── Whole-source preview-proxy self-heal ───────────────────────────────────────
// On first preview use of a source, kick off the ONE-TIME background build of a
// small all-intra proxy of the ENTIRE source at min(g_previewProxyTargetHeight,
// srcHeight). Once ready, FrameCollector binds it for ALL preview cells (grid +
// fullscreen), so live preview decodes the cheap intra proxy instead of the 4K
// original. Idempotent: a proxy already on disk for the resolved height is engaged
// without a rebuild; otherwise one build is enqueued per source per session.
// Non-blocking (runs on the ProxyManager pool). MUST hold syncEventsMutex (reads
// timeline source data and the g_sourcePreviewEnqueued guard set).
static void maybeEnqueueSourcePreviewProxy(int sourceId) {
    if (!g_proxyManager || !g_timeline || !g_projectManager) return;

    SourceMedia* src = g_timeline->getSourceMutable(sourceId);
    if (!src || !src->hasVideo) return;
    if (src->width <= 0 || src->height <= 0) return;

    const int h = previewProxyHeightFor(*src);

    // Already engaged at this height — nothing to do. Cheap fast-path so we don't
    // stat the disk every video tick once the proxy is live (this runs per active
    // source per tick). A file vanishing mid-session is re-validated on next load.
    if (src->previewProxyReady && src->previewProxyHeight == h
        && !src->previewProxyPath.empty())
        return;

    // Per-session attempt guards BEFORE the disk probe below — the same ordering
    // maybeEnqueueSourcePoster adopted for the same reason. This runs for every
    // event (not every distinct source) on every tick, and findSourcePreviewProxy
    // is two stat calls plus path building. While a proxy was still building, or
    // after its build failed, the old ordering re-probed the disk once per EVENT
    // per tick: on a 3133-clip project that was ~180 ms of every tick and the
    // preview fell to ~4 fps until the build finished (or forever, on a failure).
    // A finished build engages through drainSourcePreviewResults(), and a target
    // height change clears both this set and the ready flags, so nothing is lost.
    if (genDisabled(sourceId)) return;                       // failed too many times
    if (g_sourcePreviewEnqueued.count(sourceId) > 0) return; // one attempt per session

    const std::string proxiesDir = g_projectManager->getProxiesDir();

    // Already healthy on disk for THIS height, in either codec → engage now, no
    // rebuild (covers a proxy built in a prior session whose JSON flags didn't
    // round-trip, and the idempotent-restart requirement). Codec migration is
    // NOT started from here — only on project open (Project_Load).
    if (const auto found = ProxyTranscoder::findSourcePreviewProxy(src->filePath, proxiesDir, h);
            found.found) {
        const std::string& proxy = found.path;
        // On disk, but the decoder could not open it this session: leave it
        // demoted, and do not queue a rebuild either (ProxyManager would see
        // the same file and call it done).
        if (g_unopenableProxyPaths.count(proxy) > 0) return;
        if (!src->previewProxyReady || src->previewProxyPath != proxy
            || src->previewProxyHeight != h) {
            src->previewProxyReady  = true;
            src->previewProxyPath   = proxy;
            src->previewProxyHeight = h;
            g_previewDirty = true;
            std::cout << "[SourceProxy] valid proxy engaged for source=" << sourceId
                      << " (" << h << "p) -> " << proxy << " (no rebuild)\n";
        }
        return;
    }

    // Not on disk at this height. A proxy of another height (target was changed)
    // stays engaged while this one builds: it is far cheaper to decode than the
    // original.
    g_sourcePreviewEnqueued.insert(sourceId);

    ProxyManager::SourcePreviewRequest req;
    req.sourceId    = sourceId;
    req.inputPath   = src->filePath;
    req.codec       = ProxyTranscoder::codecForTargetSize(
        static_cast<int>(std::lround(static_cast<double>(src->width) * h / src->height)), h);
    req.outputPath  = ProxyTranscoder::getSourcePreviewProxyPath(
        src->filePath, proxiesDir, h, /*highBitDepth=*/false, req.codec);
    req.proxyHeight = h;

    std::cout << "[SourceProxy] whole-source preview proxy enqueue source=" << sourceId
              << " (" << h << "p, " << ProxyTranscoder::codecTag(req.codec) << ") -> "
              << req.outputPath << "\n";
    g_proxyManager->enqueueSourcePreview(req);
}

// Install finished whole-source preview-proxy builds: flip
// SourceMedia.previewProxyReady/Path/Height so the next collectRequests binds the
// proxy for ALL cells. Mirror of drainSourcePosterResults(). Takes
// syncEventsMutex internally (pure in-memory metadata mutation), so call it
// WITHOUT the lock held (top of the video loop).
static void drainSourcePreviewResults() {
    if (!g_proxyManager) return;

    std::vector<ProxyManager::SourcePreviewResult> results =
        g_proxyManager->drainSourcePreviewResults();
    if (results.empty()) return;

    std::vector<std::string> superseded;   // retired after the lock (see drainProxyResults)
    {
    std::lock_guard<std::recursive_mutex> lk(syncEventsMutex);
    bool anyInstalled = false;
    for (auto& r : results) {
        SourceMedia* src = g_timeline ? g_timeline->getSourceMutable(r.sourceId) : nullptr;
        if (!src) continue;

        const bool ok = r.ok && !r.outputPath.empty() && posterFileExists(r.outputPath);
        // A file the decoder already refused this session stays out of service.
        if (ok && g_unopenableProxyPaths.count(r.outputPath) > 0) continue;
        if (ok) {
            src->previewProxyPath   = r.outputPath;
            src->previewProxyReady  = true;
            src->previewProxyHeight = r.proxyHeight;
            anyInstalled = true;
            noteGenSuccess(r.sourceId);
            std::cout << "[SourceProxy] source=" << r.sourceId
                      << (r.migration ? " migrated to H.264" : " ready")
                      << " (" << r.proxyHeight << "p) -> " << r.outputPath << "\n";
            // Preview now reads the H.264 file; the legacy intra proxy of the
            // same height is superseded. (project.json is re-resolved from disk
            // on load, so a save made before this point that still names the
            // legacy file self-corrects — see ProjectManager::loadProject.)
            if (g_projectManager && r.outputPath == ProxyTranscoder::getSourcePreviewProxyPath(
                    src->filePath, g_projectManager->getProxiesDir(), r.proxyHeight,
                    /*highBitDepth=*/false, ProxyCodec::H264)) {
                superseded.push_back(ProxyTranscoder::getSourcePreviewProxyPath(
                    src->filePath, g_projectManager->getProxiesDir(), r.proxyHeight,
                    /*highBitDepth=*/false, ProxyCodec::Intra));
            }
        } else if (r.migration) {
            // The legacy proxy is untouched and still engaged — nothing to undo,
            // and a failed optional re-encode must not feed the generation
            // back-off that would stop THIS source's ordinary proxy/poster work.
            std::cerr << "[ProxyMigration] source=" << r.sourceId
                      << " H.264 re-encode FAILED — keeping the existing intra proxy\n";
        } else {
            // Leave previewProxyReady=false → preview keeps using poster/original
            // for this source. g_sourcePreviewEnqueued still holds the id, so we
            // don't respin this session.
            noteGenFailure(r.sourceId);
            std::cerr << "[SourceProxy] source=" << r.sourceId
                      << " build failed — preview falls back to poster/original\n";
        }
        // The target height changed while this one was building (one build per
        // source at a time): go on to the right size.
        if (r.proxyHeight != previewProxyHeightFor(*src)) {
            g_sourcePreviewEnqueued.erase(r.sourceId);
            maybeEnqueueSourcePreviewProxy(r.sourceId);
        }
    }
    if (anyInstalled) g_previewDirty = true;
    }
    for (const std::string& path : superseded)
        retireSupersededProxy(path);
}

// JS↔C++ conversion helpers (model types)

static JsonApi::Object clipModulationToJs(JsonApi::Env env, const ClipModulation& m) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("enabled", JsonApi::Boolean::New(env, m.enabled));

    JsonApi::Object vib = JsonApi::Object::New(env);
    vib.Set("enabled",               JsonApi::Boolean::New(env, m.vibrato.enabled));
    vib.Set("depthCents",            JsonApi::Number::New (env, m.vibrato.depthCents));
    vib.Set("rateMode",              JsonApi::String::New (env, vibratoRateModeToString(m.vibrato.rateMode)));
    vib.Set("rateHz",                JsonApi::Number::New (env, m.vibrato.rateHz));
    vib.Set("syncDivision",          JsonApi::String::New (env, vibratoSyncDivisionToString(m.vibrato.syncDivision)));
    vib.Set("shape",                 JsonApi::String::New (env, vibratoShapeToString(m.vibrato.shape)));
    vib.Set("phaseResetOnClipStart", JsonApi::Boolean::New(env, m.vibrato.phaseResetOnClipStart));
    vib.Set("phaseOffset",           JsonApi::Number::New (env, m.vibrato.phaseOffset));
    {
        JsonApi::Array arr = JsonApi::Array::New(env, m.vibrato.customShape.size());
        for (uint32_t i = 0; i < m.vibrato.customShape.size(); ++i) {
            JsonApi::Object bp = JsonApi::Object::New(env);
            bp.Set("time",  JsonApi::Number::New(env, m.vibrato.customShape[i].time));
            bp.Set("value", JsonApi::Number::New(env, m.vibrato.customShape[i].value));
            arr.Set(i, std::move(bp));
        }
        vib.Set("customShape", std::move(arr));
    }
    o.Set("vibrato", std::move(vib));

    JsonApi::Object scr = JsonApi::Object::New(env);
    scr.Set("enabled",            JsonApi::Boolean::New(env, m.scratch.enabled));
    scr.Set("timeMode",           JsonApi::String::New (env, scratchTimeModeToString(m.scratch.timeMode)));
    scr.Set("smoothingMs",        JsonApi::Number::New (env, m.scratch.smoothingMs));
    scr.Set("gainCompensationDb", JsonApi::Number::New (env, m.scratch.gainCompensationDb));
    scr.Set("edgeMode",           JsonApi::String::New (env, scratchEdgeModeToString(m.scratch.edgeMode)));
    {
        JsonApi::Array arr = JsonApi::Array::New(env, m.scratch.curve.size());
        for (uint32_t i = 0; i < m.scratch.curve.size(); ++i) {
            JsonApi::Object pt = JsonApi::Object::New(env);
            pt.Set("time",           JsonApi::Number::New(env, m.scratch.curve[i].time));
            pt.Set("rateMultiplier", JsonApi::Number::New(env, m.scratch.curve[i].rateMultiplier));
            pt.Set("curve",          JsonApi::Number::New(env, m.scratch.curve[i].curve));
            arr.Set(i, std::move(pt));
        }
        scr.Set("curve", std::move(arr));
    }
    o.Set("scratch", std::move(scr));

    JsonApi::Object vid = JsonApi::Object::New(env);
    vid.Set("vibratoSwirlEnabled",    JsonApi::Boolean::New(env, m.video.vibratoSwirlEnabled));
    vid.Set("scratchWaveEnabled",     JsonApi::Boolean::New(env, m.video.scratchWaveEnabled));
    vid.Set("swirlAmount",            JsonApi::Number::New (env, m.video.swirlAmount));
    vid.Set("swirlRadius",            JsonApi::Number::New (env, m.video.swirlRadius));
    vid.Set("swirlCenterX",           JsonApi::Number::New (env, m.video.swirlCenterX));
    vid.Set("swirlCenterY",           JsonApi::Number::New (env, m.video.swirlCenterY));
    vid.Set("waveAmount",             JsonApi::Number::New (env, m.video.waveAmount));
    vid.Set("waveFrequency",          JsonApi::Number::New (env, m.video.waveFrequency));
    vid.Set("smearAmount",            JsonApi::Number::New (env, m.video.smearAmount));
    vid.Set("reverseWaveWithScratch", JsonApi::Boolean::New(env, m.video.reverseWaveWithScratch));
    o.Set("video", std::move(vid));

    return o;
}

// Partial-update merge: start from `base` (current clip state) and override
// fields present and well-typed on the JS object. Unknown fields are ignored;
// missing nested objects preserve existing values; invalid enum strings fall
// back to the existing value (consistent with Timeline_SetClipParams style).
static ClipModulation jsToClipModulation(const JsonApi::Object& o,
                                         const ClipModulation& base) {
    ClipModulation m = base;

    if (o.Has("enabled") && o.Get("enabled").IsBoolean())
        m.enabled = o.Get("enabled").As<JsonApi::Boolean>().Value();

    if (o.Has("vibrato") && o.Get("vibrato").IsObject()) {
        JsonApi::Object v = o.Get("vibrato").As<JsonApi::Object>();
        if (v.Has("enabled") && v.Get("enabled").IsBoolean())
            m.vibrato.enabled = v.Get("enabled").As<JsonApi::Boolean>().Value();
        if (v.Has("depthCents") && v.Get("depthCents").IsNumber())
            m.vibrato.depthCents = v.Get("depthCents").As<JsonApi::Number>().FloatValue();
        if (v.Has("rateMode") && v.Get("rateMode").IsString())
            m.vibrato.rateMode = stringToVibratoRateMode(
                v.Get("rateMode").As<JsonApi::String>().Utf8Value());
        if (v.Has("rateHz") && v.Get("rateHz").IsNumber())
            m.vibrato.rateHz = v.Get("rateHz").As<JsonApi::Number>().FloatValue();
        if (v.Has("syncDivision") && v.Get("syncDivision").IsString())
            m.vibrato.syncDivision = stringToVibratoSyncDivision(
                v.Get("syncDivision").As<JsonApi::String>().Utf8Value());
        if (v.Has("shape") && v.Get("shape").IsString())
            m.vibrato.shape = stringToVibratoShape(
                v.Get("shape").As<JsonApi::String>().Utf8Value());
        if (v.Has("phaseResetOnClipStart") && v.Get("phaseResetOnClipStart").IsBoolean())
            m.vibrato.phaseResetOnClipStart =
                v.Get("phaseResetOnClipStart").As<JsonApi::Boolean>().Value();
        if (v.Has("phaseOffset") && v.Get("phaseOffset").IsNumber())
            m.vibrato.phaseOffset = v.Get("phaseOffset").As<JsonApi::Number>().FloatValue();
        if (v.Has("customShape") && v.Get("customShape").IsArray()) {
            JsonApi::Array arr = v.Get("customShape").As<JsonApi::Array>();
            std::vector<SampleRegion::LfoBreakpoint> bps;
            bps.reserve(arr.Length());
            for (uint32_t i = 0; i < arr.Length(); ++i) {
                if (!arr.Get(i).IsObject()) continue;
                JsonApi::Object bp = arr.Get(i).As<JsonApi::Object>();
                SampleRegion::LfoBreakpoint b;
                if (bp.Has("time")  && bp.Get("time").IsNumber())
                    b.time  = bp.Get("time").As<JsonApi::Number>().FloatValue();
                if (bp.Has("value") && bp.Get("value").IsNumber())
                    b.value = bp.Get("value").As<JsonApi::Number>().FloatValue();
                bps.push_back(b);
            }
            m.vibrato.customShape = std::move(bps);
        }
    }

    if (o.Has("scratch") && o.Get("scratch").IsObject()) {
        JsonApi::Object s = o.Get("scratch").As<JsonApi::Object>();
        if (s.Has("enabled") && s.Get("enabled").IsBoolean())
            m.scratch.enabled = s.Get("enabled").As<JsonApi::Boolean>().Value();
        if (s.Has("timeMode") && s.Get("timeMode").IsString())
            m.scratch.timeMode = stringToScratchTimeMode(
                s.Get("timeMode").As<JsonApi::String>().Utf8Value());
        if (s.Has("smoothingMs") && s.Get("smoothingMs").IsNumber())
            m.scratch.smoothingMs = std::max(0.0f,
                s.Get("smoothingMs").As<JsonApi::Number>().FloatValue());
        if (s.Has("gainCompensationDb") && s.Get("gainCompensationDb").IsNumber())
            m.scratch.gainCompensationDb =
                s.Get("gainCompensationDb").As<JsonApi::Number>().FloatValue();
        if (s.Has("edgeMode") && s.Get("edgeMode").IsString())
            m.scratch.edgeMode = stringToScratchEdgeMode(
                s.Get("edgeMode").As<JsonApi::String>().Utf8Value());
        if (s.Has("curve") && s.Get("curve").IsArray()) {
            JsonApi::Array arr = s.Get("curve").As<JsonApi::Array>();
            std::vector<ClipModulation::ScratchPoint> pts;
            pts.reserve(arr.Length());
            for (uint32_t i = 0; i < arr.Length(); ++i) {
                if (!arr.Get(i).IsObject()) continue;
                JsonApi::Object pj = arr.Get(i).As<JsonApi::Object>();
                ClipModulation::ScratchPoint p;
                if (pj.Has("time") && pj.Get("time").IsNumber())
                    p.time = pj.Get("time").As<JsonApi::Number>().FloatValue();
                if (pj.Has("rateMultiplier") && pj.Get("rateMultiplier").IsNumber())
                    p.rateMultiplier = pj.Get("rateMultiplier").As<JsonApi::Number>().FloatValue();
                if (pj.Has("curve") && pj.Get("curve").IsNumber())
                    p.curve = pj.Get("curve").As<JsonApi::Number>().FloatValue();
                // Phase D.1 hardening: sanitize NaN/Inf so the audio
                // evaluator never sees a non-finite curve value.
                if (!std::isfinite(p.time))           p.time = 0.0f;
                if (!std::isfinite(p.rateMultiplier)) p.rateMultiplier = 1.0f;
                if (!std::isfinite(p.curve))          p.curve = 0.0f;
                pts.push_back(p);
            }
            // The evaluator assumes points are time-sorted. Use stable_sort to
            // preserve author order for ties (e.g. an instantaneous step from
            // one rate to another at the same time).
            std::stable_sort(pts.begin(), pts.end(),
                [](const ClipModulation::ScratchPoint& a,
                   const ClipModulation::ScratchPoint& b) {
                    return a.time < b.time;
                });
            m.scratch.curve = std::move(pts);
        }
    }

    if (o.Has("video") && o.Get("video").IsObject()) {
        JsonApi::Object v = o.Get("video").As<JsonApi::Object>();
        if (v.Has("vibratoSwirlEnabled") && v.Get("vibratoSwirlEnabled").IsBoolean())
            m.video.vibratoSwirlEnabled = v.Get("vibratoSwirlEnabled").As<JsonApi::Boolean>().Value();
        if (v.Has("scratchWaveEnabled") && v.Get("scratchWaveEnabled").IsBoolean())
            m.video.scratchWaveEnabled = v.Get("scratchWaveEnabled").As<JsonApi::Boolean>().Value();
        if (v.Has("swirlAmount") && v.Get("swirlAmount").IsNumber())
            m.video.swirlAmount = v.Get("swirlAmount").As<JsonApi::Number>().FloatValue();
        if (v.Has("swirlRadius") && v.Get("swirlRadius").IsNumber())
            m.video.swirlRadius = v.Get("swirlRadius").As<JsonApi::Number>().FloatValue();
        if (v.Has("swirlCenterX") && v.Get("swirlCenterX").IsNumber())
            m.video.swirlCenterX = v.Get("swirlCenterX").As<JsonApi::Number>().FloatValue();
        if (v.Has("swirlCenterY") && v.Get("swirlCenterY").IsNumber())
            m.video.swirlCenterY = v.Get("swirlCenterY").As<JsonApi::Number>().FloatValue();
        if (v.Has("waveAmount") && v.Get("waveAmount").IsNumber())
            m.video.waveAmount = v.Get("waveAmount").As<JsonApi::Number>().FloatValue();
        if (v.Has("waveFrequency") && v.Get("waveFrequency").IsNumber())
            m.video.waveFrequency = v.Get("waveFrequency").As<JsonApi::Number>().FloatValue();
        if (v.Has("smearAmount") && v.Get("smearAmount").IsNumber())
            m.video.smearAmount = v.Get("smearAmount").As<JsonApi::Number>().FloatValue();
        if (v.Has("reverseWaveWithScratch") && v.Get("reverseWaveWithScratch").IsBoolean())
            m.video.reverseWaveWithScratch =
                v.Get("reverseWaveWithScratch").As<JsonApi::Boolean>().Value();
    }

    return m;
}

JsonApi::Value opaqueJsonToValue(JsonApi::Env env, const nlohmann::json& value);

static JsonApi::Object clipToJs(JsonApi::Env env, const Clip& c) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("id",                JsonApi::Number::New(env, c.id));
    o.Set("trackId",           JsonApi::Number::New(env, c.trackId));
    o.Set("regionId",          JsonApi::Number::New(env, c.regionId));
    o.Set("positionTicks",     JsonApi::Number::New(env, static_cast<double>(c.position.ticks)));
    o.Set("durationTicks",     JsonApi::Number::New(env, static_cast<double>(c.duration.ticks)));
    o.Set("regionOffsetTicks", JsonApi::Number::New(env, static_cast<double>(c.regionOffset.ticks)));
    o.Set("syllableIndex",     JsonApi::Number::New(env, c.syllableIndex));
    o.Set("velocity",          JsonApi::Number::New(env, c.velocity));
    o.Set("pitchOffset",       JsonApi::Number::New(env, c.pitchOffset));
    o.Set("pitchOffsetCents",  JsonApi::Number::New(env, c.pitchOffsetCents));
    o.Set("reversed",          JsonApi::Boolean::New(env, c.reversed));
    o.Set("stretchRatio",      JsonApi::Number::New(env, c.stretchRatio));
    o.Set("stretchMethod",     JsonApi::Number::New(env, static_cast<int>(c.stretchMethod)));
    o.Set("formantPreserve",   JsonApi::Boolean::New(env, c.formantPreserve));
    float fadeInPercent = c.fadeInPercent;
    float fadeOutPercent = c.fadeOutPercent;
    normalizeClipFadePercents(fadeInPercent, fadeOutPercent);
    o.Set("fadeInPercent",     JsonApi::Number::New(env, fadeInPercent));
    o.Set("fadeOutPercent",    JsonApi::Number::New(env, fadeOutPercent));
    o.Set("fadeInX1",          JsonApi::Number::New(env, c.fadeInX1));
    o.Set("fadeInY1",          JsonApi::Number::New(env, c.fadeInY1));
    o.Set("fadeInX2",          JsonApi::Number::New(env, c.fadeInX2));
    o.Set("fadeInY2",          JsonApi::Number::New(env, c.fadeInY2));
    o.Set("fadeOutX1",         JsonApi::Number::New(env, c.fadeOutX1));
    o.Set("fadeOutY1",         JsonApi::Number::New(env, c.fadeOutY1));
    o.Set("fadeOutX2",         JsonApi::Number::New(env, c.fadeOutX2));
    o.Set("fadeOutY2",         JsonApi::Number::New(env, c.fadeOutY2));
    o.Set("modulation",        clipModulationToJs(env, c.modulation));
    // Lens {base, keys}, so every JS rebuild of a clip (paste, split,
    // duplicate: all go through jsToClip) keeps it. Without it a rebuilt clip
    // is Clip{}, i.e. fit = Cover, and an old Stretch clip would change.
    o.Set("lens",              opaqueJsonToValue(env, lensroam::lensTrackToJson(c.lens)));
    // Clip Color Grade, for the same reason as the lens: every JS rebuild of a
    // clip (paste, duplicate, Shift+drag) goes through jsToClip and must carry
    // it. Only when it is not the default, so an ungraded clip costs nothing
    // on the wire and `clip.colorGrade` doubles as the "has a grade" flag.
    if (!c.colorGrade.isDefault())
        o.Set("colorGrade",    opaqueJsonToValue(env, xleth::grade::colorGradeToJson(c.colorGrade)));
    return o;
}

// Post-state of a bounded id set, read straight back out of the timeline.
// Every batch mutation answers with this instead of leaving the renderer to
// refetch the entire project (see timeline_moveClipsBatch). Ids the timeline no
// longer resolves are skipped rather than emitted as holes — a caller that
// needs to know what vanished reads the command's own removed-id list.
static JsonApi::Array clipsByIdToJs(JsonApi::Env env, const std::vector<int>& ids)
{
    JsonApi::Array arr = JsonApi::Array::New(env);
    uint32_t n = 0;
    for (int id : ids) {
        const Clip* c = g_timeline ? g_timeline->getClip(id) : nullptr;
        if (!c) continue;
        arr.Set(n++, clipToJs(env, *c));
    }
    return arr;
}

static JsonApi::Array intVectorToJs(JsonApi::Env env, const std::vector<int>& values)
{
    JsonApi::Array arr = JsonApi::Array::New(env, values.size());
    for (size_t i = 0; i < values.size(); ++i)
        arr.Set(static_cast<uint32_t>(i), JsonApi::Number::New(env, values[i]));
    return arr;
}

JsonApi::Value opaqueJsonToValue(JsonApi::Env env, const nlohmann::json& value) {
    if (value.is_null())
        return env.Null();
    if (value.is_boolean())
        return JsonApi::Boolean::New(env, value.get<bool>());
    if (value.is_number_integer())
        return JsonApi::Number::New(env, static_cast<double>(value.get<int64_t>()));
    if (value.is_number_unsigned())
        return JsonApi::Number::New(env, static_cast<double>(value.get<uint64_t>()));
    if (value.is_number_float())
        return JsonApi::Number::New(env, value.get<double>());
    if (value.is_string())
        return JsonApi::String::New(env, value.get<std::string>());
    if (value.is_array()) {
        JsonApi::Array arr = JsonApi::Array::New(env, value.size());
        for (std::size_t i = 0; i < value.size(); ++i)
            arr.Set(static_cast<uint32_t>(i), opaqueJsonToValue(env, value[i]));
        return arr;
    }

    JsonApi::Object obj = JsonApi::Object::New(env);
    for (auto it = value.begin(); it != value.end(); ++it) {
        // The bridge reads this key as "a buffer at this address"; here it is file data.
        if (it.key() == JsonApi::detail::kType) continue;
        obj.Set(it.key(), opaqueJsonToValue(env, it.value()));
    }
    return obj;
}

nlohmann::json valueToJson(const JsonApi::Value& value) {
    if (value.IsNull() || value.IsUndefined())
        return nullptr;
    if (value.IsBoolean())
        return value.As<JsonApi::Boolean>().Value();
    if (value.IsNumber())
        return value.As<JsonApi::Number>().DoubleValue();
    if (value.IsString())
        return value.As<JsonApi::String>().Utf8Value();
    if (value.IsArray()) {
        JsonApi::Array arr = value.As<JsonApi::Array>();
        nlohmann::json out = nlohmann::json::array();
        const uint32_t len = arr.Length();
        for (uint32_t i = 0; i < len; ++i)
            out.push_back(valueToJson(arr.Get(i)));
        return out;
    }
    if (value.IsObject()) {
        JsonApi::Object obj = value.As<JsonApi::Object>();
        JsonApi::Array keys = obj.GetPropertyNames();
        nlohmann::json out = nlohmann::json::object();
        const uint32_t len = keys.Length();
        for (uint32_t i = 0; i < len; ++i) {
            JsonApi::Value keyValue = keys.Get(i);
            if (!keyValue.IsString()) continue;
            const std::string key = keyValue.As<JsonApi::String>().Utf8Value();
            out[key] = valueToJson(obj.Get(key.c_str()));
        }
        return out;
    }
    return nullptr;
}

// [{ targetTrackId, gain }] for a track's sends (FL multi-wiring).
static JsonApi::Array trackSendsToJs(JsonApi::Env env, const TrackInfo& t) {
    JsonApi::Array arr = JsonApi::Array::New(env, t.sends.size());
    for (size_t k = 0; k < t.sends.size(); ++k) {
        JsonApi::Object e = JsonApi::Object::New(env);
        e.Set("targetTrackId", JsonApi::Number::New(env, t.sends[k].targetTrackId));
        e.Set("gain",          JsonApi::Number::New(env, t.sends[k].gain));
        arr.Set(static_cast<uint32_t>(k), e);
    }
    return arr;
}

// Motion view Parent as reported (design 2.1): the stored id, or -1 when there
// is none, it names the track itself, or it is dangling (no such track).
static int reportedParentTrackId(const TrackInfo& t) {
    const int p = t.parentTrackId;
    if (p < 0 || p == t.id) return -1;
    if (!g_timeline || !g_timeline->getTrack(p)) return -1;
    return p;
}

// Clones (model/Clone.h): a Clone track's settings as the UI reads them.
//   { cloneOf, kind: 'Voice'|'Trail', voice (1-based; 0 for a Trail or a
//     dangling clone), lensMode, delayTicks, tint, opacity, opacityKeys }
static JsonApi::Object cloneToJs(JsonApi::Env env, const TrackInfo& t) {
    JsonApi::Object c = JsonApi::Object::New(env);
    c.Set("cloneOf",  JsonApi::Number::New(env, t.cloneOf));
    c.Set("kind",     JsonApi::String::New(env, clones::cloneKindToString(t.cloneKind)));
    c.Set("voice",    JsonApi::Number::New(env, g_timeline ? clones::voiceNumberOf(*g_timeline, t) : 0));
    c.Set("lensMode", JsonApi::String::New(env, clones::cloneLensModeToString(t.cloneLensMode)));
    c.Set("delayTicks", JsonApi::Number::New(env, t.trail.delayTicks));
    c.Set("tint",     JsonApi::String::New(env, clones::tintToString(t.trail.tintRgb)));
    c.Set("opacity",  JsonApi::Number::New(env, t.trail.opacity));
    c.Set("opacityKeys", opaqueJsonToValue(env, clones::opacityKeysToJson(t.trail.opacityKeys)));
    return c;
}

static JsonApi::Object trackToJs(JsonApi::Env env, const TrackInfo& t) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("id",                JsonApi::Number::New(env, t.id));
    o.Set("name",              JsonApi::String::New(env, t.name));
    o.Set("volume",            JsonApi::Number::New(env, t.volume));
    o.Set("pan",               JsonApi::Number::New(env, t.pan));
    o.Set("stereoSpread",      JsonApi::Number::New(env, t.stereoSpread));
    o.Set("muted",             JsonApi::Boolean::New(env, t.muted));
    o.Set("solo",              JsonApi::Boolean::New(env, t.solo));
    o.Set("visualOnly",        JsonApi::Boolean::New(env, t.visualOnly));
    o.Set("videoHidden",       JsonApi::Boolean::New(env, t.videoHidden));
    o.Set("order",             JsonApi::Number::New(env, t.order));
    o.Set("type",              JsonApi::String::New(env, trackTypeToString(t.type)));
    o.Set("fxMode",            JsonApi::String::New(env, trackFxModeToString(t.fxMode)));
    // Motion view Parent: the stored id, -1 = none (dangling / self report -1).
    o.Set("parentTrackId",     JsonApi::Number::New(env, reportedParentTrackId(t)));
    // Clones: the source (-1 = an ordinary track) and, on a Clone, its settings.
    o.Set("cloneOf",           JsonApi::Number::New(env, t.cloneOf));
    if (t.isClone())
        o.Set("clone", cloneToJs(env, t));
    if (t.hasGraphState)
        o.Set("graphState", opaqueJsonToValue(env, t.graphState));
    // videoFlipMode: derived from videoFlipConfig for UI backward compatibility
    // until Phase 5 replaces the context-menu submenu with the v2 Flip Properties panel.
    o.Set("videoFlipMode", JsonApi::String::New(env, videoFlipConfigToLegacyMode(t.videoFlipConfig)));
    {
        // videoFlipConfig: full v2 configuration object (new API).
        const VideoFlipConfig& cfg = t.videoFlipConfig;
        JsonApi::Object fc = JsonApi::Object::New(env);
        fc.Set("enabled",         JsonApi::Boolean::New(env, cfg.enabled));
        fc.Set("startStateIndex", JsonApi::Number::New(env, cfg.startStateIndex));

        JsonApi::Array states = JsonApi::Array::New(env, cfg.states.size());
        for (uint32_t i = 0; i < static_cast<uint32_t>(cfg.states.size()); ++i) {
            JsonApi::Object s = JsonApi::Object::New(env);
            s.Set("id",          JsonApi::String::New(env, cfg.states[i].id));
            s.Set("orientation", JsonApi::String::New(env, orientationToString(cfg.states[i].orientation)));
            s.Set("label",       JsonApi::String::New(env, cfg.states[i].label));
            states[i] = s;
        }
        fc.Set("states", states);

        JsonApi::Object mod = JsonApi::Object::New(env);
        mod.Set("type", JsonApi::String::New(env, videoFlipModifierTypeToString(cfg.modifier.type)));
        JsonApi::Object mcfg = JsonApi::Object::New(env);
        if (cfg.modifier.type == VideoFlipModifier::Type::SpecificPitches) {
            JsonApi::Array pitches = JsonApi::Array::New(env, cfg.modifier.pitches.size());
            for (uint32_t i = 0; i < static_cast<uint32_t>(cfg.modifier.pitches.size()); ++i)
                pitches[i] = JsonApi::Number::New(env, cfg.modifier.pitches[i]);
            mcfg.Set("pitches", pitches);
        } else if (cfg.modifier.type == VideoFlipModifier::Type::EveryNBeats) {
            mcfg.Set("n",           JsonApi::Number::New(env, cfg.modifier.n));
            mcfg.Set("subdivision", JsonApi::String::New(env,
                videoFlipSubdivisionToString(cfg.modifier.subdivision)));
        }
        mod.Set("config", mcfg);
        fc.Set("modifier", mod);
        o.Set("videoFlipConfig", fc);
    }
    o.Set("videoHoldLastFrame", JsonApi::Boolean::New(env, t.videoHoldLastFrame));
    // Negative = unlimited. Emitted as a plain number so the renderer can test
    // `< 0` without a second "isUnlimited" flag to keep in sync.
    o.Set("videoHoldLastFrameThresholdBeats",
          JsonApi::Number::New(env, t.videoHoldLastFrameThresholdBeats));
    o.Set("videoHoldSmart",       JsonApi::Boolean::New(env, t.videoHoldSmart));
    o.Set("videoHoldKeepPlaying", JsonApi::Boolean::New(env, t.videoHoldKeepPlaying));
    o.Set("cornerRadius",      JsonApi::Number::New(env, t.cornerRadius));
    o.Set("gapScaleOverride",  JsonApi::Number::New(env, t.gapScaleOverride));
    o.Set("subdivisionFactor", JsonApi::Number::New(env, t.subdivisionFactor));
    // Pass 6D + 6F — track color metadata (UI-only). Always emit mode; emit
    // slot only for PaletteSlot mode and trackColorCustom only for Custom mode
    // so other modes don't carry stale fields.
    o.Set("trackColorMode", JsonApi::String::New(env, trackColorModeToString(t.trackColorMode)));
    if (t.trackColorMode == TrackColorMode::PaletteSlot
        && t.trackColorSlot >= 1 && t.trackColorSlot <= 16) {
        o.Set("trackColorSlot", JsonApi::Number::New(env, t.trackColorSlot));
    }
    if (t.trackColorMode == TrackColorMode::Custom
        && isValidTrackCustomColor(t.trackColorCustom)) {
        o.Set("trackColorCustom", JsonApi::String::New(env, t.trackColorCustom));
    }
    {
        JsonApi::Object b = JsonApi::Object::New(env);
        b.Set("enabled",      JsonApi::Boolean::New(env, t.bounce.enabled));
        b.Set("directionDeg", JsonApi::Number::New(env, t.bounce.directionDeg));
        b.Set("distance",     JsonApi::Number::New(env, t.bounce.distance));
        b.Set("durationMs",   JsonApi::Number::New(env, t.bounce.durationMs));
        b.Set("squashAmount", JsonApi::Number::New(env, t.bounce.squashAmount));
        b.Set("overshoot",    JsonApi::Number::New(env, t.bounce.overshoot));
        b.Set("repeatCount",  JsonApi::Number::New(env, t.bounce.repeatCount));
        b.Set("easingType",   JsonApi::Number::New(env, t.bounce.easingType));
        o.Set("bounce", b);
    }
    {
        // Serialize ZoomPanRot settings
        JsonApi::Object z = JsonApi::Object::New(env);
        const auto& zpr = t.zoomPanRot;
        z.Set("enabled",        JsonApi::Boolean::New(env, zpr.enabled));
        z.Set("startZoom",      JsonApi::Number::New(env, zpr.startZoom));
        z.Set("targetZoom",     JsonApi::Number::New(env, zpr.targetZoom));
        z.Set("startPanX",      JsonApi::Number::New(env, zpr.startPanX));
        z.Set("startPanY",      JsonApi::Number::New(env, zpr.startPanY));
        z.Set("targetPanX",     JsonApi::Number::New(env, zpr.targetPanX));
        z.Set("targetPanY",     JsonApi::Number::New(env, zpr.targetPanY));
        z.Set("startRotation",  JsonApi::Number::New(env, zpr.startRotation));
        z.Set("targetRotation", JsonApi::Number::New(env, zpr.targetRotation));
        z.Set("durationMs",     JsonApi::Number::New(env, zpr.durationMs));
        z.Set("zoomEasing",     JsonApi::Number::New(env, zpr.zoomEasing));
        z.Set("panEasing",      JsonApi::Number::New(env, zpr.panEasing));
        z.Set("rotEasing",      JsonApi::Number::New(env, zpr.rotEasing));
        z.Set("overshoot",      JsonApi::Number::New(env, zpr.overshoot));
        z.Set("lengthMode",           JsonApi::Number::New(env, static_cast<int>(zpr.lengthMode)));
        z.Set("musicalDivision",      JsonApi::Number::New(env, zpr.musicalDivision));
        z.Set("notePercentage",       JsonApi::Number::New(env, zpr.notePercentage));
        z.Set("onEndMode",            JsonApi::Number::New(env, static_cast<int>(zpr.onEndMode)));
        z.Set("retriggerMode",        JsonApi::Number::New(env, static_cast<int>(zpr.retriggerMode)));
        z.Set("retriggerCrossfadeMs", JsonApi::Number::New(env, zpr.retriggerCrossfadeMs));
        z.Set("presetName",           JsonApi::String::New(env, zpr.presetName));
        z.Set("tracksAuthored",       JsonApi::Boolean::New(env, zpr.tracks.authored));
        z.Set("tracks",               opaqueJsonToValue(env, zprTracksToJson(zpr.tracks)));
        z.Set("motionBlur",           opaqueJsonToValue(env, motionBlurToJson(zpr.motionBlur)));
        o.Set("zoomPanRot", z);
    }
    {
        // Serialize PingPong settings
        JsonApi::Object p = JsonApi::Object::New(env);
        const auto& pp = t.pingPong;
        p.Set("enabled",         JsonApi::Boolean::New(env, pp.enabled));
        p.Set("regionStartPct",  JsonApi::Number::New(env, pp.regionStartPct));
        p.Set("regionEndPct",    JsonApi::Number::New(env, pp.regionEndPct));
        p.Set("crossfadeFrames", JsonApi::Number::New(env, pp.crossfadeFrames));
        p.Set("reverseSpeed",    JsonApi::Number::New(env, pp.reverseSpeed));
        p.Set("maxLoops",        JsonApi::Number::New(env, pp.maxLoops));
        o.Set("pingPong", p);
    }
    {
        // Serialize SlideNoteEffect settings (nested per-effect objects so the
        // slide UI can reuse the same view components as the Visual FX panels).
        JsonApi::Object s = JsonApi::Object::New(env);
        const auto& sl = t.slideNoteEffect;
        s.Set("type",             JsonApi::Number::New(env, static_cast<int>(sl.type)));
        s.Set("durationMode",     JsonApi::Number::New(env, static_cast<int>(sl.durationMode)));
        s.Set("fixedDurationMs",  JsonApi::Number::New(env, sl.fixedDurationMs));
        s.Set("returnStyle",      JsonApi::Number::New(env, static_cast<int>(sl.returnStyle)));
        s.Set("returnTrigger",    JsonApi::Number::New(env, static_cast<int>(sl.returnTrigger)));
        s.Set("returnDurationMs", JsonApi::Number::New(env, sl.returnDurationMs));

        JsonApi::Object sb = JsonApi::Object::New(env);
        sb.Set("directionDeg", JsonApi::Number::New(env, sl.bounce.directionDeg));
        sb.Set("distance",     JsonApi::Number::New(env, sl.bounce.distance));
        sb.Set("squashAmount", JsonApi::Number::New(env, sl.bounce.squashAmount));
        sb.Set("overshoot",    JsonApi::Number::New(env, sl.bounce.overshoot));
        sb.Set("repeatCount",  JsonApi::Number::New(env, sl.bounce.repeatCount));
        sb.Set("easingType",   JsonApi::Number::New(env, sl.bounce.easingType));
        s.Set("bounce", sb);

        JsonApi::Object sz = JsonApi::Object::New(env);
        sz.Set("startZoom",      JsonApi::Number::New(env, sl.zoomPanRot.startZoom));
        sz.Set("targetZoom",     JsonApi::Number::New(env, sl.zoomPanRot.targetZoom));
        sz.Set("startPanX",      JsonApi::Number::New(env, sl.zoomPanRot.startPanX));
        sz.Set("startPanY",      JsonApi::Number::New(env, sl.zoomPanRot.startPanY));
        sz.Set("targetPanX",     JsonApi::Number::New(env, sl.zoomPanRot.targetPanX));
        sz.Set("targetPanY",     JsonApi::Number::New(env, sl.zoomPanRot.targetPanY));
        sz.Set("startRotation",  JsonApi::Number::New(env, sl.zoomPanRot.startRotation));
        sz.Set("targetRotation", JsonApi::Number::New(env, sl.zoomPanRot.targetRotation));
        sz.Set("zoomEasing",     JsonApi::Number::New(env, sl.zoomPanRot.zoomEasing));
        sz.Set("panEasing",      JsonApi::Number::New(env, sl.zoomPanRot.panEasing));
        sz.Set("rotEasing",      JsonApi::Number::New(env, sl.zoomPanRot.rotEasing));
        sz.Set("overshoot",      JsonApi::Number::New(env, sl.zoomPanRot.overshoot));
        // The slide ZPR is edited by the same keyframe editor as the track-level
        // one, so its curves have to make the round trip too — the editor reads
        // them from here and writes them straight back through
        // setTrackSlideNoteEffect.
        sz.Set("tracksAuthored", JsonApi::Boolean::New(env, sl.zoomPanRot.tracks.authored));
        sz.Set("tracks",         opaqueJsonToValue(env, zprTracksToJson(sl.zoomPanRot.tracks)));
        s.Set("zoomPanRot", sz);

        JsonApi::Object stv = JsonApi::Object::New(env);
        stv.Set("intensity",  JsonApi::Number::New(env, sl.tv.intensity));
        stv.Set("rollSpeed",  JsonApi::Number::New(env, sl.tv.rollSpeed));
        stv.Set("scanlines",  JsonApi::Number::New(env, sl.tv.scanlines));
        stv.Set("chroma",     JsonApi::Number::New(env, sl.tv.chroma));
        stv.Set("noise",      JsonApi::Number::New(env, sl.tv.noise));
        stv.Set("jitter",     JsonApi::Number::New(env, sl.tv.jitter));
        stv.Set("colorBleed", JsonApi::Number::New(env, sl.tv.colorBleed));
        s.Set("tv", stv);

        o.Set("slideNoteEffect", s);
    }
    {
        // Serialize the Pattern-track note fade. Sent for every track (the UI
        // decides whether to show the section from track.type), so a Clip track
        // still reports what it has stored rather than an absent key the
        // renderer would have to special-case.
        const auto& nf = t.noteFade;
        auto sideObj = [&](const NoteFadeSettings::Side& sd) {
            JsonApi::Object so = JsonApi::Object::New(env);
            so.Set("mode",                JsonApi::Number::New(env, static_cast<int>(sd.mode)));
            so.Set("percent",             JsonApi::Number::New(env, sd.percent));
            so.Set("divisionDenominator", JsonApi::Number::New(env, sd.divisionDenominator));
            so.Set("ms",                  JsonApi::Number::New(env, sd.ms));
            so.Set("curve",               JsonApi::Number::New(env, static_cast<int>(sd.curve)));
            return so;
        };
        JsonApi::Object n = JsonApi::Object::New(env);
        n.Set("enabled", JsonApi::Boolean::New(env, nf.enabled));
        n.Set("fadeIn",  sideObj(nf.fadeIn));
        n.Set("fadeOut", sideObj(nf.fadeOut));
        o.Set("noteFade", n);
    }
    {
        // Serialize visual effect chain
        JsonApi::Array chainArr = JsonApi::Array::New(env, t.visualEffectChain.size());
        for (size_t i = 0; i < t.visualEffectChain.size(); ++i) {
            const VisualEffect& fx = t.visualEffectChain[i];
            JsonApi::Object fxObj = JsonApi::Object::New(env);
            fxObj.Set("type",     JsonApi::Number::New(env, static_cast<int>(fx.type)));
            fxObj.Set("uid",      JsonApi::Number::New(env, fx.uid));
            fxObj.Set("bypassed", JsonApi::Boolean::New(env, fx.bypassed));
            JsonApi::Array paramsArr = JsonApi::Array::New(env, 16);
            for (int pi = 0; pi < 16; ++pi)
                paramsArr.Set(static_cast<uint32_t>(pi), JsonApi::Number::New(env, fx.params[pi]));
            fxObj.Set("params", paramsArr);
            chainArr.Set(static_cast<uint32_t>(i), fxObj);
        }
        o.Set("visualEffectChain", chainArr);
    }
    // ── Mixer output routing (Prompt 2A) ──────────────────────────────────
    // Always emit outputRoute so the renderer never needs to guess the default.
    {
        JsonApi::Object route = JsonApi::Object::New(env);
        route.Set("targetTrackId", JsonApi::Number::New(env, t.outputRoute.targetTrackId));
        o.Set("outputRoute", route);
        o.Set("sends", trackSendsToJs(env, t));
    }
    return o;
}

static JsonApi::Object patternNoteToJs(JsonApi::Env env, const PatternNote& n) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("id",            JsonApi::Number::New(env, n.id));
    o.Set("positionTicks", JsonApi::Number::New(env, static_cast<double>(n.position.ticks)));
    o.Set("durationTicks", JsonApi::Number::New(env, static_cast<double>(n.duration.ticks)));
    o.Set("pitch",         JsonApi::Number::New(env, n.pitch));
    o.Set("velocity",      JsonApi::Number::New(env, n.velocity));
    o.Set("isSlide",       JsonApi::Boolean::New(env, n.isSlide));
    o.Set("slideCurveCx",  JsonApi::Number::New(env, n.slideCurveCx));
    o.Set("slideCurveCy",  JsonApi::Number::New(env, n.slideCurveCy));
    // Absent key = Follow. jsToPatternNote reads it back, so a piano-roll edit
    // that returns this object untouched keeps the override.
    if (n.lensOverride)
        o.Set("lensOverride", opaqueJsonToValue(env, lensroam::lensNoteOverrideToJson(*n.lensOverride)));
    // Clones: absent = Auto. jsToPatternNote reads it back (same reason).
    if (n.voicePin >= 0)
        o.Set("voicePin", JsonApi::Number::New(env, n.voicePin));
    return o;
}

static PatternNote jsToPatternNote(const JsonApi::Object& o) {
    PatternNote n;
    if (o.Has("positionTicks") && o.Get("positionTicks").IsNumber())
        n.position.ticks = static_cast<int64_t>(o.Get("positionTicks").As<JsonApi::Number>().DoubleValue());
    if (o.Has("durationTicks") && o.Get("durationTicks").IsNumber())
        n.duration.ticks = static_cast<int64_t>(o.Get("durationTicks").As<JsonApi::Number>().DoubleValue());
    if (o.Has("pitch") && o.Get("pitch").IsNumber())
        n.pitch = o.Get("pitch").As<JsonApi::Number>().Int32Value();
    if (o.Has("velocity") && o.Get("velocity").IsNumber())
        n.velocity = o.Get("velocity").As<JsonApi::Number>().FloatValue();
    if (o.Has("isSlide") && o.Get("isSlide").IsBoolean())
        n.isSlide = o.Get("isSlide").As<JsonApi::Boolean>().Value();
    if (o.Has("slideCurveCx") && o.Get("slideCurveCx").IsNumber())
        n.slideCurveCx = o.Get("slideCurveCx").As<JsonApi::Number>().FloatValue();
    if (o.Has("slideCurveCy") && o.Get("slideCurveCy").IsNumber())
        n.slideCurveCy = o.Get("slideCurveCy").As<JsonApi::Number>().FloatValue();
    // Every note-list RPC (addNote, addNotesBatch, editPatternNotes) comes
    // through here: without this, a piano-roll edit would erase the override.
    if (o.Has("lensOverride")) {
        const nlohmann::json raw = valueToJson(o.Get("lensOverride"));
        n.lensOverride = lensroam::lensNoteOverrideFromJson(raw);
        if (!n.lensOverride && !raw.is_null())
            std::cout << "[Lens] note lensOverride ignored (needs mode Nudge|Own): "
                      << raw.dump() << "\n";
    }
    // Clones: the note's voice pin (absent / null / -1 / out of range = Auto).
    // Every note-list RPC comes through here, so a piano-roll edit keeps it.
    if (o.Has("voicePin") && o.Get("voicePin").IsNumber()) {
        const double p = o.Get("voicePin").As<JsonApi::Number>().DoubleValue();
        if (std::isfinite(p) && p >= 0.0 && p <= kMaxVoicePin && p == std::floor(p))
            n.voicePin = static_cast<int>(p);
    }
    return n;
}

static JsonApi::Object patternToJs(JsonApi::Env env, const Pattern& p) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("id",               JsonApi::Number::New(env, p.id));
    o.Set("name",             JsonApi::String::New(env, p.name));
    o.Set("regionId",         JsonApi::Number::New(env, p.regionId));
    o.Set("lengthTicks",      JsonApi::Number::New(env, static_cast<double>(p.length.ticks)));
    o.Set("nextNoteId",       JsonApi::Number::New(env, p.nextNoteId));

    JsonApi::Array arr = JsonApi::Array::New(env, p.notes.size());
    for (size_t i = 0; i < p.notes.size(); ++i)
        arr.Set(static_cast<uint32_t>(i), patternNoteToJs(env, p.notes[i]));
    o.Set("notes", arr);
    return o;
}

static JsonApi::Object patternBlockToJs(JsonApi::Env env, const PatternBlock& b) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("id",            JsonApi::Number::New(env, b.id));
    o.Set("trackId",       JsonApi::Number::New(env, b.trackId));
    o.Set("patternId",     JsonApi::Number::New(env, b.patternId));
    o.Set("positionTicks", JsonApi::Number::New(env, static_cast<double>(b.position.ticks)));
    o.Set("durationTicks", JsonApi::Number::New(env, static_cast<double>(b.duration.ticks)));
    o.Set("offsetTicks",   JsonApi::Number::New(env, static_cast<double>(b.offset.ticks)));
    o.Set("loopEnabled",   JsonApi::Boolean::New(env, b.loopEnabled));
    return o;
}

// Post-state of a bounded id set — the pattern-block twin of clipsByIdToJs.
static JsonApi::Array patternBlocksByIdToJs(JsonApi::Env env, const std::vector<int>& ids)
{
    JsonApi::Array arr = JsonApi::Array::New(env);
    uint32_t n = 0;
    for (int id : ids) {
        const PatternBlock* b = g_timeline ? g_timeline->getPatternBlock(id) : nullptr;
        if (!b) continue;
        arr.Set(n++, patternBlockToJs(env, *b));
    }
    return arr;
}

// Shared by timeline_addPatternBlocksBatch and timeline_pastePatternBlocksBatch
// so both accept exactly the timeline_addPatternBlock payload shape, plus the
// loopEnabled the single-block path needed a second RPC to set.
static std::vector<PatternBlock> jsToPatternBlocks(const JsonApi::Array& arr)
{
    std::vector<PatternBlock> blocks;
    blocks.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); i++) {
        if (!arr.Get(i).IsObject()) continue;
        JsonApi::Object o = arr.Get(i).As<JsonApi::Object>();
        if (!o.Get("trackId").IsNumber() || !o.Get("patternId").IsNumber()
            || !o.Get("positionTicks").IsNumber() || !o.Get("durationTicks").IsNumber())
            continue;
        PatternBlock b;
        b.trackId        = o.Get("trackId").As<JsonApi::Number>().Int32Value();
        b.patternId      = o.Get("patternId").As<JsonApi::Number>().Int32Value();
        b.position.ticks = static_cast<int64_t>(o.Get("positionTicks").As<JsonApi::Number>().DoubleValue());
        b.duration.ticks = static_cast<int64_t>(o.Get("durationTicks").As<JsonApi::Number>().DoubleValue());
        if (o.Has("offsetTicks") && o.Get("offsetTicks").IsNumber())
            b.offset.ticks = static_cast<int64_t>(o.Get("offsetTicks").As<JsonApi::Number>().DoubleValue());
        if (o.Has("loopEnabled") && o.Get("loopEnabled").IsBoolean())
            b.loopEnabled = o.Get("loopEnabled").As<JsonApi::Boolean>().Value();
        blocks.push_back(b);
    }
    return blocks;
}

static JsonApi::Object syllableToJs(JsonApi::Env env, const SampleRegion::Syllable& s) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("startTime", JsonApi::Number::New(env, s.startTime));
    o.Set("endTime",   JsonApi::Number::New(env, s.endTime));
    o.Set("number",    JsonApi::Number::New(env, s.number));
    o.Set("text",      JsonApi::String::New(env, s.text));
    o.Set("quickOffsetPercent", JsonApi::Number::New(env, s.quickOffsetPercent));
    return o;
}

static SampleRegion::Syllable jsToSyllable(const JsonApi::Object& o) {
    SampleRegion::Syllable s;
    if (o.Has("startTime") && o.Get("startTime").IsNumber())
        s.startTime = o.Get("startTime").As<JsonApi::Number>().DoubleValue();
    if (o.Has("endTime")   && o.Get("endTime").IsNumber())
        s.endTime   = o.Get("endTime").As<JsonApi::Number>().DoubleValue();
    if (o.Has("number")    && o.Get("number").IsNumber())
        s.number    = o.Get("number").As<JsonApi::Number>().Int32Value();
    if (o.Has("text")      && o.Get("text").IsString())
        s.text      = o.Get("text").As<JsonApi::String>().Utf8Value();
    if (o.Has("quickOffsetPercent") && o.Get("quickOffsetPercent").IsNumber()) {
        const double pct = o.Get("quickOffsetPercent").As<JsonApi::Number>().DoubleValue();
        s.quickOffsetPercent = pct < 0.0 ? 0.0 : (pct > 100.0 ? 100.0 : pct);
    }
    return s;
}

// ─── SampleSlot ↔ JS ─────────────────────────────────────────────────────────
// Each slot is exposed as a plain object inside the region's `slots` array.
// Slot 0's fields are ALSO mirrored flat on the region (rootNote/smpStart/
// loop*/fade*/declickMs/destructive flags) so every pre-slot consumer — the
// Sample tab, the waveform editor, the AUTO-loop handler — keeps reading the
// same keys it always did.

// ─── Sampler modulation ⇄ JS ─────────────────────────────────────────────────
// The wire shape mirrors the JSON on disk one-for-one — same keys, same enum
// indices, same tolerant reads — so a config that survives a save/load round
// trip survives a bridge round trip and vice versa.
//
// Every reader is a PATCH: an absent key leaves the current value alone. That
// is what lets the UI send `{lfos:[{},{rateHz:4}]}` to change one LFO's rate
// without having to echo back the other five.

static JsonApi::Object modTimeToJs(JsonApi::Env env, const xleth::sampmod::ModTime& t) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("ms",        JsonApi::Number::New(env, t.ms));
    o.Set("noteValue", JsonApi::Number::New(env, t.noteValue));
    o.Set("triplet",   JsonApi::Boolean::New(env, t.triplet));
    o.Set("dotted",    JsonApi::Boolean::New(env, t.dotted));
    return o;
}

static void jsPatchModTime(const JsonApi::Object& o, xleth::sampmod::ModTime& t) {
    if (o.Has("ms") && o.Get("ms").IsNumber())
        t.ms = o.Get("ms").As<JsonApi::Number>().FloatValue();
    if (o.Has("noteValue") && o.Get("noteValue").IsNumber()) {
        const int v = o.Get("noteValue").As<JsonApi::Number>().Int32Value();
        if (v >= 0 && v < xleth::sampmod::kNumNoteValues) t.noteValue = v;
    }
    if (o.Has("triplet") && o.Get("triplet").IsBoolean())
        t.triplet = o.Get("triplet").As<JsonApi::Boolean>().Value();
    if (o.Has("dotted") && o.Get("dotted").IsBoolean())
        t.dotted = o.Get("dotted").As<JsonApi::Boolean>().Value();
}

// Patch a nested time parameter only when the key really is an object.
static void jsPatchNestedTime(const JsonApi::Object& o, const char* key,
                              xleth::sampmod::ModTime& t) {
    if (o.Has(key) && o.Get(key).IsObject())
        jsPatchModTime(o.Get(key).As<JsonApi::Object>(), t);
}

static float jsF(const JsonApi::Object& o, const char* key, float dflt) {
    if (o.Has(key) && o.Get(key).IsNumber())
        return o.Get(key).As<JsonApi::Number>().FloatValue();
    return dflt;
}
static int jsI(const JsonApi::Object& o, const char* key, int dflt) {
    if (o.Has(key) && o.Get(key).IsNumber())
        return o.Get(key).As<JsonApi::Number>().Int32Value();
    return dflt;
}
static bool jsB(const JsonApi::Object& o, const char* key, bool dflt) {
    if (o.Has(key) && o.Get(key).IsBoolean())
        return o.Get(key).As<JsonApi::Boolean>().Value();
    return dflt;
}
static int jsEnum(const JsonApi::Object& o, const char* key, int dflt, int count) {
    const int v = jsI(o, key, dflt);
    return (v >= 0 && v < count) ? v : dflt;
}

static JsonApi::Object modEnvToJs(JsonApi::Env env, const xleth::sampmod::ModEnvConfig& c) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("tempoSync",      JsonApi::Boolean::New(env, c.tempoSync));
    o.Set("delay",          modTimeToJs(env, c.delay));
    o.Set("attack",         modTimeToJs(env, c.attack));
    o.Set("hold",           modTimeToJs(env, c.hold));
    o.Set("decay",          modTimeToJs(env, c.decay));
    o.Set("release",        modTimeToJs(env, c.release));
    o.Set("sustainPct",     JsonApi::Number::New(env, c.sustainPct));
    o.Set("attackTension",  JsonApi::Number::New(env, c.attackTension));
    o.Set("decayTension",   JsonApi::Number::New(env, c.decayTension));
    o.Set("releaseTension", JsonApi::Number::New(env, c.releaseTension));
    o.Set("outputAmount",   JsonApi::Number::New(env, c.outputAmount));
    return o;
}

static void jsPatchModEnv(const JsonApi::Object& o, xleth::sampmod::ModEnvConfig& c) {
    c.tempoSync = jsB(o, "tempoSync", c.tempoSync);
    jsPatchNestedTime(o, "delay",   c.delay);
    jsPatchNestedTime(o, "attack",  c.attack);
    jsPatchNestedTime(o, "hold",    c.hold);
    jsPatchNestedTime(o, "decay",   c.decay);
    jsPatchNestedTime(o, "release", c.release);
    c.sustainPct     = std::clamp(jsF(o, "sustainPct", c.sustainPct), 0.0f, 100.0f);
    c.attackTension  = std::clamp(jsF(o, "attackTension",  c.attackTension),  -1.0f, 1.0f);
    c.decayTension   = std::clamp(jsF(o, "decayTension",   c.decayTension),   -1.0f, 1.0f);
    c.releaseTension = std::clamp(jsF(o, "releaseTension", c.releaseTension), -1.0f, 1.0f);
    c.outputAmount   = std::clamp(jsF(o, "outputAmount", c.outputAmount), -1.0f, 1.0f);
}

static JsonApi::Object modLfoToJs(JsonApi::Env env, const xleth::sampmod::ModLfoConfig& c) {
    JsonApi::Object o = JsonApi::Object::New(env);
    const int n = std::clamp(c.numPoints, 0, xleth::sampmod::kMaxLfoPoints);
    JsonApi::Array pts = JsonApi::Array::New(env, static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        JsonApi::Object p = JsonApi::Object::New(env);
        p.Set("t",       JsonApi::Number::New(env, c.points[(size_t)i].time));
        p.Set("v",       JsonApi::Number::New(env, c.points[(size_t)i].value));
        p.Set("seg",     JsonApi::Number::New(env, c.points[(size_t)i].segment));
        p.Set("tension", JsonApi::Number::New(env, c.points[(size_t)i].tension));
        pts.Set((uint32_t)i, p);
    }
    o.Set("points",       pts);
    o.Set("tempoSync",    JsonApi::Boolean::New(env, c.tempoSync));
    o.Set("rateHz",       JsonApi::Number::New(env, c.rateHz));
    o.Set("syncRate",     modTimeToJs(env, c.syncRate));
    o.Set("rise",         modTimeToJs(env, c.rise));
    o.Set("delay",        modTimeToJs(env, c.delay));
    o.Set("smooth",       JsonApi::Number::New(env, c.smooth));
    o.Set("phase",        JsonApi::Number::New(env, c.phase));
    o.Set("behavior",     JsonApi::Number::New(env, c.behavior));
    o.Set("mono",         JsonApi::Boolean::New(env, c.mono));
    o.Set("outputAmount", JsonApi::Number::New(env, c.outputAmount));
    return o;
}

static void jsPatchModLfo(const JsonApi::Object& o, xleth::sampmod::ModLfoConfig& c) {
    if (o.Has("points") && o.Get("points").IsArray()) {
        JsonApi::Array a = o.Get("points").As<JsonApi::Array>();
        c.numPoints = 0;
        for (uint32_t i = 0; i < a.Length(); ++i) {
            if (c.numPoints >= xleth::sampmod::kMaxLfoPoints) break;
            if (!a.Get(i).IsObject()) continue;
            JsonApi::Object p = a.Get(i).As<JsonApi::Object>();
            xleth::sampmod::LfoPoint pt;
            pt.time    = std::clamp(jsF(p, "t", 0.0f), 0.0f, 1.0f);
            pt.value   = std::clamp(jsF(p, "v", 0.0f), -1.0f, 1.0f);
            pt.segment = jsEnum(p, "seg", static_cast<int>(xleth::sampmod::LfoSegment::Line), 3);
            pt.tension = std::clamp(jsF(p, "tension", 0.0f), -1.0f, 1.0f);
            c.points[(size_t)c.numPoints++] = pt;
        }
        // The evaluator assumes ordered points; sorting here means the UI never
        // has to guarantee insertion order.
        std::stable_sort(c.points.begin(), c.points.begin() + c.numPoints,
                         [](const xleth::sampmod::LfoPoint& a,
                            const xleth::sampmod::LfoPoint& b) { return a.time < b.time; });
    }
    c.tempoSync = jsB(o, "tempoSync", c.tempoSync);
    c.rateHz    = std::clamp(jsF(o, "rateHz", c.rateHz), 0.01f, 40.0f);
    jsPatchNestedTime(o, "syncRate", c.syncRate);
    jsPatchNestedTime(o, "rise",     c.rise);
    jsPatchNestedTime(o, "delay",    c.delay);
    c.smooth       = std::clamp(jsF(o, "smooth", c.smooth), 0.0f, 100.0f);
    c.phase        = std::clamp(jsF(o, "phase",  c.phase),  0.0f, 100.0f);
    c.behavior     = jsEnum(o, "behavior", c.behavior, 3);
    c.mono         = jsB(o, "mono", c.mono);
    c.outputAmount = std::clamp(jsF(o, "outputAmount", c.outputAmount), -1.0f, 1.0f);
}

static JsonApi::Object modCurveToJs(JsonApi::Env env, const xleth::sampmod::ModCurveConfig& c) {
    JsonApi::Object o = JsonApi::Object::New(env);
    const int n = std::clamp(c.numPoints, 0, xleth::sampmod::kMaxCurvePoints);
    JsonApi::Array pts = JsonApi::Array::New(env, static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        JsonApi::Object p = JsonApi::Object::New(env);
        p.Set("x",       JsonApi::Number::New(env, c.points[(size_t)i].x));
        p.Set("y",       JsonApi::Number::New(env, c.points[(size_t)i].y));
        p.Set("tension", JsonApi::Number::New(env, c.points[(size_t)i].tension));
        pts.Set((uint32_t)i, p);
    }
    o.Set("points",       pts);
    o.Set("outputAmount", JsonApi::Number::New(env, c.outputAmount));
    return o;
}

static void jsPatchModCurve(const JsonApi::Object& o, xleth::sampmod::ModCurveConfig& c) {
    if (o.Has("points") && o.Get("points").IsArray()) {
        JsonApi::Array a = o.Get("points").As<JsonApi::Array>();
        c.numPoints = 0;
        for (uint32_t i = 0; i < a.Length(); ++i) {
            if (c.numPoints >= xleth::sampmod::kMaxCurvePoints) break;
            if (!a.Get(i).IsObject()) continue;
            JsonApi::Object p = a.Get(i).As<JsonApi::Object>();
            xleth::sampmod::CurvePoint pt;
            pt.x       = std::clamp(jsF(p, "x", 0.0f), 0.0f, 1.0f);
            pt.y       = std::clamp(jsF(p, "y", 0.0f), 0.0f, 1.0f);
            pt.tension = std::clamp(jsF(p, "tension", 0.0f), -1.0f, 1.0f);
            c.points[(size_t)c.numPoints++] = pt;
        }
        std::stable_sort(c.points.begin(), c.points.begin() + c.numPoints,
                         [](const xleth::sampmod::CurvePoint& a,
                            const xleth::sampmod::CurvePoint& b) { return a.x < b.x; });
    }
    c.outputAmount = std::clamp(jsF(o, "outputAmount", c.outputAmount), -1.0f, 1.0f);
}

static JsonApi::Object modConfigToJs(JsonApi::Env env, const xleth::sampmod::ModConfig& c) {
    JsonApi::Object o = JsonApi::Object::New(env);

    JsonApi::Array envs = JsonApi::Array::New(env, xleth::sampmod::kNumEnvs);
    for (int i = 0; i < xleth::sampmod::kNumEnvs; ++i)
        envs.Set((uint32_t)i, modEnvToJs(env, c.envs[(size_t)i]));
    o.Set("envs", envs);

    JsonApi::Array lfos = JsonApi::Array::New(env, xleth::sampmod::kNumLfos);
    for (int i = 0; i < xleth::sampmod::kNumLfos; ++i)
        lfos.Set((uint32_t)i, modLfoToJs(env, c.lfos[(size_t)i]));
    o.Set("lfos", lfos);

    o.Set("velo", modCurveToJs(env, c.velo));
    o.Set("note", modCurveToJs(env, c.note));

    JsonApi::Array envPresent = JsonApi::Array::New(env, xleth::sampmod::kNumEnvs);
    for (int i = 0; i < xleth::sampmod::kNumEnvs; ++i)
        envPresent.Set((uint32_t)i, JsonApi::Boolean::New(env, c.envPresent[(size_t)i]));
    o.Set("envPresent", envPresent);
    JsonApi::Array lfoPresent = JsonApi::Array::New(env, xleth::sampmod::kNumLfos);
    for (int i = 0; i < xleth::sampmod::kNumLfos; ++i)
        lfoPresent.Set((uint32_t)i, JsonApi::Boolean::New(env, c.lfoPresent[(size_t)i]));
    o.Set("lfoPresent", lfoPresent);

    const int nr = std::clamp(c.numRoutes, 0, xleth::sampmod::kMaxRoutes);
    JsonApi::Array routes = JsonApi::Array::New(env, static_cast<size_t>(nr));
    for (int i = 0; i < nr; ++i) {
        const auto& r = c.routes[(size_t)i];
        JsonApi::Object ro = JsonApi::Object::New(env);
        ro.Set("source",  JsonApi::Number::New(env, r.source));
        ro.Set("target",  JsonApi::Number::New(env, r.target));
        ro.Set("index",   JsonApi::Number::New(env, r.index));
        ro.Set("stage",   JsonApi::Number::New(env, r.stage));
        ro.Set("amount",  JsonApi::Number::New(env, r.amount));
        ro.Set("bipolar", JsonApi::Boolean::New(env, r.bipolar));
        routes.Set((uint32_t)i, ro);
    }
    o.Set("routes", routes);
    return o;
}

// Returns the number of routes the caller SENT that were rejected as invalid,
// so the handler can report it rather than silently dropping them — an invalid
// route is almost always a UI bug and a silent drop is how it stays hidden.
static int jsPatchModConfig(const JsonApi::Object& o, xleth::sampmod::ModConfig& c) {
    int rejected = 0;

    if (o.Has("envs") && o.Get("envs").IsArray()) {
        JsonApi::Array a = o.Get("envs").As<JsonApi::Array>();
        for (uint32_t i = 0; i < a.Length() && i < (uint32_t)xleth::sampmod::kNumEnvs; ++i)
            if (a.Get(i).IsObject())
                jsPatchModEnv(a.Get(i).As<JsonApi::Object>(), c.envs[(size_t)i]);
    }
    if (o.Has("lfos") && o.Get("lfos").IsArray()) {
        JsonApi::Array a = o.Get("lfos").As<JsonApi::Array>();
        for (uint32_t i = 0; i < a.Length() && i < (uint32_t)xleth::sampmod::kNumLfos; ++i)
            if (a.Get(i).IsObject())
                jsPatchModLfo(a.Get(i).As<JsonApi::Object>(), c.lfos[(size_t)i]);
    }
    if (o.Has("velo") && o.Get("velo").IsObject())
        jsPatchModCurve(o.Get("velo").As<JsonApi::Object>(), c.velo);
    if (o.Has("note") && o.Get("note").IsObject())
        jsPatchModCurve(o.Get("note").As<JsonApi::Object>(), c.note);

    // Source presence. Replaced wholesale when the key is present, position by
    // position; a shorter array leaves the tail at its previous value, which is
    // the tolerant behaviour every other field here follows.
    if (o.Has("envPresent") && o.Get("envPresent").IsArray()) {
        JsonApi::Array a = o.Get("envPresent").As<JsonApi::Array>();
        for (uint32_t i = 0; i < a.Length() && i < (uint32_t)xleth::sampmod::kNumEnvs; ++i)
            if (a.Get(i).IsBoolean())
                c.envPresent[(size_t)i] = a.Get(i).As<JsonApi::Boolean>().Value();
    }
    if (o.Has("lfoPresent") && o.Get("lfoPresent").IsArray()) {
        JsonApi::Array a = o.Get("lfoPresent").As<JsonApi::Array>();
        for (uint32_t i = 0; i < a.Length() && i < (uint32_t)xleth::sampmod::kNumLfos; ++i)
            if (a.Get(i).IsBoolean())
                c.lfoPresent[(size_t)i] = a.Get(i).As<JsonApi::Boolean>().Value();
    }

    // The route list is REPLACED wholesale when present — a route has no stable
    // identity, so patching one by position would silently retarget it.
    if (o.Has("routes") && o.Get("routes").IsArray()) {
        JsonApi::Array a = o.Get("routes").As<JsonApi::Array>();
        c.numRoutes = 0;
        for (uint32_t i = 0; i < a.Length(); ++i) {
            if (c.numRoutes >= xleth::sampmod::kMaxRoutes) { ++rejected; continue; }
            if (!a.Get(i).IsObject()) { ++rejected; continue; }
            JsonApi::Object ro = a.Get(i).As<JsonApi::Object>();
            xleth::sampmod::ModRoute r;
            r.source  = jsI(ro, "source", -1);
            r.target  = jsEnum(ro, "target", 0, static_cast<int>(xleth::sampmod::ModTarget::Count));
            r.index   = jsI(ro, "index", 0);
            r.stage   = jsI(ro, "stage", 0);
            r.amount  = std::clamp(jsF(ro, "amount", 0.0f), -1.0f, 1.0f);
            r.bipolar = jsB(ro, "bipolar", false);
            if (!xleth::sampmod::isRouteValid(r)) { ++rejected; continue; }
            c.routes[(size_t)c.numRoutes++] = r;
        }
    }

    // ENV 0 (the amp envelope) must always exist, whatever the payload said.
    c.enforceInvariants();
    return rejected;
}

static JsonApi::Object slotToJs(JsonApi::Env env, const SampleSlot& s) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("audioFilePath",    JsonApi::String::New(env, s.audioFilePath));
    o.Set("name",             JsonApi::String::New(env, s.name));
    o.Set("rootNote",         JsonApi::Number::New(env, s.rootNote));
    o.Set("octave",           JsonApi::Number::New(env, s.octave));
    o.Set("semitone",         JsonApi::Number::New(env, s.semitone));
    o.Set("fine",             JsonApi::Number::New(env, s.fine));
    o.Set("coarse",           JsonApi::Number::New(env, s.coarse));
    o.Set("volume",           JsonApi::Number::New(env, s.volume));
    o.Set("pan",              JsonApi::Number::New(env, s.pan));
    o.Set("mute",             JsonApi::Boolean::New(env, s.mute));
    o.Set("solo",             JsonApi::Boolean::New(env, s.solo));
    o.Set("smpStart",         JsonApi::Number::New(env, static_cast<double>(s.smpStart)));
    o.Set("smpLength",        JsonApi::Number::New(env, static_cast<double>(s.smpLength)));
    o.Set("declickMs",        JsonApi::Number::New(env, s.declickMs));
    o.Set("fadeInMs",         JsonApi::Number::New(env, s.fadeInMs));
    o.Set("fadeOutMs",        JsonApi::Number::New(env, s.fadeOutMs));
    o.Set("loopEnabled",      JsonApi::Boolean::New(env, s.loopEnabled));
    o.Set("loopStart",        JsonApi::Number::New(env, static_cast<double>(s.loopStart)));
    o.Set("loopEnd",          JsonApi::Number::New(env, static_cast<double>(s.loopEnd)));
    o.Set("crossfadeSamples", JsonApi::Number::New(env, static_cast<double>(s.crossfadeSamples)));
    o.Set("loopMode",          JsonApi::Number::New(env, s.loopMode));
    o.Set("exitLoopOnRelease", JsonApi::Boolean::New(env, s.exitLoopOnRelease));
    // MANGLE chain — an ordered array of { mode, amount, mix, bypass }.
    JsonApi::Array mangleChain = JsonApi::Array::New(env, s.mangleChain.size());
    for (size_t k = 0; k < s.mangleChain.size(); ++k) {
        const auto& mi = s.mangleChain[k];
        JsonApi::Object e = JsonApi::Object::New(env);
        e.Set("mode",   JsonApi::Number::New(env, mi.mode));
        e.Set("amount", JsonApi::Number::New(env, mi.amount));
        e.Set("mix",    JsonApi::Number::New(env, mi.mix));
        e.Set("bypass", JsonApi::Boolean::New(env, mi.bypass));
        mangleChain.Set(static_cast<uint32_t>(k), e);
    }
    o.Set("mangleChain", mangleChain);
    o.Set("prepAlgorithm",     JsonApi::Number::New(env, s.prepAlgorithm));
    o.Set("prepStretch",       JsonApi::Number::New(env, s.prepStretch));
    o.Set("prepShiftCents",    JsonApi::Number::New(env, s.prepShiftCents));
    o.Set("pitchEngine",       JsonApi::Number::New(env, s.pitchEngine));
    o.Set("longNoteMode",      JsonApi::Number::New(env, s.longNoteMode));
    o.Set("dcOffsetRemoved",  JsonApi::Boolean::New(env, s.dcOffsetRemoved));
    o.Set("normalized",       JsonApi::Boolean::New(env, s.normalized));
    o.Set("polarityReversed", JsonApi::Boolean::New(env, s.polarityReversed));
    o.Set("reversed",         JsonApi::Boolean::New(env, s.reversed));
    return o;
}

// Reads whichever keys are present onto `s`, leaving the rest untouched — so
// the same helper serves a full slot object and a one-field patch.
//
// `identity` gates the two keys whose names COLLIDE with region-level fields:
// `name` and `audioFilePath` mean the region's name/path on a region object but
// the slot's on a slot object. Pass false when patching flat from a region or a
// sampler-settings payload, or slot 0 would inherit the region's name — which
// is exactly what the first GUI smoke run surfaced.
static void jsPatchSlot(const JsonApi::Object& o, SampleSlot& s, bool identity = true) {
    if (identity && o.Has("audioFilePath") && o.Get("audioFilePath").IsString())
        s.audioFilePath = o.Get("audioFilePath").As<JsonApi::String>().Utf8Value();
    if (identity && o.Has("name") && o.Get("name").IsString())
        s.name = o.Get("name").As<JsonApi::String>().Utf8Value();
    if (o.Has("rootNote") && o.Get("rootNote").IsNumber())
        s.rootNote = o.Get("rootNote").As<JsonApi::Number>().Int32Value();
    if (o.Has("octave") && o.Get("octave").IsNumber())
        s.octave = std::clamp(o.Get("octave").As<JsonApi::Number>().Int32Value(), -4, 4);
    if (o.Has("semitone") && o.Get("semitone").IsNumber())
        s.semitone = std::clamp(o.Get("semitone").As<JsonApi::Number>().Int32Value(), -12, 12);
    if (o.Has("fine") && o.Get("fine").IsNumber())
        s.fine = std::clamp(o.Get("fine").As<JsonApi::Number>().FloatValue(), -100.0f, 100.0f);
    if (o.Has("coarse") && o.Get("coarse").IsNumber())
        s.coarse = std::clamp(o.Get("coarse").As<JsonApi::Number>().Int32Value(), -48, 48);
    if (o.Has("volume") && o.Get("volume").IsNumber())
        s.volume = std::clamp(o.Get("volume").As<JsonApi::Number>().FloatValue(), 0.0f, 2.0f);
    if (o.Has("pan") && o.Get("pan").IsNumber())
        s.pan = std::clamp(o.Get("pan").As<JsonApi::Number>().FloatValue(), -1.0f, 1.0f);
    if (o.Has("mute") && o.Get("mute").IsBoolean())
        s.mute = o.Get("mute").As<JsonApi::Boolean>().Value();
    if (o.Has("solo") && o.Get("solo").IsBoolean())
        s.solo = o.Get("solo").As<JsonApi::Boolean>().Value();
    if (o.Has("smpStart") && o.Get("smpStart").IsNumber())
        s.smpStart = static_cast<int64_t>(o.Get("smpStart").As<JsonApi::Number>().DoubleValue());
    if (o.Has("smpLength") && o.Get("smpLength").IsNumber())
        s.smpLength = static_cast<int64_t>(o.Get("smpLength").As<JsonApi::Number>().DoubleValue());
    if (o.Has("declickMs") && o.Get("declickMs").IsNumber())
        s.declickMs = o.Get("declickMs").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeInMs") && o.Get("fadeInMs").IsNumber())
        s.fadeInMs = o.Get("fadeInMs").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeOutMs") && o.Get("fadeOutMs").IsNumber())
        s.fadeOutMs = o.Get("fadeOutMs").As<JsonApi::Number>().FloatValue();
    if (o.Has("loopEnabled") && o.Get("loopEnabled").IsBoolean())
        s.loopEnabled = o.Get("loopEnabled").As<JsonApi::Boolean>().Value();
    if (o.Has("loopStart") && o.Get("loopStart").IsNumber())
        s.loopStart = static_cast<int64_t>(o.Get("loopStart").As<JsonApi::Number>().DoubleValue());
    if (o.Has("loopEnd") && o.Get("loopEnd").IsNumber())
        s.loopEnd = static_cast<int64_t>(o.Get("loopEnd").As<JsonApi::Number>().DoubleValue());
    if (o.Has("crossfadeSamples") && o.Get("crossfadeSamples").IsNumber())
        s.crossfadeSamples = static_cast<int64_t>(o.Get("crossfadeSamples").As<JsonApi::Number>().DoubleValue());
    // loopMode is an ENUM, so an unknown value falls back to Forward rather
    // than clamping — clamping 99 would silently hand the user Reverse, a mode
    // they never asked for. Matches Sampler::setSlotLoop's own guard.
    if (o.Has("loopMode") && o.Get("loopMode").IsNumber()) {
        const int m = o.Get("loopMode").As<JsonApi::Number>().Int32Value();
        s.loopMode = (m >= static_cast<int>(SampleLoopMode::Forward)
                   && m <= static_cast<int>(SampleLoopMode::Reverse))
                   ? m : static_cast<int>(SampleLoopMode::Forward);
    }
    if (o.Has("exitLoopOnRelease") && o.Get("exitLoopOnRelease").IsBoolean())
        s.exitLoopOnRelease = o.Get("exitLoopOnRelease").As<JsonApi::Boolean>().Value();
    // MANGLE chain. When the key is present it REPLACES the whole chain (the
    // UI always sends the full ordered array), so add / remove / reorder are
    // all just "send the new array". Absent ⇒ the chain is left untouched, so
    // this stays a valid one-field patch. Each mode id is an ENUM — an unknown
    // id falls back to Off (no effect) rather than the last mode in the list.
    if (o.Has("mangleChain") && o.Get("mangleChain").IsArray()) {
        JsonApi::Array arr = o.Get("mangleChain").As<JsonApi::Array>();
        s.mangleChain.clear();
        const uint32_t n = arr.Length();
        for (uint32_t k = 0;
             k < n && s.mangleChain.size() < static_cast<size_t>(xleth::mangle::kMaxInstances);
             ++k) {
            JsonApi::Value ev = arr.Get(k);
            if (!ev.IsObject()) continue;
            JsonApi::Object e = ev.As<JsonApi::Object>();
            MangleInstance mi;
            if (e.Has("mode") && e.Get("mode").IsNumber()) {
                const int m = e.Get("mode").As<JsonApi::Number>().Int32Value();
                mi.mode = xleth::mangle::isValidMode(m) ? m : 0;
            }
            if (e.Has("amount") && e.Get("amount").IsNumber())
                mi.amount = std::clamp(e.Get("amount").As<JsonApi::Number>().FloatValue(), 0.0f, 1.0f);
            if (e.Has("mix") && e.Get("mix").IsNumber())
                mi.mix = std::clamp(e.Get("mix").As<JsonApi::Number>().FloatValue(), 0.0f, 1.0f);
            if (e.Has("bypass") && e.Get("bypass").IsBoolean())
                mi.bypass = e.Get("bypass").As<JsonApi::Boolean>().Value();
            s.mangleChain.push_back(mi);
        }
    }
    // PREP. prepAlgorithm is clamped to the real renderers — Global (0) is
    // the timeline's "inherit the preference" sentinel and means nothing here.
    if (o.Has("prepAlgorithm") && o.Get("prepAlgorithm").IsNumber())
        s.prepAlgorithm = std::clamp(o.Get("prepAlgorithm").As<JsonApi::Number>().Int32Value(),
                                     static_cast<int>(StretchMethod::PSOLA),
                                     kLastStretchMethod);
    if (o.Has("prepStretch") && o.Get("prepStretch").IsNumber())
        s.prepStretch = std::clamp(o.Get("prepStretch").As<JsonApi::Number>().FloatValue(),
                                   0.25f, 4.0f);
    if (o.Has("prepShiftCents") && o.Get("prepShiftCents").IsNumber())
        s.prepShiftCents = std::clamp(o.Get("prepShiftCents").As<JsonApi::Number>().FloatValue(),
                                      -2400.0f, 2400.0f);
    // Pitch engine: 0 or a voice-engine StretchMethod; anything else is "off".
    if (o.Has("pitchEngine") && o.Get("pitchEngine").IsNumber()) {
        const int m = o.Get("pitchEngine").As<JsonApi::Number>().Int32Value();
        s.pitchEngine = isVoiceShiftStretchMethod(m) ? m : 0;
    }
    if (o.Has("longNoteMode") && o.Get("longNoteMode").IsNumber())
        s.longNoteMode = o.Get("longNoteMode").As<JsonApi::Number>().Int32Value() == 1 ? 1 : 0;
    if (o.Has("dcOffsetRemoved") && o.Get("dcOffsetRemoved").IsBoolean())
        s.dcOffsetRemoved = o.Get("dcOffsetRemoved").As<JsonApi::Boolean>().Value();
    if (o.Has("normalized") && o.Get("normalized").IsBoolean())
        s.normalized = o.Get("normalized").As<JsonApi::Boolean>().Value();
    if (o.Has("polarityReversed") && o.Get("polarityReversed").IsBoolean())
        s.polarityReversed = o.Get("polarityReversed").As<JsonApi::Boolean>().Value();
    if (o.Has("reversed") && o.Get("reversed").IsBoolean())
        s.reversed = o.Get("reversed").As<JsonApi::Boolean>().Value();
}

static JsonApi::Object regionToJs(JsonApi::Env env, const SampleRegion& r) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("id",            JsonApi::Number::New(env, r.id));
    o.Set("sourceId",      JsonApi::Number::New(env, r.sourceId));
    o.Set("name",          JsonApi::String::New(env, r.name));
    o.Set("label",         JsonApi::String::New(env, sampleLabelToString(r.label)));
    o.Set("startTime",     JsonApi::Number::New(env, r.startTime));
    o.Set("endTime",       JsonApi::Number::New(env, r.endTime));
    o.Set("startFrame",    JsonApi::Number::New(env, r.startFrame));
    o.Set("endFrame",      JsonApi::Number::New(env, r.endFrame));
    o.Set("audioFilePath", JsonApi::String::New(env, r.audioFilePath));
    o.Set("swappedAudioPath",        JsonApi::String::New(env, r.swappedAudioPath));
    o.Set("hasSwappedAudio",         JsonApi::Boolean::New(env, r.hasSwappedAudio));
    o.Set("swappedAudioDurationSec", JsonApi::Number::New(env, r.swappedAudioDurationSec));
    o.Set("swappedVideoPath",             JsonApi::String::New(env, r.swappedVideoPath));
    o.Set("hasSwappedVideo",              JsonApi::Boolean::New(env, r.hasSwappedVideo));
    o.Set("swappedVideoDurationSec",      JsonApi::Number::New(env, r.swappedVideoDurationSec));
    o.Set("swappedVideoDurationMismatch", JsonApi::Boolean::New(env, r.swappedVideoDurationMismatch));
    // Slot array (authoritative) + slot-0 flat mirror (back-compat).
    {
        const int n = r.slotCount();
        JsonApi::Array slotsArr = JsonApi::Array::New(env, static_cast<size_t>(n));
        for (int i = 0; i < n; ++i)
            slotsArr.Set(static_cast<uint32_t>(i), slotToJs(env, r.slot(i)));
        o.Set("slots", slotsArr);

        const SampleSlot& s0 = r.slot(0);
        o.Set("rootNote",         JsonApi::Number::New(env, s0.rootNote));
        o.Set("smpStart",         JsonApi::Number::New(env, static_cast<double>(s0.smpStart)));
        o.Set("smpLength",        JsonApi::Number::New(env, static_cast<double>(s0.smpLength)));
        o.Set("declickMs",        JsonApi::Number::New(env, s0.declickMs));
        o.Set("fadeInMs",         JsonApi::Number::New(env, s0.fadeInMs));
        o.Set("fadeOutMs",        JsonApi::Number::New(env, s0.fadeOutMs));
        o.Set("loopEnabled",      JsonApi::Boolean::New(env, s0.loopEnabled));
        o.Set("loopStart",        JsonApi::Number::New(env, static_cast<double>(s0.loopStart)));
        o.Set("loopEnd",          JsonApi::Number::New(env, static_cast<double>(s0.loopEnd)));
        o.Set("crossfadeSamples", JsonApi::Number::New(env, static_cast<double>(s0.crossfadeSamples)));
        o.Set("dcOffsetRemoved",  JsonApi::Boolean::New(env, s0.dcOffsetRemoved));
        o.Set("normalized",       JsonApi::Boolean::New(env, s0.normalized));
        o.Set("polarityReversed", JsonApi::Boolean::New(env, s0.polarityReversed));
        o.Set("reversed",         JsonApi::Boolean::New(env, s0.reversed));
    }
    o.Set("crossfadeEnabled", JsonApi::Boolean::New(env, r.crossfadeEnabled));
    o.Set("monoEnabled",       JsonApi::Boolean::New(env, r.monoEnabled));
    o.Set("portamentoEnabled", JsonApi::Boolean::New(env, r.portamentoEnabled));
    o.Set("portamentoTimeMs",  JsonApi::Number::New(env, r.portamentoTimeMs));
    o.Set("portamentoMode",    JsonApi::Number::New(env, r.portamentoMode));
    o.Set("portamentoCurve",   JsonApi::Number::New(env, r.portamentoCurve));
    o.Set("legatoEnabled",     JsonApi::Boolean::New(env, r.legatoEnabled));
    o.Set("voiceCount",        JsonApi::Number::New(env, r.voiceCount));
    o.Set("arpEnabled",        JsonApi::Boolean::New(env, r.arpEnabled));
    o.Set("arpTempoSync",      JsonApi::Boolean::New(env, r.arpTempoSync));
    o.Set("arpDivision",       JsonApi::Number::New(env, r.arpDivision));
    o.Set("arpFreeTimeMs",     JsonApi::Number::New(env, r.arpFreeTimeMs));
    o.Set("arpGate",           JsonApi::Number::New(env, r.arpGate));
    o.Set("arpRange",          JsonApi::Number::New(env, r.arpRange));
    o.Set("arpDirection",      JsonApi::Number::New(env, r.arpDirection));
    // Modulation system. Always present, so the UI can read the current config
    // straight off a region fetch rather than needing a second round trip.
    o.Set("modulation",            modConfigToJs(env, r.modulation));
    JsonApi::Array arr = JsonApi::Array::New(env, r.syllables.size());
    for (size_t i = 0; i < r.syllables.size(); ++i)
        arr.Set((uint32_t)i, syllableToJs(env, r.syllables[i]));
    o.Set("syllables", arr);
    return o;
}

static TrackInfo jsToTrack(const JsonApi::Object& o) {
    TrackInfo t;
    if (o.Has("name")   && o.Get("name").IsString())
        t.name   = o.Get("name").As<JsonApi::String>().Utf8Value();
    if (o.Has("volume") && o.Get("volume").IsNumber())
        t.volume = o.Get("volume").As<JsonApi::Number>().FloatValue();
    if (o.Has("pan")    && o.Get("pan").IsNumber())
        t.pan    = o.Get("pan").As<JsonApi::Number>().FloatValue();
    if (o.Has("stereoSpread") && o.Get("stereoSpread").IsNumber())
        t.stereoSpread = o.Get("stereoSpread").As<JsonApi::Number>().FloatValue();
    if (o.Has("muted")  && o.Get("muted").IsBoolean())
        t.muted  = o.Get("muted").As<JsonApi::Boolean>().Value();
    if (o.Has("solo")   && o.Get("solo").IsBoolean())
        t.solo   = o.Get("solo").As<JsonApi::Boolean>().Value();
    if (o.Has("order")  && o.Get("order").IsNumber())
        t.order  = o.Get("order").As<JsonApi::Number>().Int32Value();
    if (o.Has("videoHoldLastFrame") && o.Get("videoHoldLastFrame").IsBoolean())
        t.videoHoldLastFrame = o.Get("videoHoldLastFrame").As<JsonApi::Boolean>().Value();
    if (o.Has("videoHoldLastFrameThresholdBeats")
        && o.Get("videoHoldLastFrameThresholdBeats").IsNumber()) {
        const double th = o.Get("videoHoldLastFrameThresholdBeats")
                            .As<JsonApi::Number>().DoubleValue();
        t.videoHoldLastFrameThresholdBeats =
            (std::isfinite(th) && th >= 0.0)
                ? th : TrackInfo::kHoldLastFrameThresholdUnlimited;
    }
    if (o.Has("videoHoldSmart") && o.Get("videoHoldSmart").IsBoolean())
        t.videoHoldSmart = o.Get("videoHoldSmart").As<JsonApi::Boolean>().Value();
    if (o.Has("videoHoldKeepPlaying") && o.Get("videoHoldKeepPlaying").IsBoolean())
        t.videoHoldKeepPlaying = o.Get("videoHoldKeepPlaying").As<JsonApi::Boolean>().Value();
    if (o.Has("graphState")) {
        t.hasGraphState = true;
        t.graphState = valueToJson(o.Get("graphState"));
    }
    // Pass 6D + 6F — track color metadata. Sanitize: invalid mode/slot/custom
    // → Auto. New tracks created without these fields default to Auto via
    // TrackInfo's member initializers, so callers may simply omit them.
    if (o.Has("trackColorMode") && o.Get("trackColorMode").IsString()) {
        const std::string m = o.Get("trackColorMode").As<JsonApi::String>().Utf8Value();
        TrackColorMode mode = stringToTrackColorMode(m);
        int slot = 0;
        if (o.Has("trackColorSlot") && o.Get("trackColorSlot").IsNumber())
            slot = o.Get("trackColorSlot").As<JsonApi::Number>().Int32Value();
        std::string customRaw;
        if (o.Has("trackColorCustom") && o.Get("trackColorCustom").IsString())
            customRaw = o.Get("trackColorCustom").As<JsonApi::String>().Utf8Value();
        const std::string customNorm = normalizeTrackCustomColor(customRaw);
        if (mode == TrackColorMode::PaletteSlot && slot >= 1 && slot <= 16) {
            t.trackColorMode   = TrackColorMode::PaletteSlot;
            t.trackColorSlot   = slot;
            t.trackColorCustom.clear();
        } else if (mode == TrackColorMode::Custom && !customNorm.empty()) {
            t.trackColorMode   = TrackColorMode::Custom;
            t.trackColorSlot   = 0;
            t.trackColorCustom = customNorm;
        } else {
            t.trackColorMode   = TrackColorMode::Auto;
            t.trackColorSlot   = 0;
            t.trackColorCustom.clear();
        }
    }
    return t;
}

// ─── GridLayout JS bridge helpers ─────────────────────────────────────────────

static JsonApi::Object gridSlotToJs(JsonApi::Env env, const GridSlot& s) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("trackId", JsonApi::Number::New(env, s.trackId));
    o.Set("gridX",   JsonApi::Number::New(env, s.gridX));
    o.Set("gridY",   JsonApi::Number::New(env, s.gridY));
    o.Set("spanX",   JsonApi::Number::New(env, s.spanX));
    o.Set("spanY",   JsonApi::Number::New(env, s.spanY));
    o.Set("opacity", JsonApi::Number::New(env, s.opacity));
    o.Set("zOrder",  JsonApi::Number::New(env, s.zOrder));
    return o;
}

static JsonApi::Object fullscreenLayerToJs(JsonApi::Env env, const FullscreenLayer& fl) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("trackId",   JsonApi::Number::New(env, fl.trackId));
    o.Set("placement", JsonApi::String::New(env,
        fl.placement == FullscreenLayerPlacement::BehindGrid ? "behind" : "front"));
    o.Set("opacity",   JsonApi::Number::New(env, fl.opacity));
    // zOrder: the global compositing key shared with grid slots. Exposed so a
    // future Video-tab reorder UI can read/round-trip it.
    o.Set("zOrder",    JsonApi::Number::New(env, fl.zOrder));
    // Free layer box {x, y, w, h}, canvas-normalized; absent = the whole canvas.
    if (fl.hasBox) {
        JsonApi::Object b = JsonApi::Object::New(env);
        b.Set("x", JsonApi::Number::New(env, fl.boxX));
        b.Set("y", JsonApi::Number::New(env, fl.boxY));
        b.Set("w", JsonApi::Number::New(env, fl.boxW));
        b.Set("h", JsonApi::Number::New(env, fl.boxH));
        o.Set("box", b);
    }
    return o;
}

static FullscreenLayer jsToFullscreenLayer(const JsonApi::Object& o) {
    FullscreenLayer fl;
    if (o.Has("trackId") && o.Get("trackId").IsNumber())
        fl.trackId = o.Get("trackId").As<JsonApi::Number>().Int32Value();
    if (o.Has("placement") && o.Get("placement").IsString()) {
        // Unknown placement strings default to BehindGrid for forward compat.
        const std::string p = o.Get("placement").As<JsonApi::String>().Utf8Value();
        fl.placement = (p == "front")
            ? FullscreenLayerPlacement::InFrontOfGrid
            : FullscreenLayerPlacement::BehindGrid;
    }
    if (o.Has("opacity") && o.Get("opacity").IsNumber()) {
        float v = o.Get("opacity").As<JsonApi::Number>().FloatValue();
        if (v < 0.0f) v = 0.0f;
        if (v > 1.0f) v = 1.0f;
        fl.opacity = v;
    }
    // zOrder is optional: the current UI omits it (draw order derived from
    // placement + array position by the caller via assignCanonicalFullscreenZOrders).
    // A future UI that manages interleaving will pass it explicitly.
    if (o.Has("zOrder") && o.Get("zOrder").IsNumber())
        fl.zOrder = o.Get("zOrder").As<JsonApi::Number>().Int32Value();
    // box {x, y, w, h}: all four finite and a positive size, or it is ignored.
    if (o.Has("box") && o.Get("box").IsObject()) {
        JsonApi::Object b = o.Get("box").As<JsonApi::Object>();
        auto num = [&](const char* k, float& out) {
            if (!b.Has(k) || !b.Get(k).IsNumber()) return false;
            out = b.Get(k).As<JsonApi::Number>().FloatValue();
            return std::isfinite(out);
        };
        float x, y, w, h;
        if (num("x", x) && num("y", y) && num("w", w) && num("h", h) && w > 0.0f && h > 0.0f) {
            fl.hasBox = true;
            fl.boxX = x; fl.boxY = y; fl.boxW = w; fl.boxH = h;
        }
    }
    return fl;
}

// True iff at least one JS layer object in the array carries an explicit numeric
// zOrder. When false, the caller must derive canonical placement-based zOrders
// (the current UI's only ordering signal is placement + array order).
static bool jsFullscreenLayersHaveZOrder(const JsonApi::Array& arr) {
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        if (!arr.Get(i).IsObject()) continue;
        JsonApi::Object o = arr.Get(i).As<JsonApi::Object>();
        if (o.Has("zOrder") && o.Get("zOrder").IsNumber()) return true;
    }
    return false;
}

static JsonApi::Object gridLayoutToJs(JsonApi::Env env, const GridLayout& g) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("columns",       JsonApi::Number::New(env, g.columns));
    o.Set("rows",          JsonApi::Number::New(env, g.rows));
    o.Set("previewFps",    JsonApi::Number::New(env, g.previewFps));
    o.Set("canvasWidth",       JsonApi::Number::New(env, g.canvasWidth));
    o.Set("canvasHeight",      JsonApi::Number::New(env, g.canvasHeight));
    o.Set("canvasAspectRatio", JsonApi::String::New(env, g.canvasAspectRatio));
    o.Set("gapScale",      JsonApi::Number::New(env, g.gapScale));
    JsonApi::Array slotsArr = JsonApi::Array::New(env, g.slots.size());
    for (size_t i = 0; i < g.slots.size(); ++i)
        slotsArr.Set((uint32_t)i, gridSlotToJs(env, g.slots[i]));
    o.Set("slots", slotsArr);
    JsonApi::Array layersArr = JsonApi::Array::New(env, g.fullscreenLayers.size());
    for (size_t i = 0; i < g.fullscreenLayers.size(); ++i)
        layersArr.Set((uint32_t)i, fullscreenLayerToJs(env, g.fullscreenLayers[i]));
    o.Set("fullscreenLayers", layersArr);
    return o;
}

static GridSlot jsToGridSlot(const JsonApi::Object& o) {
    GridSlot s;
    if (o.Has("trackId") && o.Get("trackId").IsNumber())
        s.trackId = o.Get("trackId").As<JsonApi::Number>().Int32Value();
    if (o.Has("gridX")   && o.Get("gridX").IsNumber())
        s.gridX   = o.Get("gridX").As<JsonApi::Number>().Int32Value();
    if (o.Has("gridY")   && o.Get("gridY").IsNumber())
        s.gridY   = o.Get("gridY").As<JsonApi::Number>().Int32Value();
    if (o.Has("spanX")   && o.Get("spanX").IsNumber())
        s.spanX   = o.Get("spanX").As<JsonApi::Number>().Int32Value();
    if (o.Has("spanY")   && o.Get("spanY").IsNumber())
        s.spanY   = o.Get("spanY").As<JsonApi::Number>().Int32Value();
    if (o.Has("opacity") && o.Get("opacity").IsNumber())
        s.opacity = o.Get("opacity").As<JsonApi::Number>().FloatValue();
    if (o.Has("zOrder")  && o.Get("zOrder").IsNumber())
        s.zOrder  = o.Get("zOrder").As<JsonApi::Number>().Int32Value();
    return s;
}

static GridLayout jsToGridLayout(const JsonApi::Object& o) {
    GridLayout g;
    if (o.Has("columns")       && o.Get("columns").IsNumber())
        g.columns       = o.Get("columns").As<JsonApi::Number>().Int32Value();
    if (o.Has("rows")          && o.Get("rows").IsNumber())
        g.rows          = o.Get("rows").As<JsonApi::Number>().Int32Value();
    if (o.Has("previewFps")    && o.Get("previewFps").IsNumber())
        g.previewFps    = o.Get("previewFps").As<JsonApi::Number>().Int32Value();
    // Project video canvas — normalized to the supported even-pixel range so the
    // UI cannot push an out-of-range or odd dimension into the renderer.
    if (o.Has("canvasWidth")   && o.Get("canvasWidth").IsNumber())
        g.canvasWidth   = normalizeCanvasDim(
            o.Get("canvasWidth").As<JsonApi::Number>().Int32Value(),
            kCanvasMinWidth, kCanvasMaxWidth);
    if (o.Has("canvasHeight")  && o.Get("canvasHeight").IsNumber())
        g.canvasHeight  = normalizeCanvasDim(
            o.Get("canvasHeight").As<JsonApi::Number>().Int32Value(),
            kCanvasMinHeight, kCanvasMaxHeight);
    if (o.Has("canvasAspectRatio") && o.Get("canvasAspectRatio").IsString())
        g.canvasAspectRatio = o.Get("canvasAspectRatio").As<JsonApi::String>().Utf8Value();
    if (o.Has("gapScale")      && o.Get("gapScale").IsNumber()) {
        float v = o.Get("gapScale").As<JsonApi::Number>().FloatValue();
        // Validate range C++-side (Prompt 11): gapScale ∈ [0.0, 0.5].
        if (v < 0.0f) v = 0.0f;
        if (v > 0.5f) v = 0.5f;
        g.gapScale      = v;
    }
    if (o.Has("slots") && o.Get("slots").IsArray()) {
        JsonApi::Array arr = o.Get("slots").As<JsonApi::Array>();
        for (uint32_t i = 0; i < arr.Length(); ++i) {
            if (arr.Get(i).IsObject())
                g.slots.push_back(jsToGridSlot(arr.Get(i).As<JsonApi::Object>()));
        }
    }
    if (o.Has("fullscreenLayers") && o.Get("fullscreenLayers").IsArray()) {
        JsonApi::Array arr = o.Get("fullscreenLayers").As<JsonApi::Array>();
        for (uint32_t i = 0; i < arr.Length(); ++i) {
            if (arr.Get(i).IsObject())
                g.fullscreenLayers.push_back(jsToFullscreenLayer(arr.Get(i).As<JsonApi::Object>()));
        }
        // Derive canonical placement-based zOrders when the UI omitted them, so
        // the full-replace path preserves the legacy behind<grid<front banding.
        if (!jsFullscreenLayersHaveZOrder(arr))
            assignCanonicalFullscreenZOrders(g.fullscreenLayers, g.slots);
    }
    return g;
}

// `base` (optional) is the region being MODIFIED. When given, parsing starts from
// a copy of it and only the keys present on `o` overwrite — so every field this
// parser does not read (swapped audio/video, proxy state, modulation, voicing,
// customLabelName, ...) survives. Without it (addRegion) it builds a fresh region.
// modifyRegion used to parse onto a DEFAULT region and then replace the whole
// stored region with that, so a plain rename/relabel silently reset every
// unparsed field — including a swapped-audio binding.
static SampleRegion jsToRegion(const JsonApi::Object& o, const SampleRegion* base = nullptr) {
    SampleRegion r;
    if (base) r = *base;
    if (o.Has("sourceId")      && o.Get("sourceId").IsNumber())
        r.sourceId = o.Get("sourceId").As<JsonApi::Number>().Int32Value();
    if (o.Has("name")          && o.Get("name").IsString())
        r.name     = o.Get("name").As<JsonApi::String>().Utf8Value();
    if (o.Has("label")         && o.Get("label").IsString())
        r.label    = stringToSampleLabel(o.Get("label").As<JsonApi::String>().Utf8Value());
    if (o.Has("startTime")     && o.Get("startTime").IsNumber())
        r.startTime = o.Get("startTime").As<JsonApi::Number>().DoubleValue();
    if (o.Has("endTime")       && o.Get("endTime").IsNumber())
        r.endTime   = o.Get("endTime").As<JsonApi::Number>().DoubleValue();
    if (o.Has("startFrame")    && o.Get("startFrame").IsNumber())
        r.startFrame = o.Get("startFrame").As<JsonApi::Number>().Int32Value();
    if (o.Has("endFrame")      && o.Get("endFrame").IsNumber())
        r.endFrame   = o.Get("endFrame").As<JsonApi::Number>().Int32Value();
    if (o.Has("audioFilePath") && o.Get("audioFilePath").IsString())
        r.audioFilePath = o.Get("audioFilePath").As<JsonApi::String>().Utf8Value();
    // Slots: a full `slots` array replaces the list; otherwise any flat
    // per-sample keys patch slot 0 (the pre-slot call shape).
    if (o.Has("slots") && o.Get("slots").IsArray()) {
        JsonApi::Array arr = o.Get("slots").As<JsonApi::Array>();
        r.slots.clear();
        for (uint32_t i = 0; i < arr.Length() && r.slots.size() < MAX_SAMPLE_SLOTS; ++i) {
            if (!arr.Get(i).IsObject()) continue;
            // Patch onto the existing slot at the same index so slot fields the
            // payload omits (bake state, etc.) are kept rather than reset.
            SampleSlot s;
            if (base && r.slots.size() < base->slots.size())
                s = base->slots[r.slots.size()];
            jsPatchSlot(arr.Get(i).As<JsonApi::Object>(), s);
            r.slots.push_back(std::move(s));
        }
        if (r.slots.empty()) r.slots.emplace_back();
    } else {
        jsPatchSlot(o, r.slot(0), /*identity=*/false);
    }
    if (o.Has("syllables") && o.Get("syllables").IsArray()) {
        JsonApi::Array arr = o.Get("syllables").As<JsonApi::Array>();
        r.syllables.reserve(arr.Length());
        for (uint32_t i = 0; i < arr.Length(); ++i) {
            if (arr.Get(i).IsObject())
                r.syllables.push_back(jsToSyllable(arr.Get(i).As<JsonApi::Object>()));
        }
    }
    return r;
}

// ─────────────────────────────────────────────────────────────────────────────
// Engine lifecycle
// ─────────────────────────────────────────────────────────────────────────────

// ─── Video thread lifecycle ──────────────────────────────────────────────
// Extracted from an inline lambda so InitVideoSharedMemory can safely stop
// the thread, reconfigure `frameOutput` (which calls FrameOutput::shutdown
// internally, freeing the heap buffer), and restart it. The video thread
// touches `frameOutput` with no mutex, so any reconfiguration must happen
// while this thread is joined.

static void videoThreadBody()
{
    bool blackWritten = false;
    // [PreviewUnify] Wall-clock delta for animation advance
    // NOTE: animation timing no longer reads steady_clock — CellAnimation runs
    // off the audio-master transport position so live preview and offline
    // export cannot drift. See the advanceTo() call in the compositor path.

    // Frame-pacing deadline: tracks the wall-clock time the NEXT tick should
    // begin. Initialized here and advanced by one frame period each iteration
    // so sleep_until() subtracts the elapsed tick work automatically.
    auto nextFrameDeadline = std::chrono::steady_clock::now();

    // [PreviewUnify] Bind GPU render cache to this thread (debug assert)
    if (g_previewRenderCache)
        g_previewRenderCache->bindToCurrentThread();

    // [PreviewTickTiming] Per-stage wall-clock instrumentation (video thread only).
    // INSTRUMENTATION ONLY — wraps existing stages with a monotonic clock and
    // accumulates µs into g_previewDiag. No behavior change, no per-tick heap
    // allocation, no locks: all state below is function-local on this single
    // thread, and the clock reads are a couple of QPC calls per stage.
    using TickClock = std::chrono::steady_clock;
    auto tickUsBetween = [](TickClock::time_point a, TickClock::time_point b) -> int32_t {
        return static_cast<int32_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(b - a).count());
    };
    // Rolling 60-sample window per stage (mirrors the readback-health window).
    // record() publishes last/avg/max µs into the supplied g_previewDiag atomics.
    struct StageTimer {
        xleth::perf::Hist* perf = nullptr;     // also recorded there under XLETH_PERF
        int32_t sum = 0, count = 0, peak = 0;
        void record(int32_t us,
                    std::atomic<int32_t>& lastA,
                    std::atomic<int32_t>& avgA,
                    std::atomic<int32_t>& maxA) {
            if (perf) perf->add(us);
            lastA.store(us, std::memory_order_relaxed);
            if (us > peak) { peak = us; maxA.store(us, std::memory_order_relaxed); }
            sum += us;
            if (++count >= 60) {
                avgA.store(sum / count, std::memory_order_relaxed);
                sum = 0; count = 0;
            }
        }
    };
    auto& perf = xleth::perf::g;
    static StageTimer s_collectTimer{&perf.collect}, s_resolveTimer{&perf.resolve},
                      s_decodeTimer{&perf.decode}, s_compositeTimer{&perf.composite},
                      s_tickTimer{&perf.tick}, s_selfHealTimer{&perf.selfHeal},
                      s_frameAgeTimer{&perf.avOffset}, s_swizzleTimer, s_videoTickTimer;
    TickClock::time_point perfLastPublish{};
    // Previous published playback frame index, for the cadence counters.
    // -1 = none yet / reset by a stop or stopped-preview render.
    int64_t lastPublishedPlaybackFrame = -1;

    // Continuous audio clock for playback ticks (see PresentationClockSmoother.h)
    // and the wake-up time it implies for the next frame.
    PresentationClockSmoother presentationClock;

    // Playback decode budgeting (see the decode loop): misses left over from a
    // tick, a running per-miss cost estimate for deciding whether one more
    // fits before the next deadline, and each cell's last drawn frame so a
    // cell whose frame is not decoded yet can hold instead of vanishing.
    std::vector<FrameCacheKey> deferredMisses;
    int32_t missCostEmaUs = 5000;
    std::unordered_map<uint64_t, FrameCacheKey> lastDrawnFrame;
    const auto usSinceStart = [epoch = TickClock::now()](TickClock::time_point tp) {
        return static_cast<int64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(tp - epoch).count());
    };

    // Paths the preview decoder failed to OPEN during the last tick's decode
    // loop. Handed to demoteUnopenableProxies() at the top of the next tick —
    // not acted on in place, because that needs the model lock and the decode
    // loop runs with only the compositor lock held (lock order).
    std::vector<std::string> unopenablePaths;

    // Latch: one event-rebuild attempt per "wanted a stopped render but the event
    // list was empty" episode. Bounds the self-heal below — a project that
    // genuinely has no video clips has legitimately empty events, and retrying
    // every tick would rebuild forever at tick rate for no benefit. Cleared as
    // soon as a render actually runs. Video-thread-local, so a plain bool.
    bool rebuildTriedForEmptyEvents = false;

    // Cadence of the whole-event-list proxy/poster self-heal sweeps (see the
    // render block). Each sweep walks EVERY VideoEvent — 3133 on BFDIA 9 —
    // through three idempotent, once-per-key-per-session checks; cheap per
    // event, but ~1 ms of hash lookups and cache misses per tick on a laptop,
    // every tick, for a result that only changes when a clip is added or a
    // build finishes. So: sweep right after an event rebuild (that is when a
    // new clip can first appear), when poster mode flips (it selects which
    // sweeps run), and otherwise on a timer.
    constexpr auto kSelfHealSweepInterval = std::chrono::milliseconds(500);
    TickClock::time_point lastSelfHealSweep{};
    bool lastSweepPosterMode = false;

    while (videoRunning) {
        g_previewDiag.videoTickCount.fetch_add(1, std::memory_order_relaxed);
        bool eventsRebuiltThisTick = false;
        // Set by a playback render below: when the smoothed audio clock reaches
        // the middle of the NEXT output frame. Unset → steady previewFps pacing.
        std::optional<TickClock::time_point> pacedNextTick;

        // [PreviewResGovernor] Apply a governor-decided resolution step now,
        // before g_previewCompositorMutex is taken further down this tick (the
        // governor itself runs later in this same tick, while that mutex is
        // already held — see g_previewGovernorPendingLevel's declaration).
        {
            const int pendingLevel =
                g_previewGovernorPendingLevel.exchange(-1, std::memory_order_acq_rel);
            if (pendingLevel >= 0)
                applyPreviewResolutionScaleInternal(kPreviewScaleLevels[pendingLevel]);
        }

        // Drain any finished proxy transcodes and install new region
        // decoders BEFORE locking syncEventsMutex — phase 2 of the drain
        // does blocking FFmpeg I/O (5-50 ms per open) that must never
        // happen under the lock shared with the audio thread path.
        drainProxyResults();
        // Install any finished lazy poster extractions (source-keyed). Same
        // rationale as drainProxyResults: do it before locking syncEventsMutex.
        drainSourcePosterResults();
        // Install any finished whole-source preview-proxy builds (source-keyed).
        // Same lock rationale — do it before locking syncEventsMutex.
        drainSourcePreviewResults();
        // Retry deleting superseded legacy proxies whose handles were still open
        // (throttled internally; no-op unless something is parked).
        sweepRetiredProxies();
        // Proxies the decoder could not open last tick stop being picked.
        if (!unopenablePaths.empty()) {
            demoteUnopenableProxies(unopenablePaths);
            unopenablePaths.clear();
        }

        // Rebuild SyncManager's VideoEvent list if something dropped it (project
        // load, new project, clear timeline). MUST be before the lock below —
        // rebuildVideoEventsFromClips() takes syncEventsMutex itself.
        //
        // This is what lets a paused preview reflect edits. Every render below is
        // gated on `!events.empty()`, and the rebuild used to happen only inside
        // transport play(), so between a load and the first play the preview could
        // not draw at all: parameter edits set g_previewDirty, the tick consumed
        // it, the empty-events gate rejected the render, and the flag was gone.
        // Rebuilding here closes that hole without making the user press play.
        // Coalesced to at most one rebuild per tick by the exchange.
        if (g_videoEventsDirty.exchange(false, std::memory_order_acq_rel)) {
            rebuildVideoEventsFromClips();
            eventsRebuiltThisTick = true;
            // Draw immediately rather than waiting for the next thing to happen
            // to mark the preview dirty.
            g_previewDirty.store(true, std::memory_order_release);
        }

        double tickBeatPos = -1.0;
        {
            // Timed separately from the s_*Timer family below: those all start
            // AFTER this block (see tTickStart further down), so they never
            // cover the beat query itself. This is the only place that measures
            // it — see bridge/test_perf_regression.js, which asserts a budget
            // on lastVideoTickUs/avgVideoTickUs.
            //
            // NO syncEventsMutex here. This used to be SyncManager::videoTick()
            // called under that lock, sweeping every VideoEvent to feed a
            // compositor that no build actually had (Issue 10). What the video
            // thread genuinely needs from SyncManager at this point is one
            // number, derived entirely from atomic Transport reads plus the
            // presentation-position provider — no SyncManager state is touched,
            // so taking the lock shared with the event-rebuild path bought
            // nothing and cost a whole extra lock round-trip per tick on top of
            // the one the render block below already takes.
            const auto tVideoTickStart = TickClock::now();
            tickBeatPos = syncManager->currentBeatPosition();
            s_videoTickTimer.record(
                tickUsBetween(tVideoTickStart, TickClock::now()),
                g_previewDiag.lastVideoTickUs,
                g_previewDiag.avgVideoTickUs,
                g_previewDiag.maxVideoTickUs);
        }

        if (audioEngine && syncManager && frameOutput.isInitialized()) {
            // Held for the part of the tick that READS the model (timeline +
            // event-list pointer) and released before decode / composite /
            // readback — see the unlock after the self-heal sweeps. Every
            // timeline mutation takes this same lock now, so holding it across
            // a whole frame (as this used to) would make each edit wait for the
            // slowest thing the preview does.
            std::unique_lock<std::recursive_mutex> eLock(syncEventsMutex);
            g_previewDiag.gateBlockReachedTicks.fetch_add(1, std::memory_order_relaxed);
            // Immutable snapshots: still valid after the lock is dropped, even
            // if a rebuild publishes a new list meanwhile.
            const auto eventsSnapshot = syncManager->eventsSnapshot();
            const auto slideSnapshot  = syncManager->slideEventsSnapshot();
            const auto& events = *eventsSnapshot;

            Transport& t = audioEngine->getTransport();
            bool isPlaying = t.isPlaying();
            if (!isPlaying) presentationClock.reset();

            bool forceRender = g_previewDirty.exchange(false);
            uint64_t stoppedPreviewSeq = 0;
            bool hasStoppedPreviewRequest = false;
            int64_t stoppedPreviewSample = 0;
            if (!isPlaying && forceRender) {
                const uint64_t pendingSeq =
                    g_pendingStoppedPreviewSeq.load(std::memory_order_acquire);
                const uint64_t latestSeq =
                    g_latestStoppedPreviewSeq.load(std::memory_order_acquire);
                if (pendingSeq != 0 && pendingSeq == latestSeq) {
                    stoppedPreviewSeq = pendingSeq;
                    stoppedPreviewSample =
                        g_pendingStoppedPreviewSample.load(std::memory_order_acquire);
                    hasStoppedPreviewRequest = true;
                }
            }

            // ── Gate-term instrumentation (INSTRUMENTATION ONLY — no logic change) ──
            // Evaluate each gate sub-condition independently every tick so we can
            // identify which term is false during playback from a single log export.
            const bool previewPausedNow =
                g_previewPauseForExport || g_previewPauseForVisibility
                || g_previewPauseForPosterLoad;
            if (isPlaying)
                g_previewDiag.gateIsPlayingTrueTicks.fetch_add(1, std::memory_order_relaxed);
            if (!events.empty())
                g_previewDiag.gateEventsNonEmptyTicks.fetch_add(1, std::memory_order_relaxed);
            if (forceRender)
                g_previewDiag.gateForceRenderTicks.fetch_add(1, std::memory_order_relaxed);
            if (previewPausedNow)
                g_previewDiag.gatePreviewPausedTicks.fetch_add(1, std::memory_order_relaxed);

            if ((isPlaying || forceRender) && !events.empty()) {
                // A render is going ahead, so the self-heal latch below is spent.
                rebuildTriedForEmptyEvents = false;

                const bool previewPaused =
                    g_previewPauseForExport || g_previewPauseForVisibility
                    || g_previewPauseForPosterLoad;

                // [PreviewUnify] GPU compositor path
                if (g_previewCompositorReady && !previewPaused) {
                    g_previewDiag.compositorPathEntered.fetch_add(1, std::memory_order_relaxed);
                    // Resolved for THIS frame's tick further down (gridLayoutAt).
                    // Only previewFps is needed before then, and it is the same
                    // in every snapshot, so read it off the active layout by
                    // reference instead of copying a whole GridLayout that the
                    // resolve below immediately replaced.
                    GridLayout layout;
                    layout.previewFps = g_timeline
                        ? g_timeline->getGridLayout().previewFps : layout.previewFps;

                    // Compute output frame index from engine-owned presentation time.
                    // Playback remains audio-master-clock driven. Stopped preview
                    // renders use an explicit project sample and feed it into
                    // FrameCollector as projectStartSample with local frame 0.
                    int     sampleRate = static_cast<int>(t.getSampleRate());
                    // Playback reads the SMOOTHED transport position. The raw one
                    // only moves once per audio block, and sampling that
                    // staircase at the preview rate repeated and skipped output
                    // frames. Latency is subtracted after smoothing so a PDC
                    // change still applies immediately.
                    const bool pacedPlayback = isPlaying && !hasStoppedPreviewRequest;
                    const auto tClockSample = TickClock::now();
                    int64_t samplePos;
                    if (hasStoppedPreviewRequest) {
                        samplePos = stoppedPreviewSample;
                    } else if (pacedPlayback) {
                        const int64_t smoothRaw = presentationClock.update(
                            t.getPositionSamples(), usSinceStart(tClockSample), sampleRate);
                        samplePos = std::max<int64_t>(
                            0, smoothRaw - audioEngine->getLivePresentationLatencySamples());
                    } else {
                        samplePos = audioEngine->getLivePresentationPositionSamples();
                    }
                    int previewFps = layout.previewFps;
                    if (previewFps < 1 || previewFps > 120) previewFps = 30;
                    AVRational fpsRat = { previewFps, 1 };
                    int64_t outputFrame = RenderClock::sampleToVideoFrame(
                        samplePos, sampleRate, fpsRat);
                    // Wake for the next frame at its MIDPOINT on the audio clock,
                    // rather than one steady_clock period after this tick. An
                    // independent timer drifts in phase against the audio, so ticks
                    // land near frame boundaries and ±1 ms of wake-up jitter decides
                    // whether a frame repeats or is skipped; half a frame of margin
                    // on both sides makes that jitter irrelevant.
                    //
                    // sampleToVideoFrame ROUNDS to the nearest frame (av_rescale_q),
                    // so frame N owns [N - 0.5, N + 0.5) frame periods and its
                    // centre is exactly videoFrameToSample(N) — not "start + half".
                    if (pacedPlayback && sampleRate > 0) {
                        const int64_t nextCentre =
                            RenderClock::videoFrameToSample(outputFrame + 1, sampleRate, fpsRat);
                        pacedNextTick = tClockSample + std::chrono::microseconds(
                            presentationClock.usUntil(nextCentre, samplePos));
                    }
                    const int64_t collectorOutputFrame = hasStoppedPreviewRequest ? 0 : outputFrame;
                    const int64_t collectorProjectStartSample =
                        hasStoppedPreviewRequest ? samplePos : 0;

                    // Absolute project sample for THIS frame — the same basis
                    // FrameCollector resolves layouts at, and the basis the
                    // offline renderer uses.
                    const int64_t frameProjectSample = collectorProjectStartSample
                        + RenderClock::videoFrameToSample(collectorOutputFrame, sampleRate, fpsRat);

                    // Advance animations from the AUDIO-MASTER CLOCK, not
                    // steady_clock. This used to accumulate a wall-clock delta
                    // capped at 200 ms, which meant the preview and the offline
                    // export were driven by two different time bases and could
                    // never agree, and every frame hitch silently dropped
                    // animation time. Feeding the transport position makes the
                    // two paths produce identical values for the same frame.
                    // Still gated on isPlaying so a paused preview holds its
                    // pose, as before; the call is idempotent for a fixed
                    // sample position regardless.
                    if (isPlaying && g_previewAnimMgr && sampleRate > 0)
                        g_previewAnimMgr->advanceTo(1000.0 * static_cast<double>(frameProjectSample)
                                                           / static_cast<double>(sampleRate));

                    // ── Snapshot transition resolve (Slice 3b) ────────────────
                    // Resolve the transition window for THIS frame's absolute
                    // project tick while we already hold syncEventsMutex (eLock),
                    // taking ResolvedTransition BY VALUE (layoutA/layoutB copied) so
                    // nothing aliases a live GridCue/GridSnapshot across the two
                    // composite calls below. The tick uses the SAME sample basis the
                    // collector resolves layouts at: projectStart + frame→sample.
                    const double previewBpm = g_timeline ? g_timeline->getBPM() : t.getBPM();
                    const int64_t frameProjectTick = RenderClock::sampleToPPQ(
                        frameProjectSample, sampleRate, previewBpm);
                    Timeline::ResolvedTransition previewTransition;
                    // ── Landing resolve (docs/XLETH_LANDING_SPEC.md) ──────────
                    // The tracks to carry on THIS frame, resolved for the same
                    // tick and under the same lock as the transition. Plain
                    // data: nothing aliases the model after this. count stays 0
                    // for a project without landings, and every landing branch
                    // below is gated on it, so such a project takes exactly the
                    // path it took before landings existed.
                    Timeline::ResolvedLandings previewLandings;
                    std::vector<xleth::ResolvedMasterFx> previewMasterFx;
                    if (g_timeline) {
                        previewMasterFx = xleth::resolveMasterFx(
                            g_timeline->getMasterFx(), static_cast<double>(frameProjectTick));
                        // Settled frames must use the snapshot resolved at this
                        // timeline tick. FrameCollector already does this for the
                        // requests; keep the compositor geometry in lockstep instead
                        // of leaking the editor's active snapshot into playback.
                        layout = g_timeline->gridLayoutAt(TickTime{ frameProjectTick });
                        previewTransition = g_timeline->transitionAt(TickTime{ frameProjectTick });
                        if (g_timeline->hasCueLandings())
                            previewLandings = g_timeline->landingsAt(TickTime{ frameProjectTick });
                    }
                    g_previewDiag.lastLayoutColumns.store(layout.columns, std::memory_order_relaxed);
                    g_previewDiag.lastLayoutRows.store(layout.rows, std::memory_order_relaxed);

                    // ── Slide-note beat-crossing dispatch ─────────────
                    // Fire SlideAnimationEvents whose startBeat fell between
                    // the previous tick's beat and the current tick's beat.
                    // Reset on stop / seek-back / first run so loop wraparound
                    // and seek-and-replay both re-fire.
                    static double s_previewPrevBeat = -1.0;
                    const double curBpm = t.getBPM();
                    const double currentBeat = (sampleRate > 0 && curBpm > 0.0)
                        ? (static_cast<double>(samplePos) * curBpm) / (60.0 * sampleRate)
                        : 0.0;
                    if (g_previewAnimResetOnStop.exchange(false, std::memory_order_acq_rel)
                            && !isPlaying && g_previewAnimMgr)
                        g_previewAnimMgr->resetAll();
                    if (!isPlaying) {
                        s_previewPrevBeat = -1.0;
                    } else {
                        if (s_previewPrevBeat < 0.0
                            || currentBeat + 1e-6 < s_previewPrevBeat) {
                            s_previewPrevBeat = currentBeat - 1e-6;
                            // Seek-back / loop wraparound: drop any latched
                            // slide visual state so a previously-cursed cell
                            // doesn't bleed across the discontinuity.
                            if (g_previewAnimMgr) {
                                g_previewAnimMgr->resetAll();
                            }
                        }
                        const auto& slideEvts = *slideSnapshot;
                        for (const auto& se : slideEvts) {
                            if (se.startBeat > s_previewPrevBeat
                                && se.startBeat <= currentBeat) {
                                const TrackInfo* tr = g_timeline->getTrack(se.trackId);
                                if (!tr) continue;
                                const auto& cfg = tr->slideNoteEffect;
                                if (cfg.type == SlideNoteEffectSettings::EffectType::None)
                                    continue;
                                double durationMs;
                                if (cfg.durationMode
                                    == SlideNoteEffectSettings::DurationMode::FollowSlide) {
                                    durationMs = se.durationBeats * (60000.0 / curBpm);
                                } else {
                                    durationMs = cfg.fixedDurationMs;
                                }
                                if (g_previewAnimMgr) {
                                    g_previewAnimMgr->onSlideEvent(
                                        se.trackId,
                                        static_cast<float>(durationMs),
                                        cfg,
                                        se.slideCurveCx, se.slideCurveCy);
                                }
                            }
                        }
                        s_previewPrevBeat = currentBeat;
                    }

                    // Lock compositor mutex for D3D11 immediate context
                    std::lock_guard<std::mutex> compLock(g_previewCompositorMutex);

                    // Collect → dedup → resolve → decode misses → composite → readback
                    // [PreviewTickTiming] whole-tick start + stage 1 (collectRequests)
                    const auto tTickStart = TickClock::now();
                    // `layout` IS gridLayoutAt(this frame's tick) — resolved above
                    // from the same project sample and BPM the collector would
                    // use — so hand it over rather than have the collector resolve
                    // (cue search + GridLayout copy) the identical layout again.
                    //
                    // Landings: beginFrame tells the collector which tracks'
                    // held frames must survive this frame's extra collects (and
                    // clears that on the first frame after a window). On a
                    // landing frame WITHOUT a transition the request list comes
                    // from the shared LandingRenderer instead: the same layout
                    // minus the landing tracks, plus those tracks carried at
                    // their in-flight rect on top. Everything downstream (dedup,
                    // decode budget, held frames, the one compositeFrame) takes
                    // that list exactly as it takes an ordinary frame's. With a
                    // transition active the carry is drawn after the blend, in
                    // the transition block below.
                    const bool carryLandings =
                        previewLandings.count > 0 && g_previewLanding != nullptr;
                    xleth::LandingRenderer::beginFrame(previewLandings, *g_previewCollector);
                    // Hold-to-compare (preview only): this frame's requests are
                    // built with no Color Grade at any level.
                    g_previewCollector->setColorGradeCompareBypass(
                        g_gradeCompare.load(std::memory_order_acquire));
                    std::vector<CellFrameRequest>* collectedRequests = nullptr;
                    if (carryLandings && !previewTransition.active) {
                        xleth::SnapshotTransitionFrameCtx landingCtx;
                        landingCtx.sampleRate          = sampleRate;
                        landingCtx.bpm                 = previewBpm;
                        landingCtx.fps                 = fpsRat;
                        landingCtx.outputFrameIndex    = collectorOutputFrame;
                        landingCtx.projectStartSample  = collectorProjectStartSample;
                        landingCtx.allowProxy          = true;
                        landingCtx.posterMode          = g_previewPosterMode;
                        landingCtx.renderProxyBySource = nullptr;
                        collectedRequests = &g_previewLanding->collectFrame(
                            previewLandings, layout, *g_timeline, events,
                            *g_previewCollector, landingCtx,
                            /*applyPreviewEffectMute=*/true);
                    } else {
                        collectedRequests = &g_previewCollector->collectRequests(
                            collectorOutputFrame, *g_timeline, sampleRate, fpsRat,
                            events, true, collectorProjectStartSample,
                            g_previewPosterMode, /*renderProxyBySource=*/nullptr,
                            /*layoutOverride=*/&layout,
                            /*applyPreviewEffectMute=*/true);
                    }
                    auto& requests = *collectedRequests;
                    // Master Color Grade for this frame. Taken here, while both
                    // the model lock and the compositor lock are held, and
                    // applied by readback() to the finished frame.
                    g_previewCompositor->setMasterGrade(g_previewCollector->masterGrade());
                    s_collectTimer.record(
                        tickUsBetween(tTickStart, TickClock::now()),
                        g_previewDiag.lastCollectUs, g_previewDiag.avgCollectUs,
                        g_previewDiag.maxCollectUs);
                    g_previewDiag.lastRequestCount.store(static_cast<int>(requests.size()),
                                                         std::memory_order_relaxed);
                    // Active cell count this tick (correlate slow ticks with cell load).
                    {
                        const int32_t cells = static_cast<int32_t>(requests.size());
                        g_previewDiag.lastCellCount.store(cells, std::memory_order_relaxed);
                        if (cells > g_previewDiag.maxCellCount.load(std::memory_order_relaxed))
                            g_previewDiag.maxCellCount.store(cells, std::memory_order_relaxed);
                    }
                    g_previewDiag.lastActiveVisualEvents.store(static_cast<int>(events.size()),
                                                              std::memory_order_relaxed);
                    const auto tSelfHealStart = TickClock::now();

                    // Whole-event sweeps below run on the cadence described at
                    // lastSelfHealSweep's declaration, not every tick.
                    const bool runSelfHealSweep =
                        eventsRebuiltThisTick
                        || lastSweepPosterMode != g_previewPosterMode
                        || lastSelfHealSweep == TickClock::time_point{}
                        || tSelfHealStart - lastSelfHealSweep >= kSelfHealSweepInterval;
                    if (runSelfHealSweep) {
                        lastSelfHealSweep   = tSelfHealStart;
                        lastSweepPosterMode = g_previewPosterMode;
                    }

                    // ── Lazy poster self-heal (PREVIEW-ONLY) ──────────────────
                    // In poster mode, make sure every active grid source has a
                    // poster. Sources that loaded with posterReady=false (imported
                    // before poster support, or whose import-time extraction
                    // failed) get a one-shot background extraction here; the
                    // result installs on a later drainSourcePosterResults() and
                    // the next tick binds it. enqueue is non-blocking and only
                    // fires once per source per session, so this is cheap to run
                    // every tick. We hold syncEventsMutex (eLock) here, which
                    // maybeEnqueueSourcePoster requires.
                    if (g_previewPosterMode && runSelfHealSweep) {
                        for (const auto& ev : events) {
                            // PER-CELL poster (Fix 2): ensure the source's base
                            // poster exists as a FALLBACK, AND enqueue THIS cell's
                            // own thumbnail decoded at its source time-offset so each
                            // cell shows its OWN representative frame (a source reused
                            // across cells at different offsets yields different
                            // frames). Both are non-blocking and one-attempt-per-key-
                            // per-session, so after the up-front per-cell prepass
                            // these are cheap no-ops. The per-tick call is the safety
                            // net for cells the prepass didn't cover — e.g. a note
                            // added after warm-up, or one whose proxy/seek landed in
                            // a new 1s bucket. FrameCollector binds thumbnailPaths
                            // [bucket] when present and the base poster otherwise.
                            maybeEnqueueSourcePoster(ev.sourceId);
                            maybeEnqueueCellThumbnail(ev.sourceId, ev.sourceStartTime);
                        }
                    }

                    // ── Proxy self-heal for active regions (grid + fullscreen) ─
                    // Ensure each active region has an all-intra DNxHR proxy so
                    // LIVE (non-poster) preview decodes the proxy instead of the
                    // long-GOP original. Fullscreen-layer events carry a regionId
                    // too (VIDEO_PREVIEW_AUDIT.txt Issue 6) — the fullscreen skip
                    // was dropped so a backdrop's region proxy is queued on first
                    // play, same as any grid cell. One attempt per region per
                    // session; maybeEnqueueRegionProxy is idempotent (skips
                    // chorus/crash and regions whose proxy is already on disk),
                    // de-duplicated by ProxyManager, and runs ffmpeg off-thread.
                    // Runs regardless of poster mode so the live fallback is
                    // prepped before the user toggles poster mode off.
                    if (runSelfHealSweep) {
                        for (const auto& ev : events) {
                            if (ev.regionId <= 0) continue;
                            if (g_proxyEnqueuedRegions.count(ev.regionId) > 0) continue;
                            g_proxyEnqueuedRegions.insert(ev.regionId);
                            maybeEnqueueRegionProxy(ev.regionId, ev.trackId);
                        }
                    }

                    // ── Whole-source preview-proxy self-heal ──────────────────
                    // The primary LIVE preview optimization: build ONE small
                    // all-intra proxy of each active source's ENTIRE timeline so
                    // live preview decodes the cheap intra proxy instead of the 4K
                    // original. `events` includes fullscreen-layer events, so
                    // backdrops are covered too. Idempotent / one-attempt-per-session.
                    //
                    // SKIPPED while poster mode is active. In poster mode the static
                    // poster is authoritative (see FrameCollector precedence), so a
                    // live proxy is neither used nor wanted — building one would make
                    // poster mode do background live-decode prep work AND contend for
                    // the single one-at-a-time generation mutex (g_genMutex) that the
                    // poster prepass needs, slowing warm-up. When the user toggles
                    // poster OFF, this resumes and builds proxies on demand.
                    if (!g_previewPosterMode && runSelfHealSweep) {
                        for (const auto& ev : events) {
                            maybeEnqueueSourcePreviewProxy(ev.sourceId);
                        }
                    }

                    // ── Model lock released ───────────────────────────────────
                    // Everything from here to the end of the tick works on
                    // things this thread owns: `requests` (self-contained — an
                    // interned path, a COPY of the effect chain, plain values),
                    // the by-value `layout`, the event snapshot, and compositor
                    // state under g_previewCompositorMutex. Nothing below may
                    // touch g_timeline or SyncManager.
                    //
                    // A snapshot transition is the exception: it collects from
                    // the timeline twice more, interleaved with its own decodes
                    // and composites, so for those frames the lock stays held
                    // to the end of the tick as it always was.
                    if (!previewTransition.active)
                        eLock.unlock();

                    // [PreviewTickTiming] stage 2 (deduplicate + resolveFrames / cache resolve)
                    const auto tResolveStart = TickClock::now();
                    s_selfHealTimer.record(
                        tickUsBetween(tSelfHealStart, tResolveStart),
                        g_previewDiag.lastSelfHealUs, g_previewDiag.avgSelfHealUs,
                        g_previewDiag.maxSelfHealUs);
                    auto deduplicated = FrameCollector::deduplicateRequests(requests);

                    // Size the decoder's open-context budget from this frame's
                    // DISTINCT source paths — not deduplicated.size() (that counts
                    // (path,frame) keys) and not requests.size() (that counts
                    // cells). deduplicated is unordered, so distinct ids are
                    // counted via a set rather than assuming adjacent equal
                    // keys. This is the "live request set" the proxy ladder
                    // inflates past raw source count (Issue 3,
                    // VIDEO_PREVIEW_AUDIT.txt): a cache hit still represents a
                    // source the grid is actively showing, so it counts too.
                    {
                        std::unordered_set<uint32_t> distinctPathIds;
                        for (const auto& [key, reqs] : deduplicated) {
                            distinctPathIds.insert(key.sourcePath.id());
                        }
                        g_previewRenderDecoder->setActiveContextBudget(
                            static_cast<int>(distinctPathIds.size()));
                    }

                    auto misses = FrameCollector::resolveFrames(
                        deduplicated, *g_previewRenderCache);
                    s_resolveTimer.record(
                        tickUsBetween(tResolveStart, TickClock::now()),
                        g_previewDiag.lastResolveUs, g_previewDiag.avgResolveUs,
                        g_previewDiag.maxResolveUs);
                    g_previewDiag.lastDecodeMissCount.store(static_cast<int>(misses.size()),
                                                            std::memory_order_relaxed);
                    g_previewDiag.lastDedupKeyCount.store(static_cast<int>(deduplicated.size()),
                                                          std::memory_order_relaxed);
                    perf.cacheKeys.add(static_cast<int64_t>(deduplicated.size()));
                    perf.cacheMisses.add(static_cast<int64_t>(misses.size()));
                    // Keys already resolved from the render cache this tick.
                    g_previewDiag.lastCacheHitCount.store(
                        static_cast<int>(deduplicated.size()) - static_cast<int>(misses.size()),
                        std::memory_order_relaxed);

                    // [PreviewTickTiming] stage 3 (decode-miss loop — decode of cache misses)
                    const auto tDecodeStart = TickClock::now();
                    auto* device = g_gpuDevice->getDevice();
                    auto* devCtx = g_gpuDevice->getContext();
                    int decodeSucc = 0, decodeFail = 0;
                    // Identity of a placement for the hold-last-drawn-frame
                    // bookkeeping: (track, layer kind). Every cell a track
                    // occupies shows the same event, so one entry per track and
                    // kind is exact — see FrameCollector's HoldState.
                    const auto cellIdOf = [](const CellFrameRequest& req) {
                        return (static_cast<uint64_t>(static_cast<uint32_t>(req.trackId)) << 8)
                             | static_cast<uint64_t>(req.layerKind);
                    };
                    // Decode no larger than the surface we composite into (this
                    // also covers the snapshot-transition decodes below, which
                    // use the same decoder). Follows previewResolutionScale.
                    if (g_previewCompositor->isInitialized())
                        g_previewRenderDecoder->setMaxOutputSize(
                            g_previewCompositor->getWidth(), g_previewCompositor->getHeight());
                    if (device && devCtx) {
                        // Sort misses by (sourcePath, frameIndex) ascending so a
                        // source with several outstanding misses decodes forward
                        // through them, letting the sequential fast path
                        // (frameIndex == lastDecodedFrame + 1) engage instead of
                        // ping-ponging between cells reading the same file at
                        // different offsets. Reorders decode order only — output
                        // pixels are unchanged.
                        std::sort(misses.begin(), misses.end());
                        // Under the budget below, order decides which cells get
                        // their frame this tick and which hold. A cell that has
                        // a held frame in the cache loses nothing visible by
                        // waiting; a cell with none (its first frame — a note
                        // that just started) shows NOTHING until its decode
                        // lands. So misses nobody can hold through go first,
                        // each group still in (path, frame) order so the
                        // forward-decode fast path keeps engaging within it.
                        // Ping-pong secondary frames have no cells of their own
                        // and sort with the holdable group.
                        if (pacedPlayback && misses.size() > 1) {
                            const auto cannotHold = [&](const FrameCacheKey& key) {
                                auto dit = deduplicated.find(key);
                                if (dit == deduplicated.end()) return false;
                                for (const CellFrameRequest* r : dit->second) {
                                    auto held = lastDrawnFrame.find(cellIdOf(*r));
                                    if (held == lastDrawnFrame.end()
                                        || !g_previewRenderCache->contains(held->second))
                                        return true;
                                }
                                return false;
                            };
                            std::stable_partition(misses.begin(), misses.end(), cannotHold);
                        }
                        // Decode budget (playback only). Several cells starting
                        // notes on the same beat each need a cold seek into a
                        // long-GOP proxy — measured 8 in one tick at ~30 ms each
                        // on BFDIA 9 — and decoding them all before compositing
                        // froze EVERY cell for a quarter second. Past the budget,
                        // the rest wait: their cells hold the last frame they drew
                        // (below) and the backlog drains in this tick's idle time
                        // (bottom of the loop) or the next tick. At least one miss
                        // always decodes, so a slow machine still makes progress.
                        // Stopped-preview renders decode everything: nothing
                        // would come back to finish them.
                        const auto decodeBudget = std::chrono::microseconds(
                            std::max(4000, 500000 / previewFps));
                        deferredMisses.clear();
                        for (size_t i = 0; i < misses.size(); ++i) {
                            const auto& key = misses[i];
                            if (pacedPlayback && i > 0
                                && TickClock::now() - tDecodeStart > decodeBudget) {
                                deferredMisses.assign(misses.begin() + i, misses.end());
                                break;
                            }
                            const auto tMiss = TickClock::now();
                            auto entry = g_previewRenderDecoder->decode(
                                key.sourcePath.str(), key.frameIndex, device, devCtx);
                            missCostEmaUs = (missCostEmaUs * 7
                                + tickUsBetween(tMiss, TickClock::now())) / 8;
                            if (entry.texture) {
                                g_previewRenderCache->put(key, std::move(entry));
                                ++decodeSucc;
                            } else {
                                ++decodeFail;
                                // A file that would not OPEN (as opposed to a
                                // frame that would not decode) is reported so
                                // a proxy at that path stops being picked —
                                // see demoteUnopenableProxies.
                                const std::string& failedPath = key.sourcePath.str();
                                if (g_previewRenderDecoder->openFailedRecently(failedPath)
                                    && std::find(unopenablePaths.begin(), unopenablePaths.end(),
                                                 failedPath) == unopenablePaths.end())
                                    unopenablePaths.push_back(failedPath);
                            }
                        }
                        g_previewDiag.deferredDecodes.fetch_add(
                            static_cast<int64_t>(deferredMisses.size()),
                            std::memory_order_relaxed);
                    }
                    // A cell whose frame is not decoded yet (deferred above, or
                    // failed) shows the last frame it drew instead of vanishing
                    // for the tick. The collector rebuilds `requests` every tick,
                    // so the substitution only ever affects this composite.
                    if (pacedPlayback) {
                        int held = 0;
                        for (auto& req : requests) {
                            const uint64_t cellId = cellIdOf(req);
                            const FrameCacheKey want{ req.sourcePath, req.sourceFrameIndex };
                            if (g_previewRenderCache->contains(want)) {
                                lastDrawnFrame[cellId] = want;
                                continue;
                            }
                            auto it = lastDrawnFrame.find(cellId);
                            if (it != lastDrawnFrame.end()
                                && g_previewRenderCache->contains(it->second)) {
                                req.sourcePath       = it->second.sourcePath;
                                req.sourceFrameIndex = it->second.frameIndex;
                                ++held;
                            }
                        }
                        g_previewDiag.heldCellFrames.fetch_add(held, std::memory_order_relaxed);
                    } else {
                        lastDrawnFrame.clear();
                    }
                    // Long-running preview sessions shouldn't hold decoder
                    // contexts (file handles) forever once a source scrolls out
                    // of the live request set. Cheap: at most kMaxOpenContextsCap
                    // map entries, no I/O unless something is actually closed.
                    g_previewRenderDecoder->pruneIdleContexts();
                    s_decodeTimer.record(
                        tickUsBetween(tDecodeStart, TickClock::now()),
                        g_previewDiag.lastDecodeUs, g_previewDiag.avgDecodeUs,
                        g_previewDiag.maxDecodeUs);
                    g_previewDiag.lastDecodeSuccessCount.store(decodeSucc, std::memory_order_relaxed);
                    g_previewDiag.lastDecodeFailCount.store(decodeFail, std::memory_order_relaxed);

                    if (g_previewCompositor->isInitialized()) {
                        // [PreviewTickTiming] set true once a frame reaches the shm
                        // back buffer this tick; drives the delivered-FPS counter below.
                        bool deliveredThisTick = false;
                        float currentTime = hasStoppedPreviewRequest
                            ? static_cast<float>(RenderClock::sampleToSeconds(samplePos, sampleRate))
                            : static_cast<float>(outputFrame)
                                * static_cast<float>(fpsRat.den)
                                / static_cast<float>(fpsRat.num);

                        // Reflect the project canvas aspect in the live preview:
                        // letterbox/pillarbox the canvas into the fixed preview
                        // surface so a non-16:9 project shows at correct
                        // proportions. A 16:9 project resolves to identity, so the
                        // common case is unchanged.
                        {
                            const xleth::CanvasFitViewport vp = xleth::computeCanvasFitViewport(
                                layout.canvasWidth, layout.canvasHeight,
                                g_previewCompositor->getWidth(), g_previewCompositor->getHeight(),
                                xleth::CanvasFitMode::Bars);
                            g_previewCompositor->setCanvasFit(vp.x, vp.y, vp.w, vp.h);
                        }

                        g_previewDiag.lastPreviewTimeMs.store(
                            static_cast<int>(currentTime * 1000.0f), std::memory_order_relaxed);
                        // [PreviewTickTiming] stage 4 (compositeFrame — GPU submit)
                        const auto tCompositeStart = TickClock::now();
                        // ── Snapshot transition (Slice 3b) ────────────────────
                        // Inside an enabled cue window, blend outgoing (layoutA) and
                        // incoming (layoutB) snapshots through the ONE shared path
                        // used by export, so preview==export frame for frame. Outside
                        // a window renderSnapshotTransition returns false and we keep
                        // today's single-composite path (byte-identical, zero cost).
                        bool didTransition = false;
                        if (previewTransition.active && g_timeline) {
                            xleth::SnapshotTransitionFrameCtx txCtx;
                            txCtx.sampleRate         = sampleRate;
                            txCtx.bpm                = previewBpm;
                            txCtx.fps                = fpsRat;
                            txCtx.outputFrameIndex   = collectorOutputFrame;
                            txCtx.projectStartSample = collectorProjectStartSample;
                            txCtx.allowProxy         = true;
                            txCtx.posterMode         = g_previewPosterMode;
                            txCtx.renderProxyBySource = nullptr;

                            // Reuse the same device/context the decode-miss loop
                            // above uses (both in scope here); mirrors that loop's
                            // decode→put so transition frames decode identically.
                            auto decodeMisses = [&](const std::vector<FrameCacheKey>& misses) {
                                if (!device || !devCtx) return;
                                for (const auto& key : misses) {
                                    auto entry = g_previewRenderDecoder->decode(
                                        key.sourcePath.str(), key.frameIndex, device, devCtx);
                                    if (entry.texture)
                                        g_previewRenderCache->put(key, std::move(entry));
                                }
                            };

                            // Landings: a carried track is taken out of BOTH
                            // snapshots before they are composited, then drawn
                            // once over the blend. Otherwise a Push would split
                            // it between A and B and a crossfade would dim it.
                            if (carryLandings) {
                                xleth::LandingRenderer::stripLandingTracks(
                                    previewLandings, previewTransition.layoutA);
                                xleth::LandingRenderer::stripLandingTracks(
                                    previewLandings, previewTransition.layoutB);
                            }

                            didTransition = xleth::renderSnapshotTransition(
                                previewTransition, *g_timeline,
                                events,
                                *g_previewCompositor, *g_previewCollector,
                                *g_previewRenderCache, txCtx, decodeMisses);

                            if (didTransition && carryLandings) {
                                g_previewLanding->renderCarryOverlay(
                                    previewLandings, *g_timeline, events,
                                    *g_previewCompositor, *g_previewCollector,
                                    *g_previewRenderCache, txCtx, decodeMisses);
                            }
                        }
                        // Visual Echo seek flush. Done here, on the video thread and
                        // immediately before the composite, because flushEchoRings
                        // touches compositor state no other thread may touch. The
                        // epoch is read-and-latch so a seek that lands between two
                        // ticks is never dropped.
                        {
                            static uint64_t s_lastEchoEpoch = 0;
                            const uint64_t epoch = g_echoSeekEpoch.load(std::memory_order_acquire);
                            if (epoch != s_lastEchoEpoch) {
                                s_lastEchoEpoch = epoch;
                                g_previewCompositor->flushEchoRings();
                            }
                        }
                        if (!didTransition) {
                            g_previewCompositor->compositeFrame(
                                requests, *g_previewRenderCache,
                                layout.columns, layout.rows,
                                currentTime, layout.gapScale);
                        }
                        // Master video channel: over the finished picture.
                        xleth::renderMasterFx(previewMasterFx, *g_previewCompositor);
                        s_compositeTimer.record(
                            tickUsBetween(tCompositeStart, TickClock::now()),
                            g_previewDiag.lastCompositeUs, g_previewDiag.avgCompositeUs,
                            g_previewDiag.maxCompositeUs);
                        g_previewDiag.compositeFrameCount.fetch_add(1, std::memory_order_relaxed);

                        // ── Direct readback into the shm back buffer ──────────
                        // The readback used to land in the compositor's owning
                        // vector and then be copied again into shared memory.
                        // The vector exists for the EXPORT path, which wants an
                        // owning buffer; the preview's destination is the shm
                        // back half, so name it and skip the intermediate copy.
                        //
                        // Only taken when the compositor's output and the shm
                        // surface agree on size — during the two sequential RPCs
                        // of a previewResolutionScale change they briefly do not,
                        // and the copy below is skipped for that frame exactly as
                        // it was before.
                        //
                        // Pixel diagnostics keep the old two-buffer route: with
                        // one destination, pre-frameoutput-write and
                        // post-frameoutput-write would read the same bytes and
                        // stop being able to tell a bad shm write from a good one.
                        const bool diagPixels = xleth::visualdiag::pixelsEnabled();
                        uint8_t* const shmBack = frameOutput.getBackBuffer();
                        const size_t shmBackBytes =
                            static_cast<size_t>(frameOutput.getBufferSize());
                        const bool shmMatchesCompositor =
                            shmBack != nullptr &&
                            frameOutput.getWidth()  == g_previewCompositor->getWidth() &&
                            frameOutput.getHeight() == g_previewCompositor->getHeight();
                        uint8_t* const rbDest =
                            (!diagPixels && shmMatchesCompositor) ? shmBack : nullptr;

                        auto rbStart = std::chrono::high_resolution_clock::now();
                        const auto& rb = g_previewCompositor->readback(
                            ReadbackMode::PreviewRing, rbDest,
                            rbDest ? shmBackBytes : 0);
                        auto rbEnd   = std::chrono::high_resolution_clock::now();
                        const int32_t rbUs = static_cast<int32_t>(
                            std::chrono::duration<float, std::micro>(rbEnd - rbStart).count());
                        g_previewDiag.lastReadbackUs.store(rbUs, std::memory_order_relaxed);
                        perf.readback.add(rbUs);
                        {
                            int32_t prevMax = g_previewDiag.maxReadbackUs.load(std::memory_order_relaxed);
                            if (rbUs > prevMax)
                                g_previewDiag.maxReadbackUs.store(rbUs, std::memory_order_relaxed);
                        }
                        const auto& rbDiag = g_previewCompositor->getLastReadbackDiagnostics();
                        g_previewDiag.lastReadbackWidth.store(rb.width, std::memory_order_relaxed);
                        g_previewDiag.lastReadbackHeight.store(rb.height, std::memory_order_relaxed);
                        g_previewDiag.lastReadbackHRESULT.store(
                            static_cast<int32_t>(rbDiag.hresult),
                            std::memory_order_relaxed);
                        g_previewDiag.lastDeviceRemovedReason.store(
                            static_cast<int32_t>(rbDiag.deviceRemovedReason),
                            std::memory_order_relaxed);
                        g_previewDiag.lastReadbackFailureStage.store(
                            static_cast<int>(rbDiag.failureStage),
                            std::memory_order_relaxed);
                        g_previewDiag.lastReadbackMapType.store(
                            static_cast<int>(rbDiag.mapType), std::memory_order_relaxed);
                        g_previewDiag.lastReadbackMapFlags.store(
                            static_cast<int>(rbDiag.mapFlags), std::memory_order_relaxed);
                        g_previewDiag.lastReadbackRowPitch.store(
                            static_cast<int>(rbDiag.mappedRowPitch), std::memory_order_relaxed);
                        g_previewDiag.lastReadbackExpectedBytes.store(
                            rbDiag.expectedBytes, std::memory_order_relaxed);
                        g_previewDiag.lastReadbackActualCopyBytes.store(
                            rbDiag.actualCopyBytes, std::memory_order_relaxed);
                        g_previewDiag.lastReadbackDimensionsMatch.store(
                            rbDiag.dimensionsMatch, std::memory_order_relaxed);
                        g_previewDiag.lastReadbackSourceWidth.store(
                            static_cast<int>(rbDiag.sourceTexture.width), std::memory_order_relaxed);
                        g_previewDiag.lastReadbackSourceHeight.store(
                            static_cast<int>(rbDiag.sourceTexture.height), std::memory_order_relaxed);
                        g_previewDiag.lastReadbackSourceFormat.store(
                            static_cast<int>(rbDiag.sourceTexture.format), std::memory_order_relaxed);
                        g_previewDiag.lastReadbackSourceSampleCount.store(
                            static_cast<int>(rbDiag.sourceTexture.sampleCount), std::memory_order_relaxed);
                        g_previewDiag.lastReadbackStagingWidth.store(
                            static_cast<int>(rbDiag.stagingTexture.width), std::memory_order_relaxed);
                        g_previewDiag.lastReadbackStagingHeight.store(
                            static_cast<int>(rbDiag.stagingTexture.height), std::memory_order_relaxed);
                        g_previewDiag.lastReadbackStagingFormat.store(
                            static_cast<int>(rbDiag.stagingTexture.format), std::memory_order_relaxed);
                        g_previewDiag.lastReadbackStagingUsage.store(
                            static_cast<int>(rbDiag.stagingTexture.usage), std::memory_order_relaxed);
                        g_previewDiag.lastReadbackStagingCPUAccessFlags.store(
                            static_cast<int>(rbDiag.stagingTexture.cpuAccessFlags), std::memory_order_relaxed);
                        g_previewDiag.lastReadbackStagingBindFlags.store(
                            static_cast<int>(rbDiag.stagingTexture.bindFlags), std::memory_order_relaxed);
                        g_previewDiag.lastReadbackStagingMiscFlags.store(
                            static_cast<int>(rbDiag.stagingTexture.miscFlags), std::memory_order_relaxed);
                        g_previewDiag.lastReadbackStagingSampleCount.store(
                            static_cast<int>(rbDiag.stagingTexture.sampleCount), std::memory_order_relaxed);
                        g_previewDiag.readbackPolicyActive.store(
                            g_previewCompositor->getActiveReadbackPolicy() ==
                                ReadbackPolicy::AsyncQueued ? 1 : 0, std::memory_order_relaxed);
                        g_previewDiag.droppedPendingFrames.store(
                            g_previewCompositor->getDroppedPendingFrames(), std::memory_order_relaxed);
                        g_previewDiag.pendingSlotsCount.store(
                            g_previewCompositor->getPendingSlotsCount(), std::memory_order_relaxed);
                        if (rb.result == ReadbackResult::Valid) {
                            g_previewDiag.readbackValidCount.fetch_add(1, std::memory_order_relaxed);
                            bool canPublish = true;
                            if (hasStoppedPreviewRequest) {
                                const uint64_t latestSeq =
                                    g_latestStoppedPreviewSeq.load(std::memory_order_acquire);
                                if (stoppedPreviewSeq != latestSeq || t.isPlaying()) {
                                    canPublish = false;
                                    g_discardedStoppedPreviewSeq.fetch_add(1, std::memory_order_relaxed);
                                }
                            }
                            // shmBack, not a fresh getBackBuffer() — the same half
                            // readback() may have just written into. Nothing on
                            // this thread swaps between the two points.
                            uint8_t* canvas = canPublish ? shmBack : nullptr;
                            if (canvas) {
                                g_previewDiag.canvasCopyCount.fetch_add(1, std::memory_order_relaxed);
                                const uint8_t* src =
                                    rb.intoDestination ? canvas : rb.pixels.data();

                                // ── Diag: pre-frameoutput-write ───────────────
                                // Stats on the BGRA source pixels we are about to
                                // copy/convert into the shared-memory back buffer.
                                // (XLETH_VISUAL_DIAG_PIXELS=1 only — zero cost off,
                                // and it forces rbDest to null above, so `src` here
                                // is always the compositor's own buffer.)
                                if (xleth::visualdiag::pixelsEnabled()) {
                                    static std::atomic<int64_t> s_preIdx{0};
                                    const int64_t fi =
                                        s_preIdx.fetch_add(1, std::memory_order_relaxed);
                                    auto ps = xleth::visualdiag::computeFrameStats(
                                        src, rb.width, rb.height, rb.stride,
                                        xleth::visualdiag::PixelFormat::BGRA, fi);
                                    xleth::visualdiag::record("pre-frameoutput-write", ps);
                                    xleth::visualdiag::maybeDumpFrame(
                                        "pre-frameoutput-write", src, rb.width,
                                        rb.height, rb.stride,
                                        xleth::visualdiag::PixelFormat::BGRA, ps);
                                }

                                // [PreviewTickTiming] stage 6 start: shared-memory copy.
                                // BGRA bytes go into shm UNCHANGED — no CPU-side channel
                                // swap. The WebGL fragment shader in VideoPreview.jsx
                                // samples .bgra on the GPU instead (see FRAG_SRC there).
                                // The Canvas2D fallback path (no WebGL) and the eyedropper
                                // pixel-read both correct for BGRA on the JS side, since
                                // ImageData has no channel-swizzle option.
                                //
                                // On the normal path this stage is now empty — readback()
                                // wrote the rows into `canvas` itself — so avgSwizzleUs
                                // collapses toward zero and its cost shows up inside
                                // avgReadbackUs instead. That is the move, not a
                                // measurement fault.
                                const auto tSwizzleStart = TickClock::now();
                                // The shm surface tracks the compositor's actual output
                                // size (see Timeline_SetPreviewResolutionScale / the JS
                                // getFrameShm call that follows a scale change), so the
                                // readback and frameOutput dimensions are equal by
                                // construction. Only the straight copy path is needed;
                                // a mismatch here means the two resizes are mid-flight
                                // (JS issues them as two sequential RPCs) — skip this
                                // frame's write rather than walk past either mapping.
                                const int fw = frameOutput.getWidth();
                                const int fh = frameOutput.getHeight();
                                if (!rb.intoDestination &&
                                    rb.width == fw && rb.height == fh) {
                                    const size_t byteCount =
                                        static_cast<size_t>(fw) * fh * 4;
                                    std::memcpy(canvas, src, byteCount);
                                }
                                // ── Diag: post-frameoutput-write ──────────────
                                // Stats on the BGRA bytes that now sit in the
                                // shared-memory back buffer (unchanged from the BGRA
                                // readback source — the swizzle happens on the GPU in
                                // the WebGL shader now, not here). Records the written
                                // buffer index so a transport/index-swap mismatch is
                                // visible against the renderer side.
                                if (xleth::visualdiag::pixelsEnabled()) {
                                    static std::atomic<int64_t> s_postIdx{0};
                                    const int64_t fi =
                                        s_postIdx.fetch_add(1, std::memory_order_relaxed);
                                    // Back buffer = the half NOT currently fronted.
                                    const int64_t writtenIdx =
                                        frameOutput.getCurrentBufferIndex() ^ 1;
                                    auto ps = xleth::visualdiag::computeFrameStats(
                                        canvas, fw, fh, fw * 4,
                                        xleth::visualdiag::PixelFormat::BGRA,
                                        fi, writtenIdx);
                                    xleth::visualdiag::record("post-frameoutput-write", ps);
                                    xleth::visualdiag::maybeDumpFrame(
                                        "post-frameoutput-write", canvas, fw,
                                        fh, fw * 4,
                                        xleth::visualdiag::PixelFormat::BGRA, ps);
                                }

                                frameOutput.swapBuffers();
                                // [PreviewTickTiming] stage 6 end: frame is now in the
                                // shm back buffer → count it toward delivered FPS.
                                s_swizzleTimer.record(
                                    tickUsBetween(tSwizzleStart, TickClock::now()),
                                    g_previewDiag.lastSwizzleUs, g_previewDiag.avgSwizzleUs,
                                    g_previewDiag.maxSwizzleUs);
                                deliveredThisTick = true;
                                if (hasStoppedPreviewRequest) {
                                    g_publishedStoppedPreviewSeq.store(
                                        stoppedPreviewSeq, std::memory_order_release);
                                }
                                // Playback cadence + frame age (instrumentation).
                                if (isPlaying && !hasStoppedPreviewRequest) {
                                    constexpr int64_t kCadenceSeekGap = 8;
                                    g_previewDiag.cadencePublished.fetch_add(
                                        1, std::memory_order_relaxed);
                                    if (lastPublishedPlaybackFrame >= 0) {
                                        const int64_t gap =
                                            outputFrame - lastPublishedPlaybackFrame;
                                        if (gap == 0)
                                            g_previewDiag.cadenceRepeated.fetch_add(
                                                1, std::memory_order_relaxed);
                                        else if (gap > 1 && gap <= kCadenceSeekGap)
                                            g_previewDiag.cadenceSkipped.fetch_add(
                                                gap - 1, std::memory_order_relaxed);
                                    }
                                    if (xleth::perf::kEnabled) {
                                        const auto published = TickClock::now();
                                        if (lastPublishedPlaybackFrame >= 0)
                                            perf.frameInterval.addSpan(perfLastPublish, published);
                                        perfLastPublish = published;
                                    }
                                    lastPublishedPlaybackFrame = outputFrame;
                                    if (sampleRate > 0) {
                                        const int64_t ageSamples =
                                            audioEngine->getLivePresentationPositionSamples()
                                            - frameProjectSample;
                                        s_frameAgeTimer.record(
                                            static_cast<int32_t>(ageSamples * 1000000
                                                                 / sampleRate),
                                            g_previewDiag.lastFrameAgeUs,
                                            g_previewDiag.avgFrameAgeUs,
                                            g_previewDiag.maxFrameAgeUs);
                                    }
                                } else {
                                    lastPublishedPlaybackFrame = -1;
                                }
                                blackWritten = isPlaying ? false : true;
                            }
                        } else if (rb.result == ReadbackResult::NotReady) {
                            g_previewDiag.readbackNotReadyCount.fetch_add(1, std::memory_order_relaxed);
                        } else {
                            g_previewDiag.readbackInvalidCount.fetch_add(1, std::memory_order_relaxed);
                            if (hasStoppedPreviewRequest) {
                                const uint64_t latestSeq =
                                    g_latestStoppedPreviewSeq.load(std::memory_order_acquire);
                                if (stoppedPreviewSeq == latestSeq && !t.isPlaying()) {
                                    frameOutput.writeBlackFrame();
                                    g_previewDiag.blackFrameCount.fetch_add(1, std::memory_order_relaxed);
                                    g_publishedStoppedPreviewSeq.store(
                                        stoppedPreviewSeq, std::memory_order_release);
                                    blackWritten = true;
                                } else {
                                    g_discardedStoppedPreviewSeq.fetch_add(1, std::memory_order_relaxed);
                                }
                            }
                        }

                        // [PreviewTickTiming] stage 7: whole-tick total
                        // (collect → end of shm copy). Recorded for every composited
                        // tick, including not-ready/invalid readbacks (no shm copy).
                        const int32_t wholeTickUs = tickUsBetween(tTickStart, TickClock::now());
                        s_tickTimer.record(
                            wholeTickUs,
                            g_previewDiag.lastTickUs, g_previewDiag.avgTickUs,
                            g_previewDiag.maxTickUs);

                        // [PreviewResGovernor] RENDER_PERF_AUDIT.txt Finding 8: step
                        // g_previewResolutionScale down when the composited tick is
                        // consistently over the frame budget, and back up when it is
                        // comfortably under it. Only the DECISION happens here; the
                        // actual re-init runs at the top of the next tick (see
                        // g_previewGovernorPendingLevel), since g_previewCompositorMutex
                        // (compLock) is already held in this scope.
                        //
                        // A window closes after 60 ticks OR one second, whichever comes
                        // first. It used to be 60 ticks only, with three over-budget
                        // windows needed per step — on exactly the machine that needs
                        // it (measured: ~10 ticks/s with the whole app on two CPUs)
                        // that was ~18 s per step and ~54 s to reach 25%, so the
                        // preview crawled at full resolution for the whole of a typical
                        // playback. Now: two over-budget windows step down, and a
                        // window whose MEDIAN tick is over budget steps down at once —
                        // the median, so a few decode spikes as playback starts on a
                        // capable machine can never trigger it. Stepping up stays slow
                        // on purpose (10 comfortable windows): each step re-inits the
                        // compositor, and oscillating is worse than sitting one notch low.
                        {
                            constexpr int   kWindowSize                  = 60;
                            constexpr auto  kWindowMaxDuration           = std::chrono::seconds(1);
                            constexpr int   kMinWindowSamples            = 5;
                            constexpr int   kOverBudgetWindowsToStepDown = 2;
                            constexpr int   kUnderBudgetWindowsToStepUp  = 10; // "a longer window"
                            constexpr float kUnderBudgetRatio            = 0.60f;

                            static int32_t s_tickWindow[kWindowSize];
                            static int     s_tickWindowCount = 0;
                            static int     s_overBudgetWindows = 0;
                            static int     s_underBudgetWindows = 0;
                            static TickClock::time_point s_windowStart = TickClock::now();

                            s_tickWindow[s_tickWindowCount++] = wholeTickUs;
                            const auto windowNow = TickClock::now();
                            if (s_tickWindowCount >= kWindowSize
                                || (s_tickWindowCount >= kMinWindowSamples
                                    && windowNow - s_windowStart >= kWindowMaxDuration)) {
                                const int n = s_tickWindowCount;
                                int32_t sorted[kWindowSize];
                                std::copy(s_tickWindow, s_tickWindow + n, sorted);
                                std::sort(sorted, sorted + n);
                                const int32_t p95Us = sorted[std::max(0, (n * 95) / 100 - 1)];
                                const int32_t p50Us = sorted[n / 2];
                                s_tickWindowCount = 0;
                                s_windowStart = windowNow;

                                if (g_previewResolutionAutoMode.load(std::memory_order_relaxed)) {
                                    // The tick's own (already validated) rate.
                                    // Read while the model lock was held; the
                                    // timeline is off limits down here.
                                    const int previewFpsNow = previewFps;
                                    const int32_t framePeriodUs = 1000000 / previewFpsNow;

                                    const bool severe = p50Us > framePeriodUs;
                                    if (p95Us > framePeriodUs) {
                                        ++s_overBudgetWindows;
                                        s_underBudgetWindows = 0;
                                    } else if (p95Us < static_cast<int32_t>(framePeriodUs * kUnderBudgetRatio)) {
                                        ++s_underBudgetWindows;
                                        s_overBudgetWindows = 0;
                                    } else {
                                        // Hysteresis band: neither clearly over nor
                                        // comfortably under budget — don't count it
                                        // either way.
                                        s_overBudgetWindows = 0;
                                        s_underBudgetWindows = 0;
                                    }

                                    const int curIdx = previewScaleLevelIndex(g_previewResolutionScale);
                                    if ((severe || s_overBudgetWindows >= kOverBudgetWindowsToStepDown)
                                        && curIdx > 0) {
                                        g_previewGovernorPendingLevel.store(
                                            curIdx - 1, std::memory_order_release);
                                        s_overBudgetWindows = 0;
                                        s_underBudgetWindows = 0;
                                    } else if (s_underBudgetWindows >= kUnderBudgetWindowsToStepUp && curIdx < 3) {
                                        g_previewGovernorPendingLevel.store(
                                            curIdx + 1, std::memory_order_release);
                                        s_overBudgetWindows = 0;
                                        s_underBudgetWindows = 0;
                                    }
                                } else {
                                    // Manual scale pinned — don't let a stale streak
                                    // fire the moment auto mode is re-enabled.
                                    s_overBudgetWindows = 0;
                                    s_underBudgetWindows = 0;
                                }
                            }
                        }

                        // [PreviewTickTiming] Delivered-FPS: frames actually written to
                        // the shm back buffer per real wall-clock second, so throughput
                        // is measured independently of playhead time. Evaluated every
                        // composited tick on the video thread (function-local statics).
                        {
                            using FpsClock = std::chrono::steady_clock;
                            static bool                  s_fpsInited = false;
                            static FpsClock::time_point  s_fpsWindowStart;
                            static int32_t               s_deliveredInWindow = 0;
                            const auto fnow = FpsClock::now();
                            if (!s_fpsInited) { s_fpsWindowStart = fnow; s_fpsInited = true; }
                            if (deliveredThisTick) ++s_deliveredInWindow;
                            if (fnow - s_fpsWindowStart >= std::chrono::seconds(1)) {
                                g_previewDiag.deliveredFps.store(
                                    s_deliveredInWindow, std::memory_order_relaxed);
                                s_deliveredInWindow = 0;
                                s_fpsWindowStart    = fnow;
                            }
                        }

                        // ── Readback timing window (diagnostics only) ──────────────────────
                        // Publishes avgReadbackUs over ~1 s of real time (and once after
                        // the first 3 readbacks, so a slow machine shows a number before
                        // the first window closes). Wall-clock, not a frame count, so the
                        // window still closes when very few frames composite.
                        //
                        // This used to also be a one-way "health switch" to
                        // ReadbackPolicy::AsyncQueued when the first 3 Maps averaged over
                        // 8 ms. That switch is gone: it was the thing killing the preview
                        // on exactly the machines it was meant to rescue. Measured
                        // 2026-09-23, BFDIA 9, 1 physical core + WARP: the first three
                        // readbacks are warm-up (10-21 ms even where steady state is
                        // 0.4 ms), so it tripped on every slow start, and the AsyncQueued
                        // ring then delivered 0-7 fps for the rest of the session (also
                        // with an explicit Flush after each CopyResource) against 41-47
                        // fps on FastImmediate. It had already been measured at 1/3
                        // throughput on a discrete GPU (VIDEO_PREVIEW_AUDIT Issue 7b).
                        // And a ring delivers frames ticks late, which is A/V offset.
                        // A slow GPU is the resolution governor's job — fewer pixels —
                        // not a deeper queue.
                        {
                            using HealthClock = std::chrono::steady_clock;

                            static bool                    s_inited        = false;
                            static HealthClock::time_point s_windowStart;
                            static float                   s_sumReadbackMs = 0.0f;
                            static int                     s_sumCount      = 0;
                            static int                     s_earlyCount    = 0;

                            constexpr int  kEarlySamples   = 3;
                            constexpr auto kWindowDuration = std::chrono::milliseconds(1000);

                            const auto now = HealthClock::now();
                            if (!s_inited) { s_windowStart = now; s_inited = true; }

                            s_sumReadbackMs += rbUs * 0.001f;   // µs → ms
                            ++s_sumCount;

                            const bool earlyPublish = s_earlyCount < kEarlySamples
                                && ++s_earlyCount == kEarlySamples;
                            const bool windowClosed = now - s_windowStart >= kWindowDuration;
                            if (earlyPublish || windowClosed) {
                                g_previewDiag.avgReadbackUs.store(
                                    static_cast<int32_t>(s_sumReadbackMs * 1000.0f
                                                         / static_cast<float>(s_sumCount)),
                                    std::memory_order_relaxed);
                            }
                            if (windowClosed) {
                                s_sumReadbackMs = 0.0f;
                                s_sumCount      = 0;
                                s_windowStart   = now;
                            }
                        }
                    } else if (hasStoppedPreviewRequest) {
                        const uint64_t latestSeq =
                            g_latestStoppedPreviewSeq.load(std::memory_order_acquire);
                        if (stoppedPreviewSeq == latestSeq && !t.isPlaying()) {
                            frameOutput.writeBlackFrame();
                            g_previewDiag.blackFrameCount.fetch_add(1, std::memory_order_relaxed);
                            g_publishedStoppedPreviewSeq.store(
                                stoppedPreviewSeq, std::memory_order_release);
                            blackWritten = true;
                        } else {
                            g_discardedStoppedPreviewSeq.fetch_add(1, std::memory_order_relaxed);
                        }
                    }
                }
                // Export OR visibility pause: write one black frame, then idle
                else if (previewPaused) {
                    bool canPublishBlack = true;
                    if (hasStoppedPreviewRequest) {
                        const uint64_t latestSeq =
                            g_latestStoppedPreviewSeq.load(std::memory_order_acquire);
                        if (stoppedPreviewSeq != latestSeq || t.isPlaying()) {
                            canPublishBlack = false;
                            g_discardedStoppedPreviewSeq.fetch_add(1, std::memory_order_relaxed);
                        }
                    }
                    if (!blackWritten && canPublishBlack) {
                        frameOutput.writeBlackFrame();
                        g_previewDiag.blackFrameCount.fetch_add(1, std::memory_order_relaxed);
                        if (hasStoppedPreviewRequest) {
                            g_publishedStoppedPreviewSeq.store(
                                stoppedPreviewSeq, std::memory_order_release);
                        }
                        blackWritten = true;
                    }
                }

            } else if (!isPlaying && forceRender) {
                // Something asked for a stopped render and we could not do it —
                // reaching here with forceRender set means `events` was empty.
                //
                // Self-heal: the event list is built from the clips on demand, and
                // before this it was only ever built by transport play(). A user
                // who assembles a project and tweaks an effect without pressing
                // play would otherwise get a permanently blank preview, with each
                // edit consuming the dirty flag and drawing nothing. Ask for a
                // rebuild and re-arm the flag so the next tick draws the frame
                // instead of losing it. Latched to a single attempt so a project
                // with no video clips at all does not rebuild every tick.
                if (!rebuildTriedForEmptyEvents) {
                    rebuildTriedForEmptyEvents = true;
                    g_videoEventsDirty.store(true, std::memory_order_release);
                    g_previewDirty.store(true, std::memory_order_release);
                }

                bool canPublishBlack = true;
                if (hasStoppedPreviewRequest) {
                    const uint64_t latestSeq =
                        g_latestStoppedPreviewSeq.load(std::memory_order_acquire);
                    if (stoppedPreviewSeq != latestSeq || t.isPlaying()) {
                        canPublishBlack = false;
                        g_discardedStoppedPreviewSeq.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                if (canPublishBlack) {
                    frameOutput.writeBlackFrame();
                    if (hasStoppedPreviewRequest) {
                        g_publishedStoppedPreviewSeq.store(
                            stoppedPreviewSeq, std::memory_order_release);
                    }
                    blackWritten = true;
                }
            }
        } else {
            g_previewDiag.gateBlockSkippedNoInit.fetch_add(1, std::memory_order_relaxed);
        }

        // Stats (unchanged)
        {
            std::lock_guard<std::mutex> lock(statsMutex);
            statsSnapshot.avgDriftMs  = syncManager->getAvgDriftMs();
            statsSnapshot.maxDriftMs  = syncManager->getMaxDriftMs();
            statsSnapshot.frameDrops  = syncManager->getFrameDropCount();
            statsSnapshot.cacheHitRate = frameCache->hitRate();
        }
        g_previewDiag.syncManagerDecodeCount.store(
            syncManager->getDecodeAttemptCount(), std::memory_order_relaxed);

        // Frame-pacing: sleep until the next frame deadline rather than
        // sleeping a full frame period after the tick work. This keeps the
        // loop running at previewFps even when tick work takes significant time
        // (achievable fps = previewFps instead of 1000/(framePeriodMs+workMs)).
        int previewFps = 30;
        {
            // A timeline read like any other on this thread: under the model
            // lock, so a project load swapping the timeline cannot land mid-read.
            std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
            if (g_timeline) {
                int f = g_timeline->getGridLayout().previewFps;
                if (f >= 1 && f <= 120) previewFps = f;
            }
        }
        const auto framePeriod = std::chrono::microseconds(1000000 / previewFps);
        const auto pacingNow = std::chrono::steady_clock::now();
        if (pacedNextTick) {
            // Playback: the mid-point of the next frame on the audio clock.
            // Bounded to two periods so a clock re-anchor can never park the
            // thread; a target already in the past means this tick overran, so
            // go straight away — the next tick then shows whatever frame the
            // audio has reached, which is the drop-frame behaviour we want.
            nextFrameDeadline = std::clamp(*pacedNextTick, pacingNow,
                                           pacingNow + 2 * framePeriod);
        } else {
            nextFrameDeadline += framePeriod;
            // If the loop has fallen behind (long decode / stall), reset the
            // deadline to now rather than burst-rendering to catch up.
            if (nextFrameDeadline < pacingNow)
                nextFrameDeadline = pacingNow;
        }

        // Spend the idle part of the frame on decodes the budget deferred, so
        // a burst drains between frames instead of stalling one. Only starts a
        // decode the running per-miss estimate says will finish before the
        // deadline. The keys are this tick's; if the playhead has moved on by
        // the time one lands, the stream it warmed is positioned right behind
        // the new request and continues forward cheaply.
        if (!deferredMisses.empty() && g_previewRenderDecoder && g_previewRenderCache
            && g_gpuDevice && g_gpuDevice->getDevice() && g_gpuDevice->getContext()) {
            std::lock_guard<std::mutex> compLock(g_previewCompositorMutex);
            while (!deferredMisses.empty()) {
                const auto now = std::chrono::steady_clock::now();
                if (now + std::chrono::microseconds(missCostEmaUs + 1000) > nextFrameDeadline)
                    break;
                const FrameCacheKey key = deferredMisses.front();
                deferredMisses.erase(deferredMisses.begin());
                if (g_previewRenderCache->contains(key)) continue;
                auto entry = g_previewRenderDecoder->decode(
                    key.sourcePath.str(), key.frameIndex,
                    g_gpuDevice->getDevice(), g_gpuDevice->getContext());
                missCostEmaUs = (missCostEmaUs * 7
                    + tickUsBetween(now, std::chrono::steady_clock::now())) / 8;
                if (entry.texture) {
                    g_previewRenderCache->put(key, std::move(entry));
                    g_previewDiag.idleDecodes.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }

        std::this_thread::sleep_until(nextFrameDeadline);
        videoThreadCompletedTicks.fetch_add(1, std::memory_order_release);
    }
}

static void startVideoThread()
{
    if (videoThread.joinable()) return;   // already running
    videoThreadCompletedTicks.store(0, std::memory_order_release);
    videoRunning = true;
    videoThread  = std::thread(&videoThreadBody);

    // Avoid shutdown racing the preview thread's first SyncManager/frame-cache
    // tick when tests initialize and immediately tear down the bridge.
    const auto deadline = std::chrono::steady_clock::now()
        + std::chrono::milliseconds(500);
    while (videoRunning
           && videoThreadCompletedTicks.load(std::memory_order_acquire) == 0
           && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

static void stopVideoThread()
{
    std::fprintf(stderr, "[BridgeShutdown] stopping video thread\n");
    videoRunning = false;
    if (videoThread.joinable())
        videoThread.join();
    std::fprintf(stderr, "[BridgeShutdown] video thread stopped\n");
}

JsonApi::Value Initialize(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    BridgeCallLog log("initialize");
    bool disablePreviewGpuForInit = false;
    if (info.Length() > 0 && info[0].IsObject()) {
        JsonApi::Object options = info[0].As<JsonApi::Object>();
        if (options.Has("disablePreviewGpu")
            && options.Get("disablePreviewGpu").IsBoolean()) {
            disablePreviewGpuForInit =
                options.Get("disablePreviewGpu").As<JsonApi::Boolean>().Value();
        }
    }

    if (isInitialised()) {
        log.done("already init");
        return JsonApi::Boolean::New(env, true);
    }

    // 1. JUCE init (must be first)
    juceInit = std::make_unique<juce::ScopedJuceInitialiser_GUI>();

    // 2. Sample bank + waveform mipmap cache
    sampleBank = std::make_unique<SampleBank>();
    g_mipmapCache = std::make_unique<WaveformMipmapCache>();

    // 3. Audio engine
    audioEngine = std::make_unique<AudioEngine>();
    audioEngine->setSampleBank(sampleBank.get());

    if (!audioEngine->initialize()) {
        audioEngine.reset();
        sampleBank.reset();
        juceInit.reset();
        JsonApi::Error::New(env, "AudioEngine::initialize() failed — no audio device?")
            .ThrowAsJavaScriptException();
        return JsonApi::Boolean::New(env, false);
    }

    // Wire the editor-host exe path so MixEngine::openPluginEditor can use it.
    // xleth-editor-host.exe lives next to xleth_native.node in the bridge/build/Release/ dir.
    audioEngine->getMixEngine().setEditorHostExe(
        getThisModuleDir().getChildFile("xleth-editor-host.exe")
            .getFullPathName().toStdString());

    // 4. Frame cache — VRAM-aware cap. Query dedicated GPU memory once at init
    //    (init thread, never the audio thread) and scale the LRU byte cap by tier.
    //    DXGI failure → silent fallback to the fixed 512 MB cap (no crash/assert).
    // The frames themselves live in system RAM (YUV planes), so the >= 4 GB
    // baseline also scales with the RAM tier (HardwareTier: 1x below 24 GB).
    const size_t kFixedCapBytes = xleth::hw::scaledCacheBytes(512ULL * 1024 * 1024);
    size_t capBytes = kFixedCapBytes;
    const uint64_t vramBytes = GpuDeviceManager::queryMaxDedicatedVramBytes();
    if (vramBytes > 0) {
        const uint64_t GB = 1024ULL * 1024 * 1024;
        if      (vramBytes >= 4 * GB) capBytes = kFixedCapBytes;                       // >= 4 GB: unchanged
        else if (vramBytes >= 2 * GB) capBytes = static_cast<size_t>(vramBytes * 0.60); // 2-4 GB: 60%
        else                          capBytes = static_cast<size_t>(vramBytes * 0.40); // < 2 GB: 40%
    }
    // Informational frame-count using a nominal full-res RGBA8 frame.
    const int nomW = 1920, nomH = 1080;
    const uint64_t bytesPerFrame = static_cast<uint64_t>(nomW) * nomH * 4;
    const uint64_t frames = capBytes / bytesPerFrame;
    std::fprintf(stderr,
                 "[XlethLRU] VRAM: %llumb dedicated -> cache cap: %llu frames (full-res: %dx%d)\n",
                 static_cast<unsigned long long>(vramBytes / (1024 * 1024)),
                 static_cast<unsigned long long>(frames), nomW, nomH);
    frameCache = std::make_unique<FrameCache>(capBytes);

    // 4b. FrameServer (shares cache — fast frame extraction for SamplePicker)
    g_frameServer = std::make_unique<FrameServer>(*frameCache);

    // 5. SyncManager — VideoEvent list + presentation beat position.
    syncManager = std::make_unique<SyncManager>(
        audioEngine->getTransport(),
        []() -> int64_t {
            return audioEngine
                ? audioEngine->getLivePresentationPositionSamples()
                : int64_t{0};
        }
    );

    // 6. Initialize FrameOutput (double-buffered RGBA)
    if (!frameOutput.isInitialized())
        frameOutput.initialize(CANVAS_W, CANVAS_H);

    // 7. Phase 1 — Timeline, UndoManager, ProjectManager
    g_timeline       = std::make_unique<Timeline>(140.0, audioEngine->getSampleRate());
    g_undoManager    = std::make_unique<UndoManager>(100);
    ProjectManager::deleteAbandonedUnsavedDirs();
    g_projectManager = std::make_unique<ProjectManager>();
    g_proxyManager   = std::make_unique<ProxyManager>();

    g_sandboxCore        = std::make_unique<xleth::sandbox::SandboxCore>();
    // RAM-tiered render budget (512 MB below 24 GB; see HardwareTier).
    g_sandboxRenderer    = std::make_unique<xleth::sandbox::SandboxRenderer>(
        xleth::hw::scaledCacheBytes(xleth::sandbox::SandboxRenderer::kDefaultMaxBytes));
    g_sandboxSpectrogram = std::make_unique<xleth::sandbox::SandboxSpectrogramAnalyzer>();
    g_sandboxPitchTrack  = std::make_unique<xleth::sandbox::SandboxPitchTrackAnalyzer>();

    // Wire MixEngine to Timeline (safe before playback starts)
    audioEngine->getMixEngine().setTimeline(g_timeline.get());
    audioEngine->refreshLivePresentationLatency();

    // Bind Timeline's per-clip cache-invalidation hook to MixEngine so that
    // addClip/restoreClip automatically enqueue a render-cache rebuild.
    // Captures audioEngine by raw pointer — same lifetime as g_timeline.
    {
        auto* ae = audioEngine.get();
        g_timeline->setClipCacheInvalidator([ae](int clipId, const char* tag) {
            if (ae) ae->getMixEngine().invalidateClipCache(clipId, tag);
        });
    }

    // Rebuild the FX Graph Envelope Controller snapshot after every timeline
    // mutation. Envelope gates are derived from notes, pattern blocks, clips and
    // mute/solo, so ANY timeline edit — including undo/redo — can change them.
    // Hooking UndoManager rather than each mutation handler makes that complete
    // by construction: every timeline mutation goes through UndoManager by project
    // invariant, so a future command type is covered without touching this wiring.
    // setTrackGraphState and setTrackFxMode are undo-tracked too, so they are
    // covered here; only setTrackGraphState's explicit non-undoable path (camera
    // writes, load-time repair write-back) still calls the refresh itself.
    {
        auto* ae = audioEngine.get();
        g_undoManager->setPostMutationHook([ae] {
            // While a video export renders, MixEngine reads the export's frozen
            // timeline copy, so these three refreshes would only rebuild the
            // same definitions from the same copy, and republishing them under
            // the export thread perturbs its audio. Skip them; the restore
            // (restoreLiveTimelineAfterExport) rebuilds all three from the live
            // timeline once the export ends.
            const bool exportOwnsMix = g_mixOnExportTimeline;
            // The audio thread plays from a published copy of the timeline,
            // never the live one: without this the edit is not heard.
            if (ae && !exportOwnsMix) ae->getMixEngine().refreshTimelineSnapshot();
            if (ae && !exportOwnsMix) ae->getMixEngine().refreshEnvelopeDefinitions();
            if (ae && !exportOwnsMix) ae->getMixEngine().refreshLfoDefinitions();
            // Automation clips live in the Timeline, so EVERY automation edit —
            // clip, lane, envelope point, base value, and their undo/redo —
            // arrives here. Hooking UndoManager instead of each handler makes
            // the coverage complete by construction, the same argument the two
            // refreshes above rest on.
            if (ae && !exportOwnsMix) ae->getMixEngine().refreshAutomationPlan();
            // The preview's VideoEvent list is derived from clips, pattern
            // blocks and notes, so any timeline edit can change it. It used to
            // be rebuilt only by transport play(): a clip or note added while
            // paused or looping stayed invisible until the next Stop/Play even
            // though the audio picked it up at once. Flag it here and the video
            // thread rebuilds at the top of its next tick — at most once per
            // tick however many commands land, so a burst of edits costs one
            // rebuild, and none of them waits for it.
            g_videoEventsDirty.store(true, std::memory_order_release);
            // Lens/Roam live on clips and tracks, so any edit (and its
            // undo/redo) can change the resolved values. Runs on the RPC
            // thread, after the command released the mutation lock.
            publishLensRoamSnapshot("edit");
            // Color Grades live on sources, clips, regions, tracks and the
            // project, so any edit (and its undo/redo) can change which
            // grades are active. Only a changed grade is re-baked.
            publishColorGradeSnapshot();
            // The export is unaffected (it reads its frozen copy), but MixEngine
            // state derived during it came from the copy; resync on restore.
            if (g_mixOnExportTimeline) g_timelineEditedDuringExport = true;
        });
        // Timeline mutations are serialised against the video thread's reads at
        // the one place they all pass through. See syncEventsMutex.
        g_undoManager->setMutationMutex(&syncEventsMutex);
    }
    publishLensRoamSnapshot("init");
    publishColorGradeSnapshot();

    // Sync transport BPM from timeline default
    audioEngine->getTransport().setBPM(g_timeline->getBPM());

    // Sync clip boundary fade from timeline default
    syncClipFadeToMixEngine();

    // 7b. [PreviewUnify] Create GPU device + preview compositor pipeline
    if (!g_gpuDevice) {
        g_gpuDevice = std::make_unique<GpuDeviceManager>();
        if (g_gpuDevice->detectAdapters()) {
            int defaultIdx = g_gpuDevice->getDefaultAdapterIndex();
            g_gpuDevice->createDevice(defaultIdx >= 0 ? defaultIdx : -1);
        }
    }

    const char* disablePreviewGpuEnv = std::getenv("XLETH_BRIDGE_DISABLE_PREVIEW_GPU");
    const bool disablePreviewGpu = disablePreviewGpuForInit
        ||
        disablePreviewGpuEnv
        && (std::strcmp(disablePreviewGpuEnv, "1") == 0
            || std::strcmp(disablePreviewGpuEnv, "true") == 0
            || std::strcmp(disablePreviewGpuEnv, "TRUE") == 0);

    if (disablePreviewGpu) {
        g_previewDiag.initInitFailures.fetch_add(1, std::memory_order_relaxed);
        std::fprintf(stderr, "[PreviewUnify] GPU preview disabled by XLETH_BRIDGE_DISABLE_PREVIEW_GPU\n");
    } else if (g_gpuDevice && g_gpuDevice->hasDevice()) {
        auto* device = g_gpuDevice->getDevice();
        auto* devCtx = g_gpuDevice->getContext();

        g_previewCompositor    = std::make_unique<GridCompositor>();
        g_previewRenderCache   = std::make_unique<RenderFrameCache>();
        {
            // Decoded-frame textures live in VRAM. Historical cap: a fixed 512 MB
            // on every card (64 full-HD frames even on 16 GB). Discrete cards now
            // get an eighth of dedicated VRAM, bounded to [512 MB, 2 GB] — see
            // HardwareTier::previewFrameCacheBytes. Integrated keeps 512 MB.
            uint64_t vram = 0;
            bool     discrete = false;
            const int active = g_gpuDevice->getActiveAdapterIndex();
            for (const auto& a : g_gpuDevice->getAdapters()) {
                if (a.adapterIndex != active) continue;
                vram     = static_cast<uint64_t>(a.dedicatedVideoMemoryMB) << 20;
                discrete = a.isDiscrete;
                break;
            }
            const size_t capBytes = xleth::hw::previewFrameCacheBytes(vram, discrete);
            g_previewRenderCache->setMemoryLimit(capBytes);
            std::fprintf(stderr,
                "[PreviewUnify] preview frame cache: %zu MB (adapter VRAM %llu MB, %s)\n",
                capBytes >> 20, static_cast<unsigned long long>(vram >> 20),
                discrete ? "discrete" : "integrated/unknown");
        }
        g_previewRenderDecoder = std::make_unique<RenderVideoDecoder>();
        // The preview re-requests every visible file each tick; a source that
        // will not open must not be re-opened sixty times a second.
        g_previewRenderDecoder->setOpenFailureBackoff(2.0);
        g_previewAnimMgr       = std::make_unique<AnimationManager>();
        g_previewCollector     = std::make_unique<FrameCollector>();
        g_previewLanding       = std::make_unique<xleth::LandingRenderer>();

        g_previewCollector->setAnimationManager(g_previewAnimMgr.get());
        g_previewCollector->setCompanionFxEnabled(true);
        {
            std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
            g_previewCollector->setLensRoamSnapshot(g_lensRoamSnapshot);
            g_previewCollector->setColorGradeSnapshot(g_colorGradeSnapshot);
        }

        // Visual Echo: point the collector at the LIVE MixEngine so a bound
        // Delay's resolved repeat interval reaches the render path. The export
        // renderer installs its own resolver over the SAME MixEngine, which is
        // what makes an exported echo identical to the previewed one — there is
        // one implementation of the delay-time math and both read it.
        if (audioEngine) {
            g_previewEchoResolver = std::make_unique<xleth::echo::MixEngineDelayResolver>(
                audioEngine->getMixEngine());
            g_previewCollector->setEchoDelayResolver(g_previewEchoResolver.get());
        }
        g_previewRenderDecoder->initHwDevice(device, devCtx);

        int initW = frameOutput.getWidth();
        int initH = frameOutput.getHeight();
        if (initW <= 0 || initH <= 0) { initW = CANVAS_W; initH = CANVAS_H; }

        // Apply preview resolution scale (workstation preference, not project data)
        int scaledW = std::max(1, static_cast<int>(initW * g_previewResolutionScale));
        int scaledH = std::max(1, static_cast<int>(initH * g_previewResolutionScale));

        g_previewDiag.lastInitW.store(scaledW, std::memory_order_relaxed);
        g_previewDiag.lastInitH.store(scaledH, std::memory_order_relaxed);
        if (g_previewCompositor->init(device, devCtx, scaledW, scaledH)) {
            if (g_previewEffectsBypass)
                g_previewCompositor->setEffectsBypass(true);
            g_previewCompositorReady = true;
            g_previewDiag.lastCompositorWidth.store(scaledW, std::memory_order_relaxed);
            g_previewDiag.lastCompositorHeight.store(scaledH, std::memory_order_relaxed);
            g_previewCompositor->setReadbackPolicy(ReadbackPolicy::FastImmediate);
            g_previewDiag.readbackPolicyActive.store(0, std::memory_order_relaxed);
            std::fprintf(stderr, "[PreviewUnify] GPU compositor initialized %dx%d (scale=%.2f) "
                         "readback=FastImmediate\n", scaledW, scaledH, g_previewResolutionScale);
        } else {
            g_previewDiag.initInitFailures.fetch_add(1, std::memory_order_relaxed);
            std::fprintf(stderr, "[PreviewUnify] WARNING: GPU compositor init failed\n");
            g_previewCompositor.reset();
            g_previewRenderDecoder.reset();
            g_previewRenderCache.reset();
            g_previewCollector.reset();
            g_previewLanding.reset();
            g_previewEchoResolver.reset();   // points at nothing useful without the collector
            g_previewAnimMgr.reset();
        }
    } else {
        g_previewDiag.initInitFailures.fetch_add(1, std::memory_order_relaxed);
        std::fprintf(stderr, "[PreviewUnify] WARNING: No GPU device, CPU fallback\n");
    }

    // 8. Video thread (preview FPS is user-controlled via GridLayout.previewFps)
    //    Body lives in videoThreadBody(); lifecycle helpers defined above.
    startVideoThread();

    // 9. Audio-health diagnostic sampler (no-op unless XLETH_AUDIO_TRACE set).
    startAudioHealthSampler();

    log.done("true");
    return JsonApi::Boolean::New(env, true);
}

// ─────────────────────────────────────────────────────────────────────────────
// Regenerable-file lifecycle — purge-on-close, "Clean up project", .tmp sweep
// ─────────────────────────────────────────────────────────────────────────────
// WHAT may be deleted is decided entirely by project/RegenerableFiles (the one
// registry; see its header for the safety contract). This block only decides
// WHEN it runs, and makes it safe on Windows by releasing every handle the
// engine holds onto those files first — an open decoder blocks the delete.
//
// g_purgeOnClose mirrors the app setting "Delete regenerable files when closing
// a project". The UI pushes it at engine start and on every change
// (project_setPurgeOnClose), the same way it pushes the proxy codec. The engine
// owns the purge — rather than the UI orchestrating "delete, then switch" —
// because the engine knows the exact moment the OLD project is torn down: after
// a project_load has proven the new project readable (a failed load must not
// leave the still-open project stripped of its proxies), and inside shutdown.

// Close every decoder / cached frame that may hold a regenerable file open.
// Idempotent, and safe to run before project_load / project_newBlank do their
// own (identical) teardown, or after shutdown has already released most of it.
static void releaseProjectMediaHandles()
{
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        if (syncManager) syncManager->clearEvents();
        if (frameCache) frameCache->clear();
    }
    if (g_frameServer) g_frameServer->closeAll();
    {
        std::lock_guard<std::mutex> lock(g_previewCompositorMutex);
        if (g_previewRenderCache)   g_previewRenderCache->clear();
        if (g_previewRenderDecoder) g_previewRenderDecoder->closeAll();
    }
}

// Delete the regenerable files of the project that is CLOSING (`closingDir`),
// if the user turned the setting on. Reads g_timeline, so it must run BEFORE the
// timeline is replaced/cleared. Never touches source media or project.json.
static void purgeClosingProject(const std::string& closingDir, const char* why)
{
    using namespace xleth::project;
    if (!g_purgeOnClose.load(std::memory_order_relaxed)) return;
    if (closingDir.empty() || !g_timeline) return;            // untitled: nothing on disk
    // Only ever a folder that really holds a project. (scanRegenerable enforces
    // the same; checking here first also skips the handle release below.)
    if (!RegenLayout::forProjectDir(closingDir).looksLikeProject()) return;

    // No job may be writing (or republishing a result) while we delete.
    if (g_proxyManager) g_proxyManager->cancelAll();
    releaseProjectMediaHandles();
    // Held until the files are gone: the preview still draws the closing project
    // and would open one again, which makes its delete fail.
    std::lock_guard<std::mutex> compLock(g_previewCompositorMutex);
    if (g_previewRenderDecoder) g_previewRenderDecoder->closeAll();

    const RegenLayout layout = RegenLayout::forProjectDir(closingDir);
    const RegenScan   scan   = scanRegenerable(layout, *g_timeline);
    const RegenResult res    = removeRegenerable(scan, RegenScope::Purge);
    const RegenTotals kept   = retainedTotals(scan);

    std::cout << "[Project] purge-on-close (" << why << "): freed "
              << formatByteCount(res.removed.total.bytes) << " in "
              << res.removed.total.files << " regenerable file(s)";
    if (kept.files > 0)
        std::cout << "; kept " << kept.files << " (" << formatByteCount(kept.bytes)
                  << ") whose source media is offline";
    if (res.failed > 0)
        std::cout << "; " << res.failed << " in use and left in place";
    std::cout << "\n";

    std::lock_guard<std::mutex> lk(g_lastPurgeMtx);
    g_lastPurge.valid      = true;
    g_lastPurge.projectDir = closingDir;
    g_lastPurge.result     = res;
}

void Shutdown(const JsonApi::CallbackInfo& info)
{
    BridgeCallLog log("shutdown");
    if (!isInitialised()) { log.done("noop"); return; }

    // The open project's Motion view UI state goes with it.
    g_motionViewState = nullptr;

    // Stop the audio-health sampler first so it never reads a half-torn engine.
    stopAudioHealthSampler();

    videoRunning = false;
    if (videoThread.joinable())
        videoThread.join();

    // A video export renders through the audio engine and the GPU device, so it
    // stops before either is touched. The destructor cancels and joins, which
    // leaves the same files as Cancel. The flags are what the last progress poll
    // of an export clears; no poll follows this one.
    g_videoRenderer.reset();
    g_mixOnExportTimeline = false;
    g_audioSuspendedForExport.store(false);
    std::fprintf(stderr, "[BridgeShutdown] video export stopped\n");

    // The capture's drain thread reads audioEngine. Join before taking the lock.
    stopAudioPerformanceCaptureDrainThread();
    {
        std::lock_guard<std::mutex> lock(g_audioPerformanceCaptureMutex);
        g_audioPerformanceCapture.active = false;
    }

    // [PreviewUnify] Destroy GPU preview pipeline (after thread join, before g_gpuDevice).
    // Shut down the initialized compositor explicitly so a short
    // initialize/assert/shutdown test does not rely on destructor ordering for
    // D3D resources. Keep the decoder/cache release path otherwise unchanged.
    {
        std::lock_guard<std::mutex> lock(g_previewCompositorMutex);
        g_previewCompositorReady = false;
        g_previewPauseForExport     = false;
        g_previewPauseForVisibility = false;   // Phase 7
        g_previewPauseForPosterLoad = false;
        g_posterPrepassActive.store(false, std::memory_order_relaxed);
        if (g_previewCompositor)
            g_previewCompositor->shutdown();
        g_previewCompositor.reset();
        g_previewRenderDecoder.reset();
        g_previewRenderCache.reset();
        g_previewCollector.reset();
        g_previewLanding.reset();
        // Released AFTER the collector that holds a raw pointer to it — order
        // matters here, not just tidiness.
        g_previewEchoResolver.reset();
        g_previewAnimMgr.reset();
    }
    std::fprintf(stderr, "[BridgeShutdown] preview pipeline released\n");

    frameOutput.shutdown();
    std::fprintf(stderr, "[BridgeShutdown] frame output stopped\n");

    // Tear down the proxy pool before SyncManager — proxy jobs can still be
    // running, and shutdown() cancels them and waits for them.
    std::fprintf(stderr, "[BridgeShutdown] stopping proxy manager\n");
    if (g_proxyManager) g_proxyManager->shutdown();
    g_proxyManager.reset();
    std::fprintf(stderr, "[BridgeShutdown] proxy manager stopped\n");

    // An audio export runs on g_exportThread and nothing ever joined it: the
    // handle stayed joinable after the export finished, so the global's
    // destructor at process exit called std::terminate — every bridge test
    // that ran audio_exportStart died with 0xC0000409 AFTER printing its
    // verdict. Ask a still-running export to stop, then join before the
    // engine it renders through goes away.
    if (g_exportThread && g_exportThread->joinable()) {
        g_exportCancel.store(true);
        g_exportThread->join();
    }
    g_exportThread.reset();
    std::fprintf(stderr, "[BridgeShutdown] export thread joined\n");

    std::fprintf(stderr, "[BridgeShutdown] stopping audio engine\n");
    audioEngine->shutdown();
    audioEngine.reset();
    std::fprintf(stderr, "[BridgeShutdown] audio engine stopped\n");

    syncManager.reset();
    std::fprintf(stderr, "[BridgeShutdown] sync manager released\n");

    g_posterEnqueued.clear();
    g_proxyEnqueuedRegions.clear();
    g_thumbnailEnqueued.clear();
    g_sourcePreviewEnqueued.clear();
    g_unopenableProxyPaths.clear();
    g_genFailCount.clear();
    g_genDisabled.clear();
    std::fprintf(stderr, "[BridgeShutdown] region decoders released\n");

    // Phase 1B teardown — FrameServer (before frameCache)
    g_frameServer.reset();
    std::fprintf(stderr, "[BridgeShutdown] frame server released\n");

    // Purge-on-close for the project the app is quitting with. Decoders and the
    // proxy pool are already down, so nothing holds these files open. Runs before
    // g_timeline / g_projectManager are released — the registry reads both.
    if (g_projectManager)
        purgeClosingProject(g_projectManager->getProjectDir(), "quit");

    // Phase 1 teardown (before audioEngine, after video thread)
    g_undoManager.reset();
    restoreAndClearClipControlEdit();
    g_timeline.reset();
    g_projectManager.reset();
    g_sandboxRenderer.reset();  // drop published buffers before sampleBank
    g_sandboxSpectrogram.reset();
    g_sandboxPitchTrack.reset();
    g_sandboxCore.reset();
    std::fprintf(stderr, "[BridgeShutdown] project state released\n");

    g_mipmapCache.reset();  // release mipmaps before SampleBank (they hold buffer ptrs)
    sampleBank.reset();
    frameCache.reset();
    std::fprintf(stderr, "[BridgeShutdown] sample/frame caches released\n");

    juceInit.reset();
    std::fprintf(stderr, "[BridgeShutdown] JUCE released\n");
    log.done();
}

// ─────────────────────────────────────────────────────────────────────────────
// Waveform mipmap helper — triggers background generation after sample loads.
// Key = std::to_string(sampleBankId) so the host bridge query layer can look up by ID.
// ─────────────────────────────────────────────────────────────────────────────
void triggerMipmapGeneration(int sampleBankId,
                                     const std::string& sourcePath,
                                     bool saveXlpeak)
{
    if (!g_mipmapCache || !sampleBank || sampleBankId < 0) return;
    auto buf = sampleBank->getSampleShared(sampleBankId);
    if (!buf || buf->getNumSamples() == 0) return;

    int sr = audioEngine ? static_cast<int>(audioEngine->getSampleRate()) : 44100;
    g_mipmapCache->generateFromBuffer(
        std::to_string(sampleBankId), std::move(buf), sr,
        juce::File(juce::String(sourcePath)), saveXlpeak);
}

// Unloads `ids` from the SampleBank and drops their waveform mipmaps (keyed by
// id, see triggerMipmapGeneration). A block or mipmap thread still reading one
// keeps it alive until done; see SampleBank::unloadSample.
static void unloadBankSamples(const std::vector<int>& ids)
{
    if (!sampleBank || ids.empty()) return;
    sampleBank->unloadSamples(ids);
    if (g_mipmapCache)
        for (int id : ids) g_mipmapCache->remove(std::to_string(id));
}

// ─────────────────────────────────────────────────────────────────────────────
// Sample management
// ─────────────────────────────────────────────────────────────────────────────

JsonApi::Value LoadSample(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised. Call initialize() first.")
            .ThrowAsJavaScriptException();
        return JsonApi::Number::New(env, -1);
    }

    if (info.Length() < 1 || !info[0].IsString()) {
        JsonApi::TypeError::New(env, "loadSample(filePath: string)")
            .ThrowAsJavaScriptException();
        return JsonApi::Number::New(env, -1);
    }

    std::string path = info[0].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("audio.loadSample");

    juce::File file{juce::String(path)};
    if (!file.existsAsFile()) {
        JsonApi::Error::New(env, "File not found: " + path)
            .ThrowAsJavaScriptException();
        return JsonApi::Number::New(env, -1);
    }

    int id = sampleBank->loadSample(file, audioEngine->getSampleRate());
    triggerMipmapGeneration(id, path, /*saveXlpeak=*/true);
    log.done(std::to_string(id));
    return JsonApi::Number::New(env, id);
}

// ─────────────────────────────────────────────────────────────────────────────
// Video management
// ─────────────────────────────────────────────────────────────────────────────

JsonApi::Value GetVideoDuration(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return JsonApi::Number::New(env, 0.0);
    }

    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "getVideoDuration(sourceId: number)")
            .ThrowAsJavaScriptException();
        return JsonApi::Number::New(env, 0.0);
    }

    int sourceId = info[0].As<JsonApi::Number>().Int32Value();
    if (sourceId < 0)
        return JsonApi::Number::New(env, 0.0);

    // Project sources no longer keep a decoder open just to be asked this; the
    // duration was probed at import and lives on the SourceMedia.
    if (g_timeline) {
        if (const SourceMedia* src = g_timeline->getSource(sourceId))
            return JsonApi::Number::New(env, src->duration);
    }
    return JsonApi::Number::New(env, 0.0);
}

// ─────────────────────────────────────────────────────────────────────────────
// Transport
// ─────────────────────────────────────────────────────────────────────────────

// Ask the video thread for one stopped frame at `sample`. Later redraws while
// stopped use the same position, until Play. Returns the request's number.
static uint64_t requestStoppedPreview(int64_t sample)
{
    const uint64_t seq = g_latestStoppedPreviewSeq.fetch_add(1, std::memory_order_acq_rel) + 1;
    g_pendingStoppedPreviewSample.store(sample, std::memory_order_release);
    g_pendingStoppedPreviewSeq.store(seq, std::memory_order_release);
    g_previewDirty.store(true, std::memory_order_release);
    return seq;
}

void Play(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    std::cout << "[Bridge] → transport.play\n" << std::flush;

    // Ensure every {trackId, regionId} sampler pair referenced by a
    // PatternBlock is loaded before audio starts. Defensive — rebuildAllSamplers
    // already fires on mutation / load / undo, but this catches edge cases
    // (blocks added before audio engine was initialised, region→sample
    // mapping updated post-creation, etc.). Main-thread only — never
    // allocates on the audio thread.
    audioEngine->getMixEngine().rebuildAllSamplers();
    rebuildVideoEventsFromClips();
    // This IS the rebuild the video thread would otherwise do for a pending
    // request, so retire the flag instead of leaving a redundant pass queued.
    g_videoEventsDirty.store(false, std::memory_order_release);

    // ── Poster prepass gate (Option B) ───────────────────────────────────────
    // If poster preview is on, make sure the one-poster-per-source cache is warm
    // before the VIDEO starts. Warm-on-toggle/load usually finished this already,
    // so the common case is a no-op and video starts instantly. If a fresh source
    // was imported (or warming is still in flight), hold the video compositor —
    // audio still plays — until the prepass drains. The UI shows a "Loading sample
    // previews" overlay and can skip to live (PosterPrepass_Skip). buildPosterPrepass
    // is only (re)armed when no run is active, so an in-flight run's counters and
    // gate are never clobbered here.
    if (g_previewPosterMode) {
        if (!g_posterPrepassActive.load(std::memory_order_relaxed))
            buildPosterPrepass();
        // Decide the hold UNDER g_posterPrepassMtx so the drain thread (which
        // flips active→false and clears the hold under the same lock) can't
        // complete the run in the gap between this check and the store — which
        // would otherwise leave the video held forever.
        std::lock_guard<std::mutex> pk(g_posterPrepassMtx);
        if (g_posterPrepassActive.load(std::memory_order_relaxed) &&
            g_posterPrepassCompleted < g_posterPrepassTotal)
            g_previewPauseForPosterLoad.store(true);
    }

    // The playhead moves on from the last stopped frame: a redraw after Pause
    // must use the paused position, not that one.
    g_pendingStoppedPreviewSeq.store(0, std::memory_order_release);

    audioEngine->playTimeline();
}

void Stop(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    std::cout << "[Bridge] → transport.stop\n" << std::flush;
    audioEngine->getTransport().stop();
    // Main-thread safety net: kill all sampler voices immediately so no
    // sustained note rings past the stop click.
    audioEngine->getMixEngine().silenceAllSamplers();
    // Drop any poster-load video hold — nothing is playing now, so the stopped
    // preview should show normally. The prepass keeps building in the background
    // (active flag untouched); the next Play re-evaluates whether to hold again.
    g_previewPauseForPosterLoad.store(false);
    // Show the start, where the playhead now is, without echoes or a held
    // animation from where playback ended.
    g_echoSeekEpoch.fetch_add(1, std::memory_order_release);
    g_previewAnimResetOnStop.store(true, std::memory_order_release);
    requestStoppedPreview(0);
}

void Pause(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    std::cout << "[Bridge] → transport.pause\n" << std::flush;
    audioEngine->getTransport().pause();
    // Main-thread safety net: kill all sampler voices on pause too.
    audioEngine->getMixEngine().silenceAllSamplers();
    // Drop any poster-load video hold on pause too (see Stop). Prepass keeps
    // building; the next Play re-evaluates the hold.
    g_previewPauseForPosterLoad.store(false);
}

// Legacy setBPM — sets transport BPM directly (no undo, for startup/audio-event use).
// Use timeline_setBPM for undo-tracked mutations from the UI.
void SetBPM(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "setBPM(bpm: number)").ThrowAsJavaScriptException();
        return;
    }
    double bpm = info[0].As<JsonApi::Number>().DoubleValue();
    audioEngine->getTransport().setBPM(bpm);
    // Keep timeline in sync if available
    if (g_timeline) g_timeline->setBPM(bpm);
    // Clip source anchors and vibrato phase are tempo-dependent.
    g_videoEventsDirty.store(true, std::memory_order_release);
}

JsonApi::Value GetTransportState(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return JsonApi::Object::New(env);
    }

    // Device-health watchdog tick. getTransportState is the engine's highest-rate
    // poll and runs on the RPC (message) thread, which is exactly the thread
    // checkDeviceHealth() requires. On a healthy device this is two atomic loads.
    audioEngine->checkDeviceHealth();

    // Same reasoning for the PREP bake pump: publish bakes that finished since
    // the last Play()/rebuild, whether or not the sampler editor is open.
    pumpSlotBakes();

    Transport& t = audioEngine->getTransport();
    const double sampleRate = t.getSampleRate();
    const double bpm = t.getBPM();
    const int64_t rawPositionSamples = t.getPositionSamples();
    const int64_t presentationPositionSamples =
        audioEngine->getLivePresentationPositionSamples();
    const double presentationSeconds = sampleRate > 0.0
        ? static_cast<double>(presentationPositionSamples) / sampleRate
        : 0.0;
    const double presentationBeats = (sampleRate > 0.0 && bpm > 0.0)
        ? (static_cast<double>(presentationPositionSamples) * bpm) / (60.0 * sampleRate)
        : 0.0;
    const auto presentationDiag =
        audioEngine->getLivePresentationLatencyDiagnostics();

    JsonApi::Object obj = JsonApi::Object::New(env);
    obj.Set("positionMs",    JsonApi::Number::New(env, presentationSeconds * 1000.0));
    obj.Set("positionBeats", JsonApi::Number::New(env, presentationBeats));
    obj.Set("positionBars",  JsonApi::Number::New(env, static_cast<int>(std::floor(presentationBeats / 4.0)) + 1));
    obj.Set("positionSamples", JsonApi::Number::New(env, static_cast<double>(presentationPositionSamples)));
    obj.Set("rawPositionMs", JsonApi::Number::New(env, t.getPositionSeconds() * 1000.0));
    obj.Set("rawPositionBeats", JsonApi::Number::New(env, t.getPositionBeats()));
    obj.Set("rawPositionBars", JsonApi::Number::New(env, t.getPositionBars()));
    obj.Set("rawPositionSamples", JsonApi::Number::New(env, static_cast<double>(rawPositionSamples)));
    obj.Set("sampleRate", JsonApi::Number::New(env, sampleRate));
    obj.Set("livePresentationLatencySamples",
            JsonApi::Number::New(env, static_cast<double>(presentationDiag.totalPresentationLatencySamples)));
    obj.Set("livePresentationMaxTrackLatencySamples",
            JsonApi::Number::New(env, static_cast<double>(presentationDiag.maxTrackLatencySamples)));
    obj.Set("livePresentationMasterLatencySamples",
            JsonApi::Number::New(env, static_cast<double>(presentationDiag.masterLatencySamples)));
    obj.Set("livePresentationDeviceOutputLatencySamples",
            JsonApi::Number::New(env, static_cast<double>(presentationDiag.deviceOutputLatencySamples)));
    obj.Set("isPlaying",     JsonApi::Boolean::New(env, t.isPlaying()));
    obj.Set("bpm",           JsonApi::Number::New(env, bpm));
    // Loop trap diagnostics — loopEnabled mirrors the model; loopArmed is the
    // live audio-thread latch (true while the trap is actively wrapping).
    obj.Set("loopEnabled",   JsonApi::Boolean::New(env, t.isLoopEnabled()));
    obj.Set("loopArmed",     JsonApi::Boolean::New(env, t.isLoopArmed()));
    return obj;
}

// proxy_getStatus() — read-only snapshot of background preview-proxy transcode
// progress for the current session. Lets the UI show a "building previews…"
// indicator and lets callers wait until pending==0 before the first Play so the
// first playback is smooth instead of choppy until the proxies warm up.
// Returns { pending, inFlight, completed, total }. pending==0 with total==0
// means nothing was scheduled (e.g. proxies already on disk).
JsonApi::Value Proxy_GetStatus(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return JsonApi::Object::New(env);
    }

    ProxyManager::ProxyStatus st{};
    if (g_proxyManager) st = g_proxyManager->getStatus();

    JsonApi::Object obj = JsonApi::Object::New(env);
    obj.Set("pending",   JsonApi::Number::New(env, st.pending));
    obj.Set("inFlight",  JsonApi::Number::New(env, st.inFlight));
    obj.Set("completed", JsonApi::Number::New(env, st.completed));
    obj.Set("total",     JsonApi::Number::New(env, st.total));

    // On-open H.264 migration batch (drives the video panel's progress badge).
    ProxyManager::MigrationStatus mig{};
    if (g_proxyManager) mig = g_proxyManager->getMigrationStatus();
    JsonApi::Object m = JsonApi::Object::New(env);
    m.Set("active",    JsonApi::Boolean::New(env, mig.active()));
    m.Set("total",     JsonApi::Number::New(env, mig.total));
    m.Set("completed", JsonApi::Number::New(env, mig.completed));
    m.Set("failed",    JsonApi::Number::New(env, mig.failed));
    m.Set("progress",  JsonApi::Number::New(env, mig.progress));
    obj.Set("migration", m);

    // Missing-file rebuild batch (proxies purged/never built, rebuilt on open) —
    // drives the video panel's "Rebuilding previews" badge. Same shape as
    // `migration`.
    ProxyManager::RebuildStatus rb{};
    if (g_proxyManager) rb = g_proxyManager->getRebuildStatus();
    JsonApi::Object rebuild = JsonApi::Object::New(env);
    rebuild.Set("active",    JsonApi::Boolean::New(env, rb.active()));
    rebuild.Set("total",     JsonApi::Number::New(env, rb.total));
    rebuild.Set("completed", JsonApi::Number::New(env, rb.completed));
    rebuild.Set("failed",    JsonApi::Number::New(env, rb.failed));
    rebuild.Set("progress",  JsonApi::Number::New(env, rb.progress));
    obj.Set("rebuild", rebuild);
    obj.Set("codec", JsonApi::String::New(env,
        ProxyTranscoder::codecTag(ProxyTranscoder::preferredCodec())));
    return obj;
}

// Proxy codec setting — { requested, effective, h264Available }. `effective` is
// what new proxies are actually encoded in (Intra when no H.264 encoder opens).
static JsonApi::Object proxyCodecStateToJs(JsonApi::Env env) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("requested", JsonApi::String::New(env,
        ProxyTranscoder::codecTag(ProxyTranscoder::requestedCodec())));
    o.Set("effective", JsonApi::String::New(env,
        ProxyTranscoder::codecTag(ProxyTranscoder::preferredCodec())));
    o.Set("h264Available", JsonApi::Boolean::New(env, ProxyTranscoder::h264EncoderAvailable()));
    return o;
}

JsonApi::Value Proxy_GetCodec(const JsonApi::CallbackInfo& info)
{
    return proxyCodecStateToJs(info.Env());
}

// proxy_setCodec('h264' | 'intra') — the app-settings proxy codec. Applies to
// proxies generated from now on; existing proxies are only converted by the
// project-open migration (H.264 only). Returns the resulting codec state so the
// caller can confirm the call reached the engine.
JsonApi::Value Proxy_SetCodec(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (info.Length() < 1 || !info[0].IsString()) {
        JsonApi::TypeError::New(env, "proxy_setCodec(codec: 'h264' | 'intra')")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const std::string codec = info[0].As<JsonApi::String>().Utf8Value();
    if (codec != "h264" && codec != "intra") {
        JsonApi::TypeError::New(env, "proxy_setCodec: codec must be 'h264' or 'intra'")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    ProxyTranscoder::setPreferredCodec(codec == "h264" ? ProxyCodec::H264 : ProxyCodec::Intra);
    return proxyCodecStateToJs(env);
}

// ── Regenerable-file RPCs (purge-on-close setting, Clean up project) ─────────
// See the "Regenerable-file lifecycle" block above Shutdown() for the design.

// { id, label, files, bytes } for every category that has something in it.
static JsonApi::Array regenCategoriesToJs(JsonApi::Env env,
                                          const xleth::project::RegenSummary& sum)
{
    using namespace xleth::project;
    JsonApi::Array arr = JsonApi::Array::New(env, 0);
    uint32_t n = 0;
    for (int c = 0; c < kRegenCategoryCount; ++c) {
        const RegenTotals& t = sum.perCategory[c];
        if (t.files == 0) continue;
        const auto cat = static_cast<RegenCategory>(c);
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("id",    JsonApi::String::New(env, regenCategoryId(cat)));
        o.Set("label", JsonApi::String::New(env, regenCategoryLabel(cat)));
        o.Set("files", JsonApi::Number::New(env, t.files));
        o.Set("bytes", JsonApi::Number::New(env, static_cast<double>(t.bytes)));
        arr.Set(n++, o);
    }
    return arr;
}

static JsonApi::Object regenResultToJs(JsonApi::Env env, const xleth::project::RegenResult& r)
{
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("freedBytes",   JsonApi::Number::New(env, static_cast<double>(r.removed.total.bytes)));
    o.Set("filesRemoved", JsonApi::Number::New(env, r.removed.total.files));
    o.Set("filesFailed",  JsonApi::Number::New(env, r.failed));
    o.Set("categories",   regenCategoriesToJs(env, r.removed));
    return o;
}

// project_setPurgeOnClose(enabled: boolean) → boolean — the value now in force.
// The app setting "Delete regenerable files when closing a project". Takes
// effect at the next project switch / quit. Returning the value lets the caller
// confirm the call really reached the engine (an undefined bridge call fails
// silently through optional chaining).
JsonApi::Value Project_SetPurgeOnClose(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (info.Length() < 1 || !info[0].IsBoolean()) {
        JsonApi::TypeError::New(env, "project_setPurgeOnClose(enabled: boolean)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const bool enabled = info[0].As<JsonApi::Boolean>().Value();
    g_purgeOnClose.store(enabled, std::memory_order_relaxed);
    std::cout << "[Project] purge regenerable files on close: "
              << (enabled ? "ON" : "off") << "\n";
    return JsonApi::Boolean::New(env, g_purgeOnClose.load(std::memory_order_relaxed));
}

// project_takeLastPurge() → null | { projectDir, freedBytes, filesRemoved,
//                                   filesFailed, categories[] }
// The result of the most recent purge-on-close, returned ONCE (consumed) so the
// UI can report the freed space after the project switch that triggered it.
// null when no purge has run since the last take.
JsonApi::Value Project_TakeLastPurge(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    PurgeReport rep;
    {
        std::lock_guard<std::mutex> lk(g_lastPurgeMtx);
        if (!g_lastPurge.valid) return env.Null();
        rep = g_lastPurge;
        g_lastPurge = PurgeReport{};
    }
    JsonApi::Object o = regenResultToJs(env, rep.result);
    o.Set("projectDir", JsonApi::String::New(env, rep.projectDir));
    return o;
}

// project_cleanupScan() — dry run of "Clean up project" for the confirmation
// dialog. Deletes nothing.
//   { hasProject, willFree: { files, bytes, categories[] },
//     kept: { files, bytes, items[{ name, reason }] },   // NOT regenerable: offline media
//     partialsSkipped }                                  // a job is running; its .tmp is left alone
JsonApi::Value Project_CleanupScan(const JsonApi::CallbackInfo& info)
{
    using namespace xleth::project;
    JsonApi::Env env = info.Env();
    JsonApi::Object out = JsonApi::Object::New(env);

    const bool hasProject = isInitialised() && g_projectManager && g_timeline
                         && g_projectManager->hasProjectDir();
    out.Set("hasProject", JsonApi::Boolean::New(env, hasProject));

    RegenSummary  would{};
    RegenTotals   kept{};
    JsonApi::Array keptItems = JsonApi::Array::New(env, 0);
    bool partialsSkipped = false;

    if (hasProject) {
        // A running job owns a <target>.tmp that is NOT a leftover.
        const bool jobsRunning = g_proxyManager && g_proxyManager->hasActiveJobs();
        partialsSkipped = jobsRunning;
        const RegenScan scan = scanRegenerable(
            RegenLayout::forProjectDir(g_projectManager->getProjectDir()), *g_timeline);
        would = summarizeRegenerable(scan, RegenScope::Cleanup, /*includePartials=*/!jobsRunning);
        kept  = retainedTotals(scan);
        uint32_t n = 0;
        for (const RegenEntry& e : scan.entries) {
            if (e.cls != RegenClass::Retained || n >= 8) continue;   // a sample is enough
            JsonApi::Object item = JsonApi::Object::New(env);
            item.Set("name",   JsonApi::String::New(env, e.displayName));
            item.Set("reason", JsonApi::String::New(env, e.note));
            keptItems.Set(n++, item);
        }
    }

    JsonApi::Object willFree = JsonApi::Object::New(env);
    willFree.Set("files",      JsonApi::Number::New(env, would.total.files));
    willFree.Set("bytes",      JsonApi::Number::New(env, static_cast<double>(would.total.bytes)));
    willFree.Set("categories", regenCategoriesToJs(env, would));
    out.Set("willFree", willFree);

    JsonApi::Object keptObj = JsonApi::Object::New(env);
    keptObj.Set("files", JsonApi::Number::New(env, kept.files));
    keptObj.Set("bytes", JsonApi::Number::New(env, static_cast<double>(kept.bytes)));
    keptObj.Set("items", keptItems);
    out.Set("kept", keptObj);
    out.Set("partialsSkipped", JsonApi::Boolean::New(env, partialsSkipped));
    return out;
}

// project_cleanupRun() → { ok, freedBytes, filesRemoved, filesFailed, categories[] }
// "Clean up project": delete the project's Orphan files (proxies/peaks nothing in
// the project can read) and leftover partial outputs — right now. The project
// stays open, so the files it is actively using are left alone; nothing that is
// merely regenerable is touched. Re-scans (rather than trusting the dialog's
// numbers) because the project can change between the dialog and the click.
JsonApi::Value Project_CleanupRun(const JsonApi::CallbackInfo& info)
{
    using namespace xleth::project;
    JsonApi::Env env = info.Env();
    BridgeCallLog log("project.cleanupRun");

    if (!isInitialised() || !g_projectManager || !g_timeline || !g_projectManager->hasProjectDir()) {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("ok",    JsonApi::Boolean::New(env, false));
        o.Set("error", JsonApi::String::New(env, "Save the project to a folder first."));
        log.done("no project dir");
        return o;
    }

    const bool jobsRunning = g_proxyManager && g_proxyManager->hasActiveJobs();
    const RegenScan scan = scanRegenerable(
        RegenLayout::forProjectDir(g_projectManager->getProjectDir()), *g_timeline);
    const RegenResult res = removeRegenerable(scan, RegenScope::Cleanup,
                                              /*includePartials=*/!jobsRunning);
    std::cout << "[Project] Clean up project: freed " << formatByteCount(res.removed.total.bytes)
              << " in " << res.removed.total.files << " file(s)"
              << (res.failed > 0 ? ", " + std::to_string(res.failed) + " in use and left in place"
                                 : std::string())
              << "\n";

    JsonApi::Object o = regenResultToJs(env, res);
    o.Set("ok", JsonApi::Boolean::New(env, true));
    log.done(formatByteCount(res.removed.total.bytes));
    return o;
}

// posterPrepass_getStatus() — read-only snapshot of the PER-CELL poster warm pass.
// The UI polls this to drive the "Loading sample previews X/Y" overlay and to know
// whether video is currently held.
//   active       — a prepass run is in flight
//   total        — DISTINCT cell thumbnails (source,bucket) scheduled this run
//   completed     — cell-thumbnail results installed this run (success OR failure)
//   pending       — total - completed
//   holdingVideo  — the video compositor is currently held for the load
// active==false with total==0 means every cell thumbnail was already on disk
// (instant Play). Counts cell thumbnails, NOT sources — a source reused across
// many cells contributes one entry per distinct 1s bucket.
JsonApi::Value PosterPrepass_GetStatus(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    int  total = 0, completed = 0;
    {
        std::lock_guard<std::mutex> pk(g_posterPrepassMtx);
        total     = g_posterPrepassTotal;
        completed = g_posterPrepassCompleted;
    }
    const bool active      = g_posterPrepassActive.load(std::memory_order_relaxed);
    const bool holding     = g_previewPauseForPosterLoad.load();

    JsonApi::Object obj = JsonApi::Object::New(env);
    obj.Set("active",       JsonApi::Boolean::New(env, active));
    obj.Set("completed",    JsonApi::Number::New(env, completed));
    obj.Set("total",        JsonApi::Number::New(env, total));
    obj.Set("pending",      JsonApi::Number::New(env, total - completed));
    obj.Set("holdingVideo", JsonApi::Boolean::New(env, holding));
    return obj;
}

// posterPrepass_skip() — user escape hatch. Drops the video hold immediately and
// abandons the WAIT (not the work): remaining posters keep building on the pool
// and bind as they land. Video resumes from whatever is already cached or live.
JsonApi::Value PosterPrepass_Skip(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    g_previewPauseForPosterLoad.store(false);
    g_posterPrepassActive.store(false, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> pk(g_posterPrepassMtx);
        g_posterPrepassPending.clear();
    }
    g_previewDirty = true;
    std::fprintf(stderr, "[PosterPrepass] skipped by user — video resumed\n");
    return env.Undefined();
}

// transport_seek(beatPos) — seek to a beat position
void Transport_Seek(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "transport_seek(beatPos: number)").ThrowAsJavaScriptException();
        return;
    }
    double beatPos = info[0].As<JsonApi::Number>().DoubleValue();
    std::cout << "[Bridge] → transport.seek beatPos=" << beatPos << "\n" << std::flush;
    audioEngine->seekTimelineToBeat(beatPos);
    // Visual Echo: the timeline just jumped, so every buffered echo frame is now
    // history of a position the playhead is no longer at. Bumping the epoch makes
    // the video thread flush the rings before its next composite; the trail then
    // grows back in from the new position over the next N*D frames, exactly as it
    // does at the start of playback.
    g_echoSeekEpoch.fetch_add(1, std::memory_order_release);
}

// ─────────────────────────────────────────────────────────────────────────────
// Video frame
// ─────────────────────────────────────────────────────────────────────────────

// Initialize FrameOutput with an externally-owned buffer (typically a
// SharedArrayBuffer from the renderer, wrapped in a Uint8Array view).
// After this call, the engine writes frames directly into that memory,
// giving the renderer zero-copy access.
JsonApi::Value InitFrameOutput(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    if (info.Length() < 3 || !info[0].IsTypedArray() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "initFrameOutput(view: Uint8Array, width: number, height: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    JsonApi::Uint8Array view = info[0].As<JsonApi::Uint8Array>();
    int width  = info[1].As<JsonApi::Number>().Int32Value();
    int height = info[2].As<JsonApi::Number>().Int32Value();

    uint8_t* ptr = view.Data();
    size_t bytes = view.ByteLength();

    const size_t required = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u * 2u + sizeof(int32_t);
    if (bytes < required) {
        JsonApi::RangeError::New(env, "initFrameOutput: buffer too small").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    // Stop the video thread before reconfiguring frameOutput. initializeExternal
    // calls FrameOutput::shutdown() internally, which frees/unmaps the backing
    // buffers; the video thread writes into a back-buffer pointer it captured
    // earlier in its tick, with no mutex (see videoThreadBody's header comment).
    // Reconfiguring underneath it corrupts whatever now owns those bytes —
    // STATUS_HEAP_CORRUPTION (0xC0000374) on the owned-vector path, an
    // ACCESS_VIOLATION on the mapped path. Same guard as InitVideoSharedMemory.
    stopVideoThread();
    frameOutput.initializeExternal(ptr, bytes, width, height);
    startVideoThread();

    JsonApi::Object obj = JsonApi::Object::New(env);
    obj.Set("width",       JsonApi::Number::New(env, frameOutput.getWidth()));
    obj.Set("height",      JsonApi::Number::New(env, frameOutput.getHeight()));
    obj.Set("bufferSize",  JsonApi::Number::New(env, frameOutput.getBufferSize()));
    obj.Set("indexOffset", JsonApi::Number::New(env, static_cast<double>(frameOutput.getIndexOffset())));
    return obj;
}

// Back the FrameOutput with a Windows named file mapping. Other processes that
// open the same name see the same physical pages — the basis for zero-copy
// delivery to the Electron main process / preload when this addon runs in a
// forked worker. Control region is 64 bytes; indexOffset = W*H*4*2.
//
// capacityWidth/capacityHeight (optional) size the SECTION, which is created
// once and never resized — width/height then move the live frame around
// inside it as previewResolutionScale changes. See FrameOutput.h for why a
// named section cannot be grown once a reader holds it open.
JsonApi::Value InitVideoSharedMemory(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    if (info.Length() < 3 || !info[0].IsString() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "initVideoSharedMemory(name: string, width: number, height: number"
                                     ", capacityWidth?: number, capacityHeight?: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    std::string name = info[0].As<JsonApi::String>().Utf8Value();
    int width  = info[1].As<JsonApi::Number>().Int32Value();
    int height = info[2].As<JsonApi::Number>().Int32Value();
    int capW   = (info.Length() > 3 && info[3].IsNumber()) ? info[3].As<JsonApi::Number>().Int32Value() : width;
    int capH   = (info.Length() > 4 && info[4].IsNumber()) ? info[4].As<JsonApi::Number>().Int32Value() : height;

    // Stop the video thread before reconfiguring frameOutput. Otherwise
    // FrameOutput::shutdown() (called from initSharedMemory) frees the
    // backing buffers while the video thread is still dereferencing them,
    // producing an ACCESS_VIOLATION. See the fix notes for details.
    stopVideoThread();

    const bool shmOk = frameOutput.initSharedMemory(name.c_str(), width, height, capW, capH);

    // Restart the video thread regardless of success — on failure it will
    // simply idle (frameOutput.isInitialized() == false).
    startVideoThread();

    if (!shmOk) {
        JsonApi::Error::New(env, "initSharedMemory failed").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    // The section's real size, not the live frame's — this is what the reader
    // must pass to MapViewOfFile so its view stays valid across every later
    // resolution change.
    const size_t totalSize = frameOutput.getRawBufferSize();
    // Bytes in ONE half of the section. The reader sizes its copy-destination
    // buffers by this, not by bufferSize, so they stay large enough when a
    // later resolution change grows the live frame.
    const size_t capacityBufferSize = static_cast<size_t>(capW) * static_cast<size_t>(capH) * 4u;

    JsonApi::Object obj = JsonApi::Object::New(env);
    obj.Set("name",        JsonApi::String::New(env, name));
    obj.Set("capacityBufferSize", JsonApi::Number::New(env, static_cast<double>(capacityBufferSize)));
    obj.Set("width",       JsonApi::Number::New(env, frameOutput.getWidth()));
    obj.Set("height",      JsonApi::Number::New(env, frameOutput.getHeight()));
    obj.Set("bufferSize",  JsonApi::Number::New(env, frameOutput.getBufferSize()));
    obj.Set("indexOffset", JsonApi::Number::New(env, static_cast<double>(frameOutput.getIndexOffset())));
    obj.Set("totalSize",   JsonApi::Number::New(env, static_cast<double>(totalSize)));
    return obj;
}

JsonApi::Value GetFrameBuffer(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    if (!frameOutput.isInitialized()) {
        JsonApi::Object obj = JsonApi::Object::New(env);
        obj.Set("width",  JsonApi::Number::New(env, 0));
        obj.Set("height", JsonApi::Number::New(env, 0));
        return obj;
    }

    JsonApi::ArrayBuffer ab = JsonApi::ArrayBuffer::New(
        env,
        frameOutput.getRawBuffer(),
        frameOutput.getRawBufferSize());

    JsonApi::Object obj = JsonApi::Object::New(env);
    obj.Set("buffer",      ab);
    obj.Set("width",       JsonApi::Number::New(env, frameOutput.getWidth()));
    obj.Set("height",      JsonApi::Number::New(env, frameOutput.getHeight()));
    obj.Set("bufferSize",  JsonApi::Number::New(env, frameOutput.getBufferSize()));
    obj.Set("indexOffset", JsonApi::Number::New(env, static_cast<double>(frameOutput.getIndexOffset())));
    return obj;
}

JsonApi::Value GetCurrentFrameRGBA(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    if (!frameOutput.isInitialized()) {
        JsonApi::Object obj = JsonApi::Object::New(env);
        obj.Set("width",  JsonApi::Number::New(env, 0));
        obj.Set("height", JsonApi::Number::New(env, 0));
        obj.Set("data",   JsonApi::Buffer<uint8_t>::New(env, 0));
        return obj;
    }

    const uint8_t* frame = frameOutput.getCurrentFrame();
    const size_t size = static_cast<size_t>(frameOutput.getBufferSize());

    // frameOutput's shm surface is native BGRA (see the [PreviewTickTiming]
    // stage-6 comment above) — the WebGL preview corrects it on the GPU, but
    // this RPC is named/contracted as RGBA and is not a per-tick hot path,
    // so it pays the swizzle here rather than leaking BGRA to whichever
    // caller eventually wires this up.
    auto out = JsonApi::Buffer<uint8_t>::New(env, size);
    uint8_t* dst = out.Data();
    for (size_t o = 0; o + 3 < size; o += 4) {
        dst[o + 0] = frame[o + 2]; // R ← B
        dst[o + 1] = frame[o + 1]; // G ← G
        dst[o + 2] = frame[o + 0]; // B ← R
        dst[o + 3] = frame[o + 3]; // A ← A
    }

    JsonApi::Object obj = JsonApi::Object::New(env);
    obj.Set("width",  JsonApi::Number::New(env, frameOutput.getWidth()));
    obj.Set("height", JsonApi::Number::New(env, frameOutput.getHeight()));
    obj.Set("data",   out);
    return obj;
}

JsonApi::Value GetCurrentFrame(const JsonApi::CallbackInfo& info)
{
    return GetCurrentFrameRGBA(info);
}

void SetVideoResolution(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "setVideoResolution(width: number, height: number)")
            .ThrowAsJavaScriptException();
        return;
    }

    int w = info[0].As<JsonApi::Number>().Int32Value();
    int h = info[1].As<JsonApi::Number>().Int32Value();

    if (w <= 0 || h <= 0 || w > 7680 || h > 4320) {
        JsonApi::RangeError::New(env, "Resolution must be 1x1 to 7680x4320")
            .ThrowAsJavaScriptException();
        return;
    }

    // Stop the video thread before reconfiguring frameOutput. FrameOutput::
    // initialize() calls shutdown() internally, which frees ownedData_ (a heap
    // std::vector) and unmaps any existing view; the video thread writes into a
    // back-buffer pointer it captured earlier in its tick, with no mutex (see
    // videoThreadBody's header comment). Freeing it underneath that write
    // smashes the heap and the process dies at the next allocation with
    // STATUS_HEAP_CORRUPTION (0xC0000374), typically inside an unrelated RPC.
    // Same guard InitVideoSharedMemory already carries.
    //
    // Both surfaces are reconfigured while the thread is joined, so it never
    // observes the frameOutput/compositor size pair mid-transition either.
    stopVideoThread();

    frameOutput.initialize(w, h);

    // [PreviewUnify] Reinitialize GPU compositor at new resolution
    if (g_previewCompositor && g_gpuDevice && g_gpuDevice->hasDevice()) {
        std::lock_guard<std::mutex> lock(g_previewCompositorMutex);
        g_previewCompositorReady = false;
        g_previewCompositor->shutdown();
        auto* device = g_gpuDevice->getDevice();
        auto* devCtx = g_gpuDevice->getContext();
        if (g_previewCompositor->init(device, devCtx, w, h)) {
            g_previewCompositorReady = true;
            g_previewCompositor->setReadbackPolicy(ReadbackPolicy::FastImmediate);
            g_previewDiag.readbackPolicyActive.store(0, std::memory_order_relaxed);
            std::fprintf(stderr, "[PreviewUnify] Compositor reinitialized %dx%d readback=FastImmediate\n", w, h);
        } else {
            std::fprintf(stderr, "[PreviewUnify] WARNING: Compositor reinit failed %dx%d\n", w, h);
        }
    }

    startVideoThread();

    std::cout << "[Bridge] video.setResolution " << w << "x" << h << "\n" << std::flush;
}

// ─────────────────────────────────────────────────────────────────────────────
// Stats
// ─────────────────────────────────────────────────────────────────────────────

JsonApi::Value GetSyncStats(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    JsonApi::Object obj = JsonApi::Object::New(env);

    StatsSnapshot snap;
    {
        std::lock_guard<std::mutex> lock(statsMutex);
        snap = statsSnapshot;
    }

    obj.Set("avgDriftMs",   JsonApi::Number::New(env, snap.avgDriftMs));
    obj.Set("maxDriftMs",   JsonApi::Number::New(env, snap.maxDriftMs));
    obj.Set("frameDrops",   JsonApi::Number::New(env, snap.frameDrops));
    obj.Set("cacheHitRate", JsonApi::Number::New(env, snap.cacheHitRate));
    return obj;
}

// ─────────────────────────────────────────────────────────────────────────────
// Phase 1 — Project management
// ─────────────────────────────────────────────────────────────────────────────

// Builds per-track effect chain JSON keyed by trackId string.
// Only includes chains that have at least one non-IO node.
static nlohmann::json buildEffectChainsJSON(MixEngine& mix, const Timeline& timeline)
{
    nlohmann::json chains = nlohmann::json::object();
    for (const auto* t : timeline.getAllTracks()) {
        nlohmann::json chainJson = mix.getEffectChainJSON(t->id);
        if (chainJson.contains("nodes") && !chainJson["nodes"].empty())
            chains[std::to_string(t->id)] = chainJson;
    }
    return chains;
}

JsonApi::Value Project_Create(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_projectManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsString() || !info[1].IsString()) {
        JsonApi::TypeError::New(env, "project_create(dir: string, name: string, videoSettings?: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    std::string dir  = info[0].As<JsonApi::String>().Utf8Value();
    std::string name = info[1].As<JsonApi::String>().Utf8Value();

    // Welcome screen New Project dialog (renderer/main only — this is the one
    // place that dialog reaches the engine). Falls back to XLETH's standing
    // default (1920x1080/30fps/16:9) for every field it doesn't send.
    int width = 1920, height = 1080;
    double fps = 30.0;
    std::string aspectRatio = "16:9";
    if (info.Length() >= 3 && info[2].IsObject()) {
        JsonApi::Object vs = info[2].As<JsonApi::Object>();
        if (vs.Has("width")  && vs.Get("width").IsNumber())  width  = vs.Get("width").As<JsonApi::Number>().Int32Value();
        if (vs.Has("height") && vs.Get("height").IsNumber()) height = vs.Get("height").As<JsonApi::Number>().Int32Value();
        if (vs.Has("fps")    && vs.Get("fps").IsNumber())    fps    = vs.Get("fps").As<JsonApi::Number>().DoubleValue();
        if (vs.Has("aspectRatio") && vs.Get("aspectRatio").IsString())
            aspectRatio = vs.Get("aspectRatio").As<JsonApi::String>().Utf8Value();
    }

    BridgeCallLog log("project.create");

    restoreAndClearClipControlEdit();
    restoreAndClearColorGradeEdits();
    bool ok = g_projectManager->createProject(dir, name, width, height, fps, aspectRatio);
    if (ok) syncSlotBakeCacheDir();
    log.done(ok ? "true" : "false");
    return JsonApi::Boolean::New(env, ok);
}

// ─── Motion view UI state (design R19, 2.3) ──────────────────────────────────
// Opaque renderer-owned JSON saved in project.json under "motionView" (schema
// v9): expanded rows, per-view heights / scroll, header width, graph on/off,
// last view. NOT undoable and NOT dirtying (like masterVolume): the renderer
// pushes it with project_setMotionViewState and it rides every save. Null =
// none (nothing written). Replaced on every successful project_load (null when
// the project has none) and cleared by project_newBlank, so a project never
// inherits the previous one's state. Message (RPC) thread only.
// (g_motionViewState itself is declared with the Lens/Roam snapshot globals,
// so Shutdown can clear it.)
static constexpr std::size_t kMaxMotionViewStateBytes = 256 * 1024;

static bool motionViewStateFinite(const nlohmann::json& v) {
    if (v.is_number_float()) return std::isfinite(v.get<double>());
    if (v.is_array() || v.is_object()) {
        for (const auto& e : v) if (!motionViewStateFinite(e)) return false;
    }
    return true;
}

// project_getMotionViewState() -> object | null
JsonApi::Value Project_GetMotionViewState(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (!g_motionViewState.is_object()) return env.Null();
    return opaqueJsonToValue(env, g_motionViewState);
}

// project_setMotionViewState(state: object | null) -> true
// STRICT: anything but a plain object or null throws, and so does an object
// whose JSON is over 256 KB or that holds a non-finite number. An empty object
// is stored as null (nothing to save). Not undoable, does not dirty the project.
JsonApi::Value Project_SetMotionViewState(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const char* sig = "project_setMotionViewState(state: object | null)";
    if (info.Length() < 1 || (!info[0].IsNull() && (!info[0].IsObject() || info[0].IsArray()))) {
        JsonApi::TypeError::New(env, sig).ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info[0].IsNull()) {
        g_motionViewState = nullptr;
        return JsonApi::Boolean::New(env, true);
    }
    nlohmann::json state = valueToJson(info[0]);
    // nlohmann writes a non-finite double as null on dump: refuse it rather
    // than save something that does not read back as it was sent.
    if (!motionViewStateFinite(state)) {
        JsonApi::TypeError::New(env, std::string(sig) + ": every number must be finite").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const std::size_t bytes = state.dump().size();
    if (bytes > kMaxMotionViewStateBytes) {
        JsonApi::TypeError::New(env, std::string(sig) + ": state is " + std::to_string(bytes)
            + " bytes (at most " + std::to_string(kMaxMotionViewStateBytes) + ")").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (state.empty()) g_motionViewState = nullptr;
    else               g_motionViewState = std::move(state);
    return JsonApi::Boolean::New(env, true);
}

JsonApi::Value Project_Save(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_projectManager || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("project.save");
    // A transient preview is intentionally not serializable. Autosave retries
    // on its next interval after the pointer gesture commits or cancels.
    if (!g_clipControlEdits.empty()) {
        log.done("deferred: clip control edit active");
        return JsonApi::Boolean::New(env, false);
    }
    // A Color Grade drag still in flight is saved as its pre-drag value.
    const ColorGradeEditsSuspended gradeDragsSuspended;
    nlohmann::json effectChains, masterChain;
    float masterVolume = 1.0f;
    if (audioEngine) {
        auto& mix   = audioEngine->getMixEngine();
        effectChains = buildEffectChainsJSON(mix, *g_timeline);
        masterChain  = mix.getMasterEffectChainJSON();
        masterVolume = mix.getMasterVolume();
    }
    // Sample Sandbox workspace (SB-6). Not Timeline content, so — like
    // masterVolume — it has to be handed to ProjectManager explicitly or the
    // hand-copied project.json key whitelist drops it.
    nlohmann::json sandboxWorkspace = nlohmann::json::object();
    if (g_sandboxCore) sandboxWorkspace = g_sandboxCore->toJson();
    sandboxWorkspace["pitchTracks"] = buildSandboxPitchTracksJson();
    bool ok = g_projectManager->saveProject(*g_timeline, effectChains, masterChain, masterVolume,
                                            sandboxWorkspace, g_motionViewState);
    if (ok && g_undoManager) g_undoManager->markSavepoint();
    log.done(ok ? "true" : "false");
    return JsonApi::Boolean::New(env, ok);
}

JsonApi::Value Project_SaveAs(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_projectManager || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsString() || !info[1].IsString()) {
        JsonApi::TypeError::New(env, "project_saveAs(dir: string, name: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    std::string dir  = info[0].As<JsonApi::String>().Utf8Value();
    std::string name = info[1].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("project.saveAs");
    if (!g_clipControlEdits.empty()) {
        log.done("deferred: clip control edit active");
        return JsonApi::Boolean::New(env, false);
    }
    // A Color Grade drag still in flight is saved as its pre-drag value.
    const ColorGradeEditsSuspended gradeDragsSuspended;
    nlohmann::json effectChains, masterChain;
    float masterVolume = 1.0f;
    if (audioEngine) {
        auto& mix   = audioEngine->getMixEngine();
        effectChains = buildEffectChainsJSON(mix, *g_timeline);
        masterChain  = mix.getMasterEffectChainJSON();
        masterVolume = mix.getMasterVolume();
    }
    nlohmann::json sandboxWorkspace = nlohmann::json::object();
    if (g_sandboxCore) sandboxWorkspace = g_sandboxCore->toJson();
    sandboxWorkspace["pitchTracks"] = buildSandboxPitchTracksJson();
    // The first save moves the project out of its temp folder. Running proxy jobs
    // write there, so they are dropped and queued again for the project folder.
    const bool firstSave = !g_projectManager->hasProjectDir();
    if (firstSave && g_proxyManager) g_proxyManager->cancelAll();
    bool ok = false;
    {
        // The video thread reads the project folder and the paths rewritten here.
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        ok = g_projectManager->saveProjectAs(dir, name, *g_timeline, effectChains, masterChain,
                                             masterVolume, sandboxWorkspace, g_motionViewState);
        if (firstSave) {
            if (ok) g_projectManager->relocateUnsavedPaths(*g_timeline);
            g_posterEnqueued.clear();
            g_proxyEnqueuedRegions.clear();
            g_thumbnailEnqueued.clear();
            g_sourcePreviewEnqueued.clear();
            if (g_proxyManager) g_proxyManager->resume();
        }
    }
    if (firstSave) {
        // The dropped poster jobs would never release a preview waiting for them.
        if (g_posterPrepassActive.load(std::memory_order_relaxed)) PosterPrepass_Skip(info);
        enqueueAllRegionProxies();
        g_previewDirty = true;
    }
    if (ok) syncSlotBakeCacheDir();
    if (ok && g_undoManager) g_undoManager->markSavepoint();
    log.done(ok ? "true" : "false");
    return JsonApi::Boolean::New(env, ok);
}

JsonApi::Value Project_HasProjectDir(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_projectManager) return JsonApi::Boolean::New(env, false);
    return JsonApi::Boolean::New(env, g_projectManager->hasProjectDir());
}

// project_isDirty() → bool. True when there are edits past the last savepoint.
JsonApi::Value Project_IsDirty(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_undoManager) return JsonApi::Boolean::New(env, false);
    return JsonApi::Boolean::New(env, g_undoManager->isDirty());
}

// project_isExportRunning() → bool
JsonApi::Value Project_IsExportRunning(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    const bool running = g_videoRenderer && g_videoRenderer->isRunning();
    return JsonApi::Boolean::New(env, running);
}

// project_newBlank() → { ok: bool, error?: string }
// In-memory full reset: stops transport, joins proxy pool, tears down effect
// chains, clears the Timeline (object identity preserved), clears undo,
// closes decoders and frame caches, and resets ProjectManager metadata.
JsonApi::Value Project_NewBlank(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    auto ret = JsonApi::Object::New(env);

    if (!isInitialised() || !g_projectManager || !g_timeline) {
        ret.Set("ok", JsonApi::Boolean::New(env, false));
        ret.Set("error", JsonApi::String::New(env, "Engine not initialised"));
        return ret;
    }

    // Guard: refuse to reset while an export is in flight.
    if (g_videoRenderer && g_videoRenderer->isRunning()) {
        ret.Set("ok", JsonApi::Boolean::New(env, false));
        ret.Set("error", JsonApi::String::New(env, "Export in progress"));
        return ret;
    }

    BridgeCallLog log("project.newBlank");
    restoreAndClearClipControlEdit();
    restoreAndClearColorGradeEdits();

    // 1. Stop playback (Transport::stop rewinds position to 0) and silence
    //    any sustained sampler voices so there is no audible carry-over.
    if (audioEngine) {
        audioEngine->getTransport().stop();
        audioEngine->getMixEngine().silenceAllSamplers();
    }

    // 2. Abandon the closing project's proxy jobs, as project_load does. Never
    //    replace the ProxyManager object: the video thread uses the pointer
    //    without a lock.
    if (g_proxyManager) g_proxyManager->cancelAll();

    // 2b. Purge-on-close for the project being closed (no-op unless the setting
    //     is on). Before step 4: the registry reads the still-loaded timeline.
    purgeClosingProject(g_projectManager->getProjectDir(), "new project");

    // 3. Close plugin editors, destroy all effect chains, clear the
    //    region→sample map so nothing references stale regions.
    if (audioEngine) {
        auto& mix = audioEngine->getMixEngine();
        mix.closeAllPluginEditors();
        mix.destroyAllEffectChains();
        mix.clearRegionToSampleMap();
        g_regionAudioOrigin.clear();
        // The loudness meter integrates over programme material; carrying the
        // old project's measurement into a blank one would be meaningless.
        mix.resetMasterLoudness();
    }

    int newProjectGlobalStretchMethod = static_cast<int>(StretchMethod::PSOLA);
    if (info.Length() > 0 && info[0].IsNumber()) {
        newProjectGlobalStretchMethod = info[0].As<JsonApi::Number>().Int32Value();
    }

    // 4. Clear the Timeline in place — preserves object identity so
    //    MixEngine / SyncManager / UI references remain valid.
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_timeline->clear();
        g_timeline->setGlobalStretchMethod(newProjectGlobalStretchMethod);
        if (g_proxyManager) g_proxyManager->resume();
    }
    publishLensRoamSnapshot("new project");
    resetColorGradeState();
    publishColorGradeSnapshot();

    // 5. Clear undo/redo history. markSavepoint at the end so the empty
    //    project starts out "clean".
    if (g_undoManager) g_undoManager->clear();

    // 5b. Clear the Sample Sandbox workspace. It is per-project state (SB-6
    //     persists it in project.json), so a blank project must not inherit the
    //     previous one's layers — the same reason step 5 clears undo. Published
    //     buffers go first: they are keyed by layer id, and the ids are about
    //     to be handed out again from 1.
    if (g_sandboxCore) {
        if (g_sandboxRenderer) {
            for (const auto& l : g_sandboxCore->layers()) g_sandboxRenderer->unpublish(l.id);
            g_sandboxRenderer->clearCache();
            if (g_sandboxSpectrogram) g_sandboxSpectrogram->clearCache();
            if (g_sandboxPitchTrack) g_sandboxPitchTrack->clearCache();
        }
        g_sandboxCore->clear();
    }

    // 5c. Release the closed project's decoded audio and waveform peaks, same as
    //     project_load. After the timeline, region map, undo history and sandbox
    //     above: they are everything that could map a sample id back to a bank
    //     buffer. A block still playing one keeps it alive through its bank pin.
    if (sampleBank) unloadBankSamples(sampleBank->liveIds());

    // 6. Drop decoders, video events, frame caches. Must happen under
    //    syncEventsMutex so the video thread never sees a dangling pointer.
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        if (syncManager) syncManager->clearEvents();
        // New project → re-attempt poster + proxy self-heal for its sources.
        g_posterEnqueued.clear();
        g_proxyEnqueuedRegions.clear();
        g_thumbnailEnqueued.clear();
        g_sourcePreviewEnqueued.clear();
        g_unopenableProxyPaths.clear();
        g_genFailCount.clear();
        g_genDisabled.clear();
        if (frameCache) frameCache->clear();
    }

    // 7. FrameServer (fast-frame decoder pool for SamplePicker).
    if (g_frameServer) g_frameServer->closeAll();

    // 8. GPU preview pipeline state.
    {
        std::lock_guard<std::mutex> lock(g_previewCompositorMutex);
        if (g_previewRenderCache)   g_previewRenderCache->clear();
        if (g_previewRenderDecoder) g_previewRenderDecoder->closeAll();
    }

    // 9. Rewire MixEngine to the (now-empty) timeline, sync transport BPM,
    //    rebuild samplers so the empty track list is reflected.
    if (audioEngine) {
        auto& mix = audioEngine->getMixEngine();
        mix.setTimeline(g_timeline.get());
        auto* ae = audioEngine.get();
        g_timeline->setClipCacheInvalidator([ae](int clipId, const char* tag) {
            if (ae) ae->getMixEngine().invalidateClipCache(clipId, tag);
        });
        audioEngine->getTransport().setBPM(g_timeline->getBPM());
        // Push the loaded project's loop region into the live transport trap.
        syncTransportLoopFromTimeline();
        syncClipFadeToMixEngine();
        mix.setGlobalStretchMethod(g_timeline->getGlobalStretchMethod());
        mix.rebuildAllSamplers();
        audioEngine->refreshLivePresentationLatency();
    }

    // 10. Reset ProjectManager (project dir / name / timestamps).
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);   // the video thread reads the folder
        g_projectManager->resetToBlank();
    }
    deleteClosedUnsavedDirs();
    g_motionViewState = nullptr;   // Motion view UI state belongs to the closed project
    syncSlotBakeCacheDir();   // no dir → bake cache goes memory-only

    // 11. Savepoint on the blank state — isDirty() must return false now.
    if (g_undoManager) g_undoManager->markSavepoint();

    // 12. Request a preview repaint so any stale frame is cleared. The events
    //     dropped in step 6 must be rebuilt first, or the repaint is gated off by
    //     the video tick's empty-events check and the dirty flag is wasted.
    g_videoEventsDirty.store(true, std::memory_order_release);
    g_previewDirty.store(true);

    log.done("true");
    ret.Set("ok", JsonApi::Boolean::New(env, true));
    return ret;
}

JsonApi::Value Project_Load(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_projectManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsString()) {
        JsonApi::TypeError::New(env, "project_load(dir: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    std::string dir = info[0].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("project.load");

    // Where a load's time goes, printed as ONE line at the end. Project load is
    // the longest thing the message thread ever does in one call; without this
    // the only way to find a slow stage was to read timestamps off the log.
    using LoadClock = std::chrono::steady_clock;
    const auto loadStart = LoadClock::now();
    auto stageStart = loadStart;
    std::string stageReport;
    auto endStage = [&](const char* name) {
        const auto now = LoadClock::now();
        const double ms = std::chrono::duration<double, std::milli>(now - stageStart).count();
        stageStart = now;
        char buf[64];
        std::snprintf(buf, sizeof buf, "%s%s=%.0fms", stageReport.empty() ? "" : " ", name, ms);
        stageReport += buf;
    };

    restoreAndClearClipControlEdit();
    restoreAndClearColorGradeEdits();
    // loadProject() re-points ProjectManager at `dir`; remember the project being
    // closed so purge-on-close (below) still finds its folder.
    const std::string closingDir = g_projectManager->getProjectDir();
    auto loaded = g_projectManager->loadProject(dir);
    endStage("parse");
    if (!loaded) {
        log.done("false");
        return JsonApi::Boolean::New(env, false);
    }
    // Motion view UI state: the loaded project's, or none. Never the previous
    // project's (a failed load above keeps the still-open project's state).
    g_motionViewState = g_projectManager->getLoadedMotionViewState().is_object()
        ? g_projectManager->getLoadedMotionViewState() : nlohmann::json();
    // Before the samplers are rebuilt below: a slot whose bake file survived in
    // the project's cache folder is then a disk HIT and costs no DSP, and one
    // whose file was deleted rebakes without anyone having to ask.
    syncSlotBakeCacheDir();

    // Close all plugin editor windows from the previous project before
    // replacing the timeline — editors hold AudioProcessor* references that
    // will be dangling once the old chains are torn down.
    //
    // Then actually tear the old chains down. Without this, effect chains from
    // the previously-open project leak into the newly-loaded one: the restore
    // pass below only *adds* chains present in the new project.json, so any
    // chain the new project doesn't mention silently keeps playing the old
    // project's plugins. The master chain is the visible case — it is written
    // only when non-empty, so loading a project with a clean master left the
    // previous project's master effects in place, making master look global.
    // Runs on the message thread (N-API call), same as project_newBlank's
    // teardown, so the JUCE graph rebuild is synchronous — see the export
    // teardown bug for why off-message-thread rebuilds never complete.
    if (audioEngine) {
        auto& mix = audioEngine->getMixEngine();
        mix.closeAllPluginEditors();
        mix.destroyAllEffectChains();
        // Same reason as project_newBlank: the loudness meter's integrated /
        // LRA / true-peak numbers belong to the project being closed, not the
        // one being opened.
        mix.resetMasterLoudness();
    }

    // Abandon the previous project's proxy/poster jobs BEFORE the timeline swap.
    // Results are keyed by region/source id, and ids restart per project, so a
    // job still running for the old project (a multi-minute whole-source encode
    // or codec migration) would otherwise publish into whichever NEW source or
    // region happens to reuse its id. cancelAll() interrupts running transcodes
    // within a frame (partial .tmp deleted) and keeps the ProxyManager object —
    // the video thread drains through g_proxyManager without a lock.
    if (g_proxyManager) g_proxyManager->cancelAll();

    // Purge-on-close for the project being replaced. Only reached once the new
    // project has loaded, so a failed open never strips the project the user is
    // still in; still before the timeline swap, which the registry needs. Skipped
    // when "opening" the folder that is already open.
    if (!xleth::project::isSameFolder(closingDir, dir))
        purgeClosingProject(closingDir, "open another project");

    {
        // The whole timeline is replaced: every map the video thread reads is
        // torn down and rebuilt by this one assignment.
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        *g_timeline = std::move(*loaded);
        if (g_proxyManager) g_proxyManager->resume();
    }
    publishLensRoamSnapshot("project load");
    resetColorGradeState();
    publishColorGradeSnapshot();
    if (g_undoManager) g_undoManager->clear();

    // Re-wire MixEngine and sync transport BPM
    if (audioEngine) {
        auto& mix = audioEngine->getMixEngine();
        mix.setTimeline(g_timeline.get());
        // Re-register the cache-invalidation hook: the move-assign above
        // overwrote Timeline's m_clipCacheInvalidator with the loaded
        // project's (empty) one.
        auto* ae = audioEngine.get();
        g_timeline->setClipCacheInvalidator([ae](int clipId, const char* tag) {
            if (ae) ae->getMixEngine().invalidateClipCache(clipId, tag);
        });
        audioEngine->getTransport().setBPM(g_timeline->getBPM());
        // Push the loaded project's loop region into the live transport trap.
        syncTransportLoopFromTimeline();
        syncClipFadeToMixEngine();
        mix.setGlobalStretchMethod(g_timeline->getGlobalStretchMethod());

        // Option A fix: rebuild regionToSampleMap_ from the loaded project before
        // calling refreshAllClipCaches(). Without this, invalidateClipCache() silently
        // skips submitJob for every clip because the map is empty (or has stale entries
        // from a previously-open project). We clear first to discard stale entries, then
        // decode each region's audio — swap-aware, same logic as audio_loadRegionAudio.
        mix.clearRegionToSampleMap();
        g_regionAudioOrigin.clear();
        // Everything the bank holds belongs to the project being replaced: its
        // regions, layers and sandbox sources, and the samples only its undo
        // history could map back (swaps, bakes), which was cleared above.
        // Without this every load kept the previous project's decoded audio.
        if (sampleBank) unloadBankSamples(sampleBank->liveIds());
        endStage("teardown");
        if (sampleBank) {
            const double engineRate = g_timeline->getSampleRate();

            // Three passes. The decodes (the slow part: one FFmpeg open + seek +
            // decode per region, ~25 ms each) are independent of each other, so
            // pass 2 runs them concurrently. Passes 1 and 3 stay on this thread
            // and in region order, so the bank ids and the region → sample map
            // come out exactly as the old one-region-at-a-time loop built them.
            struct SlotJob   { int slotIndex = 0; int request = -1; std::string path; };
            struct RegionJob { int regionId = -1; int request = -1; RegionAudioOrigin origin; std::vector<SlotJob> slots; };
            std::vector<RegionJob> regionJobs;
            std::vector<SampleBank::SourceRequest> requests;

            // A region's own audio is decoded at the rate audio_loadRegionAudio
            // uses (the running engine's), not the project's nominal rate: that
            // is the buffer the app has always ended up playing and exporting
            // from, because the timeline UI re-requested every region through
            // that call as soon as it mounted. Decoding to it here is what lets
            // that request be answered from the bank instead of decoded again.
            // Layer files (below) keep the project rate, as before.
            const double regionRate = audioEngine->getSampleRate() > 0.0
                                    ? audioEngine->getSampleRate() : engineRate;

            // Pass 1: what does each region need decoded?
            for (SampleRegion* region : g_timeline->getAllRegionsMutable()) {
                if (!region) continue;

                // Migration: projects saved before swappedAudioDurationSec existed
                // have hasSwappedAudio=true but the field at 0. Probe the file once
                // and fill it in so the UI clip-resize cap can extend past video-end.
                if (region->hasSwappedAudio && !region->swappedAudioPath.empty()
                    && region->swappedAudioDurationSec == 0.0) {
                    const auto probed = probeAudioInfo(region->swappedAudioPath);
                    if (probed.duration > 0.0) {
                        region->swappedAudioDurationSec = probed.duration;
                    } else {
                        std::fprintf(stderr,
                            "[project_load] swap-audio probe failed for region %d "
                            "(swappedAudioPath='%s') — keeping video-cap behavior\n",
                            region->id, region->swappedAudioPath.c_str());
                    }
                }

                // Swap-aware: the whole swapped file, else the region's range of
                // its source (regionAudioOriginFor — shared with audio_loadRegionAudio).
                RegionAudioOrigin origin;
                if (!regionAudioOriginFor(*region, regionRate, origin)) continue;

                RegionJob job;
                job.regionId = region->id;
                job.origin   = origin;
                job.request  = static_cast<int>(requests.size());
                {
                    SampleBank::SourceRequest req;
                    req.filePath       = origin.path;
                    req.startTimeSec   = origin.startTimeSec;
                    req.endTimeSec     = origin.endTimeSec;
                    req.toContainerEnd = origin.toContainerEnd;
                    req.sampleRate     = origin.sampleRate;
                    requests.push_back(std::move(req));
                }

                // Layers 1..7 carry their own file in the project's slots/ dir.
                // Slot 0 needs nothing here — it plays the region audio decoded
                // for the request above. Queued right after their region so the
                // bank ids keep the old order (region, its layers, next region).
                for (int si = 1; si < region->slotCount(); ++si) {
                    const std::string& slotPath = region->slot(si).audioFilePath;
                    if (slotPath.empty()) continue;
                    const auto probed = probeAudioInfo(slotPath);
                    const double slotEnd = probed.duration > 0.0 ? probed.duration : 3600.0;
                    SlotJob slot;
                    slot.slotIndex = si;
                    slot.request   = static_cast<int>(requests.size());
                    slot.path      = slotPath;
                    {
                        SampleBank::SourceRequest req;
                        req.filePath     = slotPath;
                        req.startTimeSec = 0.0;
                        req.endTimeSec   = slotEnd;
                        requests.push_back(std::move(req));
                    }
                    job.slots.push_back(std::move(slot));
                }
                regionJobs.push_back(std::move(job));
            }

            // Pass 2: decode everything at once; ids are assigned in request order.
            const std::vector<int> sampleIds = sampleBank->loadSamplesFromSources(
                requests, engineRate, /*logEachSuccess=*/false);

            // Pass 3: wire the results up, in region order.
            int regionsMapped = 0, regionsFailed = 0, slotsMapped = 0, slotsFailed = 0;
            for (const RegionJob& job : regionJobs) {
                const int sid = sampleIds[static_cast<size_t>(job.request)];
                if (sid >= 0) {
                    mix.mapRegionToSample(job.regionId, sid);
                    RegionAudioOrigin origin = job.origin;
                    origin.sampleId = sid;
                    g_regionAudioOrigin[job.regionId] = std::move(origin);
                    ++regionsMapped;
                } else {
                    ++regionsFailed;
                }

                // A slot whose file went missing stays silent rather than
                // failing the whole load.
                mix.unmapAllRegionSlots(job.regionId);
                for (const SlotJob& slot : job.slots) {
                    const int slotSid = sampleIds[static_cast<size_t>(slot.request)];
                    if (slotSid < 0) {
                        std::fprintf(stderr,
                            "[project_load] region %d slot %d: failed to decode '%s' "
                            "— layer will be silent\n",
                            job.regionId, slot.slotIndex, slot.path.c_str());
                        ++slotsFailed;
                        continue;
                    }
                    triggerMipmapGeneration(slotSid, slot.path, /*saveXlpeak=*/true);
                    mix.mapRegionSlotToSample(job.regionId, slot.slotIndex, slotSid);
                    ++slotsMapped;
                }
            }
            std::cout << "[Project] Region audio: " << regionsMapped << " region(s) + "
                      << slotsMapped << " layer file(s) decoded";
            if (regionsFailed + slotsFailed > 0)
                std::cout << ", " << regionsFailed << " region(s) and " << slotsFailed
                          << " layer file(s) FAILED (see warnings above)";
            std::cout << "\n" << std::flush;
        }
        endStage("regionAudio");

        mix.rebuildAllSamplers();
        endStage("samplers");
        refreshAllClipCaches();
        endStage("clipCaches");

        // Restore effect chains from project.json (absent in older projects — graceful no-op)
        {
            const auto& chains = g_projectManager->getLoadedEffectChains();
            if (chains.is_object()) {
                for (auto it = chains.begin(); it != chains.end(); ++it) {
                    try { mix.loadEffectChainFromJSON(std::stoi(it.key()), it.value()); }
                    catch (...) {}
                }
            }
            const auto& masterChain = g_projectManager->getLoadedMasterEffectChain();
            if (masterChain.is_object() && !masterChain.is_null())
                mix.loadMasterEffectChainFromJSON(masterChain);
            // Master fader gain — defaults to 1.0 for projects saved before it
            // was persisted, so this always lands on a definite value rather
            // than inheriting the previous project's level.
            mix.setMasterVolume(g_projectManager->getLoadedMasterVolume());
        }
        audioEngine->refreshLivePresentationLatency();
        endStage("effectChains");
    }

    // ── Sample Sandbox workspace (SB-6) ──────────────────────────────────────
    // Restored AFTER the region audio rebuild above, because it goes through
    // the same SampleBank and wants the bank in its post-load state before it
    // starts adding to it.
    //
    // Three steps, and the order is load-bearing:
    //   1. fromJson rebuilds every layer, op-stack, mix param and DURABLE
    //      source reference. It reads sourceBufferId back verbatim, which is a
    //      STALE id here — SampleBank ids are minted fresh on every load, so
    //      that number names the PREVIOUS project's audio.
    //   2. unbindAllSources() drops those ids to -1. Skipping it is the whole
    //      bug class this exists to prevent: a layer would render, and a swap
    //      would publish, entirely the wrong sample.
    //   3. Each layer's durable reference is re-resolved into a NEW bank id.
    //      A layer with no durable reference (opened over an in-memory asset,
    //      e.g. a composite bake) stays unbound — its op-stack is intact and
    //      the UI shows it as needing a source, which is honest. It is the
    //      audio binding that could not be recovered, never the edit.
    //
    // Rebuilt WITHOUT the UndoManager: raw SandboxCore mutators, exactly as
    // SandboxCore.h's mutation-discipline note prescribes for project load, so
    // opening a project does not push a hundred undo steps. g_undoManager was
    // cleared at the top of this function in any case.
    if (g_sandboxCore) {
        if (g_sandboxRenderer) {
            // The previous project's published buffers name layer ids this
            // project is about to reuse. Drop them before anything can read one.
            for (const auto& l : g_sandboxCore->layers()) g_sandboxRenderer->unpublish(l.id);
            g_sandboxRenderer->clearCache();
            if (g_sandboxSpectrogram) g_sandboxSpectrogram->clearCache();
            if (g_sandboxPitchTrack) g_sandboxPitchTrack->clearCache();
        }
        g_sandboxCore->clear();

        const auto& ws = g_projectManager->getLoadedSandboxWorkspace();
        int wsVersion = 0, wsSkippedOps = 0;
        if (ws.is_object() && ws.contains("layers")) {
            g_sandboxCore->fromJson(ws, &wsVersion, &wsSkippedOps);
            g_sandboxCore->unbindAllSources();

            int rebound = 0, unresolved = 0;
            if (sampleBank && audioEngine) {
                const double engineRate = audioEngine->getSampleRate();
                for (const auto& l : g_sandboxCore->layers()) {
                    if (!l.hasDurableSource()) { ++unresolved; continue; }
                    const int sid = sampleBank->loadSampleFromSource(
                        l.sourceFilePath, l.sourceStartTime, l.sourceEndTime, engineRate);
                    if (sid < 0) {
                        std::fprintf(stderr,
                            "[project_load] sandbox layer %d: could not decode '%s' "
                            "— layer reloads unbound\n", l.id, l.sourceFilePath.c_str());
                        ++unresolved;
                        continue;
                    }
                    const double rate = sampleBank->getSampleBufferRate(sid);
                    g_sandboxCore->setLayerSource(l.id, sid, rate > 0.0 ? rate : engineRate);
                    ++rebound;
                }
            }

            // ── Pitch-track cache (AUTOTUNE detection pass) ──────────────────
            // Persisted keyed by layerId (buildSandboxPitchTracksJson, so it
            // round-trips through fromJson above); re-key each entry to the
            // sourceBufferId the rebind loop just minted and prime the
            // analyzer's cache directly, so reopening this session does not
            // re-run NSDF analysis. A layer that stayed unbound (unresolved
            // above) has no current sourceBufferId to prime against and is
            // skipped — its next analysis simply recomputes when requested.
            if (g_sandboxPitchTrack) {
                if (auto pt = ws.find("pitchTracks"); pt != ws.end() && pt->is_object()) {
                    if (auto tracks = pt->find("tracks"); tracks != pt->end() && tracks->is_array()) {
                        for (const auto& entry : *tracks) {
                            if (!entry.is_object()) continue;
                            const int layerId = entry.value("layerId", -1);
                            const xleth::sandbox::SandboxLayer* layer = g_sandboxCore->findLayer(layerId);
                            if (!layer || layer->sourceBufferId < 0) continue;
                            auto trackIt = entry.find("track");
                            if (trackIt == entry.end()) continue;
                            xleth::dsp::PitchTrackResult restored =
                                xleth::dsp::PitchTrackResult::fromJson(*trackIt);
                            if (restored.valid())
                                g_sandboxPitchTrack->primeCache(layer->sourceBufferId, std::move(restored));
                        }
                    }
                }
            }

            std::cout << "[Project] Sandbox workspace restored: "
                      << g_sandboxCore->layerCount() << " layer(s), "
                      << rebound << " rebound, " << unresolved << " unresolved"
                      << (wsSkippedOps > 0 ? ", " + std::to_string(wsSkippedOps) + " op(s) skipped" : "")
                      << " (sandboxStackVersion " << wsVersion << ")\n";
        }
    }

    // Drop any stale decoders/events from before the load. Nothing is opened
    // for the loaded project's sources here: the preview decoder opens each
    // file the first time a cell asks for it.
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        if (syncManager) syncManager->clearEvents();
        // The per-session generation guards are keyed by ids that the loaded
        // project reuses — same reset as project_newBlank.
        g_posterEnqueued.clear();
        g_proxyEnqueuedRegions.clear();
        g_thumbnailEnqueued.clear();
        g_sourcePreviewEnqueued.clear();
        g_unopenableProxyPaths.clear();
        g_genFailCount.clear();
        g_genDisabled.clear();
        if (frameCache) frameCache->clear();
    }
    // The loaded project's events have to be rebuilt before the preview can draw
    // anything at all. Without this a just-opened project shows a blank preview,
    // and — because the video tick's empty-events check sits downstream of
    // g_previewDirty — every parameter edit made before the first play is
    // silently dropped rather than refreshing the preview.
    g_videoEventsDirty.store(true, std::memory_order_release);

    // [PreviewUnify] Clear GPU render pipeline state on project load
    {
        std::lock_guard<std::mutex> lock(g_previewCompositorMutex);
        if (g_previewRenderCache)   g_previewRenderCache->clear();
        if (g_previewRenderDecoder) g_previewRenderDecoder->closeAll();
    }
    deleteClosedUnsavedDirs();

    auto sources = g_timeline->getAllSources();

    // Partial outputs of generations interrupted last time (app killed, crash)
    // are never referenced — every artifact is written as <name>.tmp and only
    // renamed into place when complete — but they can be gigabytes. Sweep them,
    // silently and without asking, before anything new starts writing (a .tmp a
    // live writer holds open is skipped automatically). The interrupted proxy is
    // simply rebuilt below. Runs on every open, whatever the purge setting.
    if (g_projectManager && g_timeline) {
        using namespace xleth::project;
        const RegenResult swept = sweepPartialFiles(
            RegenLayout::forProjectDir(g_projectManager->getProjectDir()), *g_timeline);
        if (swept.removed.total.files > 0)
            std::cout << "[Project] swept " << swept.removed.total.files
                      << " interrupted partial file(s) (.tmp), freed "
                      << formatByteCount(swept.removed.total.bytes) << "\n";
    }

    // Proactively transcode every region's preview proxy now that the timeline
    // is fully populated, rather than waiting for the first Play to hit each
    // clip. Idempotent: a project whose proxies already exist on disk enqueues
    // no new transcodes (proxy_getStatus stays at pending==0) — apart from the
    // one-time H.264 migration of legacy intra region proxies.
    enqueueAllRegionProxies(/*allowMigration=*/true);

    // Warm the one-poster-per-source cache for poster preview (Option B). On a
    // project whose posters already exist on disk this just engages them in
    // memory (no regen) and leaves the prepass inactive, so the first Play stays
    // instant. Only runs when poster mode is on and no run is already active.
    if (g_previewPosterMode && !g_posterPrepassActive.load(std::memory_order_relaxed))
        buildPosterPrepass();

    // Proactively kick off the whole-source preview proxy for every video source
    // and clear any stale previewProxyReady flags. The video-tick self-heal
    // (maybeEnqueueSourcePreviewProxy) short-circuits when previewProxyReady is
    // true without validating disk — so a project whose source proxy was built in
    // a prior session but later deleted silently falls back to 4K original decode
    // for the entire current session. Fix: after load, re-validate disk existence
    // and enqueue a rebuild for any source whose proxy file is missing.
    //
    // enqueueSourcePreview is safe to call from the main thread — it only touches
    // ProxyManager's own resultMtx_-guarded state, not SourceMedia. The stale-flag
    // reset DOES touch SourceMedia so it goes under syncEventsMutex.
    //
    // Codec migration (proxy-codec setting = H.264): a source whose proxy on disk
    // is a legacy intra one keeps using it, and an H.264 re-encode is queued
    // beside it (different file name — the open legacy file is never
    // overwritten). drainSourcePreviewResults switches preview over when it
    // completes and retires the legacy file. A source whose media is missing is
    // left on its legacy proxy (it cannot be re-encoded) and logged.
    if (g_proxyManager && g_projectManager) {
        const std::string proxiesDir = g_projectManager->getProxiesDir();
        for (const SourceMedia* s : sources) {
            if (!s || !s->hasVideo) continue;
            if (s->width <= 0 || s->height <= 0) continue;

            const int h = previewProxyHeightFor(*s);
            const ProxyCodec wantCodec = ProxyTranscoder::codecForTargetSize(
                static_cast<int>(std::lround(static_cast<double>(s->width) * h / s->height)), h);

            const ProxyTranscoder::ProxyLookup found =
                ProxyTranscoder::findSourcePreviewProxy(s->filePath, proxiesDir, h);
            const bool onDisk = found.found;

            // The base poster (written at import) is a regenerable file too: a
            // purge, or a delete while the app was closed, removes it. Bring it
            // back regardless of whether poster mode is on, so "everything that
            // was purged returns" holds without waiting for poster mode. Reuses
            // the lazy self-heal (dedups, validates an existing sidecar first).
            // Offline media cannot be re-extracted from — leave it.
            if (ProxyTranscoder::fileExistsUtf8(s->filePath)) {
                std::lock_guard<std::recursive_mutex> lk(syncEventsMutex);   // its documented precondition
                maybeEnqueueSourcePoster(s->id);
            }

            if (found.found && found.codec == ProxyCodec::H264) {
                // Already migrated. A legacy file still beside it is leftover
                // from a session that ended before it could be deleted.
                retireSupersededProxy(ProxyTranscoder::getSourcePreviewProxyPath(
                    s->filePath, proxiesDir, h, /*highBitDepth=*/false, ProxyCodec::Intra));
            } else if (found.found && wantCodec == ProxyCodec::H264) {
                if (!ProxyTranscoder::fileExistsUtf8(s->filePath)) {
                    std::cerr << "[ProxyMigration] source=" << s->id
                              << " media missing (" << s->filePath
                              << ") — keeping the existing intra proxy, not migrating\n";
                } else {
                    ProxyManager::SourcePreviewRequest req;
                    req.sourceId    = s->id;
                    req.inputPath   = s->filePath;
                    req.codec       = ProxyCodec::H264;
                    req.outputPath  = ProxyTranscoder::getSourcePreviewProxyPath(
                        s->filePath, proxiesDir, h, /*highBitDepth=*/false, ProxyCodec::H264);
                    req.proxyHeight = h;
                    req.migration   = true;
                    std::cout << "[ProxyMigration] source=" << s->id
                              << " intra proxy " << found.path
                              << " -> H.264 re-encode queued (" << req.outputPath << ")\n";
                    g_proxyManager->enqueueSourcePreview(req);
                }
            }

            // If the JSON flag says "ready" but the file is gone, reset it so
            // the video tick's self-heal doesn't keep returning early thinking
            // the proxy is live. Do this under syncEventsMutex so the video
            // thread reads a coherent state. A proxy of another height (the
            // project was last used with the other proxy size) was validated by
            // the loader and stays in use until the right one is built.
            if (s->previewProxyReady && s->previewProxyHeight == h && !onDisk) {
                std::lock_guard<std::recursive_mutex> lk(syncEventsMutex);
                SourceMedia* sm = g_timeline->getSourceMutable(s->id);
                if (sm) {
                    sm->previewProxyReady = false;
                    sm->previewProxyPath.clear();
                    std::cout << "[SourceProxy] stale flag cleared for source=" << sm->id
                              << " — proxy file missing, will rebuild\n";
                }
            }

            if (!onDisk) {
                // A proxy that was purged (or never built) is rebuilt from its
                // source. If the source is offline there is nothing to rebuild
                // FROM — say so once instead of queueing a job that cannot
                // succeed and would flash a doomed progress badge on every open.
                if (!ProxyTranscoder::fileExistsUtf8(s->filePath)) {
                    std::cerr << "[Rebuild] source=" << s->id << " media missing ("
                              << s->filePath << ") — preview proxy cannot be rebuilt "
                                 "until the source is relinked\n";
                    continue;
                }
                // Enqueue directly (bypasses the per-session guard in
                // maybeEnqueueSourcePreviewProxy so a stale-cleared source
                // always gets a rebuild on load, not just the first session).
                ProxyManager::SourcePreviewRequest req;
                req.sourceId    = s->id;
                req.inputPath   = s->filePath;
                req.codec       = wantCodec;
                req.outputPath  = ProxyTranscoder::getSourcePreviewProxyPath(
                    s->filePath, proxiesDir, h, /*highBitDepth=*/false, wantCodec);
                req.proxyHeight = h;
                req.rebuild     = true;   // drives the "Rebuilding previews" badge
                std::cout << "[SourceProxy] proactive enqueue for source=" << s->id
                          << " (" << h << "p, " << ProxyTranscoder::codecTag(wantCodec)
                          << ") on project load\n";
                g_proxyManager->enqueueSourcePreview(req);
            }
        }
    }

    endStage("sandboxAndVideo");
    std::cout << "[Project] load timing: " << stageReport << " total="
              << static_cast<long long>(std::chrono::duration<double, std::milli>(
                     LoadClock::now() - loadStart).count())
              << "ms\n" << std::flush;

    log.done("true");
    return JsonApi::Boolean::New(env, true);
}

JsonApi::Value Project_ImportSource(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_projectManager || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsString()) {
        JsonApi::TypeError::New(env, "project_importSource(filePath: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    std::string filePath = info[0].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("project.importSource");

    int id = -1;
    {
        // Inserts into the source map the video thread reads every frame.
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        id = g_projectManager->importSource(*g_timeline, filePath);
    }
    if (id < 0) {
        JsonApi::Error::New(env, "Import failed: unsupported or unreadable media file.")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    if (id >= 0) {
        const SourceMedia* src = g_timeline->getSource(id);
        if (src && src->hasVideo) {
            if (g_frameServer)
                g_frameServer->openSourceFromTimeline(id, *g_timeline);
        }
    }

    // Kick off proxy transcodes for any regions that already reference the
    // imported source (e.g. relink/re-import). No-op for a brand-new source
    // with no clips yet — the lazy video-tick trigger covers clips added later.
    enqueueAllRegionProxies();

    log.done(std::to_string(id));
    return JsonApi::Number::New(env, id);
}

JsonApi::Value Project_RemoveSource(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_projectManager || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "project_removeSource(sourceId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    int sourceId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("project.removeSource");

    // Close frame-server resources before removing from timeline.
    if (g_frameServer)
        g_frameServer->closeSource(sourceId);

    bool ok = false;
    {
        // Erases from the source map the video thread reads every frame.
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        ok = g_timeline->removeSource(sourceId);
    }
    // Events that pointed at the source are stale now.
    g_videoEventsDirty.store(true, std::memory_order_release);
    log.done(ok ? "ok" : "not found");
    return JsonApi::Boolean::New(env, ok);
}

JsonApi::Value Project_ValidateMedia(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_projectManager || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("project.validateMedia");

    auto statuses = g_projectManager->validateMedia(*g_timeline);
    JsonApi::Array arr = JsonApi::Array::New(env, statuses.size());
    for (size_t i = 0; i < statuses.size(); ++i) {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("sourceId",    JsonApi::Number::New(env, statuses[i].sourceId));
        o.Set("regionId",    JsonApi::Number::New(env, statuses[i].regionId));
        o.Set("kind",        JsonApi::String::New(env, statuses[i].kind));
        o.Set("filePath",    JsonApi::String::New(env, statuses[i].filePath));
        o.Set("displayName", JsonApi::String::New(env, statuses[i].displayName));
        o.Set("found",       JsonApi::Boolean::New(env, statuses[i].found));
        o.Set("error",       JsonApi::String::New(env, statuses[i].error));
        arr.Set(static_cast<uint32_t>(i), o);
    }
    log.done(std::to_string(statuses.size()) + " sources");
    return arr;
}

// project_relinkSource(sourceId: number, newPath: string) → boolean
// Points a Media Pool source at a user-chosen replacement file. Re-opens the
// frame decoder so the video preview reflects the new file immediately.
JsonApi::Value Project_RelinkSource(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_projectManager || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString()) {
        JsonApi::TypeError::New(env, "project_relinkSource(sourceId: number, newPath: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const int sourceId   = info[0].As<JsonApi::Number>().Int32Value();
    std::string newPath   = info[1].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("project.relinkSource");

    const bool ok = g_projectManager->relinkSource(*g_timeline, sourceId, newPath);
    if (ok) {
        const SourceMedia* src = g_timeline->getSource(sourceId);
        if (src && src->hasVideo) {
            if (g_frameServer)
                g_frameServer->openSourceFromTimeline(sourceId, *g_timeline);
        }
    }

    log.done(ok ? "ok" : "fail");
    return JsonApi::Boolean::New(env, ok);
}

// project_relinkRegionAudio(regionId: number, newPath: string) → boolean
// Points a region's swapped audio at a replacement file and reloads it into the
// sample bank so playback works without a full project reload.
JsonApi::Value Project_RelinkRegionAudio(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_projectManager || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString()) {
        JsonApi::TypeError::New(env, "project_relinkRegionAudio(regionId: number, newPath: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const int regionId  = info[0].As<JsonApi::Number>().Int32Value();
    std::string newPath  = info[1].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("project.relinkRegionAudio");

    const bool ok = g_projectManager->relinkRegionAudio(*g_timeline, regionId, newPath);
    if (ok && audioEngine && sampleBank) {
        SampleRegion* region = g_timeline->getRegionMutable(regionId);
        if (region) {
            const auto probed = probeAudioInfo(region->swappedAudioPath);
            if (probed.duration > 0.0)
                region->swappedAudioDurationSec = probed.duration;
            const double engineRate = audioEngine->getSampleRate();
            const double endT = probed.duration > 0.0 ? probed.duration : 3600.0;
            const int sampleId = sampleBank->loadSampleFromSource(
                region->swappedAudioPath, 0.0, endT, engineRate);
            if (sampleId >= 0) {
                triggerMipmapGeneration(sampleId, region->swappedAudioPath, true);
                audioEngine->getMixEngine().mapRegionToSample(regionId, sampleId);
                // Samplers copy their PCM, so the ones playing this region
                // still hold the old file until they are rebuilt.
                refreshStaleSamplers();
            }
        }
    }

    log.done(ok ? "ok" : "fail");
    return JsonApi::Boolean::New(env, ok);
}

JsonApi::Value Project_GetInfo(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_projectManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    JsonApi::Object o = JsonApi::Object::New(env);
    // Empty for an unsaved project: the file dialogs offer these folders, and
    // anything exported into its temp folder would be deleted with it.
    const bool saved = g_projectManager->hasProjectDir();
    o.Set("projectDir",  JsonApi::String::New(env, g_projectManager->getProjectDir()));
    o.Set("proxiesDir",  JsonApi::String::New(env, saved ? g_projectManager->getProxiesDir() : ""));
    o.Set("exportsDir",  JsonApi::String::New(env, saved ? g_projectManager->getExportsDir() : ""));
    o.Set("swappedDir",  JsonApi::String::New(env, saved ? g_projectManager->getSwappedDir() : ""));
    o.Set("videoWidth",  JsonApi::Number::New(env, g_projectManager->getVideoWidth()));
    o.Set("videoHeight", JsonApi::Number::New(env, g_projectManager->getVideoHeight()));
    o.Set("videoFps",    JsonApi::Number::New(env, g_projectManager->getVideoFps()));
    o.Set("aspectRatio", JsonApi::String::New(env, g_projectManager->getAspectRatio()));
    return o;
}

// ─────────────────────────────────────────────────────────────────────────────
// Phase 1 — Timeline queries
// ─────────────────────────────────────────────────────────────────────────────

JsonApi::Value Timeline_GetBPM(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    return JsonApi::Number::New(env, g_timeline->getBPM());
}

// timeline_getGlobalStretchMethod() -> number
JsonApi::Value Timeline_GetGlobalStretchMethod(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    return JsonApi::Number::New(env, g_timeline->getGlobalStretchMethod());
}

// timeline_setGlobalStretchMethod(method: number) -> void
void Timeline_SetGlobalStretchMethod(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_setGlobalStretchMethod(method: number)")
            .ThrowAsJavaScriptException();
        return;
    }

    const int method = info[0].As<JsonApi::Number>().Int32Value();
    g_timeline->setGlobalStretchMethod(method);
    const int sanitized = g_timeline->getGlobalStretchMethod();
    if (audioEngine) {
        auto& mix = audioEngine->getMixEngine();
        mix.setGlobalStretchMethod(sanitized);
        mix.invalidateAllGlobalMethodClips();
    }
}

// timeline_getMotionBlur() -> { enabled: boolean, shutterAngle: number }
// The project-wide Lens / Roam / Sweep motion blur (MotionBlurSettings).
JsonApi::Value Timeline_GetMotionBlur(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    MotionBlurSettings m;
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        m = g_timeline->getMotionBlur();
    }
    return opaqueJsonToValue(env, motionBlurToJson(m));
}

// timeline_getMasterFx() -> MasterFx[]
// The master video channel: effects over the whole picture, in draw order. Each
// is { id, enabled, type, intensity, geomAngleDeg, zoomAmount, glitchIntensity,
// blurRadiusPx, displacementAmount, displacementScale, pixelateMaxBlockPx,
// glitchBlockPx, effectSeed, keys: [{ pos, value, interp, bez? }] }; `keys` are
// the Intensity keys (pos = timeline ticks, value 0..1).
JsonApi::Value Timeline_GetMasterFx(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    return opaqueJsonToValue(env, masterFxToJson(g_timeline->getMasterFx()));
}

// timeline_setMasterFx(list: MasterFx[]) -> MasterFx[] (post-state)
// Replaces the whole channel in one undo step. An entry without an id is a new
// effect and gets one. `type` must be one of pixelate, glitch, blurThrough,
// displacement, zoom, outThenIn; a missing setting takes its default and every
// value is held to its range. No-op = no undo entry.
JsonApi::Value Timeline_SetMasterFx(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const char* sig = "timeline_setMasterFx(list: { type, id?, enabled?, intensity?, keys?, ...settings }[])";
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env, sig).ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const nlohmann::json arr = valueToJson(info[0]);
    std::vector<MasterFx> list = masterFxFromJson(arr);
    if (list.size() != arr.size()) {
        JsonApi::TypeError::New(env, std::string(sig)
            + ": every entry needs a type of pixelate, glitch, blurThrough, displacement, zoom or outThenIn")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.setMasterFx");
    auto cmd = std::make_unique<SetMasterFxCommand>(std::move(list), *g_timeline);
    const bool changed = cmd->changesAnything();
    if (changed) {
        g_undoManager->execute(std::move(cmd), *g_timeline);
        g_previewDirty = true;
    }
    log.done(changed ? "changed" : "(unchanged)");
    return opaqueJsonToValue(env, masterFxToJson(g_timeline->getMasterFx()));
}

// timeline_setMotionBlur({ enabled?: boolean, shutterAngle?: number }) -> object
// A render preference like declickMs, so it bypasses UndoManager. Fields left
// out keep their current value. Written under syncEventsMutex, the lock the
// video tick holds around collectRequests, so a frame never sees half of it.
// Returns the stored (sanitized) settings.
JsonApi::Value Timeline_SetMotionBlur(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_setMotionBlur(settings: { enabled?: boolean, shutterAngle?: number })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    JsonApi::Object o = info[0].As<JsonApi::Object>();
    MotionBlurSettings stored;
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        MotionBlurSettings m = g_timeline->getMotionBlur();
        if (o.Has("enabled") && o.Get("enabled").IsBoolean())
            m.enabled = o.Get("enabled").As<JsonApi::Boolean>().Value();
        if (o.Has("shutterAngle") && o.Get("shutterAngle").IsNumber())
            m.shutterAngleDeg = o.Get("shutterAngle").As<JsonApi::Number>().FloatValue();
        g_timeline->setMotionBlur(m);
        stored = g_timeline->getMotionBlur();
    }
    g_previewDirty = true;   // a paused preview re-renders with the new shutter
    std::fprintf(stderr, "[MotionBlur] project: %s, shutter %.0f deg\n",
                 stored.enabled ? "on" : "off", static_cast<double>(stored.shutterAngleDeg));
    return opaqueJsonToValue(env, motionBlurToJson(stored));
}

JsonApi::Value Timeline_GetSources(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    auto sources = g_timeline->getAllSources();
    JsonApi::Array arr = JsonApi::Array::New(env, sources.size());
    for (size_t i = 0; i < sources.size(); ++i) {
        const SourceMedia& s = *sources[i];
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("id",         JsonApi::Number::New(env, s.id));
        o.Set("filePath",   JsonApi::String::New(env, s.filePath));
        o.Set("fileName",   JsonApi::String::New(env, s.fileName));
        o.Set("duration",   JsonApi::Number::New(env, s.duration));
        o.Set("width",      JsonApi::Number::New(env, s.width));
        o.Set("height",     JsonApi::Number::New(env, s.height));
        o.Set("fps",        JsonApi::Number::New(env, s.fps));
        o.Set("hasVideo",   JsonApi::Boolean::New(env, s.hasVideo));
        o.Set("proxyReady", JsonApi::Boolean::New(env, s.proxyReady));
        arr.Set(static_cast<uint32_t>(i), o);
    }
    return arr;
}

JsonApi::Value Timeline_GetRegions(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    auto regions = g_timeline->getAllRegions();
    JsonApi::Array arr = JsonApi::Array::New(env, regions.size());
    for (size_t i = 0; i < regions.size(); ++i)
        arr.Set(static_cast<uint32_t>(i), regionToJs(env, *regions[i]));
    return arr;
}

JsonApi::Value Timeline_GetRegionsByLabel(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsString()) {
        JsonApi::TypeError::New(env, "timeline_getRegionsByLabel(label: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    SampleLabel label = stringToSampleLabel(info[0].As<JsonApi::String>().Utf8Value());
    auto regions = g_timeline->getRegionsByLabel(label);
    JsonApi::Array arr = JsonApi::Array::New(env, regions.size());
    for (size_t i = 0; i < regions.size(); ++i)
        arr.Set(static_cast<uint32_t>(i), regionToJs(env, *regions[i]));
    return arr;
}

static JsonApi::Object trackLayoutToJs(JsonApi::Env env, const TrackLayout& layout);
static bool jsToTrackLayout(const JsonApi::Value& value, TrackLayout& layout);

JsonApi::Value Timeline_GetTracks(const JsonApi::CallbackInfo& info)
{
    IPC_TIME_START;
    IPC_GAP_CHECK("timeline_getTracks");
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    auto tracks = g_timeline->getAllTracks();
    JsonApi::Array arr = JsonApi::Array::New(env, tracks.size());
    for (size_t i = 0; i < tracks.size(); ++i)
        arr.Set(static_cast<uint32_t>(i), trackToJs(env, *tracks[i]));
    IPC_TIME_END("timeline_getTracks");
    return arr;
}

JsonApi::Value Timeline_GetTrackLayout(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    return trackLayoutToJs(env, g_timeline->getTrackLayout());
}

JsonApi::Value Timeline_GetClips(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    auto clips = g_timeline->getAllClips();
    JsonApi::Array arr = JsonApi::Array::New(env, clips.size());
    for (size_t i = 0; i < clips.size(); ++i)
        arr.Set(static_cast<uint32_t>(i), clipToJs(env, *clips[i]));
    return arr;
}

JsonApi::Value Timeline_GetClipsOnTrack(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_getClipsOnTrack(trackId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    auto clips = g_timeline->getClipsOnTrack(trackId);
    JsonApi::Array arr = JsonApi::Array::New(env, clips.size());
    for (size_t i = 0; i < clips.size(); ++i)
        arr.Set(static_cast<uint32_t>(i), clipToJs(env, *clips[i]));
    return arr;
}

JsonApi::Value Timeline_GetClipsInRange(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_getClipsInRange(startBeat: number, endBeat: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    double startBeat = info[0].As<JsonApi::Number>().DoubleValue();
    double endBeat   = info[1].As<JsonApi::Number>().DoubleValue();

    auto clips = g_timeline->getClipsInRange(
        TickTime::fromBeats(startBeat),
        TickTime::fromBeats(endBeat));

    JsonApi::Array arr = JsonApi::Array::New(env, clips.size());
    for (size_t i = 0; i < clips.size(); ++i)
        arr.Set(static_cast<uint32_t>(i), clipToJs(env, *clips[i]));
    return arr;
}

// ─────────────────────────────────────────────────────────────────────────────
// Phase 1 — Timeline mutations (all via UndoManager)
// ─────────────────────────────────────────────────────────────────────────────

// ── Loop / render region ──────────────────────────────────────────────────────

static void syncTransportLoopFromTimeline()
{
    if (!audioEngine || !g_timeline) return;
    const LoopRegion& lr = g_timeline->getLoopRegion();
    Transport& t = audioEngine->getTransport();
    const double bpm = t.getBPM();
    const int    sr  = static_cast<int>(t.getSampleRate());
    // ticks -> samples, TRUNCATED toward zero — not RenderClock's half-away
    // default. The trap's bounds must land in the same sample domain as the
    // pattern-note dispatch in MixEngine::processPatternBlock, which resolves a
    // note tick with ppqToSample(..., AV_ROUND_ZERO). Rounding the bounds up
    // while notes round down puts loopStartSamples one sample AFTER a note on
    // the loop-start tick, and the note's sample-membership filter then drops
    // it on every lap.
    const int64_t startSamples =
        RenderClock::ppqToSample(lr.startTick, sr, bpm, AV_ROUND_ZERO);
    const int64_t endSamples   =
        RenderClock::ppqToSample(lr.endTick,   sr, bpm, AV_ROUND_ZERO);
    t.setLoopBounds(startSamples, endSamples, lr.loopEnabled);
}

// timeline_getLoopRegion() → { startTick, endTick, loopEnabled, renderOrigin,
//                              tailMode, tailThresholdDb, tailMaxSeconds,
//                              renderScoped (derived, read-only) }
JsonApi::Value Timeline_GetLoopRegion(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const LoopRegion& lr = g_timeline->getLoopRegion();
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("startTick",       JsonApi::Number::New(env, static_cast<double>(lr.startTick)));
    o.Set("endTick",         JsonApi::Number::New(env, static_cast<double>(lr.endTick)));
    o.Set("loopEnabled",     JsonApi::Boolean::New(env, lr.loopEnabled));
    o.Set("renderOrigin",    JsonApi::String::New(env, loopRenderOriginToString(lr.renderOrigin)));
    o.Set("tailMode",        JsonApi::String::New(env, loopTailModeToString(lr.tailMode)));
    o.Set("tailThresholdDb", JsonApi::Number::New(env, lr.tailThresholdDb));
    o.Set("tailMaxSeconds",  JsonApi::Number::New(env, lr.tailMaxSeconds));
    // Derived — never stored. Exposed read-only so the UI never persists it.
    o.Set("renderScoped",    JsonApi::Boolean::New(env, g_timeline->isRenderScoped()));
    return o;
}

// timeline_setLoopRegion(region, minLengthTicks) — undo-tracked, syncs transport.
// region may be a partial patch; absent fields keep their current values.
void Timeline_SetLoopRegion(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_setLoopRegion(region: object, minLengthTicks?: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    JsonApi::Object o = info[0].As<JsonApi::Object>();
    LoopRegion r = g_timeline->getLoopRegion();  // start from current; patch fields
    if (o.Has("startTick"))
        r.startTick = static_cast<int64_t>(o.Get("startTick").As<JsonApi::Number>().DoubleValue());
    if (o.Has("endTick"))
        r.endTick = static_cast<int64_t>(o.Get("endTick").As<JsonApi::Number>().DoubleValue());
    if (o.Has("loopEnabled"))
        r.loopEnabled = o.Get("loopEnabled").As<JsonApi::Boolean>().Value();
    if (o.Has("renderOrigin"))
        r.renderOrigin = stringToLoopRenderOrigin(o.Get("renderOrigin").As<JsonApi::String>().Utf8Value());
    if (o.Has("tailMode"))
        r.tailMode = stringToLoopTailMode(o.Get("tailMode").As<JsonApi::String>().Utf8Value());
    if (o.Has("tailThresholdDb"))
        r.tailThresholdDb = o.Get("tailThresholdDb").As<JsonApi::Number>().DoubleValue();
    if (o.Has("tailMaxSeconds"))
        r.tailMaxSeconds = o.Get("tailMaxSeconds").As<JsonApi::Number>().DoubleValue();

    int64_t minLen = 1;
    if (info.Length() >= 2 && info[1].IsNumber())
        minLen = static_cast<int64_t>(info[1].As<JsonApi::Number>().DoubleValue());

    BridgeCallLog log("timeline.setLoopRegion");
    g_undoManager->execute(
        std::make_unique<SetLoopRegionCommand>(r, minLen, *g_timeline), *g_timeline);
    syncTransportLoopFromTimeline();
    log.done("");
}

// timeline_setBPM(bpm) — undo-tracked BPM change, syncs transport
void Timeline_SetBPM(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_setBPM(bpm: number)").ThrowAsJavaScriptException();
        return;
    }
    double bpm = info[0].As<JsonApi::Number>().DoubleValue();
    BridgeCallLog log("timeline.setBPM");

    // Every tick/second conversion divides by the tempo, and the tempo-locked
    // stretch rescale divides the old tempo by the new one: a zero, negative or
    // non-finite BPM turned stretch ratios into NaN and negative numbers that
    // were then saved with the project. The transport bar offers 20..999; this
    // is the engine's own, wider, floor and ceiling.
    if (!std::isfinite(bpm) || bpm < 1.0 || bpm > 2000.0) {
        JsonApi::RangeError::New(env, "timeline_setBPM: bpm must be between 1 and 2000")
            .ThrowAsJavaScriptException();
        return;
    }

    g_undoManager->execute(std::make_unique<SetBPMCommand>(bpm, *g_timeline), *g_timeline);
    // Sync live transport to match the timeline's committed BPM
    audioEngine->getTransport().setBPM(g_timeline->getBPM());
    // The command's own hook flagged a rebuild BEFORE the transport caught up,
    // and the rebuild reads the transport's tempo; flag it again so a rebuild
    // that ran in between is redone at the right one.
    g_videoEventsDirty.store(true, std::memory_order_release);
    // Loop bounds are tick-based; re-derive sample bounds at the new tempo.
    syncTransportLoopFromTimeline();
    // Invalidate all stretched clips on BPM change. Required because the render
    // loop never submits new jobs on cache miss — only explicit invalidation
    // triggers job resubmission. Without this, stretched clips fall back to raw
    // PCM permanently after a tempo change.
    // tempoLocked clips also have their stretchRatio rescaled by SetBPMCommand,
    // so their new job picks up both the corrected ratio and the new durationSamples.
    if (audioEngine && g_timeline) {
        for (const Clip* c : g_timeline->getAllClips()) {
            if (!c) continue;
            if (audioEngine->getMixEngine().clipNeedsCacheRender(*c))
                audioEngine->getMixEngine().invalidateClipCache(c->id, "setBPM");
        }
    }
    log.done(std::to_string(bpm));
}

// timeline_getTempoLocked() → boolean
JsonApi::Value Timeline_GetTempoLocked(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    return JsonApi::Boolean::New(env, g_timeline->getTempoLocked());
}

// timeline_setTempoLocked(locked: boolean) → void
void Timeline_SetTempoLocked(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsBoolean()) {
        JsonApi::TypeError::New(env, "timeline_setTempoLocked(locked: boolean)")
            .ThrowAsJavaScriptException();
        return;
    }
    g_timeline->setTempoLocked(info[0].As<JsonApi::Boolean>().Value());
}

// ─── Grid Layout bridge functions ─────────────────────────────────────────────

// timeline_getGridLayout() → { columns, rows, slots, fullscreenLayers, previewFps, gapScale }
static JsonApi::Value createGridSnapshotBridge(const JsonApi::CallbackInfo& info,
                                                bool cloneActive,
                                                const char* signature)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsString()) {
        JsonApi::TypeError::New(env, signature).ThrowAsJavaScriptException();
        return env.Undefined();
    }
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    return JsonApi::String::New(env, g_timeline->createGridSnapshot(
        cloneActive, info[0].As<JsonApi::String>().Utf8Value()));
}

JsonApi::Value Timeline_CreateSnapshot(const JsonApi::CallbackInfo& info) {
    return createGridSnapshotBridge(info, false,
        "timeline_createSnapshot(name: string)");
}

JsonApi::Value Timeline_DuplicateSnapshot(const JsonApi::CallbackInfo& info) {
    return createGridSnapshotBridge(info, true,
        "timeline_duplicateSnapshot(name: string)");
}

JsonApi::Value Timeline_DeleteSnapshot(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsString()) {
        JsonApi::TypeError::New(env, "timeline_deleteSnapshot(id: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    return JsonApi::Boolean::New(env, g_timeline->deleteGridSnapshot(
        info[0].As<JsonApi::String>().Utf8Value()));
}

JsonApi::Value Timeline_RenameSnapshot(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsString() || !info[1].IsString()) {
        JsonApi::TypeError::New(env,
            "timeline_renameSnapshot(id: string, name: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    return JsonApi::Boolean::New(env, g_timeline->renameGridSnapshot(
        info[0].As<JsonApi::String>().Utf8Value(),
        info[1].As<JsonApi::String>().Utf8Value()));
}

JsonApi::Value Timeline_SetActiveSnapshot(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsString()) {
        JsonApi::TypeError::New(env, "timeline_setActiveSnapshot(id: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    return JsonApi::Boolean::New(env, g_timeline->setActiveGridSnapshot(
        info[0].As<JsonApi::String>().Utf8Value()));
}

JsonApi::Value Timeline_ListSnapshots(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    const auto& snapshots = g_timeline->getGridSnapshots();
    JsonApi::Array result = JsonApi::Array::New(env, snapshots.size());
    for (size_t i = 0; i < snapshots.size(); ++i) {
        JsonApi::Object item = JsonApi::Object::New(env);
        item.Set("id", JsonApi::String::New(env, snapshots[i].id));
        item.Set("name", JsonApi::String::New(env, snapshots[i].name));
        item.Set("active", JsonApi::Boolean::New(
            env, snapshots[i].id == g_timeline->getActiveSnapshotId()));
        // Which tracks this snapshot places, and how (additive; Landing UI).
        // The cue inspector offers a landing only for a track with a GRID slot
        // in the cue's snapshot, and "Where it was" only for a track the
        // outgoing snapshot places at all (a slot or a fullscreen layer).
        JsonApi::Array slotTracks = JsonApi::Array::New(env, snapshots[i].slots.size());
        for (size_t k = 0; k < snapshots[i].slots.size(); ++k) {
            slotTracks.Set(static_cast<uint32_t>(k), JsonApi::Number::New(
                env, static_cast<double>(snapshots[i].slots[k].trackId)));
        }
        item.Set("slotTrackIds", slotTracks);
        JsonApi::Array fullscreenTracks =
            JsonApi::Array::New(env, snapshots[i].fullscreenLayers.size());
        for (size_t k = 0; k < snapshots[i].fullscreenLayers.size(); ++k) {
            fullscreenTracks.Set(static_cast<uint32_t>(k), JsonApi::Number::New(
                env, static_cast<double>(snapshots[i].fullscreenLayers[k].trackId)));
        }
        item.Set("fullscreenTrackIds", fullscreenTracks);
        result.Set(static_cast<uint32_t>(i), item);
    }
    return result;
}

// ─── Grid Cue bridge functions ────────────────────────────────────────────────
// Time-based snapshot cues: a cue { tick, snapshotId } says "at absolute project
// tick `tick`, switch the grid arrangement to snapshot `snapshotId`". The engine
// (Timeline cue API + gridLayoutAt resolver) owns all logic — sorted insert,
// exact-tick replace, dangling-ref tolerance. These handlers are thin marshalling
// over that API and add NO validation of their own.

// Marshal the engine's ascending-ordered cue vector to a JS array of
// { tick: <integer ticks>, snapshotId: <string> }. tick uses the same
// double-encoded integer-tick convention as clip position/duration (see
// clipToJs / Timeline_MoveClip): a TickTime.ticks (int64) carried in a JS
// number. Exact integers are lossless up to 2^53, i.e. ~9.0e15 ticks
// (~9.4e12 quarter-notes @ 960 PPQ) — far above any realistic timeline.
static JsonApi::Value gridCuesToJs(JsonApi::Env env, const std::vector<GridCue>& cues) {
    const auto easingCurveToJs = [env](const SnapshotTransitionEasingCurve& curve) {
        JsonApi::Object result = JsonApi::Object::New(env);
        result.Set("x1", JsonApi::Number::New(env, curve.x1));
        result.Set("y1", JsonApi::Number::New(env, curve.y1));
        result.Set("x2", JsonApi::Number::New(env, curve.x2));
        result.Set("y2", JsonApi::Number::New(env, curve.y2));
        return result;
    };
    JsonApi::Array result = JsonApi::Array::New(env, cues.size());
    for (size_t i = 0; i < cues.size(); ++i) {
        JsonApi::Object item = JsonApi::Object::New(env);
        item.Set("tick",       JsonApi::Number::New(env, static_cast<double>(cues[i].tick.ticks)));
        item.Set("snapshotId", JsonApi::String::New(env, cues[i].snapshotId));
        // Boundary animation, always present in the JS shape (offsets in ticks,
        // matching the tick convention above). enabled=false = a hard cut.
        const SnapshotTransition& tr = cues[i].transition;
        JsonApi::Object trJs = JsonApi::Object::New(env);
        trJs.Set("enabled",          JsonApi::Boolean::New(env, tr.enabled));
        trJs.Set("startOffsetTicks", JsonApi::Number::New(env, static_cast<double>(tr.startOffsetTicks)));
        trJs.Set("endOffsetTicks",   JsonApi::Number::New(env, static_cast<double>(tr.endOffsetTicks)));
        trJs.Set("type",             JsonApi::String::New(env, snapshotTransitionTypeToString(tr.type)));
        trJs.Set("geomAngleDeg",     JsonApi::Number::New(env, static_cast<double>(tr.geomAngleDeg)));
        trJs.Set("edgeSoftness",     JsonApi::Number::New(env, static_cast<double>(tr.edgeSoftness)));
        trJs.Set("zoomAmount",       JsonApi::Number::New(env, static_cast<double>(tr.zoomAmount)));
        trJs.Set("dissolveGrainPx",  JsonApi::Number::New(env, static_cast<double>(tr.dissolveGrainPx)));
        trJs.Set("radialOriginX",    JsonApi::Number::New(env, static_cast<double>(tr.radialOriginX)));
        trJs.Set("radialOriginY",    JsonApi::Number::New(env, static_cast<double>(tr.radialOriginY)));
        trJs.Set("pixelateMaxBlockPx", JsonApi::Number::New(env, static_cast<double>(tr.pixelateMaxBlockPx)));
        trJs.Set("glitchIntensity",  JsonApi::Number::New(env, static_cast<double>(tr.glitchIntensity)));
        trJs.Set("glitchBlockPx",    JsonApi::Number::New(env, static_cast<double>(tr.glitchBlockPx)));
        trJs.Set("blurRadiusPx",     JsonApi::Number::New(env, static_cast<double>(tr.blurRadiusPx)));
        trJs.Set("displacementAmount", JsonApi::Number::New(env, static_cast<double>(tr.displacementAmount)));
        trJs.Set("displacementScale", JsonApi::Number::New(env, static_cast<double>(tr.displacementScale)));
        trJs.Set("effectSeed",       JsonApi::Number::New(env, static_cast<double>(tr.effectSeed)));
        JsonApi::Object easingJs = JsonApi::Object::New(env);
        easingJs.Set("startToPin", easingCurveToJs(tr.startToPinEasing));
        easingJs.Set("pinToEnd", easingCurveToJs(tr.pinToEndEasing));
        trJs.Set("easing", easingJs);
        item.Set("transition", trJs);
        // Landings (docs/XLETH_LANDING_SPEC.md): present ONLY when the cue has
        // some, so a cue without landings has exactly the shape it had before.
        // Lead-in in ticks, like every other tick in this object.
        const std::vector<TrackLanding>& landings = cues[i].landings;
        if (!landings.empty()) {
            JsonApi::Array landingsJs = JsonApi::Array::New(env, landings.size());
            for (size_t k = 0; k < landings.size(); ++k) {
                const TrackLanding& l = landings[k];
                JsonApi::Object lJs = JsonApi::Object::New(env);
                lJs.Set("trackId",      JsonApi::Number::New(env, static_cast<double>(l.trackId)));
                lJs.Set("leadInTicks",  JsonApi::Number::New(env, static_cast<double>(l.leadInTicks)));
                lJs.Set("from",         JsonApi::String::New(env, trackLandingFromToString(l.from)));
                lJs.Set("edgeAngleDeg", JsonApi::Number::New(env, static_cast<double>(l.edgeAngleDeg)));
                JsonApi::Object customJs = JsonApi::Object::New(env);
                customJs.Set("x", JsonApi::Number::New(env, static_cast<double>(l.customX)));
                customJs.Set("y", JsonApi::Number::New(env, static_cast<double>(l.customY)));
                customJs.Set("w", JsonApi::Number::New(env, static_cast<double>(l.customW)));
                customJs.Set("h", JsonApi::Number::New(env, static_cast<double>(l.customH)));
                lJs.Set("custom", customJs);
                lJs.Set("fromOpacity",  JsonApi::Number::New(env, static_cast<double>(l.fromOpacity)));
                lJs.Set("easing", easingCurveToJs(l.easing));
                landingsJs.Set(static_cast<uint32_t>(k), lJs);
            }
            item.Set("landings", landingsJs);
        }
        result.Set(static_cast<uint32_t>(i), item);
    }
    return result;
}

// timeline_addCue(tick: number, snapshotId: string) → GridCue[] (post-mutation)
// Engine does the sorted insert and, on an exact-tick collision, REPLACES the
// existing snapshotId (never a double-insert — the bridge does not pre-check).
// snapshotId is passed through verbatim: a reference to a non-existent snapshot
// is deliberately NOT rejected here (the resolver skips dangling cues at render
// time). Returns the resulting cue list so the renderer gets the new state in one
// round-trip (Timeline::addGridCue itself returns void; mirroring the read-style
// snapshot methods for a useful bridge return).
JsonApi::Value Timeline_AddCue(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString()) {
        JsonApi::TypeError::New(env, "timeline_addCue(tick: number, snapshotId: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    TickTime tick; tick.ticks = static_cast<int64_t>(info[0].As<JsonApi::Number>().DoubleValue());
    const std::string snapshotId = info[1].As<JsonApi::String>().Utf8Value();
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    g_timeline->addGridCue(tick, snapshotId);
    return gridCuesToJs(env, g_timeline->getGridCues());
}

// timeline_moveCue(oldTick: number, newTick: number) → bool
// Relocates the cue at oldTick to newTick. Engine returns false if no cue exists
// at oldTick; that bool is propagated unchanged (no throw on a missing cue).
JsonApi::Value Timeline_MoveCue(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_moveCue(oldTick: number, newTick: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    TickTime oldTick; oldTick.ticks = static_cast<int64_t>(info[0].As<JsonApi::Number>().DoubleValue());
    TickTime newTick; newTick.ticks = static_cast<int64_t>(info[1].As<JsonApi::Number>().DoubleValue());
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    return JsonApi::Boolean::New(env, g_timeline->moveGridCue(oldTick, newTick));
}

// timeline_removeCue(tick: number) → bool
// Deletes the cue at the exact tick. Engine returns false if none exists there;
// that bool is propagated unchanged (no throw on a missing cue).
JsonApi::Value Timeline_RemoveCue(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_removeCue(tick: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    TickTime tick; tick.ticks = static_cast<int64_t>(info[0].As<JsonApi::Number>().DoubleValue());
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    return JsonApi::Boolean::New(env, g_timeline->removeGridCue(tick));
}

// timeline_listCues() → GridCue[] in ascending tick order (as stored by the engine).
JsonApi::Value Timeline_ListCues(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    return gridCuesToJs(env, g_timeline->getGridCues());
}

// timeline_setCueTransition(tick: number, transition: object) → GridCue[] (post-mutation)
// Replaces the boundary animation on the cue at `tick`. The transition object is
// { enabled, startOffsetTicks, endOffsetTicks, type, geomAngleDeg,
//   edgeSoftness, zoomAmount, dissolveGrainPx, radialOriginX, radialOriginY,
//   pixelateMaxBlockPx, glitchIntensity, glitchBlockPx, blurRadiusPx,
//   displacementAmount, displacementScale, effectSeed,
//   easing: { startToPin: {x1,y1,x2,y2}, pinToEnd: {x1,y1,x2,y2} } };
// missing fields fall back to the SnapshotTransition defaults (a disabled/hard-cut
// transition). No-op in the engine if no cue exists at that exact tick. Returns the
// resulting cue list so the renderer refreshes in one round-trip (mirrors
// Timeline_AddCue). Offsets are in ticks (same convention as the cue tick itself).
JsonApi::Value Timeline_SetCueTransition(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setCueTransition(tick: number, transition: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    TickTime tick; tick.ticks = static_cast<int64_t>(info[0].As<JsonApi::Number>().DoubleValue());
    JsonApi::Object trJs = info[1].As<JsonApi::Object>();

    SnapshotTransition tr;  // defaults = disabled hard cut
    if (trJs.Has("enabled") && trJs.Get("enabled").IsBoolean())
        tr.enabled = trJs.Get("enabled").As<JsonApi::Boolean>().Value();
    if (trJs.Has("startOffsetTicks") && trJs.Get("startOffsetTicks").IsNumber()) {
        const double value = trJs.Get("startOffsetTicks").As<JsonApi::Number>().DoubleValue();
        if (std::isfinite(value)) {
            tr.startOffsetTicks = static_cast<int64_t>(
                std::clamp(value, -9007199254740991.0, 9007199254740991.0));
        }
    }
    if (trJs.Has("endOffsetTicks") && trJs.Get("endOffsetTicks").IsNumber()) {
        const double value = trJs.Get("endOffsetTicks").As<JsonApi::Number>().DoubleValue();
        if (std::isfinite(value)) {
            tr.endOffsetTicks = static_cast<int64_t>(
                std::clamp(value, -9007199254740991.0, 9007199254740991.0));
        }
    }
    if (trJs.Has("type") && trJs.Get("type").IsString())
        tr.type = stringToSnapshotTransitionType(trJs.Get("type").As<JsonApi::String>().Utf8Value());
    if (trJs.Has("geomAngleDeg") && trJs.Get("geomAngleDeg").IsNumber())
        tr.geomAngleDeg = static_cast<float>(trJs.Get("geomAngleDeg").As<JsonApi::Number>().DoubleValue());
    if (trJs.Has("edgeSoftness") && trJs.Get("edgeSoftness").IsNumber())
        tr.edgeSoftness = static_cast<float>(trJs.Get("edgeSoftness").As<JsonApi::Number>().DoubleValue());
    if (trJs.Has("zoomAmount") && trJs.Get("zoomAmount").IsNumber())
        tr.zoomAmount = static_cast<float>(trJs.Get("zoomAmount").As<JsonApi::Number>().DoubleValue());
    if (trJs.Has("dissolveGrainPx") && trJs.Get("dissolveGrainPx").IsNumber()) {
        const double value = trJs.Get("dissolveGrainPx").As<JsonApi::Number>().DoubleValue();
        if (std::isfinite(value)) {
            tr.dissolveGrainPx = static_cast<int>(std::lround(std::clamp(value, 1.0, 8.0)));
        }
    }
    const auto readFloat = [&trJs](const char* key, float& out) {
        if (!trJs.Has(key) || !trJs.Get(key).IsNumber()) return;
        const double value = trJs.Get(key).As<JsonApi::Number>().DoubleValue();
        if (std::isfinite(value)) out = static_cast<float>(value);
    };
    const auto readInt = [&trJs](const char* key, int& out, double minValue, double maxValue) {
        if (!trJs.Has(key) || !trJs.Get(key).IsNumber()) return;
        const double value = trJs.Get(key).As<JsonApi::Number>().DoubleValue();
        if (std::isfinite(value)) {
            out = static_cast<int>(std::lround(std::clamp(value, minValue, maxValue)));
        }
    };
    readFloat("radialOriginX", tr.radialOriginX);
    readFloat("radialOriginY", tr.radialOriginY);
    readInt("pixelateMaxBlockPx", tr.pixelateMaxBlockPx, 1.0, 128.0);
    readFloat("glitchIntensity", tr.glitchIntensity);
    readInt("glitchBlockPx", tr.glitchBlockPx, 4.0, 128.0);
    readFloat("blurRadiusPx", tr.blurRadiusPx);
    readFloat("displacementAmount", tr.displacementAmount);
    readFloat("displacementScale", tr.displacementScale);
    readInt("effectSeed", tr.effectSeed, 0.0, 65535.0);
    if (trJs.Has("easing") && trJs.Get("easing").IsObject()) {
        JsonApi::Object easingJs = trJs.Get("easing").As<JsonApi::Object>();
        const auto readCurve = [&easingJs](const char* key,
                                           SnapshotTransitionEasingCurve& out) {
            if (!easingJs.Has(key) || !easingJs.Get(key).IsObject()) return;
            JsonApi::Object curveJs = easingJs.Get(key).As<JsonApi::Object>();
            if (!curveJs.Has("x1") || !curveJs.Get("x1").IsNumber()
                || !curveJs.Has("y1") || !curveJs.Get("y1").IsNumber()
                || !curveJs.Has("x2") || !curveJs.Get("x2").IsNumber()
                || !curveJs.Has("y2") || !curveJs.Get("y2").IsNumber()) return;
            SnapshotTransitionEasingCurve parsed;
            parsed.x1 = static_cast<float>(curveJs.Get("x1").As<JsonApi::Number>().DoubleValue());
            parsed.y1 = static_cast<float>(curveJs.Get("y1").As<JsonApi::Number>().DoubleValue());
            parsed.x2 = static_cast<float>(curveJs.Get("x2").As<JsonApi::Number>().DoubleValue());
            parsed.y2 = static_cast<float>(curveJs.Get("y2").As<JsonApi::Number>().DoubleValue());
            parsed.normalize();
            out = parsed;
        };
        readCurve("startToPin", tr.startToPinEasing);
        readCurve("pinToEnd", tr.pinToEndEasing);
    }

    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    g_timeline->setCueTransition(tick, tr);
    return gridCuesToJs(env, g_timeline->getGridCues());
}

// timeline_setCueLandings(tick: number, landings: object[]) → GridCue[] (post-mutation)
// Replaces the landing list on the cue at `tick` (docs/XLETH_LANDING_SPEC.md).
// Each entry is
//   { trackId, leadInTicks, from, edgeAngleDeg, custom: {x,y,w,h}, fromOpacity,
//     easing: {x1,y1,x2,y2} }
// with `from` one of "edge" | "grow" | "whereItWas" | "custom" (anything else
// reads as "edge"). Like timeline_setCueTransition, parsing is lenient: a
// missing or wrong-typed field falls back to the TrackLanding default, and the
// engine then normalizes, de-duplicates by trackId (the later entry wins) and
// caps the list at TrackLanding::kMaxLandingsPerCue. An entry that is not an
// object, or has no trackId, is dropped. No-op in the engine if no cue exists at
// that exact tick. Not on the UndoManager, matching every other cue edit.
// Returns the resulting cue list so the renderer refreshes in one round-trip.
JsonApi::Value Timeline_SetCueLandings(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_setCueLandings(tick: number, landings: object[])")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    TickTime tick; tick.ticks = static_cast<int64_t>(info[0].As<JsonApi::Number>().DoubleValue());
    JsonApi::Array listJs = info[1].As<JsonApi::Array>();

    std::vector<TrackLanding> landings;
    landings.reserve(listJs.Length());
    for (uint32_t i = 0; i < listJs.Length(); ++i) {
        JsonApi::Value itemValue = listJs.Get(i);
        if (!itemValue.IsObject()) continue;
        JsonApi::Object item = itemValue.As<JsonApi::Object>();

        TrackLanding l;  // defaults: one beat, from the bottom edge, no fade, "Land"
        const auto readFloat = [](JsonApi::Object obj, const char* key, float& out) {
            if (!obj.Has(key) || !obj.Get(key).IsNumber()) return;
            const double value = obj.Get(key).As<JsonApi::Number>().DoubleValue();
            if (std::isfinite(value)) out = static_cast<float>(value);
        };
        if (item.Has("trackId") && item.Get("trackId").IsNumber()) {
            const double value = item.Get("trackId").As<JsonApi::Number>().DoubleValue();
            if (std::isfinite(value) && value >= 0.0 && value <= 2147483647.0)
                l.trackId = static_cast<int>(value);
        }
        if (item.Has("leadInTicks") && item.Get("leadInTicks").IsNumber()) {
            const double value = item.Get("leadInTicks").As<JsonApi::Number>().DoubleValue();
            if (std::isfinite(value)) {
                l.leadInTicks = static_cast<int64_t>(
                    std::clamp(value, -9007199254740991.0, 9007199254740991.0));
            }
        }
        if (item.Has("from") && item.Get("from").IsString())
            l.from = stringToTrackLandingFrom(item.Get("from").As<JsonApi::String>().Utf8Value());
        readFloat(item, "edgeAngleDeg", l.edgeAngleDeg);
        if (item.Has("custom") && item.Get("custom").IsObject()) {
            JsonApi::Object customJs = item.Get("custom").As<JsonApi::Object>();
            readFloat(customJs, "x", l.customX);
            readFloat(customJs, "y", l.customY);
            readFloat(customJs, "w", l.customW);
            readFloat(customJs, "h", l.customH);
        }
        readFloat(item, "fromOpacity", l.fromOpacity);
        if (item.Has("easing") && item.Get("easing").IsObject()) {
            JsonApi::Object easingJs = item.Get("easing").As<JsonApi::Object>();
            readFloat(easingJs, "x1", l.easing.x1);
            readFloat(easingJs, "y1", l.easing.y1);
            readFloat(easingJs, "x2", l.easing.x2);
            readFloat(easingJs, "y2", l.easing.y2);
        }
        landings.push_back(l);
    }

    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    g_timeline->setCueLandings(tick, landings);
    return gridCuesToJs(env, g_timeline->getGridCues());
}

// timeline_reflowCueLandings(tick: number, leadInTicks: number) → GridCue[] (post-mutation)
// Reflow: adds or replaces a "whereItWas" landing, with this lead-in, for every
// track whose canvas rect differs between the outgoing snapshot and this cue's
// snapshot. Tracks that are in the cue's snapshot but not in the outgoing one are
// left alone, and landings for other tracks are kept. No-op if no cue exists at
// that tick or its snapshot no longer resolves. Returns the resulting cue list.
JsonApi::Value Timeline_ReflowCueLandings(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_reflowCueLandings(tick: number, leadInTicks?: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    TickTime tick; tick.ticks = static_cast<int64_t>(info[0].As<JsonApi::Number>().DoubleValue());
    int64_t leadInTicks = TrackLanding::kDefaultLeadInTicks;
    if (info.Length() >= 2 && info[1].IsNumber()) {
        const double value = info[1].As<JsonApi::Number>().DoubleValue();
        if (std::isfinite(value)) {
            leadInTicks = static_cast<int64_t>(std::clamp(
                value, 0.0, static_cast<double>(TrackLanding::kMaxLeadInTicks)));
        }
    }

    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    g_timeline->reflowCueLandings(tick, leadInTicks);
    return gridCuesToJs(env, g_timeline->getGridCues());
}

// timeline_getDefaultSnapshot() → string (the default/"Base" snapshot id).
JsonApi::Value Timeline_GetDefaultSnapshot(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    return JsonApi::String::New(env, g_timeline->getDefaultSnapshotId());
}

JsonApi::Value Timeline_GetGridLayout(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    return gridLayoutToJs(env, g_timeline->getGridLayout());
}

// timeline_setGridLayout(layout) — replaces entire grid layout, undo-tracked
void Timeline_SetGridLayout(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setGridLayout(layout: object)")
            .ThrowAsJavaScriptException();
        return;
    }
    BridgeCallLog log("timeline.setGridLayout");
    GridLayout layout = jsToGridLayout(info[0].As<JsonApi::Object>());
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<SetGridLayoutCommand>(std::move(layout), *g_timeline),
            *g_timeline);
    }
    log.done();
}

// timeline_assignTrackToGrid(trackId, gridX, gridY, spanX, spanY)
void Timeline_AssignTrackToGrid(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 5 || !info[0].IsNumber() || !info[1].IsNumber() ||
        !info[2].IsNumber() || !info[3].IsNumber() || !info[4].IsNumber()) {
        JsonApi::TypeError::New(env,
            "timeline_assignTrackToGrid(trackId, gridX, gridY, spanX, spanY)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    int gridX   = info[1].As<JsonApi::Number>().Int32Value();
    int gridY   = info[2].As<JsonApi::Number>().Int32Value();
    int spanX   = info[3].As<JsonApi::Number>().Int32Value();
    int spanY   = info[4].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.assignTrackToGrid");
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<AssignTrackToGridCommand>(trackId, gridX, gridY, spanX, spanY, *g_timeline),
            *g_timeline);
    }

    // Track is now on a normal grid cell (AssignTrackToGridCommand never
    // targets chorus/crash — those use SetChorusTrack / SetCrashOverlay).
    // Enqueue proxies for every unique region referenced by clips on this
    // track. maybeEnqueueRegionProxy is idempotent (skips regions that
    // already have a valid on-disk proxy), so no-op for unchanged regions.
    {
        std::unordered_set<int> seenRegions;
        for (const Clip* c : g_timeline->getAllClips()) {
            if (!c || c->trackId != trackId) continue;
            if (!seenRegions.insert(c->regionId).second) continue;
            maybeEnqueueRegionProxy(c->regionId, trackId);
        }
    }

    log.done(std::to_string(trackId));
}

// timeline_assignTrackToGridWithZOrder(trackId, gridX, gridY, spanX, spanY, zOrder)
// Atomic placement with explicit zOrder — used by drag-to-place so the new
// slot can land on top in a single undo step.
void Timeline_AssignTrackToGridWithZOrder(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 6 || !info[0].IsNumber() || !info[1].IsNumber() ||
        !info[2].IsNumber() || !info[3].IsNumber() || !info[4].IsNumber() ||
        !info[5].IsNumber()) {
        JsonApi::TypeError::New(env,
            "timeline_assignTrackToGridWithZOrder(trackId, gridX, gridY, spanX, spanY, zOrder)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    int gridX   = info[1].As<JsonApi::Number>().Int32Value();
    int gridY   = info[2].As<JsonApi::Number>().Int32Value();
    int spanX   = info[3].As<JsonApi::Number>().Int32Value();
    int spanY   = info[4].As<JsonApi::Number>().Int32Value();
    int zOrder  = info[5].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.assignTrackToGridWithZOrder");
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<AssignTrackToGridCommand>(trackId, gridX, gridY,
                                                       spanX, spanY, zOrder,
                                                       *g_timeline),
            *g_timeline);
    }

    // Mirror the proxy enqueue side effect from the standard assign path —
    // ensures clips on this track have on-disk proxies for the preview.
    {
        std::unordered_set<int> seenRegions;
        for (const Clip* c : g_timeline->getAllClips()) {
            if (!c || c->trackId != trackId) continue;
            if (!seenRegions.insert(c->regionId).second) continue;
            maybeEnqueueRegionProxy(c->regionId, trackId);
        }
    }

    log.done(std::to_string(trackId));
}

// timeline_removeTrackFromGrid(trackId)
void Timeline_RemoveTrackFromGrid(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_removeTrackFromGrid(trackId: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.removeTrackFromGrid");
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<RemoveTrackFromGridCommand>(trackId, *g_timeline),
            *g_timeline);
    }
    log.done(std::to_string(trackId));
}

// timeline_setFullscreenLayers(layers: Array<{trackId, placement, opacity}>)
// Atomically replaces the entire fullscreen layer stack.
void Timeline_SetFullscreenLayers(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env,
            "timeline_setFullscreenLayers(layers: Array<{trackId, placement, opacity}>)")
            .ThrowAsJavaScriptException();
        return;
    }

    JsonApi::Array arr = info[0].As<JsonApi::Array>();
    std::vector<FullscreenLayer> layers;
    layers.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        if (!arr.Get(i).IsObject()) continue;
        layers.push_back(jsToFullscreenLayer(arr.Get(i).As<JsonApi::Object>()));
    }
    // The current UI has no per-layer zOrder concept — its only ordering signal
    // is placement + array position. Derive canonical zOrders (behind<grid<front)
    // relative to the current grid so setFullscreenLayers stores a valid global
    // ordering; the command/undo then preserve those exact values verbatim. A
    // future interleaving UI will pass explicit zOrders and skip this.
    if (!jsFullscreenLayersHaveZOrder(arr))
        assignCanonicalFullscreenZOrders(layers, g_timeline->getGridLayout().slots);

    BridgeCallLog log("timeline.setFullscreenLayers");
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<SetFullscreenLayersCommand>(layers, *g_timeline),
            *g_timeline);
    }

    // Fullscreen layers always stream from the original — drop region proxies
    // for clips on every referenced track. Dedup by (trackId, regionId) so a
    // shared track or shared region isn't invalidated multiple times.
    std::unordered_set<int> referencedTracks;
    // A boxed (free) layer is cell-sized: it keeps its region proxies like a
    // grid cell did, so moving or arranging layers never churns them.
    for (const auto& fl : layers) {
        if (fl.trackId >= 0 && !fl.hasBox) referencedTracks.insert(fl.trackId);
    }
    if (!referencedTracks.empty()) {
        std::unordered_set<int> seenRegions;
        for (const Clip* c : g_timeline->getAllClips()) {
            if (!c || !referencedTracks.count(c->trackId)) continue;
            if (!seenRegions.insert(c->regionId).second) continue;
            invalidateRegionProxy(c->regionId);
        }
    }

    log.done("count=" + std::to_string(layers.size()));
}

// timeline_setPlacementZOrder(trackId, zOrder)
// Sets the single, globally-comparable compositing zOrder for a track's video
// placement — grid slot OR fullscreen layer — in one undo step. This is the
// engine entry point a future Video-tab reorder UI calls to slide a fullscreen
// layer between two grid cells (or reorder grid cells). Compositing order only;
// unrelated to timeline_setTrackOrder (audio/mixer arrangement).
void Timeline_SetPlacementZOrder(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_setPlacementZOrder(trackId: number, zOrder: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    int zOrder  = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.setPlacementZOrder");
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<SetPlacementZOrderCommand>(trackId, zOrder, *g_timeline),
            *g_timeline);
    }
    log.done(std::to_string(trackId) + " z=" + std::to_string(zOrder));
}

// timeline_setPreviewFps(fps)
void Timeline_SetPreviewFps(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_setPreviewFps(fps: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    int fps = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.setPreviewFps");
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<SetPreviewFpsCommand>(fps, *g_timeline),
            *g_timeline);
    }
    log.done(std::to_string(fps));
}

// timeline_setTrackRoutes(trackId, { targetTrackId, sends: [{ targetTrackId, gain }] })
// — FL multi-wiring. Replaces the track's WHOLE audible destination set (primary
// output, -1 = Master, plus extra sends) in one undo step. Returns
// { ok: true, targetTrackId, sends } or { ok: false, reason }.
JsonApi::Value Timeline_SetTrackRoutes(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_setTrackRoutes(trackId: number, routes: { targetTrackId, sends })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int sourceTrackId = info[0].As<JsonApi::Number>().Int32Value();
    JsonApi::Object payload = info[1].As<JsonApi::Object>();
    BridgeCallLog log("timeline.setTrackRoutes");

    const int targetTrackId = payload.Has("targetTrackId") && payload.Get("targetTrackId").IsNumber()
        ? payload.Get("targetTrackId").As<JsonApi::Number>().Int32Value() : -1;
    std::vector<TrackSend> sends;
    if (payload.Has("sends") && payload.Get("sends").IsArray()) {
        JsonApi::Array arr = payload.Get("sends").As<JsonApi::Array>();
        for (uint32_t k = 0; k < arr.Length(); ++k) {
            if (!arr.Get(k).IsObject()) continue;
            JsonApi::Object e = arr.Get(k).As<JsonApi::Object>();
            TrackSend send;
            send.targetTrackId = e.Has("targetTrackId") && e.Get("targetTrackId").IsNumber()
                ? e.Get("targetTrackId").As<JsonApi::Number>().Int32Value() : -1;
            send.gain = e.Has("gain") && e.Get("gain").IsNumber()
                ? e.Get("gain").As<JsonApi::Number>().FloatValue() : 1.0f;
            sends.push_back(send);
        }
    }

    auto result = xleth::validateTrackRoutes(*g_timeline, sourceTrackId, targetTrackId, sends);
    JsonApi::Object ret = JsonApi::Object::New(env);
    if (!result.ok()) {
        ret.Set("ok",     JsonApi::Boolean::New(env, false));
        ret.Set("reason", JsonApi::String::New(env, result.reasonString()));
        log.done(std::string("rejected:") + result.reasonString());
        return ret;
    }

    g_undoManager->execute(
        std::make_unique<SetTrackRoutesCommand>(sourceTrackId, targetTrackId, sends, *g_timeline),
        *g_timeline);
    audioEngine->refreshLivePresentationLatency();

    const TrackInfo* t = g_timeline->getTrack(sourceTrackId);
    ret.Set("ok",            JsonApi::Boolean::New(env, true));
    ret.Set("targetTrackId", JsonApi::Number::New(env, targetTrackId));
    if (t) ret.Set("sends", trackSendsToJs(env, *t));
    log.done(std::to_string(sourceTrackId) + "->" + std::to_string(targetTrackId)
             + " +" + std::to_string(sends.size()) + " sends");
    return ret;
}

// timeline_setTrackSendGain(trackId, targetTrackId, gain) — live level of one
// existing send (knob drag). Not undo-tracked, like the fader. { ok } | { ok:false, reason }.
JsonApi::Value Timeline_SetTrackSendGain(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env,
            "timeline_setTrackSendGain(trackId: number, targetTrackId: number, gain: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int   sourceTrackId = info[0].As<JsonApi::Number>().Int32Value();
    const int   targetTrackId = info[1].As<JsonApi::Number>().Int32Value();
    const float gain          = info[2].As<JsonApi::Number>().FloatValue();
    // A live knob: applied and published per step, one undo entry per drag.
    auto read = [sourceTrackId, targetTrackId] {
        if (const TrackInfo* t = g_timeline->getTrack(sourceTrackId))
            for (const auto& send : t->sends)
                if (send.targetTrackId == targetTrackId) return send.gain;
        return 0.0f;
    };
    const float before = read();
    const auto result = g_timeline->setTrackSendGain(sourceTrackId, targetTrackId, gain);
    if (result.ok()) {
        publishLiveTimelineEdit();
        recordMixValue("send:" + std::to_string(sourceTrackId) + ":" + std::to_string(targetTrackId),
            "Send from " + mixOwnerName(sourceTrackId) + " to " + mixOwnerName(targetTrackId), before, read,
            [sourceTrackId, targetTrackId](const float& g) {
                g_timeline->setTrackSendGain(sourceTrackId, targetTrackId, g);   // the undo hook publishes
            });
    }
    JsonApi::Object ret = JsonApi::Object::New(env);
    ret.Set("ok", JsonApi::Boolean::New(env, result.ok()));
    if (!result.ok())
        ret.Set("reason", JsonApi::String::New(env, result.reasonString()));
    return ret;
}

// timeline_setTrackOutputRoute(trackId, targetTrackId) — undo-tracked route change.
// targetTrackId = -1 means Master (default). Returns { ok: bool, targetTrackId? }
// or { ok: false, reason: string }.
JsonApi::Value Timeline_SetTrackOutputRoute(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env,
            "timeline_setTrackOutputRoute(trackId: number, targetTrackId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int sourceTrackId  = info[0].As<JsonApi::Number>().Int32Value();
    int targetTrackId  = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.setTrackOutputRoute");

    auto result = xleth::validateTrackOutputRoute(*g_timeline, sourceTrackId, targetTrackId);

    JsonApi::Object ret = JsonApi::Object::New(env);
    if (!result.ok()) {
        ret.Set("ok",     JsonApi::Boolean::New(env, false));
        ret.Set("reason", JsonApi::String::New(env, result.reasonString()));
        log.done(std::string("rejected:") + result.reasonString());
        return ret;
    }

    g_undoManager->execute(
        std::make_unique<SetTrackOutputRouteCommand>(sourceTrackId, targetTrackId, *g_timeline),
        *g_timeline);

    ret.Set("ok",           JsonApi::Boolean::New(env, true));
    ret.Set("targetTrackId", JsonApi::Number::New(env, targetTrackId));
    log.done(std::to_string(sourceTrackId) + "->" + std::to_string(targetTrackId));
    return ret;
}

// timeline_getRouting() — returns an array of per-track routing entries:
//   { trackId, outputRoute: { targetTrackId }, sidechainRoutes: [ … ] }
// Each sidechain entry carries a stable `status` (ok | stale_target_track |
// stale_effect_instance | invalid) computed against live engine state — NEVER an
// APG node id. Read-only; the output-route shape is unchanged for backward compat
// with the Prompt 3 mixer store. Effect-instance resolution is best-effort: when
// the audio engine is not initialised it is skipped (status falls back to ok /
// stale_target_track), so stale routes are reported, never silently dropped.
JsonApi::Value Timeline_GetRouting(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    auto tracks = g_timeline->getAllTracks();
    JsonApi::Array arr = JsonApi::Array::New(env, tracks.size());
    for (size_t i = 0; i < tracks.size(); ++i) {
        const TrackInfo& t = *tracks[i];
        JsonApi::Object entry = JsonApi::Object::New(env);
        entry.Set("trackId", JsonApi::Number::New(env, t.id));
        JsonApi::Object route = JsonApi::Object::New(env);
        route.Set("targetTrackId", JsonApi::Number::New(env, t.outputRoute.targetTrackId));
        entry.Set("outputRoute", route);
        entry.Set("sends", trackSendsToJs(env, t));

        JsonApi::Array scArr = JsonApi::Array::New(env, t.sidechainRoutes.size());
        for (size_t k = 0; k < t.sidechainRoutes.size(); ++k) {
            const SidechainRoute& sc = t.sidechainRoutes[k];
            JsonApi::Object e = JsonApi::Object::New(env);
            e.Set("routeId",                JsonApi::String::New(env, sc.routeId));
            e.Set("sourceTrackId",          JsonApi::Number::New(env, t.id));
            e.Set("targetTrackId",          JsonApi::Number::New(env, sc.targetTrackId));
            e.Set("targetEffectInstanceId", JsonApi::String::New(env, sc.targetEffectInstanceId));
            e.Set("gain",                   JsonApi::Number::New(env, sc.gain));
            e.Set("preFader",               JsonApi::Boolean::New(env, sc.preFader));
            e.Set("enabled",                JsonApi::Boolean::New(env, sc.enabled));

            // Status: stale_target_track (track gone) > stale_effect_instance
            // (track present, effect missing) > unsupported (resolves but exposes
            // no sidechain input — e.g. a now-incapable VST after re-probe) >
            // invalid (structurally broken) > ok. Never crashes / never deletes.
            // A track-level route (empty effect id, FL "Sidechain to this
            // track") only needs its target track to exist.
            const char* status = "ok";
            if (!g_timeline->getTrack(sc.targetTrackId)) {
                status = "stale_target_track";
            } else if (sc.targetEffectInstanceId.empty()) {
                status = "ok";
            } else if (isInitialised()) {
                auto& mix = audioEngine->getMixEngine();
                int nodeId = mix.getEffectNodeIdForInstance(sc.targetTrackId,
                                                            sc.targetEffectInstanceId);
                if (nodeId < 0) status = "stale_effect_instance";
                else if (!mix.isEffectInstanceSidechainCapable(sc.targetTrackId,
                                                               sc.targetEffectInstanceId))
                    status = "unsupported";
            }
            e.Set("status", JsonApi::String::New(env, status));
            scArr.Set(static_cast<uint32_t>(k), e);
        }
        entry.Set("sidechainRoutes", scArr);
        arr.Set(static_cast<uint32_t>(i), entry);
    }
    return arr;
}

// ─── Sidechain route mutations (Prompt 4B) ────────────────────────────────────
// Build a resolver answering whether targetEffectInstanceId resolves on a target
// track via the Prompt 4A lookup. Returns an empty std::function when the audio
// engine is not initialised so the model-only validation path is used.
static xleth::SidechainEffectResolver makeSidechainEffectResolver()
{
    if (!isInitialised())
        return {};
    return [](int targetTrackId, const std::string& effectInstanceId) -> bool {
        return audioEngine->getMixEngine()
                   .getEffectNodeIdForInstance(targetTrackId, effectInstanceId) >= 0;
    };
}

// VST-SC.3: build a resolver answering whether a (resolvable) target effect
// instance is actually sidechain-capable — used after the existence resolver so
// an incapable target (stereo-only VST) is rejected with sidechain_unsupported
// instead of silently stored. Empty when the engine is not initialised (the
// capability check is then skipped, matching the existence resolver).
static xleth::SidechainCapabilityResolver makeSidechainCapabilityResolver()
{
    if (!isInitialised())
        return {};
    return [](int targetTrackId, const std::string& effectInstanceId) -> bool {
        return audioEngine->getMixEngine()
                   .isEffectInstanceSidechainCapable(targetTrackId, effectInstanceId);
    };
}

// timeline_addSidechainRoute(sourceTrackId, { targetTrackId, targetEffectInstanceId,
//   gain?, preFader?, enabled? }) → { ok:true, routeId } | { ok:false, reason }.
// routeId is generated here (never supplied by the renderer); undo-tracked.
JsonApi::Value Timeline_AddSidechainRoute(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_addSidechainRoute(sourceTrackId: number, route: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int sourceTrackId   = info[0].As<JsonApi::Number>().Int32Value();
    JsonApi::Object payload = info[1].As<JsonApi::Object>();
    BridgeCallLog log("timeline.addSidechainRoute");

    SidechainRoute route;
    route.routeId = juce::Uuid().toDashedString().toStdString();
    route.targetTrackId = payload.Has("targetTrackId") && payload.Get("targetTrackId").IsNumber()
        ? payload.Get("targetTrackId").As<JsonApi::Number>().Int32Value() : -1;
    route.targetEffectInstanceId =
        payload.Has("targetEffectInstanceId") && payload.Get("targetEffectInstanceId").IsString()
            ? payload.Get("targetEffectInstanceId").As<JsonApi::String>().Utf8Value() : std::string{};
    route.gain = payload.Has("gain") && payload.Get("gain").IsNumber()
        ? payload.Get("gain").As<JsonApi::Number>().FloatValue() : 1.0f;
    route.preFader = payload.Has("preFader") && payload.Get("preFader").IsBoolean()
        ? payload.Get("preFader").As<JsonApi::Boolean>().Value() : false;
    route.enabled = payload.Has("enabled") && payload.Get("enabled").IsBoolean()
        ? payload.Get("enabled").As<JsonApi::Boolean>().Value() : true;

    auto result = xleth::validateSidechainRoute(*g_timeline, sourceTrackId, route,
                                                makeSidechainEffectResolver(),
                                                makeSidechainCapabilityResolver());

    JsonApi::Object ret = JsonApi::Object::New(env);
    if (!result.ok()) {
        ret.Set("ok",     JsonApi::Boolean::New(env, false));
        ret.Set("reason", JsonApi::String::New(env, result.reasonString()));
        log.done(std::string("rejected:") + result.reasonString());
        return ret;
    }

    g_undoManager->execute(
        std::make_unique<AddSidechainRouteCommand>(sourceTrackId, route), *g_timeline);
    audioEngine->refreshLivePresentationLatency();

    ret.Set("ok",      JsonApi::Boolean::New(env, true));
    ret.Set("routeId", JsonApi::String::New(env, route.routeId));
    log.done(std::to_string(sourceTrackId) + "->" + std::to_string(route.targetTrackId)
             + " " + route.routeId);
    return ret;
}

// timeline_removeSidechainRoute(sourceTrackId, routeId) → { ok } | { ok:false, reason }.
JsonApi::Value Timeline_RemoveSidechainRoute(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString()) {
        JsonApi::TypeError::New(env,
            "timeline_removeSidechainRoute(sourceTrackId: number, routeId: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int         sourceTrackId = info[0].As<JsonApi::Number>().Int32Value();
    std::string routeId       = info[1].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("timeline.removeSidechainRoute");

    // Validate existence first so a no-op never creates an undo entry.
    JsonApi::Object ret = JsonApi::Object::New(env);
    const TrackInfo* t = g_timeline->getTrack(sourceTrackId);
    bool exists = false;
    if (t) {
        for (const auto& r : t->sidechainRoutes)
            if (r.routeId == routeId) { exists = true; break; }
    }
    if (!exists) {
        ret.Set("ok",     JsonApi::Boolean::New(env, false));
        ret.Set("reason", JsonApi::String::New(env, t ? "unknown_route" : "unknown_source_track"));
        log.done("rejected");
        return ret;
    }

    g_undoManager->execute(
        std::make_unique<RemoveSidechainRouteCommand>(sourceTrackId, routeId, *g_timeline),
        *g_timeline);
    audioEngine->refreshLivePresentationLatency();

    ret.Set("ok", JsonApi::Boolean::New(env, true));
    log.done(std::to_string(sourceTrackId) + " " + routeId);
    return ret;
}

// timeline_setSidechainRouteParams(sourceTrackId, routeId, { gain?, preFader?,
//   enabled? }) → { ok } | { ok:false, reason }. Target is immutable; only the
// mutable params change. Undo-tracked.
JsonApi::Value Timeline_SetSidechainRouteParams(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsString() || !info[2].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_setSidechainRouteParams(sourceTrackId: number, routeId: string, params: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int          sourceTrackId = info[0].As<JsonApi::Number>().Int32Value();
    std::string  routeId       = info[1].As<JsonApi::String>().Utf8Value();
    JsonApi::Object payload       = info[2].As<JsonApi::Object>();
    BridgeCallLog log("timeline.setSidechainRouteParams");

    // Seed params from the existing route so omitted keys are left unchanged.
    JsonApi::Object ret = JsonApi::Object::New(env);
    const TrackInfo* t = g_timeline->getTrack(sourceTrackId);
    const SidechainRoute* cur = nullptr;
    if (t) {
        for (const auto& r : t->sidechainRoutes)
            if (r.routeId == routeId) { cur = &r; break; }
    }
    if (!cur) {
        ret.Set("ok",     JsonApi::Boolean::New(env, false));
        ret.Set("reason", JsonApi::String::New(env, t ? "unknown_route" : "unknown_source_track"));
        log.done("rejected");
        return ret;
    }

    xleth::SidechainRouteParams params;
    params.gain = payload.Has("gain") && payload.Get("gain").IsNumber()
        ? payload.Get("gain").As<JsonApi::Number>().FloatValue() : cur->gain;
    params.preFader = payload.Has("preFader") && payload.Get("preFader").IsBoolean()
        ? payload.Get("preFader").As<JsonApi::Boolean>().Value() : cur->preFader;
    params.enabled = payload.Has("enabled") && payload.Get("enabled").IsBoolean()
        ? payload.Get("enabled").As<JsonApi::Boolean>().Value() : cur->enabled;

    if (!std::isfinite(params.gain)) {
        ret.Set("ok",     JsonApi::Boolean::New(env, false));
        ret.Set("reason", JsonApi::String::New(env, "invalid_gain"));
        log.done("rejected:invalid_gain");
        return ret;
    }

    g_undoManager->execute(
        std::make_unique<SetSidechainRouteParamsCommand>(sourceTrackId, routeId, params, *g_timeline),
        *g_timeline);
    audioEngine->refreshLivePresentationLatency();

    ret.Set("ok", JsonApi::Boolean::New(env, true));
    log.done(std::to_string(sourceTrackId) + " " + routeId);
    return ret;
}

// timeline_setTrackMuted(trackId, muted) — undo-tracked mute toggle
void Timeline_SetTrackMuted(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsBoolean()) {
        JsonApi::TypeError::New(env, "timeline_setTrackMuted(trackId: number, muted: boolean)")
            .ThrowAsJavaScriptException();
        return;
    }
    int  trackId = info[0].As<JsonApi::Number>().Int32Value();
    bool muted   = info[1].As<JsonApi::Boolean>().Value();
    BridgeCallLog log("timeline.setTrackMuted");

    g_undoManager->execute(
        std::make_unique<SetTrackMutedCommand>(trackId, muted, *g_timeline),
        *g_timeline);
    audioEngine->refreshLivePresentationLatency();
    // Grid compositor checks track mute live per tick, so no rebuild needed.
    log.done(std::to_string(trackId) + "=" + (muted ? "1" : "0"));
}

// timeline_setTrackVisualOnly(trackId, visualOnly) — undo-tracked visual-only toggle
void Timeline_SetTrackVisualOnly(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsBoolean()) {
        JsonApi::TypeError::New(env, "timeline_setTrackVisualOnly(trackId: number, visualOnly: boolean)")
            .ThrowAsJavaScriptException();
        return;
    }
    int  trackId    = info[0].As<JsonApi::Number>().Int32Value();
    bool visualOnly = info[1].As<JsonApi::Boolean>().Value();
    BridgeCallLog log("timeline.setTrackVisualOnly");

    g_undoManager->execute(
        std::make_unique<SetTrackVisualOnlyCommand>(trackId, visualOnly, *g_timeline),
        *g_timeline);
    audioEngine->refreshLivePresentationLatency();
    log.done(std::to_string(trackId) + "=" + (visualOnly ? "1" : "0"));
}

// timeline_setTrackVideoHidden(trackId, hidden) — undo-tracked: hide or show the track's
// picture, its audio untouched.
void Timeline_SetTrackVideoHidden(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsBoolean()) {
        JsonApi::TypeError::New(env, "timeline_setTrackVideoHidden(trackId: number, hidden: boolean)")
            .ThrowAsJavaScriptException();
        return;
    }
    int  trackId = info[0].As<JsonApi::Number>().Int32Value();
    bool hidden  = info[1].As<JsonApi::Boolean>().Value();
    BridgeCallLog log("timeline.setTrackVideoHidden");

    g_undoManager->execute(
        std::make_unique<SetTrackVideoHiddenCommand>(trackId, hidden, *g_timeline),
        *g_timeline);
    log.done(std::to_string(trackId) + "=" + (hidden ? "1" : "0"));
}

// timeline_setTrackSolo(trackId, solo) — undo-tracked solo toggle (audio only)
void Timeline_SetTrackSolo(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsBoolean()) {
        JsonApi::TypeError::New(env, "timeline_setTrackSolo(trackId: number, solo: boolean)")
            .ThrowAsJavaScriptException();
        return;
    }
    int  trackId = info[0].As<JsonApi::Number>().Int32Value();
    bool solo    = info[1].As<JsonApi::Boolean>().Value();
    BridgeCallLog log("timeline.setTrackSolo");

    g_undoManager->execute(
        std::make_unique<SetTrackSoloCommand>(trackId, solo, *g_timeline),
        *g_timeline);
    // Solo does not affect video — do NOT rebuild video events.
    audioEngine->refreshLivePresentationLatency();
    log.done(std::to_string(trackId) + "=" + (solo ? "1" : "0"));
}

// timeline_setTrackOrder(trackIds[]) - undo-tracked visible track order
JsonApi::Value Timeline_SetTrackOrder(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_setTrackOrder(trackIds: number[])")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    JsonApi::Array arr = info[0].As<JsonApi::Array>();
    std::vector<int> trackIds;
    trackIds.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        JsonApi::Value v = arr.Get(i);
        if (!v.IsNumber()) {
            JsonApi::TypeError::New(env, "timeline_setTrackOrder(trackIds: number[])")
                .ThrowAsJavaScriptException();
            return env.Undefined();
        }
        trackIds.push_back(v.As<JsonApi::Number>().Int32Value());
    }

    BridgeCallLog log("timeline.setTrackOrder");
    if (trackIds.size() != g_timeline->getAllTracks().size()) {
        log.done("rejected:count-mismatch");
        return JsonApi::Boolean::New(env, false);
    }

    std::unordered_set<int> seenTrackIds;
    for (int id : trackIds) {
        if (!g_timeline->getTrack(id)) {
            log.done("rejected:track-not-found");
            return JsonApi::Boolean::New(env, false);
        }
        if (!seenTrackIds.insert(id).second) {
            log.done("rejected:duplicate-track");
            return JsonApi::Boolean::New(env, false);
        }
    }

    g_undoManager->execute(
        std::make_unique<SetTrackOrderCommand>(trackIds, *g_timeline),
        *g_timeline);
    log.done("stored");
    return JsonApi::Boolean::New(env, true);
}

JsonApi::Value Timeline_SetTrackLayout(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    TrackLayout layout;
    if (info.Length() < 1 || !jsToTrackLayout(info[0], layout)) {
        JsonApi::TypeError::New(env, "timeline_setTrackLayout({ rootOrder, folders })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (!g_timeline->isTrackLayoutValid(layout))
        return JsonApi::Boolean::New(env, false);
    g_undoManager->execute(
        std::make_unique<SetTrackLayoutCommand>(std::move(layout), *g_timeline),
        *g_timeline);
    return JsonApi::Boolean::New(env, true);
}

JsonApi::Value Timeline_CreateTrackFolder(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_createTrackFolder({ name, trackIds?, rootIndex? })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    JsonApi::Object payload = info[0].As<JsonApi::Object>();
    if (!payload.Has("name") || !payload.Get("name").IsString())
        return JsonApi::Number::New(env, -1);
    std::string name = payload.Get("name").As<JsonApi::String>().Utf8Value();
    const auto first = name.find_first_not_of(" \t\r\n");
    const auto last = name.find_last_not_of(" \t\r\n");
    if (first == std::string::npos) return JsonApi::Number::New(env, -1);
    name = name.substr(first, last - first + 1);

    std::vector<int> trackIds;
    if (payload.Has("trackIds")) {
        if (!payload.Get("trackIds").IsArray()) return JsonApi::Number::New(env, -1);
        JsonApi::Array ids = payload.Get("trackIds").As<JsonApi::Array>();
        std::set<int> seen;
        for (uint32_t i = 0; i < ids.Length(); ++i) {
            if (!ids.Get(i).IsNumber()) return JsonApi::Number::New(env, -1);
            const int id = ids.Get(i).As<JsonApi::Number>().Int32Value();
            if (!g_timeline->getTrack(id) || !seen.insert(id).second)
                return JsonApi::Number::New(env, -1);
            trackIds.push_back(id);
        }
    }
    int rootIndex = static_cast<int>(g_timeline->getTrackLayout().rootOrder.size());
    if (payload.Has("rootIndex")) {
        if (!payload.Get("rootIndex").IsNumber()) return JsonApi::Number::New(env, -1);
        rootIndex = payload.Get("rootIndex").As<JsonApi::Number>().Int32Value();
    }
    auto command = std::make_unique<CreateTrackFolderCommand>(
        name, trackIds, rootIndex, *g_timeline);
    auto* commandPtr = command.get();
    g_undoManager->execute(std::move(command), *g_timeline);
    return JsonApi::Number::New(env, commandPtr->folderId());
}

JsonApi::Value Timeline_SetTrackFolderName(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString())
        return JsonApi::Boolean::New(env, false);
    const int folderId = info[0].As<JsonApi::Number>().Int32Value();
    std::string name = info[1].As<JsonApi::String>().Utf8Value();
    const auto first = name.find_first_not_of(" \t\r\n");
    const auto last = name.find_last_not_of(" \t\r\n");
    if (first == std::string::npos) return JsonApi::Boolean::New(env, false);
    name = name.substr(first, last - first + 1);
    bool exists = false;
    for (const auto& folder : g_timeline->getTrackLayout().folders)
        if (folder.id == folderId) exists = true;
    if (!exists) return JsonApi::Boolean::New(env, false);
    g_undoManager->execute(
        std::make_unique<RenameTrackFolderCommand>(folderId, name, *g_timeline),
        *g_timeline);
    return JsonApi::Boolean::New(env, true);
}

JsonApi::Value Timeline_SetTrackFolderCollapsed(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsBoolean())
        return JsonApi::Boolean::New(env, false);
    const int folderId = info[0].As<JsonApi::Number>().Int32Value();
    bool exists = false;
    for (const auto& folder : g_timeline->getTrackLayout().folders)
        if (folder.id == folderId) exists = true;
    if (!exists) return JsonApi::Boolean::New(env, false);
    g_undoManager->execute(std::make_unique<SetTrackFolderCollapsedCommand>(
        folderId, info[1].As<JsonApi::Boolean>().Value(), *g_timeline), *g_timeline);
    return JsonApi::Boolean::New(env, true);
}

JsonApi::Value Timeline_RemoveTrackFolder(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber())
        return JsonApi::Boolean::New(env, false);
    const int folderId = info[0].As<JsonApi::Number>().Int32Value();
    bool exists = false;
    for (const auto& folder : g_timeline->getTrackLayout().folders)
        if (folder.id == folderId) exists = true;
    if (!exists) return JsonApi::Boolean::New(env, false);
    g_undoManager->execute(
        std::make_unique<RemoveTrackFolderCommand>(folderId, *g_timeline),
        *g_timeline);
    return JsonApi::Boolean::New(env, true);
}

// timeline_setTrackName(trackId, name) — undo-tracked rename
void Timeline_SetTrackName(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString()) {
        JsonApi::TypeError::New(env, "timeline_setTrackName(trackId: number, name: string)")
            .ThrowAsJavaScriptException();
        return;
    }
    int         trackId = info[0].As<JsonApi::Number>().Int32Value();
    std::string name    = info[1].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("timeline.setTrackName");

    g_undoManager->execute(
        std::make_unique<SetTrackNameCommand>(trackId, name, *g_timeline),
        *g_timeline);
    log.done(std::to_string(trackId) + "=\"" + name + "\"");
}

// timeline_setTrackFxMode(trackId, mode) -> true on success, false for unknown track.
// Undo-tracked: FX ownership transfer is a timeline mutation like any other.
JsonApi::Value Timeline_SetTrackFxMode(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString()) {
        JsonApi::TypeError::New(env, "timeline_setTrackFxMode(trackId: number, mode: 'chain'|'graph')")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const std::string modeString = info[1].As<JsonApi::String>().Utf8Value();
    const TrackFxMode mode = stringToTrackFxMode(modeString);
    BridgeCallLog log("timeline.setTrackFxMode");

    const bool ok = g_timeline->getTrack(trackId) != nullptr;
    if (ok) {
        g_undoManager->execute(
            std::make_unique<SetTrackFxModeCommand>(trackId, mode, *g_timeline),
            *g_timeline);
    }
    // Envelope modulation is active only for graph-mode tracks, so switching mode
    // arms or disarms this track's envelopes. The UndoManager post-mutation hook
    // already refreshes on execute/undo/redo — no explicit call needed here.
    log.done(ok ? trackFxModeToString(mode) : "track-not-found");
    return JsonApi::Boolean::New(env, ok);
}

// timeline_setTrackGraphState(trackId, graphState, undoable?) -> true on success.
// Renderer owns graphState semantics; the engine stores this JSON opaquely.
//
// Undo-tracked by default: an FX Graph structural edit is a timeline mutation, and
// leaving it off the stack made a global Ctrl+Z revert whatever unrelated edit came
// before it. Pass undoable === false for writes that are not user edits — camera
// pan/zoom, and the load-time repair write-back — so they never become undo steps.
JsonApi::Value Timeline_SetTrackGraphState(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_setTrackGraphState(trackId: number, graphState: any, undoable?: boolean)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const nlohmann::json graphState = valueToJson(info[1]);
    const bool undoable = !(info.Length() >= 3 && info[2].IsBoolean()
                            && !info[2].As<JsonApi::Boolean>().Value());
    BridgeCallLog log("timeline.setTrackGraphState");

    bool ok = false;
    if (undoable) {
        ok = g_timeline->getTrack(trackId) != nullptr;
        if (ok) {
            g_undoManager->execute(
                std::make_unique<SetTrackGraphStateCommand>(trackId, graphState, *g_timeline),
                *g_timeline);
        }
    } else {
        ok = g_timeline->setTrackGraphState(trackId, graphState);
        // The engine still stores graphState opaquely — it is never interpreted here.
        // But the Envelope Controller's and LFO Modulator's DEFINITIONS live inside
        // it, so the engine-side snapshots have to be rebuilt whenever it changes.
        // On the undoable path the UndoManager post-mutation hook does this for
        // execute/undo/redo alike.
        if (ok && audioEngine) {
            audioEngine->getMixEngine().refreshEnvelopeDefinitions();
            audioEngine->getMixEngine().refreshLfoDefinitions();
        }
    }
    log.done(ok ? (undoable ? "stored" : "stored(no-undo)") : "track-not-found");
    return JsonApi::Boolean::New(env, ok);
}

// timeline_setPatternName(patternId, name) — undo-tracked rename
void Timeline_SetPatternName(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString()) {
        JsonApi::TypeError::New(env, "timeline_setPatternName(patternId: number, name: string)")
            .ThrowAsJavaScriptException();
        return;
    }
    int         patternId = info[0].As<JsonApi::Number>().Int32Value();
    std::string name      = info[1].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("timeline.setPatternName");

    g_undoManager->execute(
        std::make_unique<SetPatternNameCommand>(patternId, name, *g_timeline),
        *g_timeline);
    log.done(std::to_string(patternId) + "=\"" + name + "\"");
}

// timeline_setPatternRegion(patternId, regionId) — undo-tracked region change
void Timeline_SetPatternRegion(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_setPatternRegion(patternId: number, regionId: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    int patternId = info[0].As<JsonApi::Number>().Int32Value();
    int regionId  = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.setPatternRegion");

    g_undoManager->execute(
        std::make_unique<SetPatternRegionCommand>(patternId, regionId, *g_timeline),
        *g_timeline);
    refreshSamplerForPattern(patternId);
    log.done(std::to_string(patternId) + " region=" + std::to_string(regionId));
}

// timeline_addTrack({ name, volume?, pan?, muted?, solo?, order? }) → id
JsonApi::Value Timeline_AddTrack(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_addTrack({ name, volume?, pan?, muted?, solo?, order? })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.addTrack");

    TrackInfo t = jsToTrack(info[0].As<JsonApi::Object>());
    g_undoManager->execute(std::make_unique<AddTrackCommand>(t), *g_timeline);
    syncMixerTrackSlots(false);

    // The newly added track always has the highest ID; getAllTracks() returns
    // visible timeline order, so compute the max explicitly.
    auto tracks = g_timeline->getAllTracks();
    int newId = -1;
    for (const auto* track : tracks) {
        if (track)
            newId = std::max(newId, track->id);
    }
    log.done(std::to_string(newId));
    return JsonApi::Number::New(env, newId);
}

// timeline_removeTrack(id, opts?) — cascades to clips on that track.
// opts (optional, STRICT): { keepOnScreenTick?: number >= 0 }. Motion view:
// the removed track's children detach in the SAME undo step, each keeping its
// on-screen pose at keepOnScreenTick (default 0). Unknown field, wrong type or
// a non-finite / negative tick throws.
void Timeline_RemoveTrack(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    const char* sig = "timeline_removeTrack(id: number, opts?: { keepOnScreenTick?: number })";
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, sig).ThrowAsJavaScriptException();
        return;
    }
    int id = info[0].As<JsonApi::Number>().Int32Value();
    double keepOnScreenTick = 0.0;
    if (info.Length() >= 2 && !info[1].IsUndefined() && !info[1].IsNull()) {
        if (!info[1].IsObject() || info[1].IsArray()) {
            JsonApi::TypeError::New(env, std::string(sig) + ": opts must be an object").ThrowAsJavaScriptException();
            return;
        }
        const nlohmann::json opts = valueToJson(info[1]);
        for (auto it = opts.begin(); it != opts.end(); ++it) {
            if (it.key() != "keepOnScreenTick") {
                JsonApi::TypeError::New(env, std::string(sig) + ": unknown field '" + it.key()
                    + "' (keepOnScreenTick)").ThrowAsJavaScriptException();
                return;
            }
        }
        if (opts.contains("keepOnScreenTick")) {
            const nlohmann::json& t = opts["keepOnScreenTick"];
            // Upper bound 2^53: the keep-on-screen solve casts the tick to int64.
            if (!t.is_number() || !std::isfinite(t.get<double>()) || t.get<double>() < 0.0
                || t.get<double>() > 9007199254740992.0) {
                JsonApi::TypeError::New(env, std::string(sig)
                    + ": keepOnScreenTick must be a finite number in [0, 2^53]").ThrowAsJavaScriptException();
                return;
            }
            keepOnScreenTick = t.get<double>();
        }
    }
    BridgeCallLog log("timeline.removeTrack");
    // Abandon any in-flight drag whose clip lives on the track going away (or
    // whose clip has already vanished). Sessions on other tracks are untouched.
    for (auto it = g_clipControlEdits.begin(); it != g_clipControlEdits.end(); ) {
        const Clip* editedClip = g_timeline->getClip(it->second.clipId);
        if (!editedClip || editedClip->trackId == id) {
            restoreClipControlEditSession(it->second);
            it = g_clipControlEdits.erase(it);
        } else {
            ++it;
        }
    }
    {
        // Cascades into grid slots / chorus / crash — hold syncEventsMutex
        // so the video thread sees a consistent GridLayout.
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(std::make_unique<RemoveTrackCommand>(id, *g_timeline, keepOnScreenTick),
                               *g_timeline);
    }
    // Close any open plugin editor windows for this track before tearing it down.
    if (audioEngine) audioEngine->getMixEngine().closePluginEditorsForTrack(id);
    // Release every sampler pair this track owned (no-op if it was a clip track).
    if (audioEngine) audioEngine->getMixEngine().unloadSamplersForTrack(id);
    syncMixerTrackSlots(false);
    log.done();
}

// ─── jsToClip ─────────────────────────────────────────────────────────────────
// Single source of truth for JS-object → Clip unmarshalling. Timeline_AddClip
// and Timeline_AddClipsBatch both go through it, so the batch path can never
// again silently drop fields the single-add path understands (it used to read
// 7 of these ~25, which is why copy/paste could not use it).
static Clip jsToClip(const JsonApi::Object& o)
{
    Clip clip;
    clip.trackId         = o.Get("trackId").As<JsonApi::Number>().Int32Value();
    clip.regionId        = o.Get("regionId").As<JsonApi::Number>().Int32Value();
    clip.position.ticks  = static_cast<int64_t>(o.Get("positionTicks").As<JsonApi::Number>().DoubleValue());
    clip.duration.ticks  = static_cast<int64_t>(o.Get("durationTicks").As<JsonApi::Number>().DoubleValue());
    if (o.Has("regionOffsetTicks") && o.Get("regionOffsetTicks").IsNumber())
        clip.regionOffset.ticks = static_cast<int64_t>(o.Get("regionOffsetTicks").As<JsonApi::Number>().DoubleValue());
    if (o.Has("syllableIndex") && o.Get("syllableIndex").IsNumber())
        clip.syllableIndex = o.Get("syllableIndex").As<JsonApi::Number>().Int32Value();
    if (o.Has("pitchOffset") && o.Get("pitchOffset").IsNumber())
        clip.pitchOffset = o.Get("pitchOffset").As<JsonApi::Number>().Int32Value();
    if (o.Has("velocity") && o.Get("velocity").IsNumber())
        clip.velocity = o.Get("velocity").As<JsonApi::Number>().FloatValue();
    if (o.Has("pitchOffsetCents") && o.Get("pitchOffsetCents").IsNumber()) {
        int cents = o.Get("pitchOffsetCents").As<JsonApi::Number>().Int32Value();
        clip.pitchOffsetCents = std::max(-99, std::min(99, cents));
    }
    if (o.Has("reversed") && o.Get("reversed").IsBoolean())
        clip.reversed = o.Get("reversed").As<JsonApi::Boolean>().Value();
    if (o.Has("stretchRatio") && o.Get("stretchRatio").IsNumber()) {
        double ratio = o.Get("stretchRatio").As<JsonApi::Number>().DoubleValue();
        clip.stretchRatio = (ratio <= 0.0) ? 1.0 : ratio;
    }
    if (o.Has("stretchMethod") && o.Get("stretchMethod").IsNumber()) {
        int sm = o.Get("stretchMethod").As<JsonApi::Number>().Int32Value();
        clip.stretchMethod = static_cast<StretchMethod>(
            (sm >= 0 && sm <= kLastStretchMethod) ? sm : 0 /*Global*/);
    }
    if (o.Has("formantPreserve") && o.Get("formantPreserve").IsBoolean())
        clip.formantPreserve = o.Get("formantPreserve").As<JsonApi::Boolean>().Value();

    // Fade envelope — optional, mirrors Timeline_SetClipParams field handling.
    // Legacy tick fields are converted to percentages using the clip duration.
    if (o.Has("fadeInPercent") && o.Get("fadeInPercent").IsNumber())
        clip.fadeInPercent = o.Get("fadeInPercent").As<JsonApi::Number>().FloatValue();
    else if (o.Has("fadeInTicks") && o.Get("fadeInTicks").IsNumber())
        clip.fadeInPercent = legacyFadeTicksToPercent(
            o.Get("fadeInTicks").As<JsonApi::Number>().FloatValue(), clip.duration.ticks);
    if (o.Has("fadeOutPercent") && o.Get("fadeOutPercent").IsNumber())
        clip.fadeOutPercent = o.Get("fadeOutPercent").As<JsonApi::Number>().FloatValue();
    else if (o.Has("fadeOutTicks") && o.Get("fadeOutTicks").IsNumber())
        clip.fadeOutPercent = legacyFadeTicksToPercent(
            o.Get("fadeOutTicks").As<JsonApi::Number>().FloatValue(), clip.duration.ticks);
    normalizeClipFadePercents(clip);
    if (o.Has("fadeInX1")  && o.Get("fadeInX1").IsNumber())  clip.fadeInX1  = o.Get("fadeInX1").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeInY1")  && o.Get("fadeInY1").IsNumber())  clip.fadeInY1  = o.Get("fadeInY1").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeInX2")  && o.Get("fadeInX2").IsNumber())  clip.fadeInX2  = o.Get("fadeInX2").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeInY2")  && o.Get("fadeInY2").IsNumber())  clip.fadeInY2  = o.Get("fadeInY2").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeOutX1") && o.Get("fadeOutX1").IsNumber()) clip.fadeOutX1 = o.Get("fadeOutX1").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeOutY1") && o.Get("fadeOutY1").IsNumber()) clip.fadeOutY1 = o.Get("fadeOutY1").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeOutX2") && o.Get("fadeOutX2").IsNumber()) clip.fadeOutX2 = o.Get("fadeOutX2").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeOutY2") && o.Get("fadeOutY2").IsNumber()) clip.fadeOutY2 = o.Get("fadeOutY2").As<JsonApi::Number>().FloatValue();

    // Clip modulation (Vibrato / Scratch / Video swirl-scratch) — optional.
    // Carried by copy/paste & duplicate so those operations preserve Swirl and
    // Scratch data. Parsed from a default-constructed base so any absent nested
    // field falls back to the engine default rather than leaking another clip's
    // state; a present `modulation` object round-trips clipModulationToJs.
    if (o.Has("modulation") && o.Get("modulation").IsObject())
        clip.modulation = jsToClipModulation(
            o.Get("modulation").As<JsonApi::Object>(), ClipModulation{});

    // Lens: absent = a NEW clip (Clip{} default, fit = Cover); present = a
    // rebuilt clip (paste / split / duplicate) keeping the lens clipToJs
    // emitted. Tolerant reader, the project-load one.
    if (o.Has("lens") && o.Get("lens").IsObject())
        clip.lens = lensroam::lensTrackFromJson(valueToJson(o.Get("lens")));

    // Clip Color Grade: absent = neutral (a new clip, or an ungraded one);
    // present = a rebuilt clip keeping the grade clipToJs emitted.
    if (o.Has("colorGrade") && o.Get("colorGrade").IsObject())
        clip.colorGrade = xleth::grade::colorGradeFromJson(valueToJson(o.Get("colorGrade")));

    return clip;
}

// timeline_addClip({ trackId, regionId, positionTicks, durationTicks,
//                    regionOffsetTicks?, syllableIndex?, velocity?, pitchOffset?,
//                    pitchOffsetCents?, reversed?, stretchRatio?, stretchMethod?, formantPreserve?,
//                    fadeInPercent?, fadeOutPercent?, fadeInX1?, fadeInY1?, fadeInX2?, fadeInY2?,
//                    fadeOutX1?, fadeOutY1?, fadeOutX2?, fadeOutY2?,
//                    modulation? }) → id
JsonApi::Value Timeline_AddClip(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_addClip({ trackId, regionId, positionTicks, durationTicks, velocity? })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.addClip");

    JsonApi::Object o = info[0].As<JsonApi::Object>();
    Clip clip = jsToClip(o);

#ifdef XLETH_DEBUG
    // Per-field "present/defaulted" map — reveals whether a missing JS key
    // or a wrong type (IsNumber/IsBoolean guard failure) caused a default.
    auto presence = [&](const char* key) -> const char* {
        if (!o.Has(key))                    return "MISSING";
        auto v = o.Get(key);
        if (v.IsUndefined() || v.IsNull())  return "undef/null";
        if (v.IsNumber())                   return "number";
        if (v.IsBoolean())                  return "bool";
        return "OTHER-TYPE";
    };
    fprintf(stderr,
        "[XlethAddon_AddClip] presence: regionOffsetTicks=%s syllableIndex=%s "
        "pitchOffset=%s pitchOffsetCents=%s reversed=%s stretchRatio=%s "
        "stretchMethod=%s formantPreserve=%s velocity=%s "
        "fadeInPercent=%s fadeOutPercent=%s legacyFadeInTicks=%s legacyFadeOutTicks=%s "
        "fadeInX1=%s fadeInY1=%s fadeInX2=%s fadeInY2=%s "
        "fadeOutX1=%s fadeOutY1=%s fadeOutX2=%s fadeOutY2=%s\n",
        presence("regionOffsetTicks"), presence("syllableIndex"),
        presence("pitchOffset"),       presence("pitchOffsetCents"),
        presence("reversed"),          presence("stretchRatio"),
        presence("stretchMethod"),     presence("formantPreserve"),
        presence("velocity"),
        presence("fadeInPercent"),     presence("fadeOutPercent"),
        presence("fadeInTicks"),       presence("fadeOutTicks"),
        presence("fadeInX1"),          presence("fadeInY1"),
        presence("fadeInX2"),          presence("fadeInY2"),
        presence("fadeOutX1"),         presence("fadeOutY1"),
        presence("fadeOutX2"),         presence("fadeOutY2"));
    fprintf(stderr,
        "[XlethAddon_AddClip] received: trackId=%d regionId=%d pos=%lld dur=%lld "
        "pitchOffset=%d pitchCents=%d reversed=%d stretchRatio=%.3f "
        "stretchMethod=%d formantPreserve=%d velocity=%.3f "
        "fadeIn=%.2f fadeOut=%.2f bezierIn=[%.2f,%.2f,%.2f,%.2f] "
        "bezierOut=[%.2f,%.2f,%.2f,%.2f]\n",
        clip.trackId, clip.regionId,
        (long long)clip.position.ticks, (long long)clip.duration.ticks,
        clip.pitchOffset, clip.pitchOffsetCents,
        clip.reversed ? 1 : 0, clip.stretchRatio,
        (int)clip.stretchMethod, clip.formantPreserve ? 1 : 0, clip.velocity,
        clip.fadeInPercent, clip.fadeOutPercent,
        clip.fadeInX1, clip.fadeInY1, clip.fadeInX2, clip.fadeInY2,
        clip.fadeOutX1, clip.fadeOutY1, clip.fadeOutX2, clip.fadeOutY2);
    fflush(stderr);
#endif

    g_undoManager->execute(std::make_unique<AddClipCommand>(clip), *g_timeline);

    auto clips = g_timeline->getAllClips();
    int newId = clips.empty() ? -1 : clips.back()->id;

    if (audioEngine && newId >= 0)
        audioEngine->getMixEngine().invalidateClipCache(newId, "addClip");

    // Trigger on-demand region proxy generation if this clip is on a
    // non-Chorus / non-Crash cell. No-op when region already has a ready proxy.
    maybeEnqueueRegionProxy(clip.regionId, clip.trackId);

    log.done(std::to_string(newId));
    return JsonApi::Number::New(env, newId);
}

// timeline_addClipsBatch([{ ...same shape as timeline_addClip... }, ...]) → [id, ...]
// Inserts N clips as a single undoable command and a single RPC round trip.
// Field handling is shared with timeline_addClip via jsToClip(), so paste /
// duplicate keep stretch, pitch, fades and modulation intact.
JsonApi::Value Timeline_AddClipsBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_addClipsBatch(clips: Array)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.addClipsBatch");

    JsonApi::Array arr = info[0].As<JsonApi::Array>();
    std::vector<Clip> clips;
    clips.reserve(arr.Length());

    for (uint32_t i = 0; i < arr.Length(); i++) {
        if (!arr.Get(i).IsObject()) continue;
        clips.push_back(jsToClip(arr.Get(i).As<JsonApi::Object>()));
    }

    if (clips.empty()) {
        log.done("0");
        return JsonApi::Array::New(env, 0);
    }

    // Distinct regions touched — the proxy enqueue below is per-region, and a
    // paste routinely spans several. The old code only ever looked at clips[0].
    std::vector<std::pair<int,int>> regionTrackPairs;
    for (const auto& c : clips) {
        const std::pair<int,int> pr{c.regionId, c.trackId};
        if (std::find(regionTrackPairs.begin(), regionTrackPairs.end(), pr)
            == regionTrackPairs.end())
            regionTrackPairs.push_back(pr);
    }

    auto cmd = std::make_unique<AddClipsBatchCommand>(clips);
    AddClipsBatchCommand* cmdPtr = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);

    const auto& ids = cmdPtr->getAssignedIds();
    if (audioEngine)
        audioEngine->getMixEngine().invalidateClipCaches(ids, "addClipsBatch");
    for (const auto& pr : regionTrackPairs)
        maybeEnqueueRegionProxy(pr.first, pr.second);

    JsonApi::Array result = JsonApi::Array::New(env, ids.size());
    for (size_t i = 0; i < ids.size(); i++)
        result.Set(static_cast<uint32_t>(i), JsonApi::Number::New(env, ids[i]));

    log.done(std::to_string(ids.size()));
    return result;
}

// timeline_pasteClipsBatch({ removeClipIds: [id,...], clips: [ ...addClip shape... ] })
//   → { newIds: [id,...], removedCount }
// The atomic paste: overwrite + insert as ONE undoable operation and ONE round
// trip. Splitting it into removeClipsBatch + addClipsBatch left a single Ctrl+Z
// in the half-applied state between the two halves.
JsonApi::Value Timeline_PasteClipsBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_pasteClipsBatch({ removeClipIds?: number[], clips: Array })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.pasteClipsBatch");

    JsonApi::Object arg = info[0].As<JsonApi::Object>();

    std::vector<int> removeIds;
    if (arg.Has("removeClipIds") && arg.Get("removeClipIds").IsArray()) {
        JsonApi::Array r = arg.Get("removeClipIds").As<JsonApi::Array>();
        removeIds.reserve(r.Length());
        for (uint32_t i = 0; i < r.Length(); i++) {
            if (!r.Get(i).IsNumber()) continue;
            removeIds.push_back(r.Get(i).As<JsonApi::Number>().Int32Value());
        }
    }

    std::vector<Clip> clips;
    if (arg.Has("clips") && arg.Get("clips").IsArray()) {
        JsonApi::Array c = arg.Get("clips").As<JsonApi::Array>();
        clips.reserve(c.Length());
        for (uint32_t i = 0; i < c.Length(); i++) {
            if (!c.Get(i).IsObject()) continue;
            clips.push_back(jsToClip(c.Get(i).As<JsonApi::Object>()));
        }
    }

    JsonApi::Object result = JsonApi::Object::New(env);
    if (clips.empty() && removeIds.empty()) {
        result.Set("newIds", JsonApi::Array::New(env, 0));
        result.Set("removedCount", JsonApi::Number::New(env, 0));
        log.done("0");
        return result;
    }

    // Distinct region/track pairs — proxy generation is per region and a paste
    // routinely spans several.
    std::vector<std::pair<int,int>> regionTrackPairs;
    for (const auto& c : clips) {
        const std::pair<int,int> pr{c.regionId, c.trackId};
        if (std::find(regionTrackPairs.begin(), regionTrackPairs.end(), pr)
            == regionTrackPairs.end())
            regionTrackPairs.push_back(pr);
    }

    auto cmd = std::make_unique<ReplaceClipsBatchCommand>(
        std::move(removeIds), std::move(clips), *g_timeline);
    ReplaceClipsBatchCommand* cmdPtr = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);

    const auto& newIds = cmdPtr->getAssignedIds();
    if (audioEngine) {
        audioEngine->getMixEngine().invalidateClipCaches(
            cmdPtr->getRemovedIds(), "pasteClipsBatch/removed");
        audioEngine->getMixEngine().invalidateClipCaches(newIds, "pasteClipsBatch");
    }
    for (const auto& pr : regionTrackPairs)
        maybeEnqueueRegionProxy(pr.first, pr.second);

    result.Set("newIds", intVectorToJs(env, newIds));
    result.Set("removedCount",
               JsonApi::Number::New(env, static_cast<int>(cmdPtr->getRemovedIds().size())));
    // Post-state, so the renderer splices instead of refetching the project:
    // `clips` are the inserted clips as the engine now holds them (ids, and any
    // field the engine normalized on the way in), `removedIds` exactly what the
    // overwrite buried. newIds/removedCount stay for callers that only needed
    // the ids — they are derivable from these but cheap to keep.
    result.Set("clips", clipsByIdToJs(env, newIds));
    result.Set("removedIds", intVectorToJs(env, cmdPtr->getRemovedIds()));

    log.done(std::to_string(newIds.size()));
    return result;
}

// timeline_moveClipsBatch([{ clipId, trackId, positionTicks }, ...])
//   → Clip[]  (post-move state of every clip that resolved)
// Repositions N clips in one undoable command and one RPC round trip.
// Dragging a multi-clip selection used to fire one moveClip per clip, each a
// full renderer→main→worker round trip AND its own undo entry.
//
// The return used to be a bare count, which forced the renderer to follow every
// move with a full timeline_getClips() — the entire project's clips, 26 scalar
// fields plus a nested modulation object each, structured-cloned across two
// process hops and then rebuilt into fresh JS objects that invalidated every
// clips-keyed memo. Handing back the post-state of the touched clips (a bounded
// set the command already knows, MoveClipsBatchCommand::getMovedIds) removes
// that refetch entirely. Same rationale for removeClipsBatch/pasteClipsBatch
// below; the unbounded refetch survives only for undo/redo and project load.
JsonApi::Value Timeline_MoveClipsBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env,
            "timeline_moveClipsBatch(moves: Array<{clipId, trackId, positionTicks}>)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.moveClipsBatch");

    JsonApi::Array arr = info[0].As<JsonApi::Array>();
    std::vector<MoveClipsBatchCommand::Move> moves;
    moves.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); i++) {
        if (!arr.Get(i).IsObject()) continue;
        JsonApi::Object o = arr.Get(i).As<JsonApi::Object>();
        if (!o.Get("clipId").IsNumber() || !o.Get("trackId").IsNumber()
            || !o.Get("positionTicks").IsNumber()) continue;
        MoveClipsBatchCommand::Move m;
        m.clipId              = o.Get("clipId").As<JsonApi::Number>().Int32Value();
        m.newTrackId          = o.Get("trackId").As<JsonApi::Number>().Int32Value();
        m.newPosition.ticks   = static_cast<int64_t>(
            o.Get("positionTicks").As<JsonApi::Number>().DoubleValue());
        moves.push_back(m);
    }

    if (moves.empty()) { log.done("0"); return JsonApi::Array::New(env, 0); }

    auto cmd = std::make_unique<MoveClipsBatchCommand>(std::move(moves), *g_timeline);
    MoveClipsBatchCommand* cmdPtr = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);

    // A move leaves every CacheKey input untouched, so this resolves to a
    // no-op for each clip — it exists only so a move that DID cross a
    // region/rate boundary still re-points the cache correctly.
    const auto& ids = cmdPtr->getMovedIds();
    if (audioEngine)
        audioEngine->getMixEngine().invalidateClipCaches(ids, "moveClipsBatch");

    log.done(std::to_string(ids.size()));
    return clipsByIdToJs(env, ids);
}

// timeline_removeClipsBatch([id, ...]) → number[]  (ids actually removed)
// Deletes N clips in one undoable command. Ctrl+Z restores the whole selection.
// Returns the ids rather than a count so the renderer can drop exactly those
// clips from its list instead of refetching the whole project.
JsonApi::Value Timeline_RemoveClipsBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_removeClipsBatch(ids: Array<number>)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.removeClipsBatch");

    JsonApi::Array arr = info[0].As<JsonApi::Array>();
    std::vector<int> ids;
    ids.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); i++) {
        if (!arr.Get(i).IsNumber()) continue;
        ids.push_back(arr.Get(i).As<JsonApi::Number>().Int32Value());
    }

    if (ids.empty()) { log.done("0"); return JsonApi::Array::New(env, 0); }

    auto cmd = std::make_unique<RemoveClipsBatchCommand>(std::move(ids), *g_timeline);
    RemoveClipsBatchCommand* cmdPtr = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);

    const auto& removed = cmdPtr->getRemovedIds();
    if (audioEngine)
        audioEngine->getMixEngine().invalidateClipCaches(removed, "removeClipsBatch");

    log.done(std::to_string(removed.size()));
    return intVectorToJs(env, removed);
}

// timeline_removeClip(id)
void Timeline_RemoveClip(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_removeClip(id: number)").ThrowAsJavaScriptException();
        return;
    }
    int id = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.removeClip");
    restoreAndClearClipControlEditsForClip(id);
    if (audioEngine)
        audioEngine->getMixEngine().invalidateClipCache(id, "removeClip");
    g_undoManager->execute(std::make_unique<RemoveClipCommand>(id, *g_timeline), *g_timeline);
    log.done();
}

// timeline_setClipParams(clipId: number, params: object) → clipObject
// params: { pitchOffset?, pitchOffsetCents?, reversed?, stretchRatio?,
//           stretchMethod?, formantPreserve?, fadeInPercent?, fadeOutPercent? }
static SetClipParamsCommand::Params clipParamsFromClip(const Clip& clip)
{
    SetClipParamsCommand::Params p;
    p.pitchOffsetSemis = clip.pitchOffset;
    p.pitchOffsetCents = clip.pitchOffsetCents;
    p.reversed = clip.reversed;
    p.stretchRatio = clip.stretchRatio;
    p.stretchMethod = clip.stretchMethod;
    p.formantPreserve = clip.formantPreserve;
    p.velocity = clip.velocity;
    p.fadeInPercent = clip.fadeInPercent;
    p.fadeOutPercent = clip.fadeOutPercent;
    p.fadeInX1 = clip.fadeInX1;
    p.fadeInY1 = clip.fadeInY1;
    p.fadeInX2 = clip.fadeInX2;
    p.fadeInY2 = clip.fadeInY2;
    p.fadeOutX1 = clip.fadeOutX1;
    p.fadeOutY1 = clip.fadeOutY1;
    p.fadeOutX2 = clip.fadeOutX2;
    p.fadeOutY2 = clip.fadeOutY2;
    return p;
}

static JsonApi::Object trackLayoutToJs(JsonApi::Env env, const TrackLayout& layout) {
    JsonApi::Object out = JsonApi::Object::New(env);
    JsonApi::Array root = JsonApi::Array::New(env, layout.rootOrder.size());
    for (uint32_t i = 0; i < static_cast<uint32_t>(layout.rootOrder.size()); ++i) {
        const auto& item = layout.rootOrder[i];
        JsonApi::Object row = JsonApi::Object::New(env);
        row.Set("kind", JsonApi::String::New(env,
            item.kind == TrackLayoutItem::Kind::Folder ? "folder" : "track"));
        row.Set("id", JsonApi::Number::New(env, item.id));
        root.Set(i, row);
    }
    JsonApi::Array folders = JsonApi::Array::New(env, layout.folders.size());
    for (uint32_t i = 0; i < static_cast<uint32_t>(layout.folders.size()); ++i) {
        const auto& folder = layout.folders[i];
        JsonApi::Object row = JsonApi::Object::New(env);
        row.Set("id", JsonApi::Number::New(env, folder.id));
        row.Set("name", JsonApi::String::New(env, folder.name));
        row.Set("collapsed", JsonApi::Boolean::New(env, folder.collapsed));
        JsonApi::Array trackIds = JsonApi::Array::New(env, folder.trackIds.size());
        for (uint32_t j = 0; j < static_cast<uint32_t>(folder.trackIds.size()); ++j)
            trackIds.Set(j, JsonApi::Number::New(env, folder.trackIds[j]));
        row.Set("trackIds", trackIds);
        folders.Set(i, row);
    }
    out.Set("rootOrder", root);
    out.Set("folders", folders);
    return out;
}

static bool jsToTrackLayout(const JsonApi::Value& value, TrackLayout& layout) {
    if (!value.IsObject()) return false;
    JsonApi::Object object = value.As<JsonApi::Object>();
    if (!object.Has("rootOrder") || !object.Get("rootOrder").IsArray()
        || !object.Has("folders") || !object.Get("folders").IsArray())
        return false;

    TrackLayout parsed;
    JsonApi::Array root = object.Get("rootOrder").As<JsonApi::Array>();
    for (uint32_t i = 0; i < root.Length(); ++i) {
        if (!root.Get(i).IsObject()) return false;
        JsonApi::Object row = root.Get(i).As<JsonApi::Object>();
        if (!row.Has("kind") || !row.Get("kind").IsString()
            || !row.Has("id") || !row.Get("id").IsNumber())
            return false;
        const std::string kind = row.Get("kind").As<JsonApi::String>().Utf8Value();
        if (kind != "track" && kind != "folder") return false;
        parsed.rootOrder.push_back({
            kind == "folder" ? TrackLayoutItem::Kind::Folder : TrackLayoutItem::Kind::Track,
            row.Get("id").As<JsonApi::Number>().Int32Value(),
        });
    }

    JsonApi::Array folders = object.Get("folders").As<JsonApi::Array>();
    for (uint32_t i = 0; i < folders.Length(); ++i) {
        if (!folders.Get(i).IsObject()) return false;
        JsonApi::Object row = folders.Get(i).As<JsonApi::Object>();
        if (!row.Has("id") || !row.Get("id").IsNumber()
            || !row.Has("name") || !row.Get("name").IsString()
            || !row.Has("trackIds") || !row.Get("trackIds").IsArray())
            return false;
        TrackFolder folder;
        folder.id = row.Get("id").As<JsonApi::Number>().Int32Value();
        folder.name = row.Get("name").As<JsonApi::String>().Utf8Value();
        folder.collapsed = row.Has("collapsed") && row.Get("collapsed").IsBoolean()
            ? row.Get("collapsed").As<JsonApi::Boolean>().Value() : false;
        JsonApi::Array ids = row.Get("trackIds").As<JsonApi::Array>();
        for (uint32_t j = 0; j < ids.Length(); ++j) {
            if (!ids.Get(j).IsNumber()) return false;
            folder.trackIds.push_back(ids.Get(j).As<JsonApi::Number>().Int32Value());
        }
        parsed.folders.push_back(std::move(folder));
    }
    layout = std::move(parsed);
    return true;
}

static void applyClipControlPatch(Clip& clip, const JsonApi::Object& patch)
{
    bool fadeTouched = false;
    if (patch.Has("velocity") && patch.Get("velocity").IsNumber()) {
        const float value = patch.Get("velocity").As<JsonApi::Number>().FloatValue();
        clip.velocity = std::isfinite(value) ? std::max(0.0f, std::min(2.0f, value)) : 1.0f;
    }
    if (patch.Has("fadeInPercent") && patch.Get("fadeInPercent").IsNumber()) {
        fadeTouched = true;
        const float value = patch.Get("fadeInPercent").As<JsonApi::Number>().FloatValue();
        clip.fadeInPercent = std::isfinite(value) ? value : 0.0f;
    }
    if (patch.Has("fadeOutPercent") && patch.Get("fadeOutPercent").IsNumber()) {
        fadeTouched = true;
        const float value = patch.Get("fadeOutPercent").As<JsonApi::Number>().FloatValue();
        clip.fadeOutPercent = std::isfinite(value) ? value : 0.0f;
    }
    if (fadeTouched)
        normalizeClipFadePercents(clip.fadeInPercent, clip.fadeOutPercent);
}

static bool validateClipControlPatch(JsonApi::Env env, const JsonApi::Object& patch)
{
    const JsonApi::Array keys = patch.GetPropertyNames();
    for (uint32_t i = 0; i < keys.Length(); ++i) {
        const JsonApi::Value keyValue = keys.Get(i);
        if (!keyValue.IsString()) continue;
        const std::string key = keyValue.As<JsonApi::String>().Utf8Value();
        if (key != "velocity" && key != "fadeInPercent" && key != "fadeOutPercent") {
            JsonApi::TypeError::New(env, "Clip control patches accept only velocity, fadeInPercent, and fadeOutPercent")
                .ThrowAsJavaScriptException();
            return false;
        }
        if (!patch.Get(key).IsNumber()) {
            JsonApi::TypeError::New(env, "Clip control patch values must be numbers")
                .ThrowAsJavaScriptException();
            return false;
        }
    }
    return true;
}

static ClipControlEditSession* requireClipControlEdit(
    JsonApi::Env env, const JsonApi::CallbackInfo& info, const char* signature)
{
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return nullptr;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, signature).ThrowAsJavaScriptException();
        return nullptr;
    }
    const uint32_t sessionId = info[0].As<JsonApi::Number>().Uint32Value();
    auto it = g_clipControlEdits.find(sessionId);
    if (it == g_clipControlEdits.end()) {
        JsonApi::Error::New(env, "Stale clip control edit session")
            .ThrowAsJavaScriptException();
        return nullptr;
    }
    if (!g_timeline->getClip(it->second.clipId)) {
        g_clipControlEdits.erase(it);
        JsonApi::Error::New(env, "Clip control edit target no longer exists")
            .ThrowAsJavaScriptException();
        return nullptr;
    }
    return &it->second;
}

JsonApi::Value Timeline_BeginClipControlEdit(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_beginClipControlEdit(clipId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const int clipId = info[0].As<JsonApi::Number>().Int32Value();
    // Only sessions on THIS clip are superseded. Sessions on other clips belong
    // to sibling members of a multi-clip drag and must survive.
    restoreAndClearClipControlEditsForClip(clipId);

    const Clip* clip = g_timeline->getClip(clipId);
    if (!clip) {
        JsonApi::Error::New(env, "Clip not found").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    ClipControlEditSession edit;
    edit.sessionId = g_nextClipControlEditSessionId++;
    if (edit.sessionId == 0)
        edit.sessionId = g_nextClipControlEditSessionId++;
    edit.clipId = clipId;
    edit.initialVelocity = clip->velocity;
    edit.initialFadeInPercent = clip->fadeInPercent;
    edit.initialFadeOutPercent = clip->fadeOutPercent;

    JsonApi::Object initial = JsonApi::Object::New(env);
    initial.Set("velocity", JsonApi::Number::New(env, edit.initialVelocity));
    initial.Set("fadeInPercent", JsonApi::Number::New(env, edit.initialFadeInPercent));
    initial.Set("fadeOutPercent", JsonApi::Number::New(env, edit.initialFadeOutPercent));
    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("sessionId", JsonApi::Number::New(env, edit.sessionId));
    result.Set("initial", initial);
    g_clipControlEdits[edit.sessionId] = edit;
    return result;
}

JsonApi::Value Timeline_PreviewClipControlEdit(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    ClipControlEditSession* edit = requireClipControlEdit(
        env, info, "timeline_previewClipControlEdit(sessionId: number, patch: object)");
    if (!edit) return env.Undefined();
    if (info.Length() < 2 || !info[1].IsObject()) {
        JsonApi::TypeError::New(
            env, "timeline_previewClipControlEdit(sessionId: number, patch: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    Clip* clip = g_timeline->getClipMutable(edit->clipId);
    JsonApi::Object patch = info[1].As<JsonApi::Object>();
    if (!validateClipControlPatch(env, patch)) return env.Undefined();
    applyClipControlPatch(*clip, patch);
    publishLiveTimelineEdit(edit->clipId);
    g_previewDirty.store(true);
    return clipToJs(env, *clip);
}

JsonApi::Value Timeline_CancelClipControlEdit(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    ClipControlEditSession* edit = requireClipControlEdit(
        env, info, "timeline_cancelClipControlEdit(sessionId: number)");
    if (!edit) return env.Undefined();
    const int clipId = edit->clipId;
    const uint32_t sessionId = edit->sessionId;
    restoreClipControlEditSession(*edit);
    g_clipControlEdits.erase(sessionId);   // invalidates `edit`
    g_previewDirty.store(true);
    const Clip* clip = g_timeline->getClip(clipId);
    return clip ? clipToJs(env, *clip) : env.Undefined();
}

JsonApi::Value Timeline_CommitClipControlEdit(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    ClipControlEditSession* edit = requireClipControlEdit(
        env, info, "timeline_commitClipControlEdit(sessionId: number, finalPatch: object)");
    if (!edit) return env.Undefined();
    if (info.Length() < 2 || !info[1].IsObject()) {
        JsonApi::TypeError::New(
            env, "timeline_commitClipControlEdit(sessionId: number, finalPatch: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    Clip* preview = g_timeline->getClipMutable(edit->clipId);
    JsonApi::Object finalPatch = info[1].As<JsonApi::Object>();
    if (!validateClipControlPatch(env, finalPatch)) return env.Undefined();
    applyClipControlPatch(*preview, finalPatch);
    const int clipId = edit->clipId;
    const float finalVelocity = preview->velocity;
    const float finalFadeInPercent = preview->fadeInPercent;
    const float finalFadeOutPercent = preview->fadeOutPercent;
    const bool changed =
        std::abs(finalVelocity - edit->initialVelocity) > 1.0e-6f ||
        std::abs(finalFadeInPercent - edit->initialFadeInPercent) > 1.0e-5f ||
        std::abs(finalFadeOutPercent - edit->initialFadeOutPercent) > 1.0e-5f;

    // Roll THIS clip back to its pre-drag values so the undo command below
    // records a real before/after pair, then drop only this session — sibling
    // sessions from the same multi-clip drag are still waiting to commit.
    const uint32_t sessionId = edit->sessionId;
    restoreClipControlEditSession(*edit);
    g_clipControlEdits.erase(sessionId);   // invalidates `edit`

    if (changed) {
        const Clip* baseline = g_timeline->getClip(clipId);
        if (!baseline) {
            JsonApi::Error::New(env, "Clip no longer exists").ThrowAsJavaScriptException();
            return env.Undefined();
        }
        SetClipParamsCommand::Params params = clipParamsFromClip(*baseline);
        params.velocity = finalVelocity;
        params.fadeInPercent = finalFadeInPercent;
        params.fadeOutPercent = finalFadeOutPercent;
        g_undoManager->execute(
            std::make_unique<SetClipParamsCommand>(clipId, params, *g_timeline),
            *g_timeline);
    }
    g_previewDirty.store(true);
    const Clip* committed = g_timeline->getClip(clipId);
    return committed ? clipToJs(env, *committed) : env.Undefined();
}

JsonApi::Value Timeline_SetClipParams(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setClipParams(clipId: number, params: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    int clipId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.setClipParams");

    // A normal parameter command supersedes any in-flight transient preview.
    restoreAndClearClipControlEdit();

    const Clip* existing = g_timeline->getClip(clipId);
    if (!existing) {
        JsonApi::Error::New(env, "Clip not found").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    JsonApi::Object o = info[1].As<JsonApi::Object>();
    SetClipParamsCommand::Params p;
    p.pitchOffsetSemis = existing->pitchOffset;
    p.pitchOffsetCents = existing->pitchOffsetCents;
    p.reversed         = existing->reversed;
    p.stretchRatio     = existing->stretchRatio;
    p.stretchMethod    = existing->stretchMethod;
    p.formantPreserve  = existing->formantPreserve;
    p.velocity         = existing->velocity;
    p.fadeInPercent    = existing->fadeInPercent;
    p.fadeOutPercent   = existing->fadeOutPercent;
    p.fadeInX1         = existing->fadeInX1;
    p.fadeInY1         = existing->fadeInY1;
    p.fadeInX2         = existing->fadeInX2;
    p.fadeInY2         = existing->fadeInY2;
    p.fadeOutX1        = existing->fadeOutX1;
    p.fadeOutY1        = existing->fadeOutY1;
    p.fadeOutX2        = existing->fadeOutX2;
    p.fadeOutY2        = existing->fadeOutY2;

    if (o.Has("pitchOffset") && o.Get("pitchOffset").IsNumber())
        p.pitchOffsetSemis = o.Get("pitchOffset").As<JsonApi::Number>().Int32Value();
    if (o.Has("pitchOffsetCents") && o.Get("pitchOffsetCents").IsNumber()) {
        int c = o.Get("pitchOffsetCents").As<JsonApi::Number>().Int32Value();
        p.pitchOffsetCents = std::max(-99, std::min(99, c));
    }
    if (o.Has("reversed") && o.Get("reversed").IsBoolean())
        p.reversed = o.Get("reversed").As<JsonApi::Boolean>().Value();
    if (o.Has("stretchRatio") && o.Get("stretchRatio").IsNumber()) {
        double r = o.Get("stretchRatio").As<JsonApi::Number>().DoubleValue();
        p.stretchRatio = (r <= 0.0) ? 1.0 : r;
    }
    if (o.Has("stretchMethod") && o.Get("stretchMethod").IsNumber()) {
        int sm = o.Get("stretchMethod").As<JsonApi::Number>().Int32Value();
        p.stretchMethod = static_cast<StretchMethod>(
            (sm >= 0 && sm <= kLastStretchMethod) ? sm : 0 /*Global*/);
    }
    if (o.Has("formantPreserve") && o.Get("formantPreserve").IsBoolean())
        p.formantPreserve = o.Get("formantPreserve").As<JsonApi::Boolean>().Value();
    if (o.Has("velocity") && o.Get("velocity").IsNumber())
        p.velocity = o.Get("velocity").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeInPercent") && o.Get("fadeInPercent").IsNumber())
        p.fadeInPercent = o.Get("fadeInPercent").As<JsonApi::Number>().FloatValue();
    else if (o.Has("fadeInTicks") && o.Get("fadeInTicks").IsNumber())
        p.fadeInPercent = legacyFadeTicksToPercent(
            o.Get("fadeInTicks").As<JsonApi::Number>().FloatValue(), existing->duration.ticks);
    if (o.Has("fadeOutPercent") && o.Get("fadeOutPercent").IsNumber())
        p.fadeOutPercent = o.Get("fadeOutPercent").As<JsonApi::Number>().FloatValue();
    else if (o.Has("fadeOutTicks") && o.Get("fadeOutTicks").IsNumber())
        p.fadeOutPercent = legacyFadeTicksToPercent(
            o.Get("fadeOutTicks").As<JsonApi::Number>().FloatValue(), existing->duration.ticks);
    normalizeClipFadePercents(p.fadeInPercent, p.fadeOutPercent);
    if (o.Has("fadeInX1") && o.Get("fadeInX1").IsNumber())
        p.fadeInX1 = o.Get("fadeInX1").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeInY1") && o.Get("fadeInY1").IsNumber())
        p.fadeInY1 = o.Get("fadeInY1").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeInX2") && o.Get("fadeInX2").IsNumber())
        p.fadeInX2 = o.Get("fadeInX2").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeInY2") && o.Get("fadeInY2").IsNumber())
        p.fadeInY2 = o.Get("fadeInY2").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeOutX1") && o.Get("fadeOutX1").IsNumber())
        p.fadeOutX1 = o.Get("fadeOutX1").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeOutY1") && o.Get("fadeOutY1").IsNumber())
        p.fadeOutY1 = o.Get("fadeOutY1").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeOutX2") && o.Get("fadeOutX2").IsNumber())
        p.fadeOutX2 = o.Get("fadeOutX2").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeOutY2") && o.Get("fadeOutY2").IsNumber())
        p.fadeOutY2 = o.Get("fadeOutY2").As<JsonApi::Number>().FloatValue();

    // Only invalidate render cache for pitch/stretch/reverse changes (not volume/fade)
    const bool needsCacheInvalidation =
        p.pitchOffsetSemis != existing->pitchOffset ||
        p.pitchOffsetCents != existing->pitchOffsetCents ||
        p.reversed         != existing->reversed ||
        std::abs(p.stretchRatio - existing->stretchRatio) > 1e-9 ||
        p.stretchMethod    != existing->stretchMethod ||
        p.formantPreserve  != existing->formantPreserve;

    g_undoManager->execute(
        std::make_unique<SetClipParamsCommand>(clipId, p, *g_timeline),
        *g_timeline);

    if (audioEngine && needsCacheInvalidation)
        audioEngine->getMixEngine().invalidateClipCache(clipId, "setClipParams");

    const Clip* updated = g_timeline->getClip(clipId);
    if (!updated) return env.Undefined();
    log.done(std::to_string(clipId));
    return clipToJs(env, *updated);
}

// timeline_setClipModulation(clipId: number, modulation: object) → clipObject
// Partial-update: missing nested objects/fields preserve existing values.
// Unknown fields are ignored. Invalid enum strings fall back to the existing
// value. Modulation edits refresh preview state, but do not invalidate
// ClipRenderCache because vibrato/scratch now run after the processed clip
// buffer.
JsonApi::Value Timeline_SetClipModulation(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setClipModulation(clipId: number, modulation: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    int clipId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.setClipModulation");

    const Clip* existing = g_timeline->getClip(clipId);
    if (!existing) {
        JsonApi::Error::New(env, "Clip not found").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    JsonApi::Object o = info[1].As<JsonApi::Object>();
    ClipModulation merged = jsToClipModulation(o, existing->modulation);

    g_undoManager->execute(
        std::make_unique<SetClipModulationCommand>(clipId, merged, *g_timeline),
        *g_timeline);

    // ClipRenderCache stores only pre-modulation clip processing
    // (source/trim/stretch/static pitch/reverse/formant). Vibrato and Scratch
    // run after that buffer, so modulation edits refresh preview state without
    // evicting or rebuilding the stretch cache.
    g_previewDirty.store(true);

    const Clip* updated = g_timeline->getClip(clipId);
    if (!updated) return env.Undefined();
    log.done(std::to_string(clipId));
    return clipToJs(env, *updated);
}

// timeline_setClipModulationBatch([{ clipId, modulation }, ...]) → Clip[]
// The batched form of timeline_setClipModulation: N clips, ONE undo entry, ONE
// round trip. Each `modulation` is a PARTIAL patch merged onto that clip's own
// existing descriptor — identical semantics to the single-clip call, so the
// caller can send just `{ video: { vibratoSwirlEnabled: true, swirlAmount } }`
// without having to echo back the vibrato/scratch blocks it isn't touching.
//
// Written for "apply my default video companion FX to every video clip that
// doesn't have it on": that walks the whole project, and a serial loop of
// setClipModulation pushed one undo entry per clip (UndoManager caps at 100, so
// a large project silently lost its history and Ctrl+Z reverted one clip).
// Unknown clip ids are skipped, not an error — the renderer's clip list can be
// a frame stale relative to the engine.
JsonApi::Value Timeline_SetClipModulationBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env,
            "timeline_setClipModulationBatch(edits: Array<{clipId, modulation}>)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.setClipModulationBatch");

    JsonApi::Array arr = info[0].As<JsonApi::Array>();
    std::vector<SetClipModulationBatchCommand::Edit> edits;
    edits.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        if (!arr.Get(i).IsObject()) continue;
        JsonApi::Object o = arr.Get(i).As<JsonApi::Object>();
        if (!o.Has("clipId") || !o.Get("clipId").IsNumber()) continue;
        if (!o.Has("modulation") || !o.Get("modulation").IsObject()) continue;

        int clipId = o.Get("clipId").As<JsonApi::Number>().Int32Value();
        const Clip* existing = g_timeline->getClip(clipId);
        if (!existing) continue;

        SetClipModulationBatchCommand::Edit e;
        e.clipId     = clipId;
        e.modulation = jsToClipModulation(o.Get("modulation").As<JsonApi::Object>(),
                                          existing->modulation);
        edits.push_back(std::move(e));
    }
    if (edits.empty()) { log.done("0"); return JsonApi::Array::New(env, 0); }

    auto cmd = std::make_unique<SetClipModulationBatchCommand>(std::move(edits), *g_timeline);
    SetClipModulationBatchCommand* cmdPtr = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);

    // Same reasoning as timeline_setClipModulation: vibrato/scratch run after
    // the ClipRenderCache buffer, so this refreshes preview state without
    // evicting the stretch cache.
    g_previewDirty.store(true);

    const auto& ids = cmdPtr->getEditedIds();
    log.done(std::to_string(ids.size()));
    return clipsByIdToJs(env, ids);
}


// timeline_moveClip(id, trackId, posTicks) -> clipObject | undefined
// trackId is the destination Clip track (enables cross-track clip moves);
// Timeline::moveClip rejects a Pattern-track destination.
//
// Returns the moved clip's post-state (undefined if the id no longer resolves)
// so the caller can splice one clip into its list. Every single-clip mutation
// below answers the same way, for the same reason as the batch ops: a bare void
// forced the renderer to refetch the WHOLE project to learn one clip's new
// position.
JsonApi::Value Timeline_MoveClip(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_moveClip(id: number, trackId: number, posTicks: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int     id       = info[0].As<JsonApi::Number>().Int32Value();
    int     trackId  = info[1].As<JsonApi::Number>().Int32Value();
    int64_t posTicks = static_cast<int64_t>(info[2].As<JsonApi::Number>().DoubleValue());
    BridgeCallLog log("timeline.moveClip");

    TickTime newPos; newPos.ticks = posTicks;
    g_undoManager->execute(std::make_unique<MoveClipCommand>(id, trackId, newPos, *g_timeline), *g_timeline);
    if (audioEngine) audioEngine->getMixEngine().invalidateClipCache(id, "moveClip");
    log.done();
    const Clip* moved = g_timeline->getClip(id);
    return moved ? clipToJs(env, *moved) : env.Undefined();
}

// timeline_resizeClip(id, durTicks) -> clipObject | undefined
JsonApi::Value Timeline_ResizeClip(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_resizeClip(id: number, durTicks: number, regionOffsetTicks?: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int     id       = info[0].As<JsonApi::Number>().Int32Value();
    int64_t durTicks = static_cast<int64_t>(info[1].As<JsonApi::Number>().DoubleValue());
    BridgeCallLog log("timeline.resizeClip");

    TickTime newDur; newDur.ticks = durTicks;
    // The optional third argument re-anchors the clip in its source as part of
    // the same edit: a right-edge trim of a reversed clip (see ResizeClipCommand).
    if (info.Length() > 2 && info[2].IsNumber()) {
        TickTime newOffset;
        newOffset.ticks = static_cast<int64_t>(info[2].As<JsonApi::Number>().DoubleValue());
        g_undoManager->execute(
            std::make_unique<ResizeClipCommand>(id, newDur, newOffset, *g_timeline), *g_timeline);
    } else {
        g_undoManager->execute(std::make_unique<ResizeClipCommand>(id, newDur, *g_timeline), *g_timeline);
    }
    if (audioEngine) audioEngine->getMixEngine().invalidateClipCache(id, "resizeClip");
    log.done();
    const Clip* resized = g_timeline->getClip(id);
    return resized ? clipToJs(env, *resized) : env.Undefined();
}

// timeline_resizeClipLeft(id, posTicks, durTicks, regionOffsetTicks) -> clipObject | undefined
JsonApi::Value Timeline_ResizeClipLeft(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 4 || !info[0].IsNumber() || !info[1].IsNumber() ||
        !info[2].IsNumber() || !info[3].IsNumber()) {
        JsonApi::TypeError::New(env,
            "timeline_resizeClipLeft(id: number, posTicks: number, durTicks: number, regionOffsetTicks: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int     id          = info[0].As<JsonApi::Number>().Int32Value();
    int64_t posTicks    = static_cast<int64_t>(info[1].As<JsonApi::Number>().DoubleValue());
    int64_t durTicks    = static_cast<int64_t>(info[2].As<JsonApi::Number>().DoubleValue());
    int64_t offsetTicks = static_cast<int64_t>(info[3].As<JsonApi::Number>().DoubleValue());
    BridgeCallLog log("timeline.resizeClipLeft");
#ifdef XLETH_DEBUG
    fprintf(stderr, "[BridgeStretch] timeline_resizeClipLeft(clip=%d, pos=%lld, dur=%lld, offset=%lld)\n",
            id, (long long)posTicks, (long long)durTicks, (long long)offsetTicks);
#endif

    TickTime newPos;    newPos.ticks    = posTicks;
    TickTime newDur;    newDur.ticks    = durTicks;
    TickTime newOffset; newOffset.ticks = offsetTicks;
    g_undoManager->execute(
        std::make_unique<ResizeClipLeftCommand>(id, newPos, newDur, newOffset, *g_timeline),
        *g_timeline);
    if (audioEngine) audioEngine->getMixEngine().invalidateClipCache(id, "resizeClipLeft");
    log.done();
    const Clip* updated = g_timeline->getClip(id);
    return updated ? clipToJs(env, *updated) : env.Undefined();
}

// timeline_stretchClip(id, durTicks) -> clipObject | undefined
// Changes duration + recomputes stretchRatio so audio fills the new length.
JsonApi::Value Timeline_StretchClip(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_stretchClip(id: number, durTicks: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int     id       = info[0].As<JsonApi::Number>().Int32Value();
    int64_t durTicks = static_cast<int64_t>(info[1].As<JsonApi::Number>().DoubleValue());
    BridgeCallLog log("timeline.stretchClip");
#ifdef XLETH_DEBUG
    fprintf(stderr, "[BridgeStretch] timeline_stretchClip(clip=%d, newDur=%lld)\n",
            id, (long long)durTicks);
#endif

    TickTime newDur; newDur.ticks = durTicks;
    g_undoManager->execute(std::make_unique<StretchClipCommand>(id, newDur, *g_timeline), *g_timeline);
    if (audioEngine) audioEngine->getMixEngine().invalidateClipCache(id, "stretchClip");
    log.done();
    const Clip* updated = g_timeline->getClip(id);
    return updated ? clipToJs(env, *updated) : env.Undefined();
}

// timeline_stretchClipLeft(id, posTicks, durTicks) -> clipObject | undefined
// Left-edge stretch: changes position + duration, recomputes stretchRatio.
JsonApi::Value Timeline_StretchClipLeft(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env,
            "timeline_stretchClipLeft(id: number, posTicks: number, durTicks: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int     id       = info[0].As<JsonApi::Number>().Int32Value();
    int64_t posTicks = static_cast<int64_t>(info[1].As<JsonApi::Number>().DoubleValue());
    int64_t durTicks = static_cast<int64_t>(info[2].As<JsonApi::Number>().DoubleValue());
    BridgeCallLog log("timeline.stretchClipLeft");
#ifdef XLETH_DEBUG
    fprintf(stderr, "[BridgeStretch] timeline_stretchClipLeft(clip=%d, newPos=%lld, newDur=%lld)\n",
            id, (long long)posTicks, (long long)durTicks);
#endif

    TickTime newPos; newPos.ticks = posTicks;
    TickTime newDur; newDur.ticks = durTicks;
    g_undoManager->execute(
        std::make_unique<StretchClipLeftCommand>(id, newPos, newDur, *g_timeline),
        *g_timeline);
    if (audioEngine) audioEngine->getMixEngine().invalidateClipCache(id, "stretchClipLeft");
    log.done();
    const Clip* updated = g_timeline->getClip(id);
    return updated ? clipToJs(env, *updated) : env.Undefined();
}

// timeline_pitchShiftClip(clipId, semitoneDelta, centsDelta) → clipObject
// Applies pitch delta with cents→semitone carry/wrap. Semitones clamped [-48,48].
JsonApi::Value Timeline_PitchShiftClip(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env,
            "timeline_pitchShiftClip(clipId: number, semitoneDelta: number, centsDelta: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int clipId       = info[0].As<JsonApi::Number>().Int32Value();
    int semiDelta    = info[1].As<JsonApi::Number>().Int32Value();
    int centsDelta   = info[2].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.pitchShiftClip");
#ifdef XLETH_DEBUG
    fprintf(stderr, "[BridgeStretch] timeline_pitchShiftClip(clip=%d, semiDelta=%d, centsDelta=%d)\n",
            clipId, semiDelta, centsDelta);
#endif

    const Clip* existing = g_timeline->getClip(clipId);
    if (!existing) {
        JsonApi::Error::New(env, "Clip not found").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    // Carry cents overflow into semitones
    int newCents = existing->pitchOffsetCents + centsDelta;
    int carry    = newCents / 100;   // truncation toward zero — correct for ±
    newCents     = newCents % 100;
    int newSemis = std::max(-48, std::min(48, existing->pitchOffset + semiDelta + carry));

    g_undoManager->execute(
        std::make_unique<PitchShiftClipCommand>(clipId, newSemis, newCents, *g_timeline),
        *g_timeline);

    if (audioEngine) audioEngine->getMixEngine().invalidateClipCache(clipId, "pitchShiftClip");
#ifdef XLETH_DEBUG
    fprintf(stderr, "[BridgeStretch] timeline_pitchShiftClip → result: %dst %dc\n",
            newSemis, newCents);
#endif

    const Clip* updated = g_timeline->getClip(clipId);
    if (!updated) return env.Undefined();
    log.done(std::to_string(clipId));
    return clipToJs(env, *updated);
}

// timeline_reverseClip(clipId) → clipObject
// Toggles the reversed flag on the clip.
JsonApi::Value Timeline_ReverseClip(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_reverseClip(clipId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int clipId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.reverseClip");
#ifdef XLETH_DEBUG
    fprintf(stderr, "[BridgeStretch] timeline_reverseClip(clip=%d)\n", clipId);
#endif

    const Clip* existing = g_timeline->getClip(clipId);
    if (!existing) {
        JsonApi::Error::New(env, "Clip not found").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    bool newReversed = !existing->reversed;
    g_undoManager->execute(
        std::make_unique<ReverseClipCommand>(clipId, newReversed, *g_timeline),
        *g_timeline);

    if (audioEngine) audioEngine->getMixEngine().invalidateClipCache(clipId, "reverseClip");
#ifdef XLETH_DEBUG
    fprintf(stderr, "[BridgeStretch] timeline_reverseClip → reversed=%d\n", (int)newReversed);
#endif

    const Clip* updated = g_timeline->getClip(clipId);
    if (!updated) return env.Undefined();
    log.done(std::to_string(clipId));
    return clipToJs(env, *updated);
}

// timeline_spliceClipsAtPlayhead([{clipId, splitTick}, ...])
//   → { pairs: [[leftId, rightId], ...], clips: Clip[], removedIds: number[] }
// The one implementation of "split a clip": the S key and the Split tool both
// end up here.
//   → [[leftId, rightId], ...]   (one pair per successfully split clip)
// Splits N clips atomically in a single undo step. Clips where splitTick is
// exactly at the start or end are silently skipped (zero-length would be invalid).
JsonApi::Value Timeline_SpliceClipsAtPlayhead(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Null();
    }
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env,
            "timeline_spliceClipsAtPlayhead(entries: [{clipId, splitTick}])")
            .ThrowAsJavaScriptException();
        return env.Null();
    }

    auto arr = info[0].As<JsonApi::Array>();
    std::vector<SpliceClipsCommand::Entry> entries;
    entries.reserve(arr.Length());

    for (uint32_t i = 0; i < arr.Length(); ++i) {
        JsonApi::Value item = arr.Get(i);
        if (!item.IsObject()) continue;
        auto obj = item.As<JsonApi::Object>();
        if (!obj.Has("clipId") || !obj.Has("splitTick")) continue;
        if (!obj.Get("clipId").IsNumber() || !obj.Get("splitTick").IsNumber()) continue;

        int     clipId    = obj.Get("clipId").As<JsonApi::Number>().Int32Value();
        int64_t splitTick = static_cast<int64_t>(
            obj.Get("splitTick").As<JsonApi::Number>().Int64Value());

        const Clip* c = g_timeline->getClip(clipId);
        if (!c) continue;

        // A cut on either edge would leave a zero-length piece.
        if (!xleth::clipedit::canSplitClipAt(*c, splitTick)) continue;

        // The source window and fade rules live in model/ClipSplit.h.
        xleth::clipedit::SplitClips pieces = xleth::clipedit::splitClipAt(*c, splitTick);

        SpliceClipsCommand::Entry e;
        e.original = *c;
        e.left     = std::move(pieces.left);
        e.right    = std::move(pieces.right);
        entries.push_back(std::move(e));
    }

    auto reply = [&](const std::vector<std::pair<int,int>>& pairs,
                     const std::vector<int>& removedIds) {
        auto pairsJs = JsonApi::Array::New(env, pairs.size());
        std::vector<int> newIds;
        newIds.reserve(pairs.size() * 2);
        for (size_t i = 0; i < pairs.size(); ++i) {
            auto pair = JsonApi::Array::New(env, 2);
            pair.Set(0u, JsonApi::Number::New(env, pairs[i].first));
            pair.Set(1u, JsonApi::Number::New(env, pairs[i].second));
            pairsJs.Set(static_cast<uint32_t>(i), std::move(pair));
            newIds.push_back(pairs[i].first);
            newIds.push_back(pairs[i].second);
        }
        // Post-state, like every other clip mutation: the pieces as the engine
        // now holds them and the ids they replaced, so the renderer splices
        // them in instead of refetching every clip in the project.
        JsonApi::Object out = JsonApi::Object::New(env);
        out.Set("pairs",      std::move(pairsJs));
        out.Set("clips",      clipsByIdToJs(env, newIds));
        out.Set("removedIds", intVectorToJs(env, removedIds));
        return out;
    };

    if (entries.empty()) {
        return reply({}, {});
    }

    std::vector<int> removedIds;
    removedIds.reserve(entries.size());
    for (const auto& e : entries) removedIds.push_back(e.original.id);

    std::vector<std::pair<int,int>> outIds;
    outIds.reserve(entries.size());
    BridgeCallLog log("timeline.spliceClipsAtPlayhead");
    g_undoManager->execute(
        std::make_unique<SpliceClipsCommand>(std::move(entries), &outIds),
        *g_timeline);

    // Invalidate render cache for all new clip IDs
    if (audioEngine) {
        for (const auto& p : outIds) {
            audioEngine->getMixEngine().invalidateClipCache(p.first,  "spliceLeft");
            audioEngine->getMixEngine().invalidateClipCache(p.second, "spliceRight");
        }
    }

    log.done(std::to_string(outIds.size()) + " clips split");
    return reply(outIds, removedIds);
}

// ─────────────────────────────────────────────────────────────────────────────
// Pattern / PatternBlock / Note bridge methods
// ─────────────────────────────────────────────────────────────────────────────

// timeline_addPattern({ name, regionId, lengthTicks }) → patternId
// Note: sampler fields (rootNote/ADSR/loop/crossfade) now live on SampleRegion.
// Use timeline_updateSamplerSettings(regionId, …) to configure them.
JsonApi::Value Timeline_AddPattern(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_addPattern({ name, regionId, lengthTicks, ... })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.addPattern");

    JsonApi::Object o = info[0].As<JsonApi::Object>();
    Pattern p;
    if (o.Has("name") && o.Get("name").IsString())
        p.name = o.Get("name").As<JsonApi::String>().Utf8Value();
    p.regionId       = o.Get("regionId").As<JsonApi::Number>().Int32Value();
    p.length.ticks   = static_cast<int64_t>(o.Get("lengthTicks").As<JsonApi::Number>().DoubleValue());

    g_undoManager->execute(std::make_unique<AddPatternCommand>(p), *g_timeline);

    // Recover the newly assigned ID by scanning patterns for the max.
    int newId = -1;
    for (const auto& [id, pat] : g_timeline->getAllPatterns())
        if (id > newId) newId = id;
    refreshSamplerForPattern(newId);
    log.done(std::to_string(newId));
    return JsonApi::Number::New(env, newId);
}

// timeline_getPattern(patternId) → Pattern | null
JsonApi::Value Timeline_GetPattern(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_getPattern(id: number)").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int id = info[0].As<JsonApi::Number>().Int32Value();
    const Pattern* p = g_timeline->getPattern(id);
    if (!p) return env.Null();
    return patternToJs(env, *p);
}

// timeline_getPatternAudioInfo(patternId)
//   → { audioFilePath, numSamples, originalSampleRate, duration } | null
// Returns info needed by the UI to render a waveform for the pattern's sample
// and to map loop-point sample indices (engine-rate) onto pixel positions.
JsonApi::Value Timeline_GetPatternAudioInfo(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline || !audioEngine || !sampleBank) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_getPatternAudioInfo(patternId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int patternId = info[0].As<JsonApi::Number>().Int32Value();
    const Pattern* p = g_timeline->getPattern(patternId);
    if (!p) return env.Null();
    const SampleRegion* r = g_timeline->getRegion(p->regionId);
    if (!r) return env.Null();

    const double engineSR = audioEngine->getSampleRate();
    const int sampleBankId = audioEngine->getMixEngine().getSampleIdForRegion(p->regionId);

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("audioFilePath",      r->audioFilePath);
    out.Set("engineSampleRate",   engineSR);

    if (sampleBankId >= 0 && sampleBank != nullptr) {
        const auto sInfo = sampleBank->getSampleInfo(sampleBankId);
        const double duration = engineSR > 0.0
                              ? static_cast<double>(sInfo.numSamples) / engineSR
                              : 0.0;
        out.Set("numSamples",         sInfo.numSamples);
        out.Set("originalSampleRate", sInfo.originalSampleRate);
        out.Set("duration",           duration);
    } else {
        // Region not yet mapped to a SampleBank slot — UI still needs the file
        // path to render a waveform preview via getWaveformData.
        out.Set("numSamples",         0);
        out.Set("originalSampleRate", 0);
        out.Set("duration",           0.0);
    }
    return out;
}

// timeline_getRegionAudioInfo(regionId)
//   → { audioFilePath, numSamples, originalSampleRate, duration, engineSampleRate } | null
// Region-keyed variant of Timeline_GetPatternAudioInfo. Used by SamplerPanel
// opened from the Sample Selector (which has no pattern in scope).
JsonApi::Value Timeline_GetRegionAudioInfo(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline || !audioEngine || !sampleBank) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_getRegionAudioInfo(regionId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int regionId = info[0].As<JsonApi::Number>().Int32Value();
    // Optional trailing slotIndex: the Sample tab reports the SELECTED slot so
    // its waveform, length and rate describe the layer being edited. Omitted
    // ⇒ slot 0, the pre-slot behaviour.
    const int slotIndex = (info.Length() >= 2 && info[1].IsNumber())
                        ? info[1].As<JsonApi::Number>().Int32Value() : 0;
    const SampleRegion* r = g_timeline->getRegion(regionId);
    if (!r) return env.Null();

    const double engineSR = audioEngine->getSampleRate();
    const int sampleBankId =
        audioEngine->getMixEngine().getSampleIdForRegionSlot(regionId, slotIndex);

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("audioFilePath",
            slotIndex > 0 ? r->slot(slotIndex).audioFilePath : r->audioFilePath);
    out.Set("slotIndex",          slotIndex);
    out.Set("engineSampleRate",   engineSR);

    // A slot with an active PREP bake plays the BAKED buffer, so its length is
    // the one every trim / loop index is measured against. Reporting the raw
    // length here would put the editor's knob ranges — and so its loop points —
    // in the wrong coordinate space entirely.
    const auto prepared =
        audioEngine->getMixEngine().getPreparedSlotBuffer(regionId, slotIndex);
    out.Set("prepared", JsonApi::Boolean::New(env, prepared.buffer != nullptr));

    if (prepared.buffer != nullptr) {
        const auto sInfo = (sampleBankId >= 0 && sampleBank != nullptr)
                         ? sampleBank->getSampleInfo(sampleBankId)
                         : SampleBank::SampleInfo{};
        const int numSamples = prepared.buffer->getNumSamples();
        const double duration = engineSR > 0.0
                              ? static_cast<double>(numSamples) / engineSR : 0.0;
        out.Set("numSamples",         numSamples);
        out.Set("originalSampleRate", sInfo.originalSampleRate);
        out.Set("duration",           duration);
        out.Set("rawNumSamples",      sInfo.numSamples);   // what the bake started from
    } else if (sampleBankId >= 0 && sampleBank != nullptr) {
        const auto sInfo = sampleBank->getSampleInfo(sampleBankId);
        const double duration = engineSR > 0.0
                              ? static_cast<double>(sInfo.numSamples) / engineSR
                              : 0.0;
        out.Set("numSamples",         sInfo.numSamples);
        out.Set("originalSampleRate", sInfo.originalSampleRate);
        out.Set("duration",           duration);
        out.Set("rawNumSamples",      sInfo.numSamples);
    } else {
        out.Set("numSamples",         0);
        out.Set("originalSampleRate", 0);
        out.Set("duration",           0.0);
        out.Set("rawNumSamples",      0);
    }
    return out;
}

// timeline_getAllPatterns() → Pattern[]
JsonApi::Value Timeline_GetAllPatterns(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const auto& patterns = g_timeline->getAllPatterns();
    JsonApi::Array arr = JsonApi::Array::New(env, patterns.size());
    uint32_t i = 0;
    for (const auto& [id, p] : patterns)
        arr.Set(i++, patternToJs(env, p));
    return arr;
}

// timeline_removePattern(id)
void Timeline_RemovePattern(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_removePattern(id: number)").ThrowAsJavaScriptException();
        return;
    }
    int id = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.removePattern");
    // Samplers are per-track now, so pattern deletion doesn't orphan a sampler
    // — the track still owns its sampler regardless of which pattern(s) it
    // references. Just execute the command and return.
    g_undoManager->execute(std::make_unique<RemovePatternCommand>(id, *g_timeline), *g_timeline);
    log.done();
}

// timeline_updateSamplerSettings(regionId, { rootNote?, attackMs?, decayMs?, sustain?,
//                                             releaseMs?, loopEnabled?, loopStart?,
//                                             loopEnd?, crossfadeEnabled? })
// Sampler settings are per-SampleRegion (per-instrument) — every pattern that
// binds to this region shares the same sampler and the same settings.
void Timeline_UpdateSamplerSettings(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_updateSamplerSettings(regionId: number, settings: object)")
            .ThrowAsJavaScriptException();
        return;
    }
    int regionId = info[0].As<JsonApi::Number>().Int32Value();
    const SampleRegion* r = g_timeline->getRegion(regionId);
    if (!r) {
        JsonApi::Error::New(env, "Region not found.").ThrowAsJavaScriptException();
        return;
    }
    JsonApi::Object o = info[1].As<JsonApi::Object>();
    BridgeCallLog log("timeline.updateSamplerSettings");

    // Start from the region's current settings so caller can supply a partial object.
    SamplerSettings s;
    s.slots            = r->slots;
    s.crossfadeEnabled = r->crossfadeEnabled;
    s.monoEnabled       = r->monoEnabled;
    s.portamentoEnabled = r->portamentoEnabled;
    s.portamentoTimeMs  = r->portamentoTimeMs;
    s.portamentoMode    = r->portamentoMode;
    s.portamentoCurve   = r->portamentoCurve;
    s.legatoEnabled     = r->legatoEnabled;
    s.voiceCount        = r->voiceCount;
    s.arpEnabled        = r->arpEnabled;
    s.arpTempoSync      = r->arpTempoSync;
    s.arpDivision       = r->arpDivision;
    s.arpFreeTimeMs     = r->arpFreeTimeMs;
    s.arpGate           = r->arpGate;
    s.arpRange          = r->arpRange;
    s.arpDirection      = r->arpDirection;
    s.modulation            = r->modulation;
    // ── Slot targeting ───────────────────────────────────────────────────────
    // A full `slots` array replaces the whole list (used by the slot list for
    // add/remove/reorder). Otherwise the flat per-sample keys patch ONE slot:
    // `slotIndex` if given, else slot 0 — which is exactly the pre-slot call
    // shape, so the existing Sample tab keeps working unchanged.
    if (o.Has("slots") && o.Get("slots").IsArray()) {
        JsonApi::Array arr = o.Get("slots").As<JsonApi::Array>();
        s.slots.clear();
        for (uint32_t i = 0; i < arr.Length() && s.slots.size() < MAX_SAMPLE_SLOTS; ++i) {
            if (!arr.Get(i).IsObject()) continue;
            SampleSlot slot;
            jsPatchSlot(arr.Get(i).As<JsonApi::Object>(), slot);
            s.slots.push_back(std::move(slot));
        }
        if (s.slots.empty()) s.slots.emplace_back();
    } else {
        int slotIndex = 0;
        if (o.Has("slotIndex") && o.Get("slotIndex").IsNumber())
            slotIndex = o.Get("slotIndex").As<JsonApi::Number>().Int32Value();
        if (s.slots.empty()) s.slots.emplace_back();
        if (slotIndex < 0 || slotIndex >= static_cast<int>(s.slots.size())) slotIndex = 0;
        jsPatchSlot(o, s.slots[static_cast<size_t>(slotIndex)], /*identity=*/false);
    }
    // The amp/pitch envelopes and three drawable LFOs are gone from the region —
    // they are the modulation system's job now (setSamplerModulation). Any old
    // keys a stale caller still sends are simply ignored.
    if (o.Has("crossfadeEnabled") && o.Get("crossfadeEnabled").IsBoolean())
        s.crossfadeEnabled = o.Get("crossfadeEnabled").As<JsonApi::Boolean>().Value();
    if (o.Has("monoEnabled")       && o.Get("monoEnabled").IsBoolean())
        s.monoEnabled       = o.Get("monoEnabled").As<JsonApi::Boolean>().Value();
    if (o.Has("portamentoEnabled") && o.Get("portamentoEnabled").IsBoolean())
        s.portamentoEnabled = o.Get("portamentoEnabled").As<JsonApi::Boolean>().Value();
    if (o.Has("portamentoTimeMs")  && o.Get("portamentoTimeMs").IsNumber())
        s.portamentoTimeMs  = o.Get("portamentoTimeMs").As<JsonApi::Number>().FloatValue();
    if (o.Has("portamentoMode")    && o.Get("portamentoMode").IsNumber())
        s.portamentoMode    = o.Get("portamentoMode").As<JsonApi::Number>().Int32Value();
    if (o.Has("portamentoCurve")   && o.Get("portamentoCurve").IsNumber())
        s.portamentoCurve   = o.Get("portamentoCurve").As<JsonApi::Number>().FloatValue();
    if (o.Has("legatoEnabled")     && o.Get("legatoEnabled").IsBoolean())
        s.legatoEnabled     = o.Get("legatoEnabled").As<JsonApi::Boolean>().Value();
    if (o.Has("voiceCount")        && o.Get("voiceCount").IsNumber())
        s.voiceCount        = o.Get("voiceCount").As<JsonApi::Number>().Int32Value();
    if (o.Has("arpEnabled")        && o.Get("arpEnabled").IsBoolean())
        s.arpEnabled        = o.Get("arpEnabled").As<JsonApi::Boolean>().Value();
    if (o.Has("arpTempoSync")      && o.Get("arpTempoSync").IsBoolean())
        s.arpTempoSync      = o.Get("arpTempoSync").As<JsonApi::Boolean>().Value();
    if (o.Has("arpDivision")       && o.Get("arpDivision").IsNumber())
        s.arpDivision       = o.Get("arpDivision").As<JsonApi::Number>().Int32Value();
    if (o.Has("arpFreeTimeMs")     && o.Get("arpFreeTimeMs").IsNumber())
        s.arpFreeTimeMs     = o.Get("arpFreeTimeMs").As<JsonApi::Number>().FloatValue();
    if (o.Has("arpGate")           && o.Get("arpGate").IsNumber())
        s.arpGate           = o.Get("arpGate").As<JsonApi::Number>().FloatValue();
    if (o.Has("arpRange")          && o.Get("arpRange").IsNumber())
        s.arpRange          = o.Get("arpRange").As<JsonApi::Number>().Int32Value();
    if (o.Has("arpDirection")      && o.Get("arpDirection").IsNumber())
        s.arpDirection      = o.Get("arpDirection").As<JsonApi::Number>().Int32Value();

    // Modulation system. Accepted here as well as through the dedicated
    // timeline_setSamplerModulation call, so a panel that already sends one
    // bulk settings object does not need a second RPC.
    if (o.Has("modulation") && o.Get("modulation").IsObject())
        jsPatchModConfig(o.Get("modulation").As<JsonApi::Object>(), s.modulation);

    g_undoManager->execute(std::make_unique<SetSamplerSettingsCommand>(regionId, s, *g_timeline),
                           *g_timeline);
    refreshSamplerForRegion(regionId);
    log.done();
}

// ─── Timeline_SetSamplerModulation ───────────────────────────────────────────
// Patch a sampler's modulation config. Routes through the SAME undoable
// SetSamplerSettingsCommand as every other sampler edit, so one Ctrl+Z restores
// the previous config wholesale — including a route list the user had just
// cleared. Returns the number of routes that were rejected as invalid plus the
// number that survived, so a UI bug shows up as a number instead of silence.
JsonApi::Value Timeline_SetSamplerModulation(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_setSamplerModulation(regionId: number, modulation: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    const SampleRegion* r = g_timeline->getRegion(regionId);
    if (!r) {
        JsonApi::Error::New(env, "Region not found.").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    SamplerSettings s = samplerSettingsFromRegion(*r);
    const int rejected = jsPatchModConfig(info[1].As<JsonApi::Object>(), s.modulation);

    g_undoManager->execute(
        std::make_unique<SetSamplerSettingsCommand>(regionId, s, *g_timeline), *g_timeline);
    refreshSamplerForRegion(regionId);

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("routeCount",     JsonApi::Number::New(env, s.modulation.numRoutes));
    out.Set("rejectedRoutes", JsonApi::Number::New(env, rejected));
    return out;
}

// ─── Timeline_GetSamplerModulation ───────────────────────────────────────────
JsonApi::Value Timeline_GetSamplerModulation(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_getSamplerModulation(regionId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const SampleRegion* r = g_timeline->getRegion(info[0].As<JsonApi::Number>().Int32Value());
    if (!r) {
        JsonApi::Error::New(env, "Region not found.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    return modConfigToJs(env, r->modulation);
}

// timeline_autoLoopForSelection(regionId, selStart?, selEnd?, slotIndex?)
//   → { valid, loopStart, loopEnd, crossfadeSamples, period, periodMultiple,
//       spanDriftCents, driftCutCents, spansConsidered, spansKept, longestSpan,
//       sampleDurationSec, engineSampleRate, gatesBound: string[], reason }
//
// Runs the selection-first AUTO loop policy (policy v2 port, dsp/AutoLoopPolicy.h)
// over the region's decoded ENGINE-domain buffer, then — when a loop is found —
// writes loopStart/loopEnd/crossfadeSamples (+ loopEnabled/crossfadeEnabled) to
// the region through the SAME undoable SetSamplerSettingsCommand path the manual
// knobs use, so AUTO is a single undo step and both the preview and playback
// samplers rebuild from it. selStart/selEnd are engine-buffer samples; passing
// selEnd <= selStart (or omitting them) auto-loops the whole sample.
//
// All work is on the UI action thread — allocations fine, never the audio
// callback. The engine rate is MEASURED (audioEngine->getSampleRate()), never
// assumed, because SampleBank stores at the device rate (44100 on some machines).
JsonApi::Value Timeline_AutoLoopForSelection(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager || !audioEngine || !sampleBank) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_autoLoopForSelection(regionId, selStart?, selEnd?, slotIndex?)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    const SampleRegion* r = g_timeline->getRegion(regionId);
    if (!r) { JsonApi::Error::New(env, "Region not found.").ThrowAsJavaScriptException(); return env.Undefined(); }

    // Optional 4th arg: which slot to analyse and write the loop onto.
    // Omitted ⇒ slot 0 (the pre-slot behaviour).
    const int slotIndex = (info.Length() >= 4 && info[3].IsNumber())
                        ? info[3].As<JsonApi::Number>().Int32Value() : 0;

    const double engineSR = audioEngine->getSampleRate();
    const int sampleBankId =
        audioEngine->getMixEngine().getSampleIdForRegionSlot(regionId, slotIndex);
    const juce::AudioBuffer<float>* buf =
        sampleBankId >= 0 ? sampleBank->getSample(sampleBankId) : nullptr;

    auto emit = [&](const xleth::dsp::AutoLoopResult& res, double durSec) {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("valid", res.valid);
        o.Set("loopStart",        static_cast<double>(res.loopStart));
        o.Set("loopEnd",          static_cast<double>(res.loopEnd));
        o.Set("crossfadeSamples", static_cast<double>(res.crossfadeSamples));
        o.Set("period",           res.period);
        o.Set("periodMultiple",   res.periodMultiple);
        o.Set("spanDriftCents",   res.spanDriftCents);
        o.Set("driftCutCents",    res.driftCutCents);
        o.Set("spansConsidered",  res.spansConsidered);
        o.Set("spansKept",        res.spansKept);
        o.Set("longestSpan",      static_cast<double>(res.longestSpan));
        o.Set("sampleDurationSec", durSec);
        o.Set("engineSampleRate", engineSR);
        o.Set("reason",           res.reason);
        JsonApi::Array gates = JsonApi::Array::New(env, res.gatesBound.size());
        for (size_t i = 0; i < res.gatesBound.size(); ++i)
            gates.Set(static_cast<uint32_t>(i), JsonApi::String::New(env, res.gatesBound[i]));
        o.Set("gatesBound", gates);
        return o;
    };

    if (!buf || buf->getNumSamples() == 0 || engineSR <= 0.0) {
        xleth::dsp::AutoLoopResult none;
        none.reason = "region has no decoded audio";
        return emit(none, 0.0);
    }

    const int N   = buf->getNumSamples();
    const int nch = buf->getNumChannels();
    const double durSec = static_cast<double>(N) / engineSR;

    // Merge to mono — the policy measures a single seam, and AUTO's target
    // (monophonic tonal material) has near-identical channels.
    std::vector<float> mono(static_cast<size_t>(N), 0.0f);
    for (int ch = 0; ch < nch; ++ch) {
        const float* src = buf->getReadPointer(ch);
        for (int i = 0; i < N; ++i) mono[static_cast<size_t>(i)] += src[i];
    }
    if (nch > 1) {
        const float inv = 1.0f / static_cast<float>(nch);
        for (int i = 0; i < N; ++i) mono[static_cast<size_t>(i)] *= inv;
    }

    int64_t selStart = 0, selEnd = N;
    if (info.Length() >= 3 && info[1].IsNumber() && info[2].IsNumber()) {
        selStart = static_cast<int64_t>(info[1].As<JsonApi::Number>().DoubleValue());
        selEnd   = static_cast<int64_t>(info[2].As<JsonApi::Number>().DoubleValue());
    }
    if (selEnd <= selStart) { selStart = 0; selEnd = N; }  // no selection → whole sample

    BridgeCallLog log("timeline.autoLoopForSelection");
    const xleth::dsp::AutoLoopResult res =
        xleth::dsp::autoLoopForSelection(mono.data(), N, engineSR, selStart, selEnd);

    if (res.valid) {
        SamplerSettings s = samplerSettingsFromRegion(*r);
        // Loop points are per-slot; sustained mode is sampler-level.
        s.crossfadeEnabled = true;
        if (s.slots.empty()) s.slots.emplace_back();
        const int target = (slotIndex >= 0 && slotIndex < static_cast<int>(s.slots.size()))
                         ? slotIndex : 0;
        SampleSlot& sl = s.slots[static_cast<size_t>(target)];
        sl.loopEnabled      = true;
        sl.loopStart        = res.loopStart;
        sl.loopEnd          = res.loopEnd;
        sl.crossfadeSamples = res.crossfadeSamples;
        g_undoManager->execute(std::make_unique<SetSamplerSettingsCommand>(regionId, s, *g_timeline),
                               *g_timeline);
        refreshSamplerForRegion(regionId);
    }
    log.done(res.valid ? "loop" : res.reason);
    return emit(res, durSec);
}

// timeline_addPatternBlock({ trackId, patternId, positionTicks, durationTicks, offsetTicks? })
//   → blockId, or -1 when the add was REFUSED and nothing was added: an unknown
//   track or pattern, or an exact {trackId, patternId, positionTicks} duplicate
//   of a block already on the timeline. Callers must check for -1 before using
//   the id; it is never the id of some other, existing block.
JsonApi::Value Timeline_AddPatternBlock(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_addPatternBlock({ trackId, patternId, positionTicks, durationTicks, offsetTicks? })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.addPatternBlock");

    JsonApi::Object o = info[0].As<JsonApi::Object>();
    PatternBlock b;
    b.trackId        = o.Get("trackId").As<JsonApi::Number>().Int32Value();
    b.patternId      = o.Get("patternId").As<JsonApi::Number>().Int32Value();
    b.position.ticks = static_cast<int64_t>(o.Get("positionTicks").As<JsonApi::Number>().DoubleValue());
    b.duration.ticks = static_cast<int64_t>(o.Get("durationTicks").As<JsonApi::Number>().DoubleValue());
    if (o.Has("offsetTicks") && o.Get("offsetTicks").IsNumber())
        b.offset.ticks = static_cast<int64_t>(o.Get("offsetTicks").As<JsonApi::Number>().DoubleValue());
    if (const TrackInfo* t = g_timeline->getTrack(b.trackId); t && t->isClone()) {
        JsonApi::Error::New(env, "timeline.addPatternBlock: track " + std::to_string(b.trackId)
                                 + " is a Clone (it plays its source's blocks)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    auto cmd = std::make_unique<AddPatternBlockCommand>(b);
    AddPatternBlockCommand* cmdPtr = cmd.get();   // stays alive after execute(), recorded or not
    g_undoManager->execute(std::move(cmd), *g_timeline);

    // A refused add is not applied (and not on the undo stack). Report it as -1:
    // "the newest block" below would be some OTHER block's id.
    if (!cmdPtr->shouldRecordInUndoHistory()) {
        bool known = false;
        for (const PatternBlock* e : g_timeline->getAllPatternBlocks())
            if (e->trackId == b.trackId && e->patternId == b.patternId
                && e->position.ticks == b.position.ticks) { known = true; break; }
        log.done(known ? "refused: a block already exists at the same track/pattern/position"
                       : "refused: track or pattern does not exist");
        return JsonApi::Number::New(env, -1);
    }

    auto blocks = g_timeline->getAllPatternBlocks();
    int newId = blocks.empty() ? -1 : blocks.back()->id;
    log.done(std::to_string(newId));
    return JsonApi::Number::New(env, newId);
}

// timeline_addPatternBlocksBatch([{ trackId, patternId, positionTicks, durationTicks,
//                                  offsetTicks?, loopEnabled? }, ...]) → PatternBlock[]
// Inserts N pattern blocks in ONE undoable command and ONE round trip, and
// hands back their post-state so the caller need not refetch.
//
// Ctrl+V / Ctrl+D used to run a serial for-loop of awaited addPatternBlock, plus
// a SECOND awaited setPatternBlockLoop for every looped block — a 64-block paste
// was 64+ stacked round trips and 64+ undo entries. loopEnabled rides on the
// block here, so the loop flag costs nothing: Timeline::addPatternBlock stores
// the whole struct. (The drag paths had already pipelined their calls with
// Promise.all; the keyboard paths never were.)
JsonApi::Value Timeline_AddPatternBlocksBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_addPatternBlocksBatch(blocks: Array)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.addPatternBlocksBatch");

    std::vector<PatternBlock> blocks = jsToPatternBlocks(info[0].As<JsonApi::Array>());
    if (blocks.empty()) { log.done("0"); return JsonApi::Array::New(env, 0); }

    auto cmd = std::make_unique<AddPatternBlocksBatchCommand>(std::move(blocks));
    AddPatternBlocksBatchCommand* cmdPtr = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);

    const auto& ids = cmdPtr->getAssignedIds();
    log.done(std::to_string(ids.size()));
    return patternBlocksByIdToJs(env, ids);
}

// timeline_pastePatternBlocksBatch({ removeBlockIds: [id,...], blocks: [...] })
//   → { blocks: PatternBlock[], removedIds: number[] }
// The atomic pattern-block paste: overwrite + insert as ONE undoable operation
// and ONE round trip, exactly like timeline_pasteClipsBatch. Splitting it into
// removes + adds left a single Ctrl+Z in the half-applied state between them.
JsonApi::Value Timeline_PastePatternBlocksBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_pastePatternBlocksBatch({ removeBlockIds?: number[], blocks: Array })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.pastePatternBlocksBatch");

    JsonApi::Object arg = info[0].As<JsonApi::Object>();

    std::vector<int> removeIds;
    if (arg.Has("removeBlockIds") && arg.Get("removeBlockIds").IsArray()) {
        JsonApi::Array r = arg.Get("removeBlockIds").As<JsonApi::Array>();
        removeIds.reserve(r.Length());
        for (uint32_t i = 0; i < r.Length(); i++) {
            if (!r.Get(i).IsNumber()) continue;
            removeIds.push_back(r.Get(i).As<JsonApi::Number>().Int32Value());
        }
    }

    std::vector<PatternBlock> blocks;
    if (arg.Has("blocks") && arg.Get("blocks").IsArray())
        blocks = jsToPatternBlocks(arg.Get("blocks").As<JsonApi::Array>());

    JsonApi::Object result = JsonApi::Object::New(env);
    if (blocks.empty() && removeIds.empty()) {
        result.Set("blocks", JsonApi::Array::New(env, 0));
        result.Set("removedIds", JsonApi::Array::New(env, 0));
        log.done("0");
        return result;
    }

    auto cmd = std::make_unique<ReplacePatternBlocksBatchCommand>(
        std::move(removeIds), std::move(blocks), *g_timeline);
    ReplacePatternBlocksBatchCommand* cmdPtr = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);

    result.Set("blocks", patternBlocksByIdToJs(env, cmdPtr->getAssignedIds()));
    result.Set("removedIds", intVectorToJs(env, cmdPtr->getRemovedIds()));
    log.done(std::to_string(cmdPtr->getAssignedIds().size()));
    return result;
}

// timeline_getPatternBlocks() → PatternBlock[]
JsonApi::Value Timeline_GetPatternBlocks(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    auto blocks = g_timeline->getAllPatternBlocks();
    JsonApi::Array arr = JsonApi::Array::New(env, blocks.size());
    for (size_t i = 0; i < blocks.size(); ++i)
        arr.Set(static_cast<uint32_t>(i), patternBlockToJs(env, *blocks[i]));
    return arr;
}

// timeline_removePatternBlock(id)
void Timeline_RemovePatternBlock(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_removePatternBlock(id: number)").ThrowAsJavaScriptException();
        return;
    }
    int id = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.removePatternBlock");
    g_undoManager->execute(std::make_unique<RemovePatternBlockCommand>(id, *g_timeline), *g_timeline);
    log.done();
}

// timeline_movePatternBlock(id, trackId, posTicks)
void Timeline_MovePatternBlock(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_movePatternBlock(id, trackId, posTicks)")
            .ThrowAsJavaScriptException();
        return;
    }
    int     id       = info[0].As<JsonApi::Number>().Int32Value();
    int     trackId  = info[1].As<JsonApi::Number>().Int32Value();
    int64_t posTicks = static_cast<int64_t>(info[2].As<JsonApi::Number>().DoubleValue());
    BridgeCallLog log("timeline.movePatternBlock");

    TickTime newPos; newPos.ticks = posTicks;
    g_undoManager->execute(std::make_unique<MovePatternBlockCommand>(id, trackId, newPos, *g_timeline),
                           *g_timeline);
    log.done();
}

// timeline_resizePatternBlock(id, durTicks)
void Timeline_ResizePatternBlock(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_resizePatternBlock(id, durTicks)")
            .ThrowAsJavaScriptException();
        return;
    }
    int     id       = info[0].As<JsonApi::Number>().Int32Value();
    int64_t durTicks = static_cast<int64_t>(info[1].As<JsonApi::Number>().DoubleValue());
    BridgeCallLog log("timeline.resizePatternBlock");

    TickTime newDur; newDur.ticks = durTicks;
    g_undoManager->execute(std::make_unique<ResizePatternBlockCommand>(id, newDur, *g_timeline),
                           *g_timeline);
    log.done();
}

// timeline_resizePatternBlockLeft(id, newPosTicks, newDurTicks, newOffsetTicks)
void Timeline_ResizePatternBlockLeft(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 4 || !info[0].IsNumber() || !info[1].IsNumber() ||
        !info[2].IsNumber() || !info[3].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_resizePatternBlockLeft(id, newPosTicks, newDurTicks, newOffsetTicks)")
            .ThrowAsJavaScriptException();
        return;
    }
    int     id             = info[0].As<JsonApi::Number>().Int32Value();
    int64_t newPosTicks    = static_cast<int64_t>(info[1].As<JsonApi::Number>().DoubleValue());
    int64_t newDurTicks    = static_cast<int64_t>(info[2].As<JsonApi::Number>().DoubleValue());
    int64_t newOffsetTicks = static_cast<int64_t>(info[3].As<JsonApi::Number>().DoubleValue());
    BridgeCallLog log("timeline.resizePatternBlockLeft");

    TickTime newPos; newPos.ticks = newPosTicks;
    TickTime newDur; newDur.ticks = newDurTicks;
    TickTime newOff; newOff.ticks = newOffsetTicks;
    g_undoManager->execute(
        std::make_unique<ResizePatternBlockLeftCommand>(id, newPos, newDur, newOff, *g_timeline),
        *g_timeline);
    log.done();
}

// timeline_setPatternBlockLoop(id, enabled)
void Timeline_SetPatternBlockLoop(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsBoolean()) {
        JsonApi::TypeError::New(env, "timeline_setPatternBlockLoop(id, enabled: boolean)")
            .ThrowAsJavaScriptException();
        return;
    }
    int  id      = info[0].As<JsonApi::Number>().Int32Value();
    bool enabled = info[1].As<JsonApi::Boolean>().Value();
    BridgeCallLog log("timeline.setPatternBlockLoop");
    g_undoManager->execute(std::make_unique<SetPatternBlockLoopCommand>(id, enabled, *g_timeline),
                           *g_timeline);
    log.done();
}

// timeline_addNote(patternId, { positionTicks, durationTicks, pitch, velocity? }) → noteId
JsonApi::Value Timeline_AddNote(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_addNote(patternId: number, note: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int patternId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.addNote");

    PatternNote n = jsToPatternNote(info[1].As<JsonApi::Object>());
    g_undoManager->execute(std::make_unique<AddNoteCommand>(patternId, n), *g_timeline);

    // Recover new note ID: it's the last note in the pattern.
    const Pattern* p = g_timeline->getPattern(patternId);
    int newId = (p && !p->notes.empty()) ? p->notes.back().id : -1;
    log.done(std::to_string(newId));
    return JsonApi::Number::New(env, newId);
}

// timeline_removeNote(patternId, noteId)
void Timeline_RemoveNote(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_removeNote(patternId, noteId)")
            .ThrowAsJavaScriptException();
        return;
    }
    int patternId = info[0].As<JsonApi::Number>().Int32Value();
    int noteId    = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.removeNote");
    g_undoManager->execute(std::make_unique<RemoveNoteCommand>(patternId, noteId, *g_timeline),
                           *g_timeline);
    log.done();
}

// timeline_moveNote(patternId, noteId, posTicks, pitch)
void Timeline_MoveNote(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 4 || !info[0].IsNumber() || !info[1].IsNumber()
        || !info[2].IsNumber() || !info[3].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_moveNote(patternId, noteId, posTicks, pitch)")
            .ThrowAsJavaScriptException();
        return;
    }
    int     patternId = info[0].As<JsonApi::Number>().Int32Value();
    int     noteId    = info[1].As<JsonApi::Number>().Int32Value();
    int64_t posTicks  = static_cast<int64_t>(info[2].As<JsonApi::Number>().DoubleValue());
    int     pitch     = info[3].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.moveNote");

    TickTime newPos; newPos.ticks = posTicks;
    g_undoManager->execute(
        std::make_unique<MoveNoteCommand>(patternId, noteId, newPos, pitch, *g_timeline),
        *g_timeline);
    log.done();
}

// timeline_moveNotesBatch(patternId, moves[])
// moves = [{ noteId, positionTicks, pitch }, ...]
// Folds N moves into a single undo entry.
void Timeline_MoveNotesBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_moveNotesBatch(patternId, moves: array)")
            .ThrowAsJavaScriptException();
        return;
    }
    int patternId = info[0].As<JsonApi::Number>().Int32Value();
    JsonApi::Array arr = info[1].As<JsonApi::Array>();
    std::vector<MoveNotesBatchCommand::Move> moves;
    moves.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        JsonApi::Value v = arr.Get(i);
        if (!v.IsObject()) continue;
        JsonApi::Object o = v.As<JsonApi::Object>();
        if (!o.Has("noteId") || !o.Has("positionTicks") || !o.Has("pitch")) continue;
        MoveNotesBatchCommand::Move m;
        m.noteId = o.Get("noteId").As<JsonApi::Number>().Int32Value();
        m.newPosition.ticks = static_cast<int64_t>(
            o.Get("positionTicks").As<JsonApi::Number>().DoubleValue());
        m.newPitch = o.Get("pitch").As<JsonApi::Number>().Int32Value();
        moves.push_back(m);
    }
    if (moves.empty()) return;
    BridgeCallLog log("timeline.moveNotesBatch");
    g_undoManager->execute(
        std::make_unique<MoveNotesBatchCommand>(patternId, std::move(moves), *g_timeline),
        *g_timeline);
    log.done();
}

// timeline_addNotesBatch(patternId, notes[])
// notes = [{ positionTicks, durationTicks, pitch, velocity, isSlide,
//            slideCurveCx?, slideCurveCy? }, ...]
// Inserts N notes into an existing pattern as a single undoable command.
// Returns the array of real note IDs the pattern assigned (one per inserted
// note, in insertion order). Invalid note entries are skipped defensively.
JsonApi::Value Timeline_AddNotesBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_addNotesBatch(patternId: number, notes: array)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int patternId = info[0].As<JsonApi::Number>().Int32Value();
    JsonApi::Array arr = info[1].As<JsonApi::Array>();

    std::vector<PatternNote> notes;
    notes.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        JsonApi::Value v = arr.Get(i);
        if (!v.IsObject()) continue;
        JsonApi::Object o = v.As<JsonApi::Object>();
        // Reject malformed entries: require the minimum geometry fields.
        if (!o.Has("positionTicks") || !o.Has("durationTicks") || !o.Has("pitch"))
            continue;
        PatternNote n = jsToPatternNote(o);   // id stays 0 → assigned by the command
        n.id = 0;
        notes.push_back(n);
    }

    BridgeCallLog log("timeline.addNotesBatch");

    auto cmd = std::make_unique<AddNotesBatchCommand>(patternId, std::move(notes));
    AddNotesBatchCommand* cmdPtr = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);

    // Return the real IDs the pattern assigned during execute().
    const std::vector<int>& ids = cmdPtr->getAssignedIds();
    JsonApi::Array out = JsonApi::Array::New(env, ids.size());
    for (size_t i = 0; i < ids.size(); ++i)
        out.Set(static_cast<uint32_t>(i), JsonApi::Number::New(env, ids[i]));
    log.done(std::to_string(ids.size()) + " note(s)");
    return out;
}

// timeline_editPatternNotes(patternId, notes[])
// notes = the pattern's COMPLETE note list after the edit. Entries with an
// `id` > 0 keep it; entries without one are new notes. One undo entry.
// Returns the resulting note list (with every id filled in).
JsonApi::Value Timeline_EditPatternNotes(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_editPatternNotes(patternId: number, notes: array)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int patternId = info[0].As<JsonApi::Number>().Int32Value();
    if (!g_timeline->getPattern(patternId)) return env.Null();
    JsonApi::Array arr = info[1].As<JsonApi::Array>();

    std::vector<PatternNote> notes;
    notes.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        JsonApi::Value v = arr.Get(i);
        if (!v.IsObject()) continue;
        JsonApi::Object o = v.As<JsonApi::Object>();
        if (!o.Has("positionTicks") || !o.Has("durationTicks") || !o.Has("pitch"))
            continue;
        PatternNote n = jsToPatternNote(o);
        n.id = (o.Has("id") && o.Get("id").IsNumber())
            ? o.Get("id").As<JsonApi::Number>().Int32Value() : 0;
        if (n.position.ticks < 0) n.position.ticks = 0;
        if (n.duration.ticks < 1) n.duration.ticks = 1;
        if (n.pitch < 0) n.pitch = 0;
        if (n.pitch > 127) n.pitch = 127;
        notes.push_back(n);
    }

    BridgeCallLog log("timeline.editPatternNotes");
    auto cmd = std::make_unique<EditPatternNotesCommand>(patternId, std::move(notes), *g_timeline);
    EditPatternNotesCommand* cmdPtr = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);

    const std::vector<PatternNote>& after = cmdPtr->getAfter();
    JsonApi::Array out = JsonApi::Array::New(env, after.size());
    for (size_t i = 0; i < after.size(); ++i)
        out.Set(static_cast<uint32_t>(i), patternNoteToJs(env, after[i]));
    log.done(std::to_string(after.size()) + " note(s)");
    return out;
}

// fsc_parse(filePath)
// Pure read-only FL Studio Score (.fsc) parse. Wraps FscScoreParser::parseFile.
// Does NOT touch Timeline / Pattern / undo / project state. Returns neutral
// note data converted to Xleth's 960 PPQ, preserving droppedCount and the
// source (FL) timing for diagnostics.
JsonApi::Value Fsc_Parse(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (info.Length() < 1 || !info[0].IsString()) {
        JsonApi::TypeError::New(env, "fsc_parse(filePath: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const std::string filePath = info[0].As<JsonApi::String>().Utf8Value();

    BridgeCallLog log("fsc.parse");
    const xleth::import::FscParseResult res =
        xleth::import::FscScoreParser::parseFile(filePath);

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("ok",           JsonApi::Boolean::New(env, res.ok));
    if (!res.error.empty())
        out.Set("error",    JsonApi::String::New(env, res.error));
    out.Set("sourcePpq",    JsonApi::Number::New(env, res.sourcePpq));
    out.Set("xlethPpq",     JsonApi::Number::New(env, res.xlethPpq));
    out.Set("droppedCount", JsonApi::Number::New(env, res.droppedCount));

    JsonApi::Array notes = JsonApi::Array::New(env, res.notes.size());
    for (size_t i = 0; i < res.notes.size(); ++i) {
        const xleth::import::ImportedFscNote& n = res.notes[i];
        JsonApi::Object jn = JsonApi::Object::New(env);
        // Converted Xleth 960-PPQ timing.
        jn.Set("positionTicks",       JsonApi::Number::New(env, static_cast<double>(n.xlethStartTick)));
        jn.Set("lengthTicks",         JsonApi::Number::New(env, static_cast<double>(n.xlethLengthTick)));
        jn.Set("pitch",               JsonApi::Number::New(env, n.key));
        jn.Set("velocity",            JsonApi::Number::New(env, n.velocity));
        jn.Set("isSlide",             JsonApi::Boolean::New(env, n.isSlide));
        jn.Set("markerByte",          JsonApi::Number::New(env, n.markerByte));
        // Source (FL) timing + raw fields for diagnostics.
        jn.Set("sourcePositionTicks", JsonApi::Number::New(env, static_cast<double>(n.sourcePositionTicks)));
        jn.Set("sourceLengthTicks",   JsonApi::Number::New(env, static_cast<double>(n.sourceLengthTicks)));
        jn.Set("flags",               JsonApi::Number::New(env, n.flags));
        jn.Set("group",               JsonApi::Number::New(env, n.group));
        notes.Set(static_cast<uint32_t>(i), jn);
    }
    out.Set("notes", notes);

    log.done(res.ok ? (std::to_string(res.notes.size()) + " note(s)") : res.error);
    return out;
}

// timeline_quantizeClipsBatch(specs[])
// specs = [{ id, isPatternBlock, newStartTicks, newEndTicks, newOffsetTicks,
//            newStretchRatio }, ...]
// The UI pre-computes the new geometry; this handler snapshots the current
// state for undo and applies all changes in one atomic command.
JsonApi::Value Timeline_QuantizeClipsBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_quantizeClipsBatch(specs: array)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    JsonApi::Array arr = info[0].As<JsonApi::Array>();
    std::vector<QuantizeClipsBatchCommand::QuantizeClipSnapshot> snaps;
    snaps.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        JsonApi::Value v = arr.Get(i);
        if (!v.IsObject()) continue;
        JsonApi::Object o = v.As<JsonApi::Object>();
        if (!o.Has("id") || !o.Has("isPatternBlock")
            || !o.Has("newStartTicks") || !o.Has("newEndTicks")
            || !o.Has("newOffsetTicks")) continue;

        QuantizeClipsBatchCommand::QuantizeClipSnapshot s;
        s.id             = o.Get("id").As<JsonApi::Number>().Int32Value();
        s.isPatternBlock = o.Get("isPatternBlock").As<JsonApi::Boolean>().Value();
        s.newStart       = static_cast<int64_t>(o.Get("newStartTicks").As<JsonApi::Number>().DoubleValue());
        s.newEnd         = static_cast<int64_t>(o.Get("newEndTicks").As<JsonApi::Number>().DoubleValue());
        s.newOffset      = static_cast<int64_t>(o.Get("newOffsetTicks").As<JsonApi::Number>().DoubleValue());
        s.newStretch     = o.Has("newStretchRatio")
            ? o.Get("newStretchRatio").As<JsonApi::Number>().DoubleValue()
            : 1.0;

        // Capture old state from the timeline.
        if (s.isPatternBlock) {
            const PatternBlock* pb = g_timeline->getPatternBlock(s.id);
            if (!pb) {
                std::cerr << "[Quantize] patternBlock id=" << s.id << " not found, skipping\n";
                continue;
            }
            s.oldStart   = pb->position.ticks;
            s.oldEnd     = pb->position.ticks + pb->duration.ticks;
            s.oldOffset  = pb->offset.ticks;
            s.oldStretch = 1.0;
            s.newStretch = 1.0; // ignored for pattern blocks
        } else {
            const Clip* c = g_timeline->getClip(s.id);
            if (!c) {
                std::cerr << "[Quantize] clip id=" << s.id << " not found, skipping\n";
                continue;
            }
            s.oldStart   = c->position.ticks;
            s.oldEnd     = c->position.ticks + c->duration.ticks;
            s.oldOffset  = c->regionOffset.ticks;
            s.oldStretch = c->stretchRatio;
        }
        snaps.push_back(s);
    }
    if (snaps.empty()) return JsonApi::Array::New(env, 0);
    BridgeCallLog log("timeline.quantizeClipsBatch");
    // Post-state of the CLIP entries only (pattern blocks have their own list
    // renderer-side and are refetched with it); the caller reconciles from this
    // instead of refetching every clip in the project.
    std::vector<int> clipIds;
    clipIds.reserve(snaps.size());
    for (const auto& s : snaps)
        if (!s.isPatternBlock) clipIds.push_back(s.id);

    g_undoManager->execute(
        std::make_unique<QuantizeClipsBatchCommand>(std::move(snaps)),
        *g_timeline);
    log.done();
    return clipsByIdToJs(env, clipIds);
}

// timeline_resizeNotesBatch(patternId, resizes[])
// resizes = [{ noteId, durationTicks }, ...]
// Folds N resizes into a single undo entry.
void Timeline_ResizeNotesBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_resizeNotesBatch(patternId, resizes: array)")
            .ThrowAsJavaScriptException();
        return;
    }
    int patternId = info[0].As<JsonApi::Number>().Int32Value();
    JsonApi::Array arr = info[1].As<JsonApi::Array>();
    std::vector<ResizeNotesBatchCommand::Resize> resizes;
    resizes.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        JsonApi::Value v = arr.Get(i);
        if (!v.IsObject()) continue;
        JsonApi::Object o = v.As<JsonApi::Object>();
        if (!o.Has("noteId") || !o.Has("durationTicks")) continue;
        ResizeNotesBatchCommand::Resize r;
        r.noteId = o.Get("noteId").As<JsonApi::Number>().Int32Value();
        r.newDuration.ticks = static_cast<int64_t>(
            o.Get("durationTicks").As<JsonApi::Number>().DoubleValue());
        resizes.push_back(r);
    }
    if (resizes.empty()) return;
    BridgeCallLog log("timeline.resizeNotesBatch");
    g_undoManager->execute(
        std::make_unique<ResizeNotesBatchCommand>(patternId, std::move(resizes), *g_timeline),
        *g_timeline);
    log.done();
}

// timeline_resizeNote(patternId, noteId, durTicks)
void Timeline_ResizeNote(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_resizeNote(patternId, noteId, durTicks)")
            .ThrowAsJavaScriptException();
        return;
    }
    int     patternId = info[0].As<JsonApi::Number>().Int32Value();
    int     noteId    = info[1].As<JsonApi::Number>().Int32Value();
    int64_t durTicks  = static_cast<int64_t>(info[2].As<JsonApi::Number>().DoubleValue());
    BridgeCallLog log("timeline.resizeNote");

    TickTime newDur; newDur.ticks = durTicks;
    g_undoManager->execute(
        std::make_unique<ResizeNoteCommand>(patternId, noteId, newDur, *g_timeline),
        *g_timeline);
    log.done();
}

// timeline_setNoteVelocity(patternId, noteId, velocity)
void Timeline_SetNoteVelocity(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_setNoteVelocity(patternId, noteId, velocity)")
            .ThrowAsJavaScriptException();
        return;
    }
    int   patternId = info[0].As<JsonApi::Number>().Int32Value();
    int   noteId    = info[1].As<JsonApi::Number>().Int32Value();
    float velocity  = info[2].As<JsonApi::Number>().FloatValue();
    BridgeCallLog log("timeline.setNoteVelocity");
    g_undoManager->execute(
        std::make_unique<SetNoteVelocityCommand>(patternId, noteId, velocity, *g_timeline),
        *g_timeline);
    log.done();
}

// timeline_previewNote(regionId, pitch, velocity, lengthSec?) — fires noteOn on
// the region's Sampler for audition while transport is stopped. Not undoable.
// lengthSec (optional, > 0) plays the note as if drawn that long, which is what a
// slot set to stretch to the note needs to audition the way it will play.
void Timeline_PreviewNote(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_previewNote(regionId, pitch, velocity)")
            .ThrowAsJavaScriptException();
        return;
    }
    int   regionId = info[0].As<JsonApi::Number>().Int32Value();
    int   pitch    = info[1].As<JsonApi::Number>().Int32Value();
    float velocity = info[2].As<JsonApi::Number>().FloatValue();
    const double lengthSec = (info.Length() >= 4 && info[3].IsNumber())
                           ? info[3].As<JsonApi::Number>().DoubleValue() : -1.0;

    auto& mix = audioEngine->getMixEngine();
    if (!mix.hasPreviewSampler(regionId)) mix.ensurePreviewSampler(regionId);
    if (mix.getPreviewSamplerPtr(regionId) == nullptr) return;
    // Resolve the audition's effect route here, at note-on: the arrangement may
    // have changed since the last preview, and this is the one point where a
    // fresh answer is always cheap and always correct.
    mix.refreshPreviewRoute(regionId);
    // Queued: the audio thread is the only writer of a sampler's voices.
    mix.previewNoteOn(regionId, pitch, velocity,
                      lengthSec > 0.0 ? lengthSec * mix.getPreparedSampleRate() : -1.0);
}

// sampler_getPreviewRouting() → { mode, selectedTrackId }
// mode: 0 = dedicated (follow the sample's own track), 1 = selected track,
// 2 = off (audition dry).
JsonApi::Value Sampler_GetPreviewRouting(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || audioEngine == nullptr) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    auto& mix = audioEngine->getMixEngine();
    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("mode", JsonApi::Number::New(env,
        static_cast<int>(mix.getSamplerPreviewRouteMode())));
    out.Set("selectedTrackId", JsonApi::Number::New(env, mix.getSamplerPreviewSelectedTrack()));
    return out;
}

// sampler_setPreviewRouting(mode: number, selectedTrackId: number) → void
// Not undoable: this is a monitoring preference, not a project edit.
void Sampler_SetPreviewRouting(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || audioEngine == nullptr) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "sampler_setPreviewRouting(mode: number, selectedTrackId?: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    const int rawMode = info[0].As<JsonApi::Number>().Int32Value();
    if (rawMode < 0 || rawMode > 2) {
        JsonApi::TypeError::New(env, "sampler_setPreviewRouting: mode must be 0, 1 or 2")
            .ThrowAsJavaScriptException();
        return;
    }
    auto& mix = audioEngine->getMixEngine();
    mix.setSamplerPreviewRouteMode(static_cast<xleth::SamplerPreviewRouteMode>(rawMode));
    if (info.Length() >= 2 && info[1].IsNumber())
        mix.setSamplerPreviewSelectedTrack(info[1].As<JsonApi::Number>().Int32Value());
}

// sampler_getPreviewRouteTrack(regionId) → number
// The track id an audition of this region would be heard through right now, or
// -1 when it would play dry. Drives the UI's "routed through X" readout.
JsonApi::Value Sampler_GetPreviewRouteTrack(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || audioEngine == nullptr) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "sampler_getPreviewRouteTrack(regionId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    auto& mix = audioEngine->getMixEngine();
    return JsonApi::Number::New(env, mix.refreshPreviewRoute(regionId));
}

// timeline_previewNoteOff(regionId, pitch) — fires noteOff for a previously
// auditioned note so sustained envelopes release cleanly. Not undoable.
void Timeline_PreviewNoteOff(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_previewNoteOff(regionId, pitch)")
            .ThrowAsJavaScriptException();
        return;
    }
    int regionId = info[0].As<JsonApi::Number>().Int32Value();
    int pitch    = info[1].As<JsonApi::Number>().Int32Value();

    auto& mix = audioEngine->getMixEngine();
    if (!mix.hasPreviewSampler(regionId)) return;
    mix.previewNoteOff(regionId, pitch);
}

// timeline_previewAllNotesOff(regionId) — releases every held preview note on
// the region's Sampler. Used when the piano roll loses focus/unmounts to
// prevent stuck notes. Not undoable.
void Timeline_PreviewAllNotesOff(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_previewAllNotesOff(regionId)")
            .ThrowAsJavaScriptException();
        return;
    }
    int regionId = info[0].As<JsonApi::Number>().Int32Value();

    auto& mix = audioEngine->getMixEngine();
    if (!mix.hasPreviewSampler(regionId)) return;
    mix.previewAllNotesOff(regionId);
}

// timeline_startPatternAudition(patternId, loop) → boolean
// Plays one pattern on its own (no arrangement), through its track's effects.
// Pauses the transport first: the track chains belong to playback while it
// rolls. Returns false when the pattern has no sample / no length. Not undoable.
JsonApi::Value Timeline_StartPatternAudition(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || audioEngine == nullptr) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_startPatternAudition(patternId, loop?)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int patternId = info[0].As<JsonApi::Number>().Int32Value();
    const bool loop = info.Length() > 1 && info[1].IsBoolean()
                      && info[1].As<JsonApi::Boolean>().Value();

    if (audioEngine->getTransport().isPlaying()) {
        audioEngine->getTransport().pause();
        audioEngine->getMixEngine().silenceAllSamplers();
        g_previewPauseForPosterLoad.store(false);
    }
    const bool started = audioEngine->getMixEngine().startPatternAudition(patternId, loop);
    return JsonApi::Boolean::New(env, started);
}

// timeline_stopPatternAudition() — ends a pattern audition; its voices release.
void Timeline_StopPatternAudition(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || audioEngine == nullptr) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    audioEngine->getMixEngine().stopPatternAudition();
}

// timeline_setPatternAuditionLoop(loop) — live: off lets the current pass finish.
void Timeline_SetPatternAuditionLoop(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || audioEngine == nullptr) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    const bool loop = info.Length() > 0 && info[0].IsBoolean()
                      && info[0].As<JsonApi::Boolean>().Value();
    audioEngine->getMixEngine().setPatternAuditionLoop(loop);
}

// timeline_getPatternAuditionState() → { active, patternId, loop, positionTicks }
JsonApi::Value Timeline_GetPatternAuditionState(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || audioEngine == nullptr) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const auto s = audioEngine->getMixEngine().getPatternAuditionState();
    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("active", JsonApi::Boolean::New(env, s.active));
    out.Set("patternId", JsonApi::Number::New(env, s.patternId));
    out.Set("loop", JsonApi::Boolean::New(env, s.loop));
    out.Set("positionTicks", JsonApi::Number::New(env, static_cast<double>(s.positionTicks)));
    return out;
}

// timeline_convertToPatternTrack(trackId)
void Timeline_ConvertToPatternTrack(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_convertToPatternTrack(trackId)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.convertToPatternTrack");
    g_undoManager->execute(
        std::make_unique<ConvertTrackTypeCommand>(trackId, TrackInfo::Type::Pattern,
                                                  *g_timeline),
        *g_timeline);
    // Pattern tracks are now sample-agnostic — samplers get created lazily
    // per {trackId, regionId} as PatternBlocks are dropped onto the track.
    log.done();
}

// timeline_convertToClipTrack(trackId)
void Timeline_ConvertToClipTrack(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_convertToClipTrack(trackId)").ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    if (const TrackInfo* t = g_timeline->getTrack(trackId); t && t->isClone()) {
        JsonApi::Error::New(env, "timeline.convertToClipTrack: track " + std::to_string(trackId)
                                 + " is a Clone (Clones are always video-only Pattern tracks)")
            .ThrowAsJavaScriptException();
        return;
    }
    BridgeCallLog log("timeline.convertToClipTrack");
    g_undoManager->execute(
        std::make_unique<ConvertTrackTypeCommand>(trackId, TrackInfo::Type::Clip, *g_timeline),
        *g_timeline);
    // Release every sampler pair this track owned — clip tracks don't need any.
    if (audioEngine) audioEngine->getMixEngine().unloadSamplersForTrack(trackId);
    log.done();
}

// timeline_setVideoFlipConfig(trackId, configObj)
// New v2 entry: accepts a full VideoFlipConfig object from the renderer.
void Timeline_SetVideoFlipConfig(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_setVideoFlipConfig(trackId: number, config: VideoFlipConfig)")
            .ThrowAsJavaScriptException();
        return;
    }
    int          trackId = info[0].As<JsonApi::Number>().Int32Value();
    JsonApi::Object obj     = info[1].As<JsonApi::Object>();

    VideoFlipConfig cfg;

    if (obj.Has("enabled") && obj.Get("enabled").IsBoolean())
        cfg.enabled = obj.Get("enabled").As<JsonApi::Boolean>().Value();
    if (obj.Has("startStateIndex") && obj.Get("startStateIndex").IsNumber())
        cfg.startStateIndex = obj.Get("startStateIndex").As<JsonApi::Number>().Int32Value();

    if (obj.Has("states") && obj.Get("states").IsArray()) {
        cfg.states.clear();
        auto arr = obj.Get("states").As<JsonApi::Array>();
        for (uint32_t i = 0; i < arr.Length(); ++i) {
            if (!arr.Get(i).IsObject()) continue;
            JsonApi::Object s = arr.Get(i).As<JsonApi::Object>();
            VideoFlipState st;
            if (s.Has("id") && s.Get("id").IsString())
                st.id = s.Get("id").As<JsonApi::String>().Utf8Value();
            if (s.Has("orientation") && s.Get("orientation").IsString())
                st.orientation = stringToOrientation(
                    s.Get("orientation").As<JsonApi::String>().Utf8Value());
            if (s.Has("label") && s.Get("label").IsString())
                st.label = s.Get("label").As<JsonApi::String>().Utf8Value();
            cfg.states.push_back(st);
        }
    }
    if (cfg.states.empty())
        cfg.states = { {"s0", Orientation::None, ""} };

    if (obj.Has("modifier") && obj.Get("modifier").IsObject()) {
        JsonApi::Object mod = obj.Get("modifier").As<JsonApi::Object>();
        if (mod.Has("type") && mod.Get("type").IsString())
            cfg.modifier.type = stringToVideoFlipModifierType(
                mod.Get("type").As<JsonApi::String>().Utf8Value());
        if (mod.Has("config") && mod.Get("config").IsObject()) {
            JsonApi::Object c = mod.Get("config").As<JsonApi::Object>();
            if (cfg.modifier.type == VideoFlipModifier::Type::SpecificPitches) {
                if (c.Has("pitches") && c.Get("pitches").IsArray()) {
                    cfg.modifier.pitches.clear();
                    auto pa = c.Get("pitches").As<JsonApi::Array>();
                    for (uint32_t i = 0; i < pa.Length(); ++i)
                        if (pa.Get(i).IsNumber())
                            cfg.modifier.pitches.push_back(
                                pa.Get(i).As<JsonApi::Number>().Int32Value());
                }
            } else if (cfg.modifier.type == VideoFlipModifier::Type::EveryNBeats) {
                if (c.Has("n") && c.Get("n").IsNumber())
                    cfg.modifier.n = c.Get("n").As<JsonApi::Number>().Int32Value();
                if (c.Has("subdivision") && c.Get("subdivision").IsString())
                    cfg.modifier.subdivision = stringToVideoFlipSubdivision(
                        c.Get("subdivision").As<JsonApi::String>().Utf8Value());
            }
        }
    }

    // Clamp startStateIndex after parsing.
    if (!cfg.states.empty()) {
        if (cfg.startStateIndex < 0) cfg.startStateIndex = 0;
        if (cfg.startStateIndex >= static_cast<int>(cfg.states.size()))
            cfg.startStateIndex = static_cast<int>(cfg.states.size()) - 1;
    }

    BridgeCallLog log("timeline.setVideoFlipConfig");
    g_undoManager->execute(
        std::make_unique<SetVideoFlipConfigCommand>(trackId, std::move(cfg), *g_timeline),
        *g_timeline);
    log.done();
}

// timeline_setVideoHoldLastFrame(trackId, hold)
void Timeline_SetVideoHoldLastFrame(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsBoolean()) {
        JsonApi::TypeError::New(env, "timeline_setVideoHoldLastFrame(trackId: number, hold: boolean)")
            .ThrowAsJavaScriptException();
        return;
    }
    int  trackId = info[0].As<JsonApi::Number>().Int32Value();
    bool hold    = info[1].As<JsonApi::Boolean>().Value();
    BridgeCallLog log("timeline.setVideoHoldLastFrame");
    g_undoManager->execute(
        std::make_unique<SetTrackVideoHoldLastFrameCommand>(trackId, hold, *g_timeline),
        *g_timeline);
    log.done();
}

// timeline_setVideoHoldBehavior(trackId, { smart?: boolean, keepPlaying?: boolean })
// Omitted keys keep the track's current value. One undo step.
void Timeline_SetVideoHoldBehavior(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_setVideoHoldBehavior(trackId: number, { smart?: boolean, keepPlaying?: boolean })")
            .ThrowAsJavaScriptException();
        return;
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const TrackInfo* t = g_timeline->getTrack(trackId);
    if (!t) {
        JsonApi::Error::New(env, "timeline_setVideoHoldBehavior: track not found").ThrowAsJavaScriptException();
        return;
    }
    const JsonApi::Object o = info[1].As<JsonApi::Object>();
    bool smart       = t->videoHoldSmart;
    bool keepPlaying = t->videoHoldKeepPlaying;
    if (o.Has("smart") && o.Get("smart").IsBoolean())
        smart = o.Get("smart").As<JsonApi::Boolean>().Value();
    if (o.Has("keepPlaying") && o.Get("keepPlaying").IsBoolean())
        keepPlaying = o.Get("keepPlaying").As<JsonApi::Boolean>().Value();
    BridgeCallLog log("timeline.setVideoHoldBehavior");
    g_undoManager->execute(
        std::make_unique<SetTrackVideoHoldBehaviorCommand>(trackId, smart, keepPlaying, *g_timeline),
        *g_timeline);
    log.done();
}

// timeline_setVideoHoldLastFrameThreshold(trackId, thresholdBeats)
// thresholdBeats < 0 (or non-finite) means "unlimited" — hold until the next
// clip, which is the pre-threshold behavior and the default for old projects.
void Timeline_SetVideoHoldLastFrameThreshold(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env,
            "timeline_setVideoHoldLastFrameThreshold(trackId: number, thresholdBeats: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    int    trackId        = info[0].As<JsonApi::Number>().Int32Value();
    double thresholdBeats = info[1].As<JsonApi::Number>().DoubleValue();
    BridgeCallLog log("timeline.setVideoHoldLastFrameThreshold");
    g_undoManager->execute(
        std::make_unique<SetTrackVideoHoldLastFrameThresholdCommand>(
            trackId, thresholdBeats, *g_timeline),
        *g_timeline);
    log.done();
}

// timeline_setTrackCornerRadius(trackId, value)
void Timeline_SetTrackCornerRadius(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_setTrackCornerRadius(trackId: number, value: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    int   trackId = info[0].As<JsonApi::Number>().Int32Value();
    float value   = info[1].As<JsonApi::Number>().FloatValue();
    BridgeCallLog log("timeline.setTrackCornerRadius");
    g_undoManager->execute(
        std::make_unique<SetTrackCornerRadiusCommand>(trackId, value, *g_timeline),
        *g_timeline);
    g_previewDirty = true;
    log.done();
}

// timeline_setTrackColor(trackId, {
//     mode: 'auto' | 'paletteSlot' | 'custom',
//     slot?: 1..16,
//     customColor?: '#RRGGBB'
// })
//
// Pass 6D + 6F — UI-only metadata. Sanitization: unknown mode → Auto.
// PaletteSlot mode requires slot ∈ 1..16; Custom mode requires a valid
// #RRGGBB customColor. Otherwise the engine collapses to Auto with slot=0
// and trackColorCustom="" inside Timeline::setTrackColor. Undo-tracked.
void Timeline_SetTrackColor(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_setTrackColor(trackId: number, { mode: 'auto'|'paletteSlot'|'custom', slot?: 1..16, customColor?: '#RRGGBB' })")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    JsonApi::Object o = info[1].As<JsonApi::Object>();

    TrackColorMode mode = TrackColorMode::Auto;
    if (o.Has("mode") && o.Get("mode").IsString()) {
        mode = stringToTrackColorMode(o.Get("mode").As<JsonApi::String>().Utf8Value());
    }
    int slot = 0;
    if (o.Has("slot") && o.Get("slot").IsNumber()) {
        slot = o.Get("slot").As<JsonApi::Number>().Int32Value();
    }
    std::string customColor;
    if (o.Has("customColor") && o.Get("customColor").IsString()) {
        customColor = o.Get("customColor").As<JsonApi::String>().Utf8Value();
    }

    BridgeCallLog log("timeline.setTrackColor");
    g_undoManager->execute(
        std::make_unique<SetTrackColorCommand>(
            trackId, mode, slot, std::move(customColor), *g_timeline),
        *g_timeline);
    log.done();
}

static BounceSettings jsToBounceSettings(JsonApi::Object o) {
    BounceSettings b;
    if (o.Has("enabled")      && o.Get("enabled").IsBoolean())
        b.enabled       = o.Get("enabled").As<JsonApi::Boolean>().Value();
    if (o.Has("directionDeg") && o.Get("directionDeg").IsNumber())
        b.directionDeg  = o.Get("directionDeg").As<JsonApi::Number>().FloatValue();
    if (o.Has("distance")     && o.Get("distance").IsNumber())
        b.distance      = o.Get("distance").As<JsonApi::Number>().FloatValue();
    if (o.Has("durationMs")   && o.Get("durationMs").IsNumber())
        b.durationMs    = o.Get("durationMs").As<JsonApi::Number>().FloatValue();
    if (o.Has("squashAmount") && o.Get("squashAmount").IsNumber())
        b.squashAmount  = o.Get("squashAmount").As<JsonApi::Number>().FloatValue();
    if (o.Has("overshoot")    && o.Get("overshoot").IsNumber())
        b.overshoot     = o.Get("overshoot").As<JsonApi::Number>().FloatValue();
    if (o.Has("repeatCount")  && o.Get("repeatCount").IsNumber())
        b.repeatCount   = o.Get("repeatCount").As<JsonApi::Number>().Int32Value();
    if (o.Has("easingType")   && o.Get("easingType").IsNumber())
        b.easingType    = o.Get("easingType").As<JsonApi::Number>().Int32Value();
    return b;
}

// timeline_setTrackBounceSettings(trackId, bounceObj)
void Timeline_SetTrackBounceSettings(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setTrackBounceSettings(trackId: number, bounce: object)")
            .ThrowAsJavaScriptException();
        return;
    }
    int   trackId = info[0].As<JsonApi::Number>().Int32Value();
    BounceSettings settings = jsToBounceSettings(info[1].As<JsonApi::Object>());
    BridgeCallLog log("timeline.setTrackBounceSettings");
    g_undoManager->execute(
        std::make_unique<SetTrackBounceSettingsCommand>(trackId, settings, *g_timeline),
        *g_timeline);
    g_previewDirty = true;
    log.done();
}

static ZoomPanRotSettings jsToZoomPanRotSettings(JsonApi::Object o) {
    ZoomPanRotSettings z;
    auto getF = [&](const char* k, float& v) {
        if (o.Has(k) && o.Get(k).IsNumber()) v = o.Get(k).As<JsonApi::Number>().FloatValue();
    };
    auto getB = [&](const char* k, bool& v) {
        if (o.Has(k) && o.Get(k).IsBoolean()) v = o.Get(k).As<JsonApi::Boolean>().Value();
    };
    auto getI = [&](const char* k, int& v) {
        if (o.Has(k) && o.Get(k).IsNumber()) v = o.Get(k).As<JsonApi::Number>().Int32Value();
    };
    getB("enabled",        z.enabled);
    getF("startZoom",      z.startZoom);
    getF("targetZoom",     z.targetZoom);
    getF("startPanX",      z.startPanX);
    getF("startPanY",      z.startPanY);
    getF("targetPanX",     z.targetPanX);
    getF("targetPanY",     z.targetPanY);
    getF("startRotation",  z.startRotation);
    getF("targetRotation", z.targetRotation);
    getF("durationMs",     z.durationMs);
    getI("zoomEasing",     z.zoomEasing);
    getI("panEasing",      z.panEasing);
    getI("rotEasing",      z.rotEasing);
    getF("overshoot",      z.overshoot);
    {
        int lengthMode = static_cast<int>(z.lengthMode);
        getI("lengthMode", lengthMode);
        z.lengthMode = static_cast<ZoomPanRotSettings::LengthMode>(lengthMode);
    }
    getI("musicalDivision", z.musicalDivision);
    getF("notePercentage",  z.notePercentage);
    {
        int onEndMode = static_cast<int>(z.onEndMode);
        getI("onEndMode", onEndMode);
        z.onEndMode = static_cast<ZoomPanRotSettings::OnEndMode>(onEndMode);
    }
    {
        int retriggerMode = static_cast<int>(z.retriggerMode);
        getI("retriggerMode", retriggerMode);
        z.retriggerMode = static_cast<ZoomPanRotSettings::RetriggerMode>(retriggerMode);
    }
    getF("retriggerCrossfadeMs", z.retriggerCrossfadeMs);
    if (o.Has("presetName") && o.Get("presetName").IsString())
        z.presetName = o.Get("presetName").As<JsonApi::String>().Utf8Value();
    // {enabled, shutterAngle}; absent = default (off). The track setter below
    // keeps the track's own value when the caller omits it.
    if (o.Has("motionBlur") && o.Get("motionBlur").IsObject())
        z.motionBlur = motionBlurFromJson(valueToJson(o.Get("motionBlur")));
    return z;
}

// timeline_setTrackZoomPanRotSettings(trackId, zprObj)
void Timeline_SetTrackZoomPanRotSettings(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setTrackZoomPanRotSettings(trackId: number, zpr: object)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    JsonApi::Object zprObj = info[1].As<JsonApi::Object>();
    ZoomPanRotSettings settings = jsToZoomPanRotSettings(zprObj);
    // Motion blur is a newer field than most callers (presets, older scalar
    // writers): one that does not send it must not switch the track's off.
    if (!zprObj.Has("motionBlur")) {
        if (const TrackInfo* t = g_timeline->getTrack(trackId))
            settings.motionBlur = t->zoomPanRot.motionBlur;
    }
    BridgeCallLog log("timeline.setTrackZoomPanRotSettings");
    g_undoManager->execute(
        std::make_unique<SetTrackZoomPanRotSettingsCommand>(trackId, settings, *g_timeline),
        *g_timeline);
    g_previewDirty = true;
    log.done();
}

// timeline_setTrackZprTracks(trackId, tracksObj)
// tracksObj is the zprTracksToJson shape: { panX, panY, zoomLog2, rotationDeg },
// each { constantValue, keys: [{ t, v, c:[p1x,p1y,p2x,p2y] }] }. This is the
// keyframe-editor authoring seam — unlike setTrackZoomPanRotSettings, it always
// writes the curves and always latches authored=true; there is no scalar
// fallback to protect here because the caller IS the keyframe editor.
void Timeline_SetTrackZprTracks(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setTrackZprTracks(trackId: number, tracks: object)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    nlohmann::json tj = valueToJson(info[1]);
    ZprTracks tracks = zprTracksFromJson(tj);
    BridgeCallLog log("timeline.setTrackZprTracks");
    g_undoManager->execute(
        std::make_unique<SetTrackZprTracksCommand>(trackId, tracks, *g_timeline),
        *g_timeline);
    g_previewDirty = true;
    log.done();
}

static PingPongSettings jsToPingPongSettings(JsonApi::Object o) {
    PingPongSettings p;
    auto getF = [&](const char* k, float& v) {
        if (o.Has(k) && o.Get(k).IsNumber()) v = o.Get(k).As<JsonApi::Number>().FloatValue();
    };
    auto getB = [&](const char* k, bool& v) {
        if (o.Has(k) && o.Get(k).IsBoolean()) v = o.Get(k).As<JsonApi::Boolean>().Value();
    };
    auto getI = [&](const char* k, int& v) {
        if (o.Has(k) && o.Get(k).IsNumber()) v = o.Get(k).As<JsonApi::Number>().Int32Value();
    };
    getB("enabled",         p.enabled);
    getF("regionStartPct",  p.regionStartPct);
    getF("regionEndPct",    p.regionEndPct);
    getI("crossfadeFrames", p.crossfadeFrames);
    getF("reverseSpeed",    p.reverseSpeed);
    getI("maxLoops",        p.maxLoops);
    return p;
}

// timeline_setTrackPingPongSettings(trackId, ppObj)
void Timeline_SetTrackPingPongSettings(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setTrackPingPongSettings(trackId: number, pp: object)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    PingPongSettings settings = jsToPingPongSettings(info[1].As<JsonApi::Object>());
    BridgeCallLog log("timeline.setTrackPingPongSettings");
    g_undoManager->execute(
        std::make_unique<SetTrackPingPongSettingsCommand>(trackId, settings, *g_timeline),
        *g_timeline);
    g_previewDirty = true;
    log.done();
}

static SlideTVSettings jsToSlideTVSettings(JsonApi::Object o) {
    SlideTVSettings t;
    auto getF = [&](const char* k, float& v) {
        if (o.Has(k) && o.Get(k).IsNumber()) v = o.Get(k).As<JsonApi::Number>().FloatValue();
    };
    getF("intensity",  t.intensity);
    getF("rollSpeed",  t.rollSpeed);
    getF("scanlines",  t.scanlines);
    getF("chroma",     t.chroma);
    getF("noise",      t.noise);
    getF("jitter",     t.jitter);
    getF("colorBleed", t.colorBleed);
    return t;
}

static SlideNoteEffectSettings jsToSlideNoteEffectSettings(JsonApi::Object o) {
    SlideNoteEffectSettings s;
    if (o.Has("type") && o.Get("type").IsNumber()) {
        int t = o.Get("type").As<JsonApi::Number>().Int32Value();
        if (t < 0) t = 0;
        if (t > 3) t = 3;
        s.type = static_cast<SlideNoteEffectSettings::EffectType>(t);
    }
    if (o.Has("durationMode") && o.Get("durationMode").IsNumber()) {
        int d = o.Get("durationMode").As<JsonApi::Number>().Int32Value();
        if (d < 0) d = 0;
        if (d > 1) d = 1;
        s.durationMode = static_cast<SlideNoteEffectSettings::DurationMode>(d);
    }
    if (o.Has("fixedDurationMs") && o.Get("fixedDurationMs").IsNumber())
        s.fixedDurationMs = o.Get("fixedDurationMs").As<JsonApi::Number>().FloatValue();

    // Visual return policy (added with the configurable-return system).
    if (o.Has("returnStyle") && o.Get("returnStyle").IsNumber()) {
        int r = o.Get("returnStyle").As<JsonApi::Number>().Int32Value();
        if (r < 0) r = 0; if (r > 1) r = 1;
        s.returnStyle = static_cast<SlideNoteEffectSettings::ReturnStyle>(r);
    }
    if (o.Has("returnTrigger") && o.Get("returnTrigger").IsNumber()) {
        int r = o.Get("returnTrigger").As<JsonApi::Number>().Int32Value();
        if (r < 0) r = 0; if (r > 1) r = 1;
        s.returnTrigger = static_cast<SlideNoteEffectSettings::ReturnTrigger>(r);
    }
    if (o.Has("returnDurationMs") && o.Get("returnDurationMs").IsNumber())
        s.returnDurationMs = o.Get("returnDurationMs").As<JsonApi::Number>().FloatValue();

    // New nested shape — reuse the existing Visual FX converters.
    if (o.Has("bounce") && o.Get("bounce").IsObject()) {
        s.bounce = jsToBounceSettings(o.Get("bounce").As<JsonApi::Object>());
    } else {
        // Legacy migration: flat slideBounce* keys
        if (o.Has("slideBounceDistance") && o.Get("slideBounceDistance").IsNumber())
            s.bounce.distance = o.Get("slideBounceDistance").As<JsonApi::Number>().FloatValue();
        if (o.Has("slideBounceDirDeg") && o.Get("slideBounceDirDeg").IsNumber())
            s.bounce.directionDeg = o.Get("slideBounceDirDeg").As<JsonApi::Number>().FloatValue();
    }

    if (o.Has("zoomPanRot") && o.Get("zoomPanRot").IsObject()) {
        JsonApi::Object zo = o.Get("zoomPanRot").As<JsonApi::Object>();
        s.zoomPanRot = jsToZoomPanRotSettings(zo);
        // Keyframe curves, when the slide's own ZPR editor sent them. Unlike
        // the track-level path there is no separate tracks RPC here: the slide
        // config is written whole, so the curves ride along with it.
        //
        // authored is DERIVED, not taken on trust — exactly the rule
        // loadOrMigrateZprTracks uses. A payload whose curves are just what
        // the scalars would produce stays non-authored, so scalar edits keep
        // working; only genuinely hand-authored keyframes latch the flag and
        // become un-flattenable.
        if (zo.Has("tracks") && zo.Get("tracks").IsObject()) {
            ZprTracks incoming = zprTracksFromJson(valueToJson(zo.Get("tracks")));
            const bool anyKeys =
                !incoming.panX.keys.empty() || !incoming.panY.keys.empty()
                || !incoming.zoomLog2.keys.empty() || !incoming.rotationDeg.keys.empty();
            if (anyKeys) {
                ZprTracks derived;
                buildZprTracks(derived, s.zoomPanRot);
                incoming.authored = !zprTracksEquivalent(incoming, derived);
                s.zoomPanRot.tracks = std::move(incoming);
            }
        }
    } else {
        // Legacy migration: literal value preserved, semantics shift from
        // delta to absolute. Default-valued projects behave identically.
        s.zoomPanRot.startZoom     = 1.0f;
        s.zoomPanRot.startPanX     = 0.0f;
        s.zoomPanRot.startPanY     = 0.0f;
        s.zoomPanRot.startRotation = 0.0f;
        if (o.Has("slideZoomDelta") && o.Get("slideZoomDelta").IsNumber())
            s.zoomPanRot.targetZoom = o.Get("slideZoomDelta").As<JsonApi::Number>().FloatValue();
        if (o.Has("slidePanXDelta") && o.Get("slidePanXDelta").IsNumber())
            s.zoomPanRot.targetPanX = o.Get("slidePanXDelta").As<JsonApi::Number>().FloatValue();
        if (o.Has("slidePanYDelta") && o.Get("slidePanYDelta").IsNumber())
            s.zoomPanRot.targetPanY = o.Get("slidePanYDelta").As<JsonApi::Number>().FloatValue();
        if (o.Has("slideRotationDelta") && o.Get("slideRotationDelta").IsNumber())
            s.zoomPanRot.targetRotation = o.Get("slideRotationDelta").As<JsonApi::Number>().FloatValue();
    }

    if (o.Has("tv") && o.Get("tv").IsObject()) {
        s.tv = jsToSlideTVSettings(o.Get("tv").As<JsonApi::Object>());
    } else if (o.Has("slideTVIntensity") && o.Get("slideTVIntensity").IsNumber()) {
        s.tv.intensity = o.Get("slideTVIntensity").As<JsonApi::Number>().FloatValue();
    }
    return s;
}

static NoteFadeSettings jsToNoteFadeSettings(JsonApi::Object o) {
    NoteFadeSettings s;
    if (o.Has("enabled") && o.Get("enabled").IsBoolean())
        s.enabled = o.Get("enabled").As<JsonApi::Boolean>().Value();

    // Every side field is optional and falls back to the struct default, so the
    // UI can send a partial patch merged onto what it already read back without
    // the engine reinterpreting an absent key as zero.
    auto readSide = [](JsonApi::Object so, NoteFadeSettings::Side& side) {
        if (so.Has("mode") && so.Get("mode").IsNumber()) {
            int m = so.Get("mode").As<JsonApi::Number>().Int32Value();
            if (m < 0) m = 0;
            if (m > 2) m = 2;
            side.mode = static_cast<NoteFadeSettings::LengthMode>(m);
        }
        if (so.Has("percent") && so.Get("percent").IsNumber())
            side.percent = so.Get("percent").As<JsonApi::Number>().FloatValue();
        if (so.Has("divisionDenominator") && so.Get("divisionDenominator").IsNumber())
            side.divisionDenominator = so.Get("divisionDenominator").As<JsonApi::Number>().Int32Value();
        if (so.Has("ms") && so.Get("ms").IsNumber())
            side.ms = so.Get("ms").As<JsonApi::Number>().FloatValue();
        if (so.Has("curve") && so.Get("curve").IsNumber()) {
            int c = so.Get("curve").As<JsonApi::Number>().Int32Value();
            if (c < 0) c = 0;
            if (c > 3) c = 3;
            side.curve = static_cast<NoteFadeSettings::Curve>(c);
        }
    };
    if (o.Has("fadeIn") && o.Get("fadeIn").IsObject())
        readSide(o.Get("fadeIn").As<JsonApi::Object>(), s.fadeIn);
    if (o.Has("fadeOut") && o.Get("fadeOut").IsObject())
        readSide(o.Get("fadeOut").As<JsonApi::Object>(), s.fadeOut);
    return s;
}

// timeline_setTrackNoteFade(trackId, nObj)
//
// Pattern-track exclusive by CONVENTION, not by rejection: a Clip track that
// somehow receives one stores it and renders unchanged (FrameCollector gates on
// the track type). Refusing the call instead would make the setting impossible
// to preserve across a track-type change and would give the UI an error path it
// has no way to trigger.
void Timeline_SetTrackNoteFade(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setTrackNoteFade(trackId: number, n: object)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    NoteFadeSettings settings = jsToNoteFadeSettings(info[1].As<JsonApi::Object>());
    BridgeCallLog log("timeline.setTrackNoteFade");
    g_undoManager->execute(
        std::make_unique<SetTrackNoteFadeCommand>(trackId, settings, *g_timeline),
        *g_timeline);
    g_previewDirty = true;
    log.done();
}

// ─── Lens + Roam editing (docs/XLETH_LENS_ROAM_SPEC.md, phase P3) ─────────────
//
// Every setter is ONE UndoManager command, built only when the value really
// changes (a mouseup that lands where the drag started leaves no undo entry).
// The UI previews a drag locally and sends one call on mouseup: there is no
// streaming path here, by design (spec "Threading").
//
// `params` is a PATCH over the current base: absent fields keep their value.
// Parsing is STRICT, unlike the tolerant project-load reader: an unknown field,
// a wrong type, a non-finite number or an unknown enum string throws, so a
// typo in the renderer surfaces as a rejected call instead of a silent no-op.
//
// The post-mutation hook republishes the Lens/Roam snapshot the compositor
// reads, so the next preview frame (and its undo/redo) shows the change.
//
// Return value of every setter/reset: the post-state, so the caller never
// refetches: { ..ids, changed, lens|roam }.

namespace {

bool lensRoamReadFinite(const JsonApi::Object& o, const char* key, float& out, std::string& err)
{
    JsonApi::Value v = o.Get(key);
    if (!v.IsNumber()) { err = std::string(key) + " must be a number"; return false; }
    const double d = v.As<JsonApi::Number>().DoubleValue();
    if (!std::isfinite(d)) { err = std::string(key) + " must be finite"; return false; }
    out = static_cast<float>(d);
    return true;
}

bool lensRoamReadString(const JsonApi::Object& o, const char* key, std::string& out, std::string& err)
{
    JsonApi::Value v = o.Get(key);
    if (!v.IsString()) { err = std::string(key) + " must be a string"; return false; }
    out = v.As<JsonApi::String>().Utf8Value();
    return true;
}

// Applies a Lens patch onto `p`. False + err on the first bad field.
bool applyLensPatch(const JsonApi::Object& o, LensParams& p, std::string& err)
{
    JsonApi::Array keys = o.GetPropertyNames();
    for (uint32_t i = 0; i < keys.Length(); ++i) {
        const std::string k = keys.Get(i).As<JsonApi::String>().Utf8Value();
        if (k == "fit") {
            std::string s;
            if (!lensRoamReadString(o, "fit", s, err)) return false;
            if      (s == "Stretch") p.fit = LensFit::Stretch;
            else if (s == "Cover")   p.fit = LensFit::Cover;
            else if (s == "Contain") p.fit = LensFit::Contain;
            else { err = "fit must be Stretch | Cover | Contain, got '" + s + "'"; return false; }
        } else if (k == "flip") {
            std::string s;
            if (!lensRoamReadString(o, "flip", s, err)) return false;
            if      (s == "FollowTrack") p.flip = LensFlip::FollowTrack;
            else if (s == "None")        p.flip = LensFlip::None;
            else if (s == "Horizontal")  p.flip = LensFlip::Horizontal;
            else if (s == "Vertical")    p.flip = LensFlip::Vertical;
            else { err = "flip must be FollowTrack | None | Horizontal | Vertical, got '" + s + "'"; return false; }
        } else if (k == "centerX" || k == "centerY") {
            float v = 0.0f;
            if (!lensRoamReadFinite(o, k.c_str(), v, err)) return false;
            // Spec: 0..1, source-normalized.
            (k == "centerX" ? p.centerX : p.centerY) = std::clamp(v, 0.0f, 1.0f);
        } else if (k == "zoom") {
            float v = 0.0f;
            if (!lensRoamReadFinite(o, "zoom", v, err)) return false;
            if (v <= 0.0f) { err = "zoom must be > 0"; return false; }
            p.zoom = std::clamp(v, 1e-3f, 1e3f);   // the evaluator's own bounds
        } else if (k == "rotationDeg") {
            if (!lensRoamReadFinite(o, "rotationDeg", p.rotationDeg, err)) return false;
        } else {
            err = "unknown Lens field '" + k + "' (fit, centerX, centerY, zoom, rotationDeg, flip)";
            return false;
        }
    }
    return true;
}

bool applyRoamPatch(const JsonApi::Object& o, RoamParams& p, std::string& err)
{
    JsonApi::Array keys = o.GetPropertyNames();
    for (uint32_t i = 0; i < keys.Length(); ++i) {
        const std::string k = keys.Get(i).As<JsonApi::String>().Utf8Value();
        if (k == "bounds") {
            std::string s;
            if (!lensRoamReadString(o, "bounds", s, err)) return false;
            if      (s == "Clip")  p.bounds = RoamBounds::Clip;
            else if (s == "Float") p.bounds = RoamBounds::Float;
            else { err = "bounds must be Clip | Float, got '" + s + "'"; return false; }
        } else if (k == "layer") {
            std::string s;
            if (!lensRoamReadString(o, "layer", s, err)) return false;
            if      (s == "GridOrder")       p.layer = RoamLayer::GridOrder;
            else if (s == "AboveNeighbours") p.layer = RoamLayer::AboveNeighbours;
            else if (s == "Top")             p.layer = RoamLayer::Top;
            else { err = "layer must be GridOrder | AboveNeighbours | Top, got '" + s + "'"; return false; }
        } else if (k == "offsetX") {
            if (!lensRoamReadFinite(o, "offsetX", p.offsetX, err)) return false;
        } else if (k == "offsetY") {
            if (!lensRoamReadFinite(o, "offsetY", p.offsetY, err)) return false;
        } else if (k == "scale") {
            float v = 0.0f;
            if (!lensRoamReadFinite(o, "scale", v, err)) return false;
            if (v <= 0.0f) { err = "scale must be > 0"; return false; }
            p.scale = std::clamp(v, 1e-3f, 1e3f);  // the evaluator's own bounds
        } else if (k == "scaleY") {
            float v = 0.0f;
            if (!lensRoamReadFinite(o, "scaleY", v, err)) return false;
            if (v <= 0.0f) { err = "scaleY must be > 0"; return false; }
            p.scaleY = std::clamp(v, 1e-3f, 1e3f);
        } else if (k == "scaleLinked") {
            JsonApi::Value v = o.Get("scaleLinked");
            if (!v.IsBoolean()) { err = "scaleLinked must be a boolean"; return false; }
            p.scaleLinked = v.As<JsonApi::Boolean>().Value();
        } else if (k == "cropLeft" || k == "cropRight" || k == "cropTop" || k == "cropBottom") {
            float v = 0.0f;
            if (!lensRoamReadFinite(o, k.c_str(), v, err)) return false;
            v = std::clamp(v, 0.0f, 0.99f);
            if      (k == "cropLeft")  p.cropLeft  = v;
            else if (k == "cropRight") p.cropRight = v;
            else if (k == "cropTop")   p.cropTop   = v;
            else                       p.cropBottom = v;
        } else if (k == "rotationDeg") {
            if (!lensRoamReadFinite(o, "rotationDeg", p.rotationDeg, err)) return false;
        } else if (k == "opacity") {
            float v = 1.0f;
            if (!lensRoamReadFinite(o, "opacity", v, err)) return false;
            p.opacity = std::clamp(v, 0.0f, 1.0f);
        } else {
            err = "unknown Roam field '" + k + "' (offsetX, offsetY, scale, scaleY, scaleLinked, rotationDeg, cropLeft, cropRight, cropTop, cropBottom, opacity, bounds, layer)";
            return false;
        }
    }
    return true;
}

std::string describeLens(const LensParams& p)
{
    char buf[192];
    std::snprintf(buf, sizeof(buf), "fit=%s center=(%.4g,%.4g) zoom=%.4g rot=%.4g flip=%s",
                  lensroam::lensFitToString(p.fit), p.centerX, p.centerY, p.zoom,
                  p.rotationDeg, lensroam::lensFlipToString(p.flip));
    return buf;
}

std::string describeRoam(const RoamParams& p)
{
    char buf[192];
    std::snprintf(buf, sizeof(buf), "offset=(%.4g,%.4g) scale=%.4g,%.4g rot=%.4g bounds=%s layer=%s",
                  p.offsetX, p.offsetY, p.scale, p.scaleYEff(), p.rotationDeg,
                  lensroam::roamBoundsToString(p.bounds), lensroam::roamLayerToString(p.layer));
    return buf;
}

// Reset keeps the fit (Stretch stays Stretch, Cover stays Cover) and returns
// everything else to neutral: a reset re-frames, it does not change how the
// source is fitted, so an old Stretch clip does not suddenly crop.
LensParams resetLens(const LensParams& current)
{
    LensParams p;
    p.fit = current.fit;
    return p;
}

bool lensRoamReady(JsonApi::Env env)
{
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return false;
    }
    return true;
}

JsonApi::Value clipLensResult(JsonApi::Env env, int clipId, bool changed)
{
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("clipId",  JsonApi::Number::New(env, clipId));
    r.Set("changed", JsonApi::Boolean::New(env, changed));
    const Clip* c = g_timeline->getClip(clipId);
    r.Set("lens", opaqueJsonToValue(env, lensroam::lensParamsToJson(c ? c->lens.base : LensParams{})));
    // P9: the event's keys (EventTicks), so a keys write needs no refetch.
    r.Set("keys", opaqueJsonToValue(env, lensroam::lensTrackToJson(c ? c->lens : LensTrack{}, "keys").at("keys")));
    return r;
}

JsonApi::Value trackLensResult(JsonApi::Env env, int trackId, int regionId, bool changed)
{
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("trackId",  JsonApi::Number::New(env, trackId));
    r.Set("regionId", JsonApi::Number::New(env, regionId));
    r.Set("changed",  JsonApi::Boolean::New(env, changed));
    const TrackInfo* t = g_timeline->getTrack(trackId);
    const bool explicitEntry = t && t->trackLens.count(regionId) != 0;
    r.Set("explicit", JsonApi::Boolean::New(env, explicitEntry));
    r.Set("lens", opaqueJsonToValue(env, lensroam::lensParamsToJson(
        t ? lensroam::resolveSourceLens(*t, regionId) : LensParams{})));
    return r;
}

JsonApi::Value trackRoamResult(JsonApi::Env env, int trackId, bool changed)
{
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("trackId", JsonApi::Number::New(env, trackId));
    r.Set("changed", JsonApi::Boolean::New(env, changed));
    const TrackInfo* t = g_timeline->getTrack(trackId);
    r.Set("roam", opaqueJsonToValue(env, lensroam::roamParamsToJson(t ? t->roam.base : RoamParams{})));
    // P10: the track's keys (TimelineTicks), so a keys write needs no refetch.
    r.Set("keys", opaqueJsonToValue(env, lensroam::roamTrackToJson(t ? t->roam : RoamTrack{}).at("keys")));
    return r;
}

// P11: the track's Sweep keys (Lens channels, TimelineTicks), so a keys write
// needs no refetch.
JsonApi::Value trackSweepResult(JsonApi::Env env, int trackId, bool changed)
{
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("trackId", JsonApi::Number::New(env, trackId));
    r.Set("changed", JsonApi::Boolean::New(env, changed));
    const TrackInfo* t = g_timeline->getTrack(trackId);
    r.Set("keys", opaqueJsonToValue(env, lensroam::sweepTrackToJson(t ? t->sweep : SweepTrack{}).at("keys")));
    return r;
}

JsonApi::Value trackFxKeysResult(JsonApi::Env env, int trackId, bool changed)
{
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("trackId", JsonApi::Number::New(env, trackId));
    r.Set("changed", JsonApi::Boolean::New(env, changed));
    const TrackInfo* t = g_timeline->getTrack(trackId);
    r.Set("fxKeys", opaqueJsonToValue(env, lensroam::fxKeysToJson(t ? t->fxKeys : std::vector<FxKey>{})));
    return r;
}

// Shared body of setClipLens / resetClipLens. `patch` null = reset.
JsonApi::Value applyClipLens(JsonApi::Env env, int clipId, const JsonApi::Object* patch,
                             const char* logName)
{
    BridgeCallLog log(logName);
    const Clip* c = g_timeline->getClip(clipId);
    if (!c) {
        JsonApi::Error::New(env, std::string(logName) + ": no clip " + std::to_string(clipId))
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const LensParams before = c->lens.base;
    LensParams after = before;
    if (patch) {
        std::string err;
        if (!applyLensPatch(*patch, after, err)) {
            JsonApi::TypeError::New(env, std::string(logName) + ": " + err).ThrowAsJavaScriptException();
            return env.Undefined();
        }
    } else {
        after = resetLens(before);
    }
    const bool changed = after != before;
    if (changed) {
        g_undoManager->execute(
            std::make_unique<SetClipLensCommand>(clipId, after, *g_timeline, patch == nullptr),
            *g_timeline);
        g_previewDirty = true;
    }
    log.done("clip " + std::to_string(clipId) + (changed ? " " : " unchanged ") + describeLens(after));
    return clipLensResult(env, clipId, changed);
}

JsonApi::Value applyTrackLens(JsonApi::Env env, int trackId, int regionId,
                              const JsonApi::Object* patch, const char* logName)
{
    BridgeCallLog log(logName);
    const TrackInfo* t = g_timeline->getTrack(trackId);
    if (!t) {
        JsonApi::Error::New(env, std::string(logName) + ": no track " + std::to_string(trackId))
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    // Track Lens is the Pattern Track source default ({trackId, regionId});
    // a Clip track's clips each carry their own (setClipLens).
    if (t->type != TrackInfo::Type::Pattern) {
        JsonApi::Error::New(env, std::string(logName) + ": track " + std::to_string(trackId)
            + " is not a Pattern track (use setClipLens for clips)").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (!g_timeline->getRegion(regionId)) {
        JsonApi::Error::New(env, std::string(logName) + ": no region " + std::to_string(regionId))
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const LensParams before = lensroam::resolveSourceLens(*t, regionId);
    LensParams after = before;
    if (patch) {
        std::string err;
        if (!applyLensPatch(*patch, after, err)) {
            JsonApi::TypeError::New(env, std::string(logName) + ": " + err).ThrowAsJavaScriptException();
            return env.Undefined();
        }
    } else {
        after = resetLens(before);
    }
    const bool changed = after != before;
    if (changed) {
        g_undoManager->execute(
            std::make_unique<SetTrackLensCommand>(trackId, regionId, after, *g_timeline,
                                                  patch == nullptr),
            *g_timeline);
        g_previewDirty = true;
    }
    log.done("track " + std::to_string(trackId) + " region " + std::to_string(regionId)
             + (changed ? " " : " unchanged ") + describeLens(after));
    return trackLensResult(env, trackId, regionId, changed);
}

JsonApi::Value applyTrackRoam(JsonApi::Env env, int trackId, const JsonApi::Object* patch,
                              const char* logName)
{
    BridgeCallLog log(logName);
    const TrackInfo* t = g_timeline->getTrack(trackId);
    if (!t) {
        JsonApi::Error::New(env, std::string(logName) + ": no track " + std::to_string(trackId))
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const RoamParams before = t->roam.base;
    RoamParams after = before;
    if (patch) {
        std::string err;
        if (!applyRoamPatch(*patch, after, err)) {
            JsonApi::TypeError::New(env, std::string(logName) + ": " + err).ThrowAsJavaScriptException();
            return env.Undefined();
        }
    } else {
        after = RoamParams{};
    }
    const bool changed = after != before;
    if (changed) {
        g_undoManager->execute(
            std::make_unique<SetTrackRoamCommand>(trackId, after, *g_timeline, patch == nullptr),
            *g_timeline);
        g_previewDirty = true;
    }
    log.done("track " + std::to_string(trackId) + (changed ? " " : " unchanged ") + describeRoam(after));
    return trackRoamResult(env, trackId, changed);
}

} // namespace

// timeline_setClipLens(clipId, params) -> { clipId, changed, lens }
// clipId is the Clip Track event id (the spec's eventId).
JsonApi::Value Timeline_SetClipLens(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setClipLens(clipId: number, params: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    JsonApi::Object patch = info[1].As<JsonApi::Object>();
    return applyClipLens(env, info[0].As<JsonApi::Number>().Int32Value(), &patch,
                         "timeline.setClipLens");
}

// timeline_resetClipLens(clipId) -> { clipId, changed, lens }
JsonApi::Value Timeline_ResetClipLens(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_resetClipLens(clipId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    return applyClipLens(env, info[0].As<JsonApi::Number>().Int32Value(), nullptr,
                         "timeline.resetClipLens");
}

// timeline_setTrackLens(trackId, regionId, params) -> { trackId, regionId, changed, explicit, lens }
JsonApi::Value Timeline_SetTrackLens(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setTrackLens(trackId: number, regionId: number, params: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    JsonApi::Object patch = info[2].As<JsonApi::Object>();
    return applyTrackLens(env, info[0].As<JsonApi::Number>().Int32Value(),
                          info[1].As<JsonApi::Number>().Int32Value(), &patch,
                          "timeline.setTrackLens");
}

// timeline_resetTrackLens(trackId, regionId) -> { trackId, regionId, changed, explicit, lens }
JsonApi::Value Timeline_ResetTrackLens(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_resetTrackLens(trackId: number, regionId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    return applyTrackLens(env, info[0].As<JsonApi::Number>().Int32Value(),
                          info[1].As<JsonApi::Number>().Int32Value(), nullptr,
                          "timeline.resetTrackLens");
}

// timeline_setTrackRoam(trackId, params) -> { trackId, changed, roam }
JsonApi::Value Timeline_SetTrackRoam(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setTrackRoam(trackId: number, params: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    JsonApi::Object patch = info[1].As<JsonApi::Object>();
    return applyTrackRoam(env, info[0].As<JsonApi::Number>().Int32Value(), &patch,
                          "timeline.setTrackRoam");
}

// timeline_resetTrackRoam(trackId) -> { trackId, changed, roam }
JsonApi::Value Timeline_ResetTrackRoam(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_resetTrackRoam(trackId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    return applyTrackRoam(env, info[0].As<JsonApi::Number>().Int32Value(), nullptr,
                          "timeline.resetTrackRoam");
}

// timeline_getLensRoam({ clipIds?, sources?: [{trackId, regionId}], trackIds? })
//   -> { clips:   [{ clipId, lens, keys }],
//        sources: [{ trackId, regionId, explicit, lens, hitCurve, zones }],
//        tracks:  [{ trackId, roam, keys, sweep, parentTrackId, masks }],
//        missing: { clipIds: [], sources: [], trackIds: [] } }
// `lens`/`roam` are the static bases (what the UI edits). A source with no
// entry reports the value it renders with (newContentDefault) and
// explicit=false. Ids that do not resolve go to `missing`, never a hole.
JsonApi::Value Timeline_GetLensRoam(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_getLensRoam({ clipIds?: number[], sources?: {trackId, regionId}[], trackIds?: number[] })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    JsonApi::Object sel = info[0].As<JsonApi::Object>();
    auto arrayOf = [&](const char* key) -> JsonApi::Array {
        if (sel.Has(key) && sel.Get(key).IsArray()) return sel.Get(key).As<JsonApi::Array>();
        return JsonApi::Array::New(env);
    };

    JsonApi::Array clips = JsonApi::Array::New(env), sources = JsonApi::Array::New(env),
                   tracks = JsonApi::Array::New(env);
    JsonApi::Array missClips = JsonApi::Array::New(env), missSources = JsonApi::Array::New(env),
                   missTracks = JsonApi::Array::New(env);
    uint32_t nc = 0, ns = 0, nt = 0, mc = 0, ms = 0, mt = 0;

    JsonApi::Array clipIds = arrayOf("clipIds");
    for (uint32_t i = 0; i < clipIds.Length(); ++i) {
        JsonApi::Value v = clipIds.Get(i);
        const int id = v.IsNumber() ? v.As<JsonApi::Number>().Int32Value() : -1;
        const Clip* c = id >= 0 ? g_timeline->getClip(id) : nullptr;
        if (!c) { missClips.Set(mc++, v); continue; }
        JsonApi::Object e = JsonApi::Object::New(env);
        e.Set("clipId", JsonApi::Number::New(env, id));
        e.Set("lens", opaqueJsonToValue(env, lensroam::lensParamsToJson(c->lens.base)));
        e.Set("keys", opaqueJsonToValue(env, lensroam::lensTrackToJson(c->lens, "keys").at("keys")));
        clips.Set(nc++, e);
    }

    JsonApi::Array srcSel = arrayOf("sources");
    for (uint32_t i = 0; i < srcSel.Length(); ++i) {
        JsonApi::Value v = srcSel.Get(i);
        const TrackInfo* t = nullptr;
        int trackId = -1, regionId = -1;
        if (v.IsObject()) {
            JsonApi::Object so = v.As<JsonApi::Object>();
            if (so.Get("trackId").IsNumber())  trackId  = so.Get("trackId").As<JsonApi::Number>().Int32Value();
            if (so.Get("regionId").IsNumber()) regionId = so.Get("regionId").As<JsonApi::Number>().Int32Value();
            t = g_timeline->getTrack(trackId);
        }
        if (!t || t->type != TrackInfo::Type::Pattern || !g_timeline->getRegion(regionId)) {
            missSources.Set(ms++, v);
            continue;
        }
        JsonApi::Object e = JsonApi::Object::New(env);
        e.Set("trackId",  JsonApi::Number::New(env, trackId));
        e.Set("regionId", JsonApi::Number::New(env, regionId));
        e.Set("explicit", JsonApi::Boolean::New(env, t->trackLens.count(regionId) != 0));
        e.Set("lens", opaqueJsonToValue(env, lensroam::lensParamsToJson(
            lensroam::resolveSourceLens(*t, regionId))));
        // P8: the hit curve and its zones (an absent entry: none, the defaults).
        {
            const auto it = t->trackLens.find(regionId);
            const LensTrack entry = it != t->trackLens.end() ? it->second : LensTrack{};
            e.Set("hitCurve", opaqueJsonToValue(env,
                lensroam::lensTrackToJson(entry, "hitCurve").at("hitCurve")));
            e.Set("zones", opaqueJsonToValue(env, lensroam::noteZonesToJson(entry.zones)));
        }
        sources.Set(ns++, e);
    }

    JsonApi::Array trackIds = arrayOf("trackIds");
    for (uint32_t i = 0; i < trackIds.Length(); ++i) {
        JsonApi::Value v = trackIds.Get(i);
        const TrackInfo* t = v.IsNumber() ? g_timeline->getTrack(v.As<JsonApi::Number>().Int32Value())
                                          : nullptr;
        if (!t) { missTracks.Set(mt++, v); continue; }
        JsonApi::Object e = JsonApi::Object::New(env);
        e.Set("trackId", JsonApi::Number::New(env, t->id));
        e.Set("roam", opaqueJsonToValue(env, lensroam::roamParamsToJson(t->roam.base)));
        e.Set("keys", opaqueJsonToValue(env, lensroam::roamTrackToJson(t->roam).at("keys")));
        // P11: the track's Sweep keys (Lens channels, TimelineTicks).
        e.Set("sweep", opaqueJsonToValue(env, lensroam::sweepTrackToJson(t->sweep).at("keys")));
        // Motion view: video effect param keys (uid + params index, TimelineTicks).
        e.Set("fxKeys", opaqueJsonToValue(env, lensroam::fxKeysToJson(t->fxKeys)));
        // Motion view: the parent (-1 = none / dangling / self) and the masks ([] = none).
        e.Set("parentTrackId", JsonApi::Number::New(env, reportedParentTrackId(*t)));
        e.Set("masks", opaqueJsonToValue(env, lensroam::masksToJson(t->roam.masks)));
        // Clones: -1 = an ordinary track; a Clone also carries its settings
        // (Motion view's Trail rows read the opacity keys from here).
        e.Set("cloneOf", JsonApi::Number::New(env, t->cloneOf));
        if (t->isClone()) e.Set("clone", cloneToJs(env, *t));
        tracks.Set(nt++, e);
    }

    JsonApi::Object missing = JsonApi::Object::New(env);
    missing.Set("clipIds", missClips);
    missing.Set("sources", missSources);
    missing.Set("trackIds", missTracks);
    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("clips", clips);
    out.Set("sources", sources);
    out.Set("tracks", tracks);
    out.Set("missing", missing);
    return out;
}

// ─── Lens + Roam P8: per-note overrides, hit curve, presets ──────────────────
// docs/XLETH_LENS_ROAM_SPEC.md. Same contract as the P3 setters above: one
// UndoManager command per call, built only when something changes; STRICT
// parsing (unknown field, wrong type, non-finite number, unknown enum string
// or an id that does not resolve rejects the whole call, so the four-layer
// bridge cannot swallow a typo); the post-state comes back so the caller
// never refetches.
//
// Notes are addressed by the spec's override key {patternId, noteId} (note
// ids are unique only inside one pattern), so one call can span several
// patterns (a Reel lane selection) and still be ONE undo step.

namespace {

const char* noteLensModeOf(const LensNoteOverridePtr& o) {
    if (!o) return "Follow";
    return o->mode == LensOverrideMode::Own ? "Own" : "Nudge";
}

bool isIntegral(const nlohmann::json& v) {
    return v.is_number_integer() || v.is_number_unsigned()
        || (v.is_number_float() && std::isfinite(v.get<double>())
            && v.get<double>() == std::floor(v.get<double>()));
}

// [{patternId, noteId}, ...] -> refs. Every ref must name an existing note.
bool parseNoteRefs(const nlohmann::json& arr, std::vector<NoteLensRef>& out, std::string& err) {
    if (!arr.is_array()) { err = "notes must be an array of {patternId, noteId}"; return false; }
    for (std::size_t i = 0; i < arr.size(); ++i) {
        const nlohmann::json& e = arr[i];
        const std::string at = "notes[" + std::to_string(i) + "]";
        if (!e.is_object()) { err = at + " must be {patternId, noteId}"; return false; }
        for (auto it = e.begin(); it != e.end(); ++it) {
            if (it.key() != "patternId" && it.key() != "noteId") {
                err = at + ": unknown field '" + it.key() + "' (patternId, noteId)";
                return false;
            }
        }
        if (!e.contains("patternId") || !isIntegral(e["patternId"])
            || !e.contains("noteId") || !isIntegral(e["noteId"])) {
            err = at + ": patternId and noteId must be integers";
            return false;
        }
        NoteLensRef r;
        r.patternId = static_cast<int>(e["patternId"].get<double>());
        r.noteId    = static_cast<int>(e["noteId"].get<double>());
        if (r.noteId <= 0) {   // not an address (old data); the renderer never plays it
            err = at + ": noteId must be > 0";
            return false;
        }
        const Pattern* p = g_timeline->getPattern(r.patternId);
        bool found = false;
        if (p) for (const PatternNote& n : p->notes) if (n.id == r.noteId) { found = true; break; }
        if (!found) {
            err = at + ": no note " + std::to_string(r.noteId) + " in pattern "
                + std::to_string(r.patternId);
            return false;
        }
        out.push_back(r);
    }
    if (out.empty()) { err = "notes is empty"; return false; }
    return true;
}

// A Lens / Roam / Sweep key's optional `interp` and, for a Bezier key, its
// optional `bez` handles [x1, y1, x2, y2] (missing = the default ease-in-out).
// Strict: an unknown interp, or a `bez` that is not four finite numbers, is an
// error. `bez` on a non-Bezier key is accepted and ignored (a key switched to
// Linear may still carry its old handles), so it never makes two keys differ.
bool parseKeyInterp(const nlohmann::json& e, const std::string& at,
                    xleth::keycurve::Interp& interp, xleth::keycurve::BezierHandles& bez,
                    std::string& err) {
    interp = xleth::keycurve::Interp::Linear;
    bez    = xleth::keycurve::BezierHandles{};
    if (e.contains("interp")) {
        const std::string in = e["interp"].is_string() ? e["interp"].get<std::string>() : "";
        if      (in == "Hold")    interp = xleth::keycurve::Interp::Hold;
        else if (in == "Linear")  interp = xleth::keycurve::Interp::Linear;
        else if (in == "EaseOut") interp = xleth::keycurve::Interp::EaseOut;
        else if (in == "Bezier")  interp = xleth::keycurve::Interp::Bezier;
        else { err = at + ": interp must be Hold | Linear | EaseOut | Bezier"; return false; }
    }
    if (e.contains("bez") && !e["bez"].is_null()) {
        xleth::keycurve::BezierHandles b;
        if (!lensroam::bezierFromJson(e["bez"], b)) {
            err = at + ": bez must be [x1, y1, x2, y2], four finite numbers";
            return false;
        }
        if (interp == xleth::keycurve::Interp::Bezier) bez = b;
    }
    return true;
}

// One note-anchored key {channel, anchor, pos, value, interp?, bez?}. Hit curves
// and note overrides hold note anchors only (Head ticks | Body fraction | Tail ticks).
bool parseNoteKey(const nlohmann::json& e, const std::string& at, LensKey& k, std::string& err) {
    if (!e.is_object()) { err = at + " must be an object"; return false; }
    for (auto it = e.begin(); it != e.end(); ++it) {
        const std::string& f = it.key();
        if (f != "channel" && f != "anchor" && f != "pos" && f != "value" && f != "interp" && f != "bez") {
            err = at + ": unknown field '" + f + "' (channel, anchor, pos, value, interp, bez)";
            return false;
        }
    }
    const std::string ch = e.contains("channel") && e["channel"].is_string() ? e["channel"].get<std::string>() : "";
    if      (ch == "centerX")     k.channel = LensChannel::CenterX;
    else if (ch == "centerY")     k.channel = LensChannel::CenterY;
    else if (ch == "zoom")        k.channel = LensChannel::Zoom;
    else if (ch == "rotationDeg") k.channel = LensChannel::RotationDeg;
    else { err = at + ": channel must be centerX | centerY | zoom | rotationDeg"; return false; }
    const std::string an = e.contains("anchor") && e["anchor"].is_string() ? e["anchor"].get<std::string>() : "";
    if      (an == "Head") k.anchor = KeyAnchor::Head;
    else if (an == "Body") k.anchor = KeyAnchor::Body;
    else if (an == "Tail") k.anchor = KeyAnchor::Tail;
    else { err = at + ": anchor must be Head | Body | Tail"; return false; }
    if (!e.contains("pos") || !e["pos"].is_number() || !std::isfinite(e["pos"].get<double>())) {
        err = at + ": pos must be a finite number"; return false;
    }
    if (!e.contains("value") || !e["value"].is_number() || !std::isfinite(e["value"].get<double>())) {
        err = at + ": value must be a finite number"; return false;
    }
    k.pos   = e["pos"].get<double>();
    k.value = e["value"].get<double>();
    if (k.pos < 0.0) { err = at + ": pos must be >= 0"; return false; }
    if (k.anchor == KeyAnchor::Body && k.pos > 1.0) { err = at + ": a Body pos is a fraction 0..1"; return false; }
    if (k.channel == LensChannel::Zoom && !(k.value > 0.0)) { err = at + ": a zoom value must be > 0"; return false; }
    return parseKeyInterp(e, at, k.interp, k.bez, err);
}

bool parseNoteKeys(const nlohmann::json& arr, const char* what, std::vector<LensKey>& out,
                   std::string& err) {
    if (!arr.is_array()) { err = std::string(what) + " must be an array of keys"; return false; }
    for (std::size_t i = 0; i < arr.size(); ++i) {
        LensKey k;
        if (!parseNoteKey(arr[i], std::string(what) + "[" + std::to_string(i) + "]", k, err))
            return false;
        out.push_back(k);
    }
    return true;
}

// A zones PATCH {headTicks?, tailTicks?, shortNote?} over `z`.
bool parseZonesPatch(const nlohmann::json& j, xleth::keycurve::NoteZones& z, std::string& err) {
    if (!j.is_object()) { err = "zones must be an object"; return false; }
    for (auto it = j.begin(); it != j.end(); ++it) {
        const std::string& f = it.key();
        if (f == "headTicks" || f == "tailTicks") {
            if (!it->is_number() || !std::isfinite(it->get<double>()) || it->get<double>() < 0.0) {
                err = "zones." + f + " must be a finite number >= 0"; return false;
            }
            (f == "headTicks" ? z.headTicks : z.tailTicks) = it->get<double>();
        } else if (f == "shortNote") {
            const std::string s = it->is_string() ? it->get<std::string>() : "";
            if      (s == "Squash") z.rule = xleth::keycurve::ShortNoteRule::Squash;
            else if (s == "Cut")    z.rule = xleth::keycurve::ShortNoteRule::Cut;
            else { err = "zones.shortNote must be Squash | Cut"; return false; }
        } else {
            err = "zones: unknown field '" + f + "' (headTicks, tailTicks, shortNote)";
            return false;
        }
    }
    return true;
}

JsonApi::Value noteLensResult(JsonApi::Env env, const std::vector<NoteLensRef>& refs, bool changed) {
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("changed", JsonApi::Boolean::New(env, changed));
    JsonApi::Array notes = JsonApi::Array::New(env);
    uint32_t i = 0;
    for (const NoteLensRef& ref : refs) {
        const LensNoteOverridePtr o = noteLensOverrideOf(*g_timeline, ref);
        JsonApi::Object n = JsonApi::Object::New(env);
        n.Set("patternId", JsonApi::Number::New(env, ref.patternId));
        n.Set("noteId",    JsonApi::Number::New(env, ref.noteId));
        n.Set("mode",      JsonApi::String::New(env, noteLensModeOf(o)));
        n.Set("lensOverride", o ? opaqueJsonToValue(env, lensroam::lensNoteOverrideToJson(*o))
                                : env.Null());
        notes.Set(i++, n);
    }
    r.Set("notes", notes);
    return r;
}

// Runs a note command (already built) when it changes anything.
JsonApi::Value runNoteLensCommand(JsonApi::Env env, std::unique_ptr<NoteLensOverrideCommand> cmd,
                                  BridgeCallLog& log) {
    const std::vector<NoteLensRef> refs = cmd->notes();
    const bool changed = cmd->changesAnything();
    const std::string what = cmd->describe();
    if (changed) {
        g_undoManager->execute(std::move(cmd), *g_timeline);
        g_previewDirty = true;
    }
    log.done(what + (changed ? "" : " (unchanged)"));
    return noteLensResult(env, refs, changed);
}

JsonApi::Value hitCurveResult(JsonApi::Env env, int trackId, int regionId, bool changed,
                              const char* preset) {
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("trackId",  JsonApi::Number::New(env, trackId));
    r.Set("regionId", JsonApi::Number::New(env, regionId));
    r.Set("changed",  JsonApi::Boolean::New(env, changed));
    const TrackInfo* t = g_timeline->getTrack(trackId);
    const auto it = t ? t->trackLens.find(regionId) : std::map<int, LensTrack>::const_iterator{};
    const bool explicitEntry = t && it != t->trackLens.end();
    r.Set("explicit", JsonApi::Boolean::New(env, explicitEntry));
    r.Set("lens", opaqueJsonToValue(env, lensroam::lensParamsToJson(
        t ? lensroam::resolveSourceLens(*t, regionId) : LensParams{})));
    const LensTrack entry = explicitEntry ? it->second : LensTrack{};
    const nlohmann::json j = lensroam::lensTrackToJson(entry, "hitCurve");
    r.Set("hitCurve", opaqueJsonToValue(env, j.at("hitCurve")));
    r.Set("zones", opaqueJsonToValue(env, lensroam::noteZonesToJson(entry.zones)));
    if (preset) r.Set("preset", JsonApi::String::New(env, preset));
    return r;
}

// Validates {trackId, regionId} as a Pattern Track source; throws otherwise.
bool checkPatternSource(JsonApi::Env env, int trackId, int regionId, const char* logName) {
    const TrackInfo* t = g_timeline->getTrack(trackId);
    std::string err;
    if (!t)                                       err = "no track " + std::to_string(trackId);
    else if (t->type != TrackInfo::Type::Pattern) err = "track " + std::to_string(trackId) + " is not a Pattern track";
    else if (!g_timeline->getRegion(regionId))    err = "no region " + std::to_string(regionId);
    if (err.empty()) return true;
    JsonApi::Error::New(env, std::string(logName) + ": " + err).ThrowAsJavaScriptException();
    return false;
}

JsonApi::Value runHitCurveCommand(JsonApi::Env env, int trackId, int regionId,
                                  std::vector<LensKey> keys, const xleth::keycurve::NoteZones* zones,
                                  std::string label, const char* preset, BridgeCallLog& log) {
    auto cmd = std::make_unique<SetHitCurveCommand>(trackId, regionId, std::move(keys), zones,
                                                    *g_timeline, label);
    const bool changed = cmd->changesAnything();
    if (changed) {
        g_undoManager->execute(std::move(cmd), *g_timeline);
        g_previewDirty = true;
    }
    log.done(label + (changed ? "" : " (unchanged)"));
    return hitCurveResult(env, trackId, regionId, changed, preset);
}

void throwType(JsonApi::Env env, const std::string& msg) {
    JsonApi::TypeError::New(env, msg).ThrowAsJavaScriptException();
}

} // namespace

// timeline_setNoteLensMode(notes: [{patternId, noteId}], mode: 'Follow'|'Nudge'|'Own')
//   -> { changed, notes: [{ patternId, noteId, mode, lensOverride|null }] }
// Switching between Nudge and Own keeps the note's keys; Follow drops them
// (undo brings them back).
JsonApi::Value Timeline_SetNoteLensMode(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_setNoteLensMode(notes: {patternId, noteId}[], mode: 'Follow'|'Nudge'|'Own')";
    if (info.Length() < 2 || !info[0].IsArray() || !info[1].IsString()) { throwType(env, sig); return env.Undefined(); }
    BridgeCallLog log("timeline.setNoteLensMode");
    std::vector<NoteLensRef> refs;
    std::string err;
    if (!parseNoteRefs(valueToJson(info[0]), refs, err)) { throwType(env, std::string(sig) + ": " + err); return env.Undefined(); }
    const std::string m = info[1].As<JsonApi::String>().Utf8Value();
    NoteLensMode mode;
    if      (m == "Follow") mode = NoteLensMode::Follow;
    else if (m == "Nudge")  mode = NoteLensMode::Nudge;
    else if (m == "Own")    mode = NoteLensMode::Own;
    else { throwType(env, std::string(sig) + ": unknown mode '" + m + "'"); return env.Undefined(); }
    return runNoteLensCommand(env, std::make_unique<SetNoteLensModeCommand>(refs, mode, *g_timeline), log);
}

// timeline_setNoteLensKeys(note: {patternId, noteId}, keys: [{channel, anchor, pos, value, interp?, bez?}])
//   -> { changed, notes: [one] }
// Replaces the note's keys (note anchors only). A Follow note becomes Nudge.
JsonApi::Value Timeline_SetNoteLensKeys(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_setNoteLensKeys(note: {patternId, noteId}, keys: object[])";
    if (info.Length() < 2 || !info[0].IsObject() || !info[1].IsArray()) { throwType(env, sig); return env.Undefined(); }
    BridgeCallLog log("timeline.setNoteLensKeys");
    std::vector<NoteLensRef> refs;
    std::vector<LensKey> keys;
    std::string err;
    nlohmann::json one = nlohmann::json::array();
    one.push_back(valueToJson(info[0]));
    if (!parseNoteRefs(one, refs, err) || !parseNoteKeys(valueToJson(info[1]), "keys", keys, err)) {
        throwType(env, std::string(sig) + ": " + err);
        return env.Undefined();
    }
    return runNoteLensCommand(env, std::make_unique<SetNoteLensKeysCommand>(refs[0], std::move(keys),
                                                                             *g_timeline), log);
}

// timeline_setNotesLensKeys(entries: [{patternId, noteId, keys: [...]}]) -> { changed, notes }
// P9. The multi-select form of setNoteLensKeys: each listed note gets its own
// new key list, all as ONE UndoManager command (one undo step). A Follow note
// becomes Nudge; a Nudge or Own note keeps its mode.
JsonApi::Value Timeline_SetNotesLensKeys(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_setNotesLensKeys(entries: {patternId, noteId, keys: object[]}[])";
    if (info.Length() < 1 || !info[0].IsArray()) { throwType(env, sig); return env.Undefined(); }
    BridgeCallLog log("timeline.setNotesLensKeys");
    const nlohmann::json arr = valueToJson(info[0]);
    std::vector<std::pair<NoteLensRef, std::vector<LensKey>>> entries;
    std::vector<NoteLensRef> asRefs;
    std::string err;
    for (std::size_t i = 0; i < arr.size(); ++i) {
        const nlohmann::json& e = arr[i];
        const std::string at = "entries[" + std::to_string(i) + "]";
        if (!e.is_object() || !e.contains("keys")) { throwType(env, std::string(sig) + ": " + at + " needs patternId, noteId, keys"); return env.Undefined(); }
        nlohmann::json ref = nlohmann::json::object();
        for (auto it = e.begin(); it != e.end(); ++it) {
            if (it.key() == "keys") continue;
            ref[it.key()] = *it;   // unknown fields are rejected by parseNoteRefs
        }
        nlohmann::json one = nlohmann::json::array();
        one.push_back(ref);
        std::vector<NoteLensRef> r;
        std::vector<LensKey> keys;
        if (!parseNoteRefs(one, r, err) || !parseNoteKeys(e["keys"], (at + ".keys").c_str(), keys, err)) {
            throwType(env, std::string(sig) + ": " + err);
            return env.Undefined();
        }
        entries.emplace_back(r[0], std::move(keys));
    }
    if (entries.empty()) { throwType(env, std::string(sig) + ": entries is empty"); return env.Undefined(); }
    return runNoteLensCommand(env, std::make_unique<SetNoteLensKeysCommand>(entries, *g_timeline), log);
}

// timeline_getHitPresets() -> [{ name, keys: [...], zones: {headTicks, tailTicks} }]
// P9. The presets' keys, straight from model/LensHitPresets.h (the one data
// file), so the UI lists and scales them without keeping a copy.
JsonApi::Value Timeline_GetHitPresets(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    JsonApi::Array out = JsonApi::Array::New(env);
    uint32_t i = 0;
    for (const lensroam::HitPreset& p : lensroam::kHitPresets) {
        LensTrack t;
        t.keys = lensroam::hitPresetKeys(p);
        const xleth::keycurve::NoteZones z = lensroam::hitPresetZones(xleth::keycurve::NoteZones{});
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("name", JsonApi::String::New(env, p.name));
        o.Set("keys", opaqueJsonToValue(env, lensroam::lensTrackToJson(t, "keys").at("keys")));
        JsonApi::Object zo = JsonApi::Object::New(env);
        zo.Set("headTicks", JsonApi::Number::New(env, z.headTicks));
        zo.Set("tailTicks", JsonApi::Number::New(env, z.tailTicks));
        o.Set("zones", zo);
        out.Set(i++, o);
    }
    return out;
}

// timeline_revertNotesToFollow(notes: [{patternId, noteId}]) -> { changed, notes }
JsonApi::Value Timeline_RevertNotesToFollow(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_revertNotesToFollow(notes: {patternId, noteId}[])";
    if (info.Length() < 1 || !info[0].IsArray()) { throwType(env, sig); return env.Undefined(); }
    BridgeCallLog log("timeline.revertNotesToFollow");
    std::vector<NoteLensRef> refs;
    std::string err;
    if (!parseNoteRefs(valueToJson(info[0]), refs, err)) { throwType(env, std::string(sig) + ": " + err); return env.Undefined(); }
    return runNoteLensCommand(env, std::make_unique<RevertNotesToFollowCommand>(refs, *g_timeline), log);
}

// timeline_setHitCurve(trackId, regionId, curve: { keys: [...], zones?: {headTicks?, tailTicks?, shortNote?} })
//   -> { trackId, regionId, changed, explicit, lens, hitCurve, zones }
// Replaces the source's hit curve (and patches its zones). Follow and Nudge
// notes play it; Own notes never do.
JsonApi::Value Timeline_SetHitCurve(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_setHitCurve(trackId: number, regionId: number, curve: { keys: object[], zones?: object })";
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsObject()) {
        throwType(env, sig); return env.Undefined();
    }
    const int trackId  = info[0].As<JsonApi::Number>().Int32Value();
    const int regionId = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.setHitCurve");
    if (!checkPatternSource(env, trackId, regionId, "timeline.setHitCurve")) return env.Undefined();
    const nlohmann::json curve = valueToJson(info[2]);
    std::string err;
    for (auto it = curve.begin(); it != curve.end(); ++it) {
        if (it.key() != "keys" && it.key() != "zones") {
            throwType(env, std::string(sig) + ": unknown field '" + it.key() + "' (keys, zones)");
            return env.Undefined();
        }
    }
    std::vector<LensKey> keys;
    if (!curve.contains("keys") || !parseNoteKeys(curve["keys"], "keys", keys, err)) {
        throwType(env, std::string(sig) + ": " + (err.empty() ? "keys is required" : err));
        return env.Undefined();
    }
    const TrackInfo* t = g_timeline->getTrack(trackId);
    const auto entry = t->trackLens.find(regionId);
    xleth::keycurve::NoteZones zones = entry != t->trackLens.end() ? entry->second.zones
                                                                     : xleth::keycurve::NoteZones{};
    const bool hasZones = curve.contains("zones");
    if (hasZones && !parseZonesPatch(curve["zones"], zones, err)) {
        throwType(env, std::string(sig) + ": " + err);
        return env.Undefined();
    }
    const std::string label = "Set hit curve (track=" + std::to_string(trackId)
                            + ", region=" + std::to_string(regionId) + ", "
                            + std::to_string(keys.size()) + " keys)";
    return runHitCurveCommand(env, trackId, regionId, std::move(keys), hasZones ? &zones : nullptr,
                              label, nullptr, log);
}

// timeline_applyHitPreset(trackId, regionId, name: 'Still'|'Punch'|'Punch + drift'|'Zoom pulse')
//   -> { trackId, regionId, changed, explicit, lens, hitCurve, zones, preset }
// The preset's keys come from model/LensHitPresets.h (the one data file); the
// source's head/tail lengths are set to the ones its keys are written in.
JsonApi::Value Timeline_ApplyHitPreset(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_applyHitPreset(trackId: number, regionId: number, name: string)";
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsString()) {
        throwType(env, sig); return env.Undefined();
    }
    const int trackId  = info[0].As<JsonApi::Number>().Int32Value();
    const int regionId = info[1].As<JsonApi::Number>().Int32Value();
    const std::string name = info[2].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("timeline.applyHitPreset");
    if (!checkPatternSource(env, trackId, regionId, "timeline.applyHitPreset")) return env.Undefined();
    const lensroam::HitPreset* preset = lensroam::findHitPreset(name.c_str());
    if (!preset) {
        std::string names;
        for (const auto& p : lensroam::kHitPresets) names += std::string(names.empty() ? "" : ", ") + p.name;
        JsonApi::Error::New(env, std::string("timeline.applyHitPreset: unknown preset '") + name
                                 + "' (" + names + ")").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const TrackInfo* t = g_timeline->getTrack(trackId);
    const auto entry = t->trackLens.find(regionId);
    const xleth::keycurve::NoteZones zones = lensroam::hitPresetZones(
        entry != t->trackLens.end() ? entry->second.zones : xleth::keycurve::NoteZones{});
    const std::string label = std::string("Apply hit preset '") + preset->name + "' (track="
                            + std::to_string(trackId) + ", region=" + std::to_string(regionId) + ")";
    return runHitCurveCommand(env, trackId, regionId, lensroam::hitPresetKeys(*preset), &zones,
                              label, preset->name, log);
}

// timeline_setClipLensKeys(clipId, keys: [{channel, anchor: 'Origin', pos, value, interp?, bez?}])
//   -> { clipId, changed, lens, keys }
// P9. Replaces a Clip Track event's Lens keys. A clip's keys are ABSOLUTE
// (a keyed channel follows its keys, an unkeyed one holds the base) and sit on
// EventTicks: pos = ticks from the event start, so they move with the event.
// Same contract as the other setters: strict parse, one UndoManager command
// only when something changes, post-state returned.
JsonApi::Value Timeline_SetClipLensKeys(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_setClipLensKeys(clipId: number, keys: {channel, anchor:'Origin', pos, value, interp?, bez?}[])";
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) { throwType(env, sig); return env.Undefined(); }
    BridgeCallLog log("timeline.setClipLensKeys");
    const int clipId = info[0].As<JsonApi::Number>().Int32Value();
    if (!g_timeline->getClip(clipId)) {
        JsonApi::Error::New(env, "timeline.setClipLensKeys: no clip " + std::to_string(clipId))
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const nlohmann::json arr = valueToJson(info[1]);
    std::vector<LensKey> keys;
    std::string err;
    for (std::size_t i = 0; i < arr.size(); ++i) {
        const nlohmann::json& e = arr[i];
        const std::string at = "keys[" + std::to_string(i) + "]";
        // Reuse the note-key parser on a copy whose anchor is a placeholder it
        // accepts, then insist the real anchor was Origin.
        if (!e.is_object() || !e.contains("anchor") || !e["anchor"].is_string()
            || e["anchor"].get<std::string>() != "Origin") {
            throwType(env, std::string(sig) + ": " + at + ": anchor must be 'Origin' (a clip key is ticks from the event start)");
            return env.Undefined();
        }
        nlohmann::json asHead = e;
        asHead["anchor"] = "Head";
        LensKey k;
        if (!parseNoteKey(asHead, at, k, err)) { throwType(env, std::string(sig) + ": " + err); return env.Undefined(); }
        k.anchor = KeyAnchor::Origin;
        keys.push_back(k);
    }
    auto cmd = std::make_unique<SetClipLensKeysCommand>(clipId, std::move(keys), *g_timeline);
    const bool changed = cmd->changesAnything();
    const std::string what = cmd->describe();
    if (changed) {
        g_undoManager->execute(std::move(cmd), *g_timeline);
        g_previewDirty = true;
    }
    log.done(what + (changed ? "" : " (unchanged)"));
    return clipLensResult(env, clipId, changed);
}

// timeline_setTrackRoamKeys(trackId, keys: [{channel, anchor: 'Origin', pos, value, interp?, bez?}])
//   -> { trackId, changed, roam, keys }
// P10. Replaces a track's Roam keys. Roam keys are ABSOLUTE (a keyed channel
// follows its keys, an unkeyed one holds the base) and sit on TimelineTicks:
// pos = ticks from timeline tick 0. Same contract as the other setters: strict
// parse (unknown field, unknown channel/enum, non-finite number, a scale <= 0,
// a negative pos), ONE UndoManager command only when something changes, the
// post-state returned. A drag in the UI previews locally and calls this once.
JsonApi::Value Timeline_SetTrackRoamKeys(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_setTrackRoamKeys(trackId: number, keys: {channel, anchor:'Origin', pos, value, interp?, bez?}[])";
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) { throwType(env, sig); return env.Undefined(); }
    BridgeCallLog log("timeline.setTrackRoamKeys");
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    if (!g_timeline->getTrack(trackId)) {
        JsonApi::Error::New(env, "timeline.setTrackRoamKeys: no track " + std::to_string(trackId))
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const nlohmann::json arr = valueToJson(info[1]);
    std::vector<RoamKey> keys;
    for (std::size_t i = 0; i < arr.size(); ++i) {
        const nlohmann::json& e = arr[i];
        const std::string at = "keys[" + std::to_string(i) + "]";
        if (!e.is_object()) { throwType(env, std::string(sig) + ": " + at + " must be an object"); return env.Undefined(); }
        for (auto it = e.begin(); it != e.end(); ++it) {
            const std::string& f = it.key();
            if (f != "channel" && f != "anchor" && f != "pos" && f != "value" && f != "interp" && f != "bez") {
                throwType(env, std::string(sig) + ": " + at + ": unknown field '" + f + "' (channel, anchor, pos, value, interp, bez)");
                return env.Undefined();
            }
        }
        RoamKey k;
        const std::string ch = e.contains("channel") && e["channel"].is_string() ? e["channel"].get<std::string>() : "";
        if      (ch == "offsetX")     k.channel = RoamChannel::OffsetX;
        else if (ch == "offsetY")     k.channel = RoamChannel::OffsetY;
        else if (ch == "scale")       k.channel = RoamChannel::Scale;
        else if (ch == "rotationDeg") k.channel = RoamChannel::RotationDeg;
        else if (ch == "scaleY")      k.channel = RoamChannel::ScaleY;
        else if (ch == "cropLeft")    k.channel = RoamChannel::CropLeft;
        else if (ch == "cropRight")   k.channel = RoamChannel::CropRight;
        else if (ch == "cropTop")     k.channel = RoamChannel::CropTop;
        else if (ch == "cropBottom")  k.channel = RoamChannel::CropBottom;
        else if (ch == "opacity")     k.channel = RoamChannel::Opacity;
        else { throwType(env, std::string(sig) + ": " + at + ": channel must be offsetX | offsetY | scale | scaleY | rotationDeg | cropLeft | cropRight | cropTop | cropBottom | opacity"); return env.Undefined(); }
        if (!e.contains("anchor") || !e["anchor"].is_string() || e["anchor"].get<std::string>() != "Origin") {
            throwType(env, std::string(sig) + ": " + at + ": anchor must be 'Origin' (a Roam key is timeline ticks)");
            return env.Undefined();
        }
        k.anchor = KeyAnchor::Origin;
        if (!e.contains("pos") || !e["pos"].is_number() || !std::isfinite(e["pos"].get<double>())
            || e["pos"].get<double>() < 0.0) {
            throwType(env, std::string(sig) + ": " + at + ": pos must be a finite number >= 0"); return env.Undefined();
        }
        if (!e.contains("value") || !e["value"].is_number() || !std::isfinite(e["value"].get<double>())) {
            throwType(env, std::string(sig) + ": " + at + ": value must be a finite number"); return env.Undefined();
        }
        k.pos   = e["pos"].get<double>();
        k.value = e["value"].get<double>();
        if ((k.channel == RoamChannel::Scale || k.channel == RoamChannel::ScaleY) && !(k.value > 0.0)) {
            throwType(env, std::string(sig) + ": " + at + ": a scale value must be > 0"); return env.Undefined();
        }
        if (k.channel == RoamChannel::Opacity && (k.value < 0.0 || k.value > 1.0)) {
            throwType(env, std::string(sig) + ": " + at + ": an opacity value must be within 0..1"); return env.Undefined();
        }
        if (k.channel >= RoamChannel::CropLeft && k.channel <= RoamChannel::CropBottom
            && (k.value < 0.0 || k.value > 0.99)) {
            throwType(env, std::string(sig) + ": " + at + ": a crop value must be within 0..0.99"); return env.Undefined();
        }
        {
            std::string err;
            if (!parseKeyInterp(e, at, k.interp, k.bez, err)) {
                throwType(env, std::string(sig) + ": " + err); return env.Undefined();
            }
        }
        keys.push_back(k);
    }
    auto cmd = std::make_unique<SetTrackRoamKeysCommand>(trackId, std::move(keys), *g_timeline);
    const bool changed = cmd->changesAnything();
    const std::string what = cmd->describe();
    if (changed) {
        g_undoManager->execute(std::move(cmd), *g_timeline);
        g_previewDirty = true;
    }
    log.done(what + (changed ? "" : " (unchanged)"));
    return trackRoamResult(env, trackId, changed);
}

// timeline_setTrackSweepKeys(trackId, keys: [{channel, anchor: 'Origin', pos, value, interp?, bez?}])
//   -> { trackId, changed, keys }
// P11 (spec "Sweep lane"). Replaces a track's Sweep keys: a timeline-absolute
// Lens OFFSET for moves that span several notes. Channels are the Lens ones
// (centerX, centerY, zoom, rotationDeg); the keys are a LAYER on the track's
// Lens (an unkeyed channel is the layer identity: zoom x1, centre +0, rotation
// +0), blended after the note animation: zoom multiplies, centre and rotation
// add. They sit on TimelineTicks: pos = ticks from timeline tick 0. Same
// contract as every setter: strict parse (unknown field, unknown channel /
// interp, non-finite number, a zoom <= 0, a negative pos, an anchor other than
// Origin), ONE UndoManager command only when something changes, the post-state
// returned. A drag in the UI previews locally and calls this once.
JsonApi::Value Timeline_SetTrackSweepKeys(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_setTrackSweepKeys(trackId: number, keys: {channel, anchor:'Origin', pos, value, interp?, bez?}[])";
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) { throwType(env, sig); return env.Undefined(); }
    BridgeCallLog log("timeline.setTrackSweepKeys");
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    if (!g_timeline->getTrack(trackId)) {
        JsonApi::Error::New(env, "timeline.setTrackSweepKeys: no track " + std::to_string(trackId))
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const nlohmann::json arr = valueToJson(info[1]);
    std::vector<LensKey> keys;
    std::string err;
    for (std::size_t i = 0; i < arr.size(); ++i) {
        const nlohmann::json& e = arr[i];
        const std::string at = "keys[" + std::to_string(i) + "]";
        // Same trick as setClipLensKeys: the note-key parser (strict on fields,
        // channel, numbers, interp, zoom > 0) on a copy with an anchor it
        // accepts, after insisting the real anchor was Origin.
        if (!e.is_object() || !e.contains("anchor") || !e["anchor"].is_string()
            || e["anchor"].get<std::string>() != "Origin") {
            throwType(env, std::string(sig) + ": " + at + ": anchor must be 'Origin' (a Sweep key is timeline ticks)");
            return env.Undefined();
        }
        if (!e.contains("pos") || !e["pos"].is_number() || !std::isfinite(e["pos"].get<double>())
            || e["pos"].get<double>() < 0.0) {
            throwType(env, std::string(sig) + ": " + at + ": pos must be a finite number >= 0"); return env.Undefined();
        }
        nlohmann::json asHead = e;
        asHead["anchor"] = "Head";
        LensKey k;
        if (!parseNoteKey(asHead, at, k, err)) { throwType(env, std::string(sig) + ": " + err); return env.Undefined(); }
        k.anchor = KeyAnchor::Origin;
        keys.push_back(k);
    }
    auto cmd = std::make_unique<SetTrackSweepKeysCommand>(trackId, std::move(keys), *g_timeline);
    const bool changed = cmd->changesAnything();
    const std::string what = cmd->describe();
    if (changed) {
        g_undoManager->execute(std::move(cmd), *g_timeline);
        g_previewDirty = true;
    }
    log.done(what + (changed ? "" : " (unchanged)"));
    return trackSweepResult(env, trackId, changed);
}

// timeline_setTrackFxKeys(trackId, keys: [{uid, param, pos, value, interp?, bez?}])
//   -> { trackId, changed, fxKeys }
// Motion view: replaces a track's video effect param keys (the whole list). `uid` is
// a chain effect's VisualEffect::uid (timeline_getTracks lists it on each chain
// entry), `param` an animatable params[] index of that effect's type (see
// fxparam::range), `pos` timeline ticks >= 0, `value` the param's own units (held
// to its range when rendered). Strict like every setter: unknown field, wrong type,
// non-finite number, a uid not in the track's chain, a param that cannot be
// animated -> throw. ONE command only when something changes; the post-state back.
JsonApi::Value Timeline_SetTrackFxKeys(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_setTrackFxKeys(trackId: number, keys: {uid, param, pos, value, interp?, bez?}[])";
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) { throwType(env, sig); return env.Undefined(); }
    BridgeCallLog log("timeline.setTrackFxKeys");
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const TrackInfo* track = g_timeline->getTrack(trackId);
    if (!track) {
        JsonApi::Error::New(env, "timeline.setTrackFxKeys: no track " + std::to_string(trackId))
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const nlohmann::json arr = valueToJson(info[1]);
    std::vector<FxKey> keys;
    for (std::size_t i = 0; i < arr.size(); ++i) {
        const nlohmann::json& e = arr[i];
        const std::string at = "keys[" + std::to_string(i) + "]";
        if (!e.is_object()) { throwType(env, std::string(sig) + ": " + at + " must be an object"); return env.Undefined(); }
        for (auto it = e.begin(); it != e.end(); ++it) {
            const std::string& f = it.key();
            if (f != "uid" && f != "param" && f != "pos" && f != "value" && f != "interp" && f != "bez") {
                throwType(env, std::string(sig) + ": " + at + ": unknown field '" + f + "' (uid, param, pos, value, interp, bez)");
                return env.Undefined();
            }
        }
        FxKey k;
        // JS numbers arrive as doubles: accept any whole number.
        auto wholeNumber = [&](const char* f, int& out) {
            if (!e.contains(f) || !e[f].is_number()) return false;
            const double d = e[f].get<double>();
            if (!std::isfinite(d) || d != std::floor(d) || std::fabs(d) > 1e9) return false;
            out = static_cast<int>(d);
            return true;
        };
        if (!wholeNumber("uid", k.uid) || !wholeNumber("param", k.param)) {
            throwType(env, std::string(sig) + ": " + at + ": uid and param must be integers"); return env.Undefined();
        }
        const VisualEffect* fx = nullptr;
        for (const VisualEffect& c : track->visualEffectChain) if (c.uid == k.uid) { fx = &c; break; }
        double lo = 0.0, hi = 1.0;
        if (!fx) { throwType(env, std::string(sig) + ": " + at + ": no effect with that uid in the track's chain"); return env.Undefined(); }
        if (!fxparam::range(static_cast<int>(fx->type), k.param, lo, hi)) {
            throwType(env, std::string(sig) + ": " + at + ": that param cannot be animated"); return env.Undefined();
        }
        if (!e.contains("pos") || !e["pos"].is_number() || !std::isfinite(e["pos"].get<double>()) || e["pos"].get<double>() < 0.0) {
            throwType(env, std::string(sig) + ": " + at + ": pos must be a finite number >= 0"); return env.Undefined();
        }
        if (!e.contains("value") || !e["value"].is_number() || !std::isfinite(e["value"].get<double>())) {
            throwType(env, std::string(sig) + ": " + at + ": value must be a finite number"); return env.Undefined();
        }
        k.pos   = e["pos"].get<double>();
        k.value = e["value"].get<double>();
        std::string err;
        if (!parseKeyInterp(e, at, k.interp, k.bez, err)) { throwType(env, std::string(sig) + ": " + err); return env.Undefined(); }
        keys.push_back(k);
    }
    auto cmd = std::make_unique<SetTrackFxKeysCommand>(trackId, std::move(keys), *g_timeline);
    const bool changed = cmd->changesAnything();
    const std::string what = cmd->describe();
    if (changed) {
        g_undoManager->execute(std::move(cmd), *g_timeline);
        g_previewDirty = true;
    }
    log.done(what + (changed ? "" : " (unchanged)"));
    return trackFxKeysResult(env, trackId, changed);
}

// ─── Motion view: Parent and Masks (docs/XLETH_MOTION_VIEW_DESIGN.md 3.1) ────
// Same contract as every Lens/Roam setter: STRICT parse (unknown field, wrong
// type, non-finite number -> throw), ONE UndoManager command built only when
// something changes, g_previewDirty, the post-state returned. SEMANTIC refusals
// (a loop, a chain deeper than 4, the track itself, an unknown track) are not
// errors: they return changed:false plus `rejected`.

namespace {

const char* const kRoamChannelNames[kLensRoamChannels] = {
    "offsetX", "offsetY", "scale", "rotationDeg", "scaleY", "cropLeft", "cropRight", "cropTop", "cropBottom",
    "opacity" };

JsonApi::Array roamChannelList(JsonApi::Env env, const bool (&flags)[kLensRoamChannels]) {
    JsonApi::Array a = JsonApi::Array::New(env);
    uint32_t n = 0;
    for (int c = 0; c < kLensRoamChannels; ++c)
        if (flags[c]) a.Set(n++, JsonApi::String::New(env, kRoamChannelNames[c]));
    return a;
}

} // namespace

// timeline_setTrackParent(trackId, parentTrackId /* -1 = none */, opts?)
//   opts (strict): { keepOnScreen?: boolean, tick?: number >= 0 }
//   -> { trackId, changed, parentTrackId, roam, keys, compensated: string[],
//        uncompensated: string[], rejected?: 'unknown_track'|'self'|'cycle'|'too_deep',
//        keepOnScreenSkipped?: 'not_placed' }
// keepOnScreen (R6): the child's Roam BASE is solved at `tick` (default 0) so
// its on-screen centre, scale and rotation stay put under the new chain; only
// UNKEYED channels change (offset as a pair). `compensated` lists the channels
// kept, `uncompensated` the ones that could not be (keyed). A child with no
// placement at that tick has nothing to keep: both lists are empty and
// keepOnScreenSkipped = 'not_placed'. Setting the parent it already has is a
// no-op (changed:false) even with keepOnScreen.
JsonApi::Value Timeline_SetTrackParent(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_setTrackParent(trackId: number, parentTrackId: number /* -1 = none */, "
                      "opts?: { keepOnScreen?: boolean, tick?: number })";
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) { throwType(env, sig); return env.Undefined(); }
    const double trackD  = info[0].As<JsonApi::Number>().DoubleValue();
    const double parentD = info[1].As<JsonApi::Number>().DoubleValue();
    if (!std::isfinite(trackD) || trackD != std::floor(trackD) || std::fabs(trackD) > 2147483647.0) {
        throwType(env, std::string(sig) + ": trackId must be an integer"); return env.Undefined();
    }
    if (!std::isfinite(parentD) || parentD != std::floor(parentD) || parentD < -1.0 || parentD > 2147483647.0) {
        throwType(env, std::string(sig) + ": parentTrackId must be an integer >= -1"); return env.Undefined();
    }
    const int trackId  = static_cast<int>(trackD);
    const int parentId = static_cast<int>(parentD);
    bool   keepOnScreen = false;
    double tick = 0.0;
    if (info.Length() >= 3 && !info[2].IsUndefined() && !info[2].IsNull()) {
        if (!info[2].IsObject() || info[2].IsArray()) { throwType(env, std::string(sig) + ": opts must be an object"); return env.Undefined(); }
        const nlohmann::json opts = valueToJson(info[2]);
        for (auto it = opts.begin(); it != opts.end(); ++it) {
            if (it.key() != "keepOnScreen" && it.key() != "tick") {
                throwType(env, std::string(sig) + ": unknown field '" + it.key() + "' (keepOnScreen, tick)");
                return env.Undefined();
            }
        }
        if (opts.contains("keepOnScreen")) {
            if (!opts["keepOnScreen"].is_boolean()) { throwType(env, std::string(sig) + ": keepOnScreen must be a boolean"); return env.Undefined(); }
            keepOnScreen = opts["keepOnScreen"].get<bool>();
        }
        if (opts.contains("tick")) {
            const nlohmann::json& t = opts["tick"];
            // Upper bound 2^53 (exact integers in a double): the solve casts the
            // tick to int64, which is undefined past its range.
            if (!t.is_number() || !std::isfinite(t.get<double>()) || t.get<double>() < 0.0
                || t.get<double>() > 9007199254740992.0) {
                throwType(env, std::string(sig) + ": tick must be a finite number in [0, 2^53]"); return env.Undefined();
            }
            tick = t.get<double>();
        }
    }
    BridgeCallLog log("timeline.setTrackParent");

    bool compensated[kLensRoamChannels]   = {};
    bool uncompensated[kLensRoamChannels] = {};
    bool changed = false;
    bool notPlaced = false;
    const parentmath::ParentReject reject = parentmath::validateParent(*g_timeline, trackId, parentId);
    std::string what = "rejected";
    // Clones: a Trail clone always follows its source; it can be neither a
    // parent nor a child (Motion view spec "Parent").
    const TrackInfo* trailChild  = g_timeline->getTrack(trackId);
    const TrackInfo* trailParent = parentId >= 0 ? g_timeline->getTrack(parentId) : nullptr;
    const bool trailInvolved = (trailChild && trailChild->isTrailClone())
                            || (trailParent && trailParent->isTrailClone());
    if (trailInvolved) {
        JsonApi::Value base0 = trackRoamResult(env, trackId, false);
        JsonApi::Object r0 = base0.As<JsonApi::Object>();
        r0.Set("parentTrackId", JsonApi::Number::New(env, trailChild ? reportedParentTrackId(*trailChild) : -1));
        r0.Set("compensated",   roamChannelList(env, compensated));
        r0.Set("uncompensated", roamChannelList(env, uncompensated));
        r0.Set("rejected", JsonApi::String::New(env, "trail_clone"));
        log.done("rejected (trail_clone)");
        return r0;
    }
    if (reject == parentmath::ParentReject::None) {
        const TrackInfo* t = g_timeline->getTrack(trackId);
        if (t && t->parentTrackId != parentId) {
            std::optional<RoamParams> newBase;
            if (keepOnScreen) {
                const parentmath::KeepOnScreen k = parentmath::keepOnScreen(*g_timeline, trackId, parentId, tick);
                if (k.placed) {
                    newBase = k.solve.base;
                    for (int c = 0; c < kLensRoamChannels; ++c) {
                        compensated[c]   = k.solve.compensated[c];
                        uncompensated[c] = k.solve.uncompensated[c];
                    }
                } else {
                    notPlaced = true;
                }
            }
            auto cmd = std::make_unique<SetTrackParentCommand>(trackId, parentId, *g_timeline, newBase);
            what = cmd->describe();
            if (cmd->changesAnything()) {
                g_undoManager->execute(std::move(cmd), *g_timeline);
                changed = true;
                g_previewDirty = true;
            }
        } else {
            what = "unchanged";
        }
    }
    JsonApi::Value base = trackRoamResult(env, trackId, changed);
    JsonApi::Object r = base.As<JsonApi::Object>();
    const TrackInfo* after = g_timeline->getTrack(trackId);
    r.Set("parentTrackId", JsonApi::Number::New(env, after ? reportedParentTrackId(*after) : -1));
    r.Set("compensated",   roamChannelList(env, compensated));
    r.Set("uncompensated", roamChannelList(env, uncompensated));
    if (reject != parentmath::ParentReject::None)
        r.Set("rejected", JsonApi::String::New(env, parentmath::parentRejectToString(reject)));
    if (notPlaced) r.Set("keepOnScreenSkipped", JsonApi::String::New(env, "not_placed"));
    log.done(what + (reject != parentmath::ParentReject::None
                     ? std::string(" (") + parentmath::parentRejectToString(reject) + ")" : std::string()));
    return r;
}

// timeline_setTrackMasks(trackId, masks[]) -> { trackId, changed, masks }
// Replaces the track's whole mask list (design 2.2; strict parse:
// lensroam::masksFromJsonStrict, caps from the motion schema: 8 masks, 3..32
// vertices each, 64 per track). An unknown track throws, like every Roam
// setter. Shape keys come back sorted by pos.
JsonApi::Value Timeline_SetTrackMasks(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_setTrackMasks(trackId: number, masks: {id, name?, kind?, base, keys?, shapeKeys?}[])";
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) { throwType(env, sig); return env.Undefined(); }
    BridgeCallLog log("timeline.setTrackMasks");
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    if (!g_timeline->getTrack(trackId)) {
        JsonApi::Error::New(env, "timeline.setTrackMasks: no track " + std::to_string(trackId))
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    std::vector<RoamMask> masks;
    std::string err;
    if (!lensroam::masksFromJsonStrict(valueToJson(info[1]), masks, err)) {
        throwType(env, std::string(sig) + ": " + err);
        return env.Undefined();
    }
    auto cmd = std::make_unique<SetTrackMasksCommand>(trackId, std::move(masks), *g_timeline);
    const bool changed = cmd->changesAnything();
    const std::string what = cmd->describe();
    if (changed) {
        g_undoManager->execute(std::move(cmd), *g_timeline);
        g_previewDirty = true;
    }
    log.done(what + (changed ? "" : " (unchanged)"));
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("trackId", JsonApi::Number::New(env, trackId));
    r.Set("changed", JsonApi::Boolean::New(env, changed));
    const TrackInfo* t = g_timeline->getTrack(trackId);
    r.Set("masks", opaqueJsonToValue(env, lensroam::masksToJson(t ? t->roam.masks : std::vector<RoamMask>{})));
    return r;
}

// ─── Clones (docs/XLETH_CLONE_SPEC.md, model/Clone.h) ────────────────────────

namespace {

bool cloneRpcReady(JsonApi::Env env) {
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return false;
    }
    return true;
}

bool intArg(const JsonApi::Value& v, int& out, double lo = -2147483648.0, double hi = 2147483647.0) {
    if (!v.IsNumber()) return false;
    const double d = v.As<JsonApi::Number>().DoubleValue();
    if (!std::isfinite(d) || d != std::floor(d) || d < lo || d > hi) return false;
    out = static_cast<int>(d);
    return true;
}

// The next free "<source> · <Clone|Trail> N" number for a source.
int nextCloneNumber(const TrackInfo& src, CloneKind kind) {
    const std::string prefix = src.name + (kind == CloneKind::Trail ? " \xC2\xB7 Trail " : " \xC2\xB7 Clone ");
    int n = 0;
    for (const TrackInfo* c : clones::allClonesOf(*g_timeline, src.id)) {
        if (c->cloneKind != kind) continue;
        ++n;
        if (c->name.rfind(prefix, 0) == 0) {
            try { n = std::max(n, std::stoi(c->name.substr(prefix.size()))); } catch (...) {}
        }
    }
    return n + 1;
}

constexpr uint32_t kTrailTints[] = { 0xF07A2Au, 0x9B7BF0u, 0x8FE8C4u, 0xE9B949u, 0x6F8FD0u };

// Strict Trail opacity keys: [{pos >= 0, value in [0, 1], interp?, bez?}].
bool parseOpacityKeysStrict(const nlohmann::json& arr, std::vector<xleth::keycurve::Key>& out,
                            std::string& err) {
    out.clear();
    if (!arr.is_array()) { err = "opacityKeys must be an array"; return false; }
    for (const auto& e : arr) {
        if (!e.is_object()) { err = "an opacity key must be an object"; return false; }
        for (auto it = e.begin(); it != e.end(); ++it) {
            const std::string& k = it.key();
            if (k != "pos" && k != "value" && k != "interp" && k != "bez") {
                err = "unknown opacity key field '" + k + "' (pos, value, interp, bez)"; return false;
            }
        }
        if (!e.contains("pos") || !e["pos"].is_number() || !e.contains("value") || !e["value"].is_number()) {
            err = "an opacity key needs numeric pos and value"; return false;
        }
        const double pos = e["pos"].get<double>(), value = e["value"].get<double>();
        if (!std::isfinite(pos) || pos < 0.0) { err = "opacity key pos must be a finite number >= 0"; return false; }
        if (!std::isfinite(value) || value < 0.0 || value > 1.0) { err = "opacity key value must be in [0, 1]"; return false; }
        xleth::keycurve::Key key;
        key.position = xleth::keycurve::Position::timelineTicks(pos);
        key.value    = value;
        key.interp   = xleth::keycurve::Interp::Linear;
        if (e.contains("interp")) {
            if (!e["interp"].is_string()) { err = "interp must be a string"; return false; }
            const std::string s = e["interp"].get<std::string>();
            if (s == "Hold") key.interp = xleth::keycurve::Interp::Hold;
            else if (s == "Linear") key.interp = xleth::keycurve::Interp::Linear;
            else if (s == "EaseOut") key.interp = xleth::keycurve::Interp::EaseOut;
            else if (s == "Bezier") key.interp = xleth::keycurve::Interp::Bezier;
            else { err = "unknown interp '" + s + "' (Hold, Linear, EaseOut, Bezier)"; return false; }
        }
        if (e.contains("bez") && !lensroam::bezierFromJson(e["bez"], key.bez)) {
            err = "bez must be [x1, y1, x2, y2] (finite numbers)"; return false;
        }
        out.push_back(key);
    }
    std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
        return a.position.v < b.position.v;
    });
    return true;
}

} // namespace

// timeline_addClone(sourceTrackId, kind: 'Voice'|'Trail', opts?)
//   opts (strict): { name?, autoPlace? (Voice, default true), delayTicks?, tint?, opacity? (Trail) }
//   -> { trackId, placed, track }
// The source must be a Pattern track that is not itself a Clone. The Clone is a
// video-only (visualOnly) Pattern track named "<source> · Clone N" / "· Trail N",
// placed directly under the source's Clones. A Voice clone starts from a copy of
// the source's video settings (effects, flip, ZPR, note fade, grade, corner
// radius, gap, opacity) and, with autoPlace, a layer of its own on top; its Lens
// is Linked. A Trail starts 1/8 x (number of Trails + 1) behind with the next
// tint of a fixed stack and falling opacity. One undo step.
JsonApi::Value Timeline_AddClone(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!cloneRpcReady(env)) return env.Undefined();
    const char* sig = "timeline_addClone(sourceTrackId: number, kind: 'Voice'|'Trail', "
                      "opts?: { name?, autoPlace?, delayTicks?, tint?, opacity? })";
    int sourceId = -1;
    if (info.Length() < 2 || !intArg(info[0], sourceId) || !info[1].IsString()) { throwType(env, sig); return env.Undefined(); }
    CloneKind kind = CloneKind::Voice;
    if (!clones::cloneKindFromString(info[1].As<JsonApi::String>().Utf8Value(), kind)) {
        throwType(env, std::string(sig) + ": kind must be 'Voice' or 'Trail'"); return env.Undefined();
    }
    const TrackInfo* src = g_timeline->getTrack(sourceId);
    if (!src) { JsonApi::Error::New(env, "timeline.addClone: no track " + std::to_string(sourceId)).ThrowAsJavaScriptException(); return env.Undefined(); }
    if (src->isClone()) { JsonApi::Error::New(env, "timeline.addClone: a Clone cannot have Clones").ThrowAsJavaScriptException(); return env.Undefined(); }
    if (src->type != TrackInfo::Type::Pattern) { JsonApi::Error::New(env, "timeline.addClone: Clones exist only for Pattern tracks").ThrowAsJavaScriptException(); return env.Undefined(); }

    TrackInfo c;
    c.type       = TrackInfo::Type::Pattern;
    c.visualOnly = true;
    c.cloneOf    = src->id;
    c.cloneKind  = kind;
    c.trackColorMode   = src->trackColorMode;
    c.trackColorSlot   = src->trackColorSlot;
    c.trackColorCustom = src->trackColorCustom;
    bool autoPlace = true;
    const int existingTrails = static_cast<int>(clones::trailClonesOf(*g_timeline, src->id).size());
    if (kind == CloneKind::Voice) {
        c.videoFlipConfig   = src->videoFlipConfig;
        c.videoOpacity      = src->videoOpacity;
        c.gapScaleOverride  = src->gapScaleOverride;
        c.cornerRadius      = src->cornerRadius;
        c.bounce            = src->bounce;
        c.pingPong          = src->pingPong;
        c.zoomPanRot        = src->zoomPanRot;
        c.slideNoteEffect   = src->slideNoteEffect;
        c.noteFade          = src->noteFade;
        c.visualEffectChain = src->visualEffectChain;
        c.colorGrade        = src->colorGrade;
        c.subdivisionFactor = src->subdivisionFactor;
    } else {
        c.trail.delayTicks = 480.0 * (existingTrails + 1);
        c.trail.tintRgb    = kTrailTints[existingTrails % (sizeof(kTrailTints) / sizeof(kTrailTints[0]))];
        c.trail.opacity    = std::max(0.3, 0.9 - 0.15 * existingTrails);
    }
    c.name = src->name + (kind == CloneKind::Trail ? " \xC2\xB7 Trail " : " \xC2\xB7 Clone ")
           + std::to_string(nextCloneNumber(*src, kind));

    if (info.Length() >= 3 && !info[2].IsUndefined() && !info[2].IsNull()) {
        if (!info[2].IsObject() || info[2].IsArray()) { throwType(env, std::string(sig) + ": opts must be an object"); return env.Undefined(); }
        const nlohmann::json opts = valueToJson(info[2]);
        for (auto it = opts.begin(); it != opts.end(); ++it) {
            const std::string& k = it.key();
            const bool voiceKey = k == "autoPlace";
            const bool trailKey = k == "delayTicks" || k == "tint" || k == "opacity";
            if (k != "name" && !voiceKey && !trailKey) { throwType(env, std::string(sig) + ": unknown field '" + k + "'"); return env.Undefined(); }
            if ((voiceKey && kind != CloneKind::Voice) || (trailKey && kind != CloneKind::Trail)) {
                throwType(env, std::string(sig) + ": '" + k + "' does not apply to a " + clones::cloneKindToString(kind) + " clone");
                return env.Undefined();
            }
        }
        if (opts.contains("name")) {
            if (!opts["name"].is_string() || opts["name"].get<std::string>().empty()) { throwType(env, std::string(sig) + ": name must be a non-empty string"); return env.Undefined(); }
            c.name = opts["name"].get<std::string>();
        }
        if (opts.contains("autoPlace")) {
            if (!opts["autoPlace"].is_boolean()) { throwType(env, std::string(sig) + ": autoPlace must be a boolean"); return env.Undefined(); }
            autoPlace = opts["autoPlace"].get<bool>();
        }
        if (opts.contains("delayTicks")) {
            const auto& d = opts["delayTicks"];
            if (!d.is_number() || !std::isfinite(d.get<double>()) || d.get<double>() < clones::kMinTrailDelayTicks
                || d.get<double>() > clones::kMaxTrailDelayTicks) { throwType(env, std::string(sig) + ": delayTicks must be in [1, 245760]"); return env.Undefined(); }
            c.trail.delayTicks = d.get<double>();
        }
        if (opts.contains("tint")) {
            if (!opts["tint"].is_string() || !clones::tintFromString(opts["tint"].get<std::string>(), c.trail.tintRgb)) {
                throwType(env, std::string(sig) + ": tint must be '#RRGGBB'"); return env.Undefined();
            }
        }
        if (opts.contains("opacity")) {
            const auto& o = opts["opacity"];
            if (!o.is_number() || !std::isfinite(o.get<double>()) || o.get<double>() < 0.0 || o.get<double>() > 1.0) {
                throwType(env, std::string(sig) + ": opacity must be in [0, 1]"); return env.Undefined();
            }
            c.trail.opacity = o.get<double>();
        }
    }

    BridgeCallLog log("timeline.addClone");
    auto cmd = std::make_unique<AddCloneCommand>(c, autoPlace, *g_timeline);
    AddCloneCommand* raw = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);
    const int newId = raw->trackId();
    const bool placed = raw->placed();
    g_previewDirty = true;
    log.done(std::to_string(newId) + (placed ? " (placed)" : ""));
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("trackId", JsonApi::Number::New(env, newId));
    r.Set("placed",  JsonApi::Boolean::New(env, placed));
    if (const TrackInfo* t = g_timeline->getTrack(newId)) r.Set("track", trackToJs(env, *t));
    return r;
}

// timeline_setCloneSettings(trackId, patch) -> { trackId, changed, clone }
//   Voice patch (strict): { lensMode?: 'Linked'|'Own' }. Linked -> Own seeds the
//     clone's Track Lens with a copy of the source's (every source entry).
//   Trail patch (strict): { delayTicks?, tint?: '#RRGGBB', opacity?, opacityKeys? }
//     opacityKeys = the WHOLE list: [{pos >= 0, value in [0, 1], interp?, bez?}].
// A field that does not apply to the clone's kind throws. No-op = no undo entry.
JsonApi::Value Timeline_SetCloneSettings(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!cloneRpcReady(env)) return env.Undefined();
    const char* sig = "timeline_setCloneSettings(trackId: number, patch: { lensMode? } | "
                      "{ delayTicks?, tint?, opacity?, opacityKeys? })";
    int trackId = -1;
    if (info.Length() < 2 || !intArg(info[0], trackId) || !info[1].IsObject() || info[1].IsArray()) { throwType(env, sig); return env.Undefined(); }
    const TrackInfo* t = g_timeline->getTrack(trackId);
    if (!t) { JsonApi::Error::New(env, "timeline.setCloneSettings: no track " + std::to_string(trackId)).ThrowAsJavaScriptException(); return env.Undefined(); }
    if (!t->isClone()) { JsonApi::Error::New(env, "timeline.setCloneSettings: track " + std::to_string(trackId) + " is not a Clone").ThrowAsJavaScriptException(); return env.Undefined(); }
    const nlohmann::json patch = valueToJson(info[1]);
    CloneLensMode mode = t->cloneLensMode;
    std::map<int, LensTrack> lens = t->trackLens;
    TrailSettings trail = t->trail;
    for (auto it = patch.begin(); it != patch.end(); ++it) {
        const std::string& k = it.key();
        const bool voiceKey = k == "lensMode";
        const bool trailKey = k == "delayTicks" || k == "tint" || k == "opacity" || k == "opacityKeys";
        if (!voiceKey && !trailKey) { throwType(env, std::string(sig) + ": unknown field '" + k + "'"); return env.Undefined(); }
        if ((voiceKey && !t->isVoiceClone()) || (trailKey && !t->isTrailClone())) {
            throwType(env, std::string(sig) + ": '" + k + "' does not apply to a " + clones::cloneKindToString(t->cloneKind) + " clone");
            return env.Undefined();
        }
    }
    if (patch.contains("lensMode")) {
        if (!patch["lensMode"].is_string() || !clones::cloneLensModeFromString(patch["lensMode"].get<std::string>(), mode)) {
            throwType(env, std::string(sig) + ": lensMode must be 'Linked' or 'Own'"); return env.Undefined();
        }
        if (mode == CloneLensMode::Own && t->cloneLensMode != CloneLensMode::Own) {
            if (const TrackInfo* src = clones::sourceOf(*g_timeline, *t)) lens = src->trackLens;
        }
    }
    if (patch.contains("delayTicks")) {
        const auto& d = patch["delayTicks"];
        if (!d.is_number() || !std::isfinite(d.get<double>()) || d.get<double>() < clones::kMinTrailDelayTicks
            || d.get<double>() > clones::kMaxTrailDelayTicks) { throwType(env, std::string(sig) + ": delayTicks must be in [1, 245760]"); return env.Undefined(); }
        trail.delayTicks = d.get<double>();
    }
    if (patch.contains("tint")) {
        if (!patch["tint"].is_string() || !clones::tintFromString(patch["tint"].get<std::string>(), trail.tintRgb)) {
            throwType(env, std::string(sig) + ": tint must be '#RRGGBB'"); return env.Undefined();
        }
    }
    if (patch.contains("opacity")) {
        const auto& o = patch["opacity"];
        if (!o.is_number() || !std::isfinite(o.get<double>()) || o.get<double>() < 0.0 || o.get<double>() > 1.0) {
            throwType(env, std::string(sig) + ": opacity must be in [0, 1]"); return env.Undefined();
        }
        trail.opacity = o.get<double>();
    }
    if (patch.contains("opacityKeys")) {
        std::string err;
        if (!parseOpacityKeysStrict(patch["opacityKeys"], trail.opacityKeys, err)) {
            throwType(env, std::string(sig) + ": " + err); return env.Undefined();
        }
    }
    BridgeCallLog log("timeline.setCloneSettings");
    auto cmd = std::make_unique<SetCloneSettingsCommand>(trackId, mode, std::move(lens), std::move(trail), *g_timeline);
    const bool changed = cmd->changesAnything();
    if (changed) {
        g_undoManager->execute(std::move(cmd), *g_timeline);
        g_previewDirty = true;
    }
    log.done(changed ? "changed" : "unchanged");
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("trackId", JsonApi::Number::New(env, trackId));
    r.Set("changed", JsonApi::Boolean::New(env, changed));
    if (const TrackInfo* after = g_timeline->getTrack(trackId)) r.Set("clone", cloneToJs(env, *after));
    return r;
}

// timeline_reorderClones(sourceTrackId, cloneIds[]) -> { sourceTrackId, changed }
// cloneIds = every Clone of the source, once, in the new order. Voice clones
// renumber; pins follow their Clones. Throws on an invalid list.
JsonApi::Value Timeline_ReorderClones(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!cloneRpcReady(env)) return env.Undefined();
    const char* sig = "timeline_reorderClones(sourceTrackId: number, cloneIds: number[])";
    int sourceId = -1;
    if (info.Length() < 2 || !intArg(info[0], sourceId) || !info[1].IsArray()) { throwType(env, sig); return env.Undefined(); }
    std::vector<int> ids;
    JsonApi::Array arr = info[1].As<JsonApi::Array>();
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        int id = -1;
        if (!intArg(arr.Get(i), id)) { throwType(env, std::string(sig) + ": cloneIds must be integers"); return env.Undefined(); }
        ids.push_back(id);
    }
    BridgeCallLog log("timeline.reorderClones");
    auto cmd = std::make_unique<ReorderClonesCommand>(sourceId, ids, *g_timeline);
    if (!cmd->isValid()) {
        log.done("rejected");
        JsonApi::Error::New(env, "timeline.reorderClones: cloneIds must list every Clone of track "
                                 + std::to_string(sourceId) + " exactly once").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const bool changed = cmd->changesAnything();
    if (changed) {
        g_undoManager->execute(std::move(cmd), *g_timeline);
        g_previewDirty = true;
    }
    log.done(changed ? "changed" : "unchanged");
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("sourceTrackId", JsonApi::Number::New(env, sourceId));
    r.Set("changed", JsonApi::Boolean::New(env, changed));
    return r;
}

// timeline_setNotesVoicePin(notes: {patternId, noteId}[], pin: number /* -1 = Auto */)
//   -> { changed, count }   One undo step for every note. Unknown refs are skipped.
JsonApi::Value Timeline_SetNotesVoicePin(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!cloneRpcReady(env)) return env.Undefined();
    const char* sig = "timeline_setNotesVoicePin(notes: {patternId, noteId}[], pin: number /* -1 = Auto */)";
    int pin = -1;
    if (info.Length() < 2 || !info[0].IsArray() || !intArg(info[1], pin, -1.0, kMaxVoicePin)) { throwType(env, sig); return env.Undefined(); }
    std::vector<SetNotesVoicePinCommand::Ref> refs;
    JsonApi::Array arr = info[0].As<JsonApi::Array>();
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        JsonApi::Value v = arr.Get(i);
        if (!v.IsObject() || v.IsArray()) { throwType(env, std::string(sig) + ": each note must be {patternId, noteId}"); return env.Undefined(); }
        JsonApi::Object o = v.As<JsonApi::Object>();
        SetNotesVoicePinCommand::Ref r;
        if (!intArg(o.Get("patternId"), r.patternId) || !intArg(o.Get("noteId"), r.noteId)) {
            throwType(env, std::string(sig) + ": patternId and noteId must be integers"); return env.Undefined();
        }
        refs.push_back(r);
    }
    BridgeCallLog log("timeline.setNotesVoicePin");
    auto cmd = std::make_unique<SetNotesVoicePinCommand>(refs, pin, *g_timeline);
    const std::size_t count = cmd->noteCount();
    const bool changed = cmd->changesAnything();
    const std::string what = cmd->describe();
    if (changed) {
        g_undoManager->execute(std::move(cmd), *g_timeline);
        g_previewDirty = true;
    }
    log.done(what + (changed ? "" : " (unchanged)"));
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("changed", JsonApi::Boolean::New(env, changed));
    r.Set("count",   JsonApi::Number::New(env, static_cast<double>(count)));
    return r;
}

// timeline_getVoiceAssignment(trackId) -> { trackId, voices, cloneIds,
//   patterns: [{ patternId, notes: [{ noteId, voice, overflow }] }] }
// For a source (or any of its Clones: the answer is the source's). The engine's
// own assignment (model/Clone.h assignVoices), for the UI's parity tests and
// tools; the Reel lane uses its JS port.
JsonApi::Value Timeline_GetVoiceAssignment(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!cloneRpcReady(env)) return env.Undefined();
    int trackId = -1;
    if (info.Length() < 1 || !intArg(info[0], trackId)) { throwType(env, "timeline_getVoiceAssignment(trackId: number)"); return env.Undefined(); }
    const TrackInfo* t = g_timeline->getTrack(trackId);
    if (!t) { JsonApi::Error::New(env, "timeline.getVoiceAssignment: no track " + std::to_string(trackId)).ThrowAsJavaScriptException(); return env.Undefined(); }
    if (t->isClone()) {
        if (const TrackInfo* s = clones::sourceOf(*g_timeline, *t)) t = s;
    }
    const auto voiceClones = clones::voiceClonesOf(*g_timeline, t->id);
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("trackId", JsonApi::Number::New(env, t->id));
    r.Set("voices",  JsonApi::Number::New(env, static_cast<double>(voiceClones.size())));
    JsonApi::Array ids = JsonApi::Array::New(env, voiceClones.size());
    for (uint32_t i = 0; i < voiceClones.size(); ++i) ids.Set(i, JsonApi::Number::New(env, voiceClones[i]->id));
    r.Set("cloneIds", ids);
    JsonApi::Array pats = JsonApi::Array::New(env);
    uint32_t np = 0;
    for (int pid : clones::patternsPlayedBy(*g_timeline, t->id)) {
        const Pattern* p = g_timeline->getPattern(pid);
        if (!p) continue;
        const auto slots = clones::assignVoices(*p, static_cast<int>(voiceClones.size()));
        JsonApi::Object po = JsonApi::Object::New(env);
        po.Set("patternId", JsonApi::Number::New(env, pid));
        JsonApi::Array notes = JsonApi::Array::New(env, p->notes.size());
        for (uint32_t i = 0; i < p->notes.size(); ++i) {
            JsonApi::Object n = JsonApi::Object::New(env);
            n.Set("noteId",   JsonApi::Number::New(env, p->notes[i].id));
            n.Set("voice",    JsonApi::Number::New(env, slots[i].voice));
            n.Set("overflow", JsonApi::Boolean::New(env, slots[i].overflow));
            notes.Set(i, n);
        }
        po.Set("notes", notes);
        pats.Set(np++, po);
    }
    r.Set("patterns", pats);
    return r;
}

// timeline_setTrackSlideNoteEffect(trackId, sObj)
void Timeline_SetTrackSlideNoteEffect(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setTrackSlideNoteEffect(trackId: number, s: object)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    SlideNoteEffectSettings settings = jsToSlideNoteEffectSettings(info[1].As<JsonApi::Object>());
    BridgeCallLog log("timeline.setTrackSlideNoteEffect");
    g_undoManager->execute(
        std::make_unique<SetTrackSlideNoteEffectCommand>(trackId, settings, *g_timeline),
        *g_timeline);
    g_previewDirty = true;
    log.done();
}

// timeline_setNoteSlide(patternId, noteId, isSlide, curveCx?, curveCy?)
void Timeline_SetNoteSlide(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsBoolean()) {
        JsonApi::TypeError::New(env, "timeline_setNoteSlide(patternId, noteId, isSlide, cx?, cy?)")
            .ThrowAsJavaScriptException();
        return;
    }
    int   patternId = info[0].As<JsonApi::Number>().Int32Value();
    int   noteId    = info[1].As<JsonApi::Number>().Int32Value();
    bool  isSlide   = info[2].As<JsonApi::Boolean>().Value();
    float cx = 0.5f, cy = 0.5f;
    if (info.Length() >= 4 && info[3].IsNumber()) cx = info[3].As<JsonApi::Number>().FloatValue();
    if (info.Length() >= 5 && info[4].IsNumber()) cy = info[4].As<JsonApi::Number>().FloatValue();

    BridgeCallLog log("timeline.setNoteSlide");
    g_undoManager->execute(
        std::make_unique<SetNoteSlideCommand>(patternId, noteId, isSlide, cx, cy, *g_timeline),
        *g_timeline);
    g_previewDirty = true;
    log.done();
}

// ── Preview Performance Controls ─────────────────────────────────────────────
// These settings are workstation-local (not per-project). The engine applies
// them immediately; the UI persists them to xleth-settings.json separately.

JsonApi::Value Timeline_GetPreviewResolutionScale(const JsonApi::CallbackInfo& info)
{
    return JsonApi::Number::New(info.Env(), g_previewResolutionScale);
}

void Timeline_SetPreviewResolutionScale(const JsonApi::CallbackInfo& info)
{
    if (info.Length() < 1 || !info[0].IsNumber()) return;
    const float scale = info[0].As<JsonApi::Number>().FloatValue();
    // An explicit manual pick always wins over the governor — see the
    // g_previewResolutionAutoMode comment above applyPreviewResolutionScaleInternal.
    // Cleared here (JS-facing entry point) rather than inside the shared apply
    // function, which the governor itself also calls and must not affect this flag.
    g_previewResolutionAutoMode.store(false, std::memory_order_relaxed);
    applyPreviewResolutionScaleInternal(scale);
}

void Timeline_SetPreviewResolutionAutoMode(const JsonApi::CallbackInfo& info)
{
    if (info.Length() < 1 || !info[0].IsBoolean()) return;
    g_previewResolutionAutoMode.store(
        info[0].As<JsonApi::Boolean>().Value(), std::memory_order_relaxed);
}

// ═════════════════════════════════════════════════════════════════════════════
// Color Grade (model/ColorGrade.h)
// ═════════════════════════════════════════════════════════════════════════════
//
// A target is { level: "source" | "clip" | "region" | "layer" | "master", id }.
// `id` is the source / clip / region / track id; Master has none.
//
//   colorGrade_get(target)                -> { level, id, exists, grade, isDefault, lutError }
//   colorGrade_getAll()                   -> every non-default grade, by level
//   colorGrade_preview(target, grade)     live write, no undo entry (a drag in progress)
//   colorGrade_commit(target, grade)      ends the drag as ONE undo step (or writes outright)
//   colorGrade_cancel(target)             drops the drag, restoring what was there
//   colorGrade_setMany(entries, label)    several targets, ONE undo step (bulk apply, paste, reset)
//   colorGrade_analyze(target, opts)      statistics + the grade Auto proposes at full strength
//   colorGrade_setCompare(bool)           preview-only hold-to-compare (all grades off)
//   colorGrade_checkLut(path)             is this a usable .cube file?

static bool parseGradeTarget(const JsonApi::Value& v, xleth::grade::Level& level, int& id) {
    if (!v.IsObject()) return false;
    JsonApi::Object o = v.As<JsonApi::Object>();
    if (!o.Has("level") || !o.Get("level").IsString()) return false;
    if (!xleth::grade::levelFromName(o.Get("level").As<JsonApi::String>().Utf8Value(), level))
        return false;
    id = 0;
    if (level != xleth::grade::Level::Master) {
        if (!o.Has("id") || !o.Get("id").IsNumber()) return false;
        id = o.Get("id").As<JsonApi::Number>().Int32Value();
    }
    return true;
}

static bool colorGradeReady(JsonApi::Env env) {
    if (isInitialised() && g_timeline && g_undoManager) return true;
    JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
    return false;
}

// Why a grade's LUT is not rendering, or "" when it is fine / there is none.
static std::string gradeLutError(const ColorGrade& g) {
    if (g.lutPath.empty()) return {};
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    if (g_gradeLuts.get(g.lutPath)) return {};
    const std::string why = g_gradeLuts.errorFor(g.lutPath);
    return why.empty() ? std::string("the LUT file could not be loaded") : why;
}

static JsonApi::Object gradeStateToJs(JsonApi::Env env, xleth::grade::Level level, int id) {
    const ColorGrade* g = g_timeline->getColorGrade(level, id);
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("level",  JsonApi::String::New(env, xleth::grade::levelName(level)));
    o.Set("id",     JsonApi::Number::New(env, id));
    o.Set("exists", JsonApi::Boolean::New(env, g != nullptr));
    const ColorGrade value = g ? *g : ColorGrade{};
    o.Set("grade",     opaqueJsonToValue(env, xleth::grade::colorGradeToJson(value)));
    o.Set("isDefault", JsonApi::Boolean::New(env, value.isDefault()));
    o.Set("isNeutral", JsonApi::Boolean::New(env, value.isNeutral()));
    o.Set("lutError",  JsonApi::String::New(env, gradeLutError(value)));
    return o;
}

JsonApi::Value ColorGrade_Get(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!colorGradeReady(env)) return env.Undefined();
    xleth::grade::Level level; int id = 0;
    if (info.Length() < 1 || !parseGradeTarget(info[0], level, id)) {
        JsonApi::TypeError::New(env, "colorGrade_get({ level, id })").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    return gradeStateToJs(env, level, id);
}

// Every grade that is not the default, for the indicators and the stack view.
// A level with nothing graded is an empty list, so the renderer can tell "no
// grades" from "not asked".
JsonApi::Value ColorGrade_GetAll(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!colorGradeReady(env)) return env.Undefined();

    nlohmann::json out = nlohmann::json::object();
    auto entry = [](int id, const ColorGrade& g) {
        return nlohmann::json{
            {"id", id},
            {"grade", xleth::grade::colorGradeToJson(g)},
            {"active", g.isActive()},
        };
    };
    nlohmann::json sources = nlohmann::json::array();
    for (const SourceMedia* s : g_timeline->getAllSources())
        if (!s->colorGrade.isDefault()) sources.push_back(entry(s->id, s->colorGrade));
    nlohmann::json clips = nlohmann::json::array();
    for (const Clip* c : g_timeline->getAllClips())
        if (!c->colorGrade.isDefault()) clips.push_back(entry(c->id, c->colorGrade));
    nlohmann::json regions = nlohmann::json::array();
    for (const SampleRegion* r : g_timeline->getAllRegions())
        if (!r->colorGrade.isDefault()) regions.push_back(entry(r->id, r->colorGrade));
    nlohmann::json layers = nlohmann::json::array();
    for (const TrackInfo* t : g_timeline->getAllTracks())
        if (!t->colorGrade.isDefault()) layers.push_back(entry(t->id, t->colorGrade));

    out["sources"] = std::move(sources);
    out["clips"]   = std::move(clips);
    out["regions"] = std::move(regions);
    out["layers"]  = std::move(layers);
    const ColorGrade& master = g_timeline->getMasterColorGrade();
    out["master"]  = master.isDefault() ? nlohmann::json(nullptr) : entry(0, master);
    out["compare"] = g_gradeCompare.load(std::memory_order_acquire);
    return opaqueJsonToValue(env, out);
}

// Live write of a drag in progress. No undo entry: see ColorGradeEditSession.
JsonApi::Value ColorGrade_Preview(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!colorGradeReady(env)) return env.Undefined();
    xleth::grade::Level level; int id = 0;
    if (info.Length() < 2 || !parseGradeTarget(info[0], level, id) || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "colorGrade_preview({ level, id }, grade)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const ColorGrade grade = xleth::grade::colorGradeFromJson(valueToJson(info[1]));

    bool ok = false;
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        const ColorGrade* current = g_timeline->getColorGrade(level, id);
        if (current) {
            if (findColorGradeEdit(level, id) < 0)
                g_colorGradeEdits.push_back(ColorGradeEditSession{ level, id, *current });
            ok = g_timeline->setColorGrade(level, id, grade);
        }
    }
    if (ok) {
        publishColorGradeSnapshot();
        g_previewDirty = true;   // a paused preview redraws with the new look
    }
    return JsonApi::Boolean::New(env, ok);
}

JsonApi::Value ColorGrade_Cancel(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!colorGradeReady(env)) return env.Undefined();
    xleth::grade::Level level; int id = 0;
    if (info.Length() < 1 || !parseGradeTarget(info[0], level, id)) {
        JsonApi::TypeError::New(env, "colorGrade_cancel({ level, id })").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (restoreColorGradeEdit(level, id)) {
        publishColorGradeSnapshot();
        g_previewDirty = true;
    }
    return gradeStateToJs(env, level, id);
}

// The undo boundary. With a drag open on this target it rolls back to the
// value from before the drag and runs ONE command from there to `grade`;
// without one it is a plain undoable write (a typed value, a reset, Auto).
JsonApi::Value ColorGrade_Commit(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!colorGradeReady(env)) return env.Undefined();
    xleth::grade::Level level; int id = 0;
    if (info.Length() < 2 || !parseGradeTarget(info[0], level, id) || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "colorGrade_commit({ level, id }, grade, label?)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const ColorGrade grade = xleth::grade::colorGradeFromJson(valueToJson(info[1]));
    std::string label;
    if (info.Length() > 2 && info[2].IsString())
        label = info[2].As<JsonApi::String>().Utf8Value();

    BridgeCallLog log("colorGrade.commit");
    restoreColorGradeEdit(level, id);   // back to the pre-drag value, if a drag was open

    if (!g_timeline->getColorGrade(level, id)) {
        log.done("no such target");
        return gradeStateToJs(env, level, id);
    }

    std::vector<SetColorGradesCommand::Target> targets;
    targets.push_back(SetColorGradesCommand::Target{ level, id, grade });
    auto command = std::make_unique<SetColorGradesCommand>(std::move(targets), *g_timeline,
                                                           std::move(label));
    const int changed = command->changedCount();
    g_undoManager->execute(std::move(command), *g_timeline);
    // The post-mutation hook republishes; an unchanged commit that only rolled
    // a drag back did not go through it with anything to do, so publish here
    // as well. Cheap: an unchanged grade is reused, not re-baked.
    publishColorGradeSnapshot();
    g_previewDirty = true;
    log.done(changed ? "changed" : "unchanged");

    JsonApi::Object state = gradeStateToJs(env, level, id);
    state.Set("changed", JsonApi::Boolean::New(env, changed > 0));
    return state;
}

// Several grades, one undo step: bulk apply across sources, Auto over a
// selection, paste, reset. entries = [{ level, id, grade }].
JsonApi::Value ColorGrade_SetMany(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!colorGradeReady(env)) return env.Undefined();
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env, "colorGrade_setMany([{ level, id, grade }], label?)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    JsonApi::Array arr = info[0].As<JsonApi::Array>();
    std::string label;
    if (info.Length() > 1 && info[1].IsString())
        label = info[1].As<JsonApi::String>().Utf8Value();

    std::vector<SetColorGradesCommand::Target> targets;
    targets.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        JsonApi::Value v = arr.Get(i);
        xleth::grade::Level level; int id = 0;
        if (!parseGradeTarget(v, level, id)) {
            JsonApi::TypeError::New(env, "colorGrade_setMany: every entry needs { level, id, grade }")
                .ThrowAsJavaScriptException();
            return env.Undefined();
        }
        JsonApi::Object o = v.As<JsonApi::Object>();
        if (!o.Has("grade") || !o.Get("grade").IsObject()) {
            JsonApi::TypeError::New(env, "colorGrade_setMany: every entry needs { level, id, grade }")
                .ThrowAsJavaScriptException();
            return env.Undefined();
        }
        targets.push_back(SetColorGradesCommand::Target{
            level, id, xleth::grade::colorGradeFromJson(valueToJson(o.Get("grade"))) });
    }

    BridgeCallLog log("colorGrade.setMany");
    // A drag still open on any of these targets is superseded.
    for (const auto& t : targets) restoreColorGradeEdit(t.level, t.id);

    auto command = std::make_unique<SetColorGradesCommand>(std::move(targets), *g_timeline,
                                                           std::move(label));
    const int changed = command->changedCount();
    g_undoManager->execute(std::move(command), *g_timeline);
    publishColorGradeSnapshot();
    g_previewDirty = true;
    log.done(std::to_string(changed) + " changed");

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("changed", JsonApi::Number::New(env, changed));
    return out;
}

void ColorGrade_SetCompare(const JsonApi::CallbackInfo& info)
{
    if (info.Length() < 1 || !info[0].IsBoolean()) return;
    g_gradeCompare.store(info[0].As<JsonApi::Boolean>().Value(), std::memory_order_release);
    g_previewDirty = true;   // a paused preview has to redraw to show the change
}

JsonApi::Value ColorGrade_CheckLut(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    JsonApi::Object out = JsonApi::Object::New(env);
    if (info.Length() < 1 || !info[0].IsString()) {
        out.Set("ok", JsonApi::Boolean::New(env, false));
        out.Set("error", JsonApi::String::New(env, "no file given"));
        return out;
    }
    const std::string path = info[0].As<JsonApi::String>().Utf8Value();
    std::shared_ptr<const xleth::grade::Lut3D> lut;
    std::string error;
    {
        // Through the library, so the file is read once and a file that has
        // been replaced on disk is picked up by this explicit check.
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_gradeLuts.forget(path);
        lut = g_gradeLuts.get(path);
        if (!lut) error = g_gradeLuts.errorFor(path);
    }
    out.Set("ok", JsonApi::Boolean::New(env, lut != nullptr));
    if (lut) {
        out.Set("size",  JsonApi::Number::New(env, lut->size));
        out.Set("title", JsonApi::String::New(env, lut->title));
    } else {
        out.Set("error", JsonApi::String::New(env, error.empty() ? "could not read the file" : error));
    }
    return out;
}

// ── Auto: analysis ───────────────────────────────────────────────────────────
// One span of one source to look at, and the grade that sits ABOVE the level
// being analysed (so Auto corrects what that level actually receives).
struct GradeAnalysisSpan {
    int         sourceId = 0;
    std::string filePath;
    double      startSec = 0.0;
    double      endSec   = 0.0;     // <= startSec: to the end of the file
    std::shared_ptr<const xleth::grade::BakedGrade> upstream;   // nullptr = none
};

static void accumulateGradeSpan(const GradeAnalysisSpan& span, int frames,
                                xleth::grade::GradeAnalysis& out, std::string& error)
{
    xleth::grade::sampleSourceFrames(span.filePath, span.startSec, span.endSec,
        frames, /*maxWidth=*/192, /*maxHeight=*/108,
        [&](const xleth::grade::SampledFrame& f) {
            if (!span.upstream) {
                out.addFrame(f.rgb.data(), f.width, f.height, f.width * 3, 3, 0, 1, 2);
                return;
            }
            // Through the grade above this level, on the CPU reference.
            std::vector<uint8_t> graded(f.rgb.size());
            const size_t n = static_cast<size_t>(f.width) * f.height;
            for (size_t i = 0; i < n; ++i) {
                float c[3] = { f.rgb[i * 3] / 255.0f, f.rgb[i * 3 + 1] / 255.0f, f.rgb[i * 3 + 2] / 255.0f };
                xleth::grade::applyBakedGrade(*span.upstream, c);
                graded[i * 3]     = static_cast<uint8_t>(std::lround(c[0] * 255.0f));
                graded[i * 3 + 1] = static_cast<uint8_t>(std::lround(c[1] * 255.0f));
                graded[i * 3 + 2] = static_cast<uint8_t>(std::lround(c[2] * 255.0f));
            }
            out.addFrame(graded.data(), f.width, f.height, f.width * 3, 3, 0, 1, 2);
        },
        error);
}

// colorGrade_analyze(target, { refresh? }) -> { ok, analysis, auto, error }
//
// What Auto looks at, by level:
//   source  the whole source file
//   clip    the clip's region of its source, through the Source grade
//   region  the region of its source, through the Source grade
//   layer   every source the track plays (clips and patterns), each through
//           its Source grade
//   master  every video source in the project, each through its Source grade
// Always whole spans, many frames, one set of statistics: one steady grade.
JsonApi::Value ColorGrade_Analyze(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!colorGradeReady(env)) return env.Undefined();
    xleth::grade::Level level; int id = 0;
    if (info.Length() < 1 || !parseGradeTarget(info[0], level, id)) {
        JsonApi::TypeError::New(env, "colorGrade_analyze({ level, id }, opts?)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    bool refresh = false;
    if (info.Length() > 1 && info[1].IsObject()) {
        JsonApi::Object opts = info[1].As<JsonApi::Object>();
        if (opts.Has("refresh") && opts.Get("refresh").IsBoolean())
            refresh = opts.Get("refresh").As<JsonApi::Boolean>().Value();
    }
    BridgeCallLog log("colorGrade.analyze");

    using xleth::grade::Level;
    auto fail = [&](const std::string& why) {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("ok", JsonApi::Boolean::New(env, false));
        o.Set("error", JsonApi::String::New(env, why));
        log.done(why.c_str());
        return o;
    };

    // The Source grade a span is seen through. Baked here, on the RPC thread,
    // from the timeline's current value (which includes a drag in progress).
    auto sourceGradeFor = [&](const SourceMedia& s) -> std::shared_ptr<const xleth::grade::BakedGrade> {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        return xleth::grade::bakeColorGrade(s.colorGrade, &g_gradeLuts);
    };
    auto spanForRegion = [&](const SampleRegion& r, GradeAnalysisSpan& span) -> bool {
        const SourceMedia* s = g_timeline->getSource(r.sourceId);
        if (!s || !s->hasVideo || s->filePath.empty()) return false;
        span.sourceId = s->id;
        span.filePath = s->filePath;
        span.startSec = r.startTime;
        span.endSec   = r.endTime;
        span.upstream = sourceGradeFor(*s);
        return true;
    };

    xleth::grade::GradeAnalysis analysis;
    std::string error;

    if (level == Level::Source) {
        const SourceMedia* s = g_timeline->getSource(id);
        if (!s) return fail("no such source");
        if (!s->hasVideo || s->filePath.empty()) return fail("this source has no picture");
        auto cached = g_gradeAnalysisBySource.find(id);
        if (!refresh && cached != g_gradeAnalysisBySource.end()
            && cached->second.filePath == s->filePath) {
            analysis = cached->second.analysis;
        } else {
            GradeAnalysisSpan span;
            span.sourceId = s->id;
            span.filePath = s->filePath;
            accumulateGradeSpan(span, /*frames=*/24, analysis, error);
            if (!analysis.empty())
                g_gradeAnalysisBySource[id] = CachedGradeAnalysis{ s->filePath, analysis };
        }
    } else if (level == Level::Clip || level == Level::Region) {
        const SampleRegion* r = nullptr;
        if (level == Level::Clip) {
            const Clip* c = g_timeline->getClip(id);
            if (!c) return fail("no such clip");
            r = g_timeline->getRegion(c->regionId);
        } else {
            r = g_timeline->getRegion(id);
        }
        if (!r) return fail("no such region");
        GradeAnalysisSpan span;
        if (!spanForRegion(*r, span)) return fail("this region has no picture");
        accumulateGradeSpan(span, /*frames=*/12, analysis, error);
    } else {
        // Layer: the regions this track plays. Master: every video source.
        std::vector<GradeAnalysisSpan> spans;
        if (level == Level::Layer) {
            if (!g_timeline->getTrack(id)) return fail("no such track");
            std::vector<int> regionIds;
            auto addRegion = [&](int regionId) {
                if (std::find(regionIds.begin(), regionIds.end(), regionId) == regionIds.end())
                    regionIds.push_back(regionId);
            };
            for (const Clip* c : g_timeline->getClipsOnTrack(id)) addRegion(c->regionId);
            for (const PatternBlock* b : g_timeline->getPatternBlocksOnTrack(id))
                if (const Pattern* p = g_timeline->getPattern(b->patternId)) addRegion(p->regionId);
            std::sort(regionIds.begin(), regionIds.end());   // a fixed order: a fixed result
            for (int regionId : regionIds) {
                const SampleRegion* r = g_timeline->getRegion(regionId);
                GradeAnalysisSpan span;
                if (r && spanForRegion(*r, span)) spans.push_back(std::move(span));
            }
        } else {
            for (const SourceMedia* s : g_timeline->getAllSources()) {
                if (!s->hasVideo || s->filePath.empty()) continue;
                GradeAnalysisSpan span;
                span.sourceId = s->id;
                span.filePath = s->filePath;
                span.upstream = sourceGradeFor(*s);
                spans.push_back(std::move(span));
            }
        }
        if (spans.empty()) return fail("nothing with a picture to analyse here");
        // Keep the wait bounded on a big project: at most 16 spans, and fewer
        // frames from each as there are more of them.
        if (spans.size() > 16) spans.resize(16);
        const int framesEach = std::max(4, 48 / static_cast<int>(spans.size()));
        for (const auto& span : spans) {
            std::string spanError;
            accumulateGradeSpan(span, framesEach, analysis, spanError);
            if (error.empty()) error = spanError;
        }
    }

    if (analysis.empty())
        return fail(error.empty() ? "no frame could be analysed" : error);

    const ColorGrade proposal = xleth::grade::autoGradeFromAnalysis(analysis);
    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("ok", JsonApi::Boolean::New(env, true));
    out.Set("analysis", opaqueJsonToValue(env, xleth::grade::gradeAnalysisToJson(analysis)));
    out.Set("auto", opaqueJsonToValue(env, xleth::grade::colorGradeToJson(proposal)));
    log.done("ok");
    return out;
}

JsonApi::Value Timeline_GetPreviewEffectsBypass(const JsonApi::CallbackInfo& info)
{
    return JsonApi::Boolean::New(info.Env(), g_previewEffectsBypass);
}

void Timeline_SetPreviewEffectsBypass(const JsonApi::CallbackInfo& info)
{
    if (info.Length() < 1 || !info[0].IsBoolean()) return;
    g_previewEffectsBypass = info[0].As<JsonApi::Boolean>().Value();
    if (g_previewCompositor)
        g_previewCompositor->setEffectsBypass(g_previewEffectsBypass);
    g_previewDirty = true;
    std::fprintf(stderr, "[Preview] Effects bypass: %s\n",
                 g_previewEffectsBypass ? "ON" : "OFF");
}

JsonApi::Value Timeline_GetPreviewPosterMode(const JsonApi::CallbackInfo& info)
{
    return JsonApi::Boolean::New(info.Env(), g_previewPosterMode);
}

void Timeline_SetPreviewPosterMode(const JsonApi::CallbackInfo& info)
{
    if (info.Length() < 1 || !info[0].IsBoolean()) return;
    g_previewPosterMode = info[0].As<JsonApi::Boolean>().Value();
    // Poster mode only changes which frame collectRequests picks for grid cells;
    // no compositor re-init needed. Force a re-render so a stopped preview
    // reflects the change immediately.
    g_previewDirty = true;
    std::fprintf(stderr, "[Preview] Poster mode: %s\n",
                 g_previewPosterMode ? "ON" : "OFF");

    // ── Warm-on-toggle (Option B) ────────────────────────────────────────────
    // Turning poster ON: start warming the one-poster-per-source cache in the
    // background now, so the next Play is instant (or shows only a short overlay
    // for whatever is still building). Guarded on !active so we never clobber an
    // in-flight run. Turning poster OFF: release any video hold and abandon the
    // run — live preview resumes immediately.
    if (g_previewPosterMode) {
        if (!g_posterPrepassActive.load(std::memory_order_relaxed))
            buildPosterPrepass();
    } else {
        g_previewPauseForPosterLoad.store(false);
        g_posterPrepassActive.store(false, std::memory_order_relaxed);
        std::lock_guard<std::mutex> pk(g_posterPrepassMtx);
        g_posterPrepassPending.clear();
    }
}

JsonApi::Value Timeline_GetPreviewProxyHeight(const JsonApi::CallbackInfo& info)
{
    return JsonApi::Number::New(info.Env(), g_previewProxyTargetHeight);
}

void Timeline_SetPreviewProxyHeight(const JsonApi::CallbackInfo& info)
{
    if (info.Length() < 1 || !info[0].IsNumber()) return;
    int h = info[0].As<JsonApi::Number>().Int32Value();
    // Only 480 / 720 are meaningful preview targets; clamp anything else to 720.
    if (h != 480 && h != 720) h = 720;
    if (h == g_previewProxyTargetHeight) return;

    // Engage each source's proxy at the new size, or start building it: here, since
    // the video tick's self-heal only runs during live playback. Until it is ready a
    // source keeps the proxy it has. The old-height files stay on disk and are reused
    // if the user switches back.
    {
        std::lock_guard<std::recursive_mutex> lk(syncEventsMutex);
        g_previewProxyTargetHeight = h;
        g_sourcePreviewEnqueued.clear();
        if (g_timeline)
            for (const SourceMedia* src : g_timeline->getAllSources())
                maybeEnqueueSourcePreviewProxy(src->id);
    }
    g_previewDirty = true;
    std::fprintf(stderr, "[Preview] Preview proxy target height: %dp\n",
                 g_previewProxyTargetHeight);
}

// ── Visual Effect Chain ───────────────────────────────────────────────────────

// Helper: serialise chain → JsonApi::Array (shared by trackToJs and Timeline_GetVisualEffectChain)
static JsonApi::Array visualChainToJs(JsonApi::Env env, const std::vector<VisualEffect>& chain)
{
    JsonApi::Array arr = JsonApi::Array::New(env, chain.size());
    for (size_t i = 0; i < chain.size(); ++i) {
        const VisualEffect& fx = chain[i];
        JsonApi::Object fxObj = JsonApi::Object::New(env);
        fxObj.Set("type",     JsonApi::Number::New(env, static_cast<int>(fx.type)));
        fxObj.Set("uid",      JsonApi::Number::New(env, fx.uid));
        fxObj.Set("bypassed", JsonApi::Boolean::New(env, fx.bypassed));
        JsonApi::Array paramsArr = JsonApi::Array::New(env, 16);
        for (int pi = 0; pi < 16; ++pi)
            paramsArr.Set(static_cast<uint32_t>(pi), JsonApi::Number::New(env, fx.params[pi]));
        fxObj.Set("params", paramsArr);
        arr.Set(static_cast<uint32_t>(i), fxObj);
    }
    return arr;
}

// timeline_addVisualEffect(trackId, effectType) → number (new effect index)
JsonApi::Value Timeline_AddVisualEffect(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_addVisualEffect(trackId: number, effectType: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int trackId    = info[0].As<JsonApi::Number>().Int32Value();
    int effectType = info[1].As<JsonApi::Number>().Int32Value();
    // Keep this upper bound in lockstep with VisualEffect::Type (TimelineTypes.h).
    // A stale bound here fails as a RangeError that the UI's optional-chaining
    // bridge swallows silently, so the effect just never appears.
    if (effectType < 0 || effectType > 8) {
        JsonApi::RangeError::New(env, "effectType must be 0-8").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.addVisualEffect");
    // Bug 1 fix: syncEventsMutex now also guards visualEffectChain
    // mutation, matching the pattern already used by grid-layout/
    // fullscreen-layer bridge functions above (Timeline_SetGridLayout et
    // al.) — the video thread's FrameCollector copies this same track's
    // chain under the same lock every tick (see FrameCollector.cpp).
    auto* cmd = new AddVisualEffectCommand(trackId,
        static_cast<VisualEffect::Type>(effectType));
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(std::unique_ptr<Command>(cmd), *g_timeline);
    }
    g_previewDirty = true;
    int idx = cmd->getAddedIndex();
    log.done(std::to_string(idx));
    return JsonApi::Number::New(env, idx);
}

// timeline_removeVisualEffect(trackId, effectIndex)
void Timeline_RemoveVisualEffect(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_removeVisualEffect(trackId: number, effectIndex: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId     = info[0].As<JsonApi::Number>().Int32Value();
    int effectIndex = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.removeVisualEffect");
    {
        // Bug 1 fix: see Timeline_AddVisualEffect above.
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<RemoveVisualEffectCommand>(trackId, effectIndex, *g_timeline),
            *g_timeline);
    }
    g_previewDirty = true;
    log.done();
}

// timeline_reorderVisualEffect(trackId, fromIndex, toIndex)
void Timeline_ReorderVisualEffect(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_reorderVisualEffect(trackId, fromIndex, toIndex)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId   = info[0].As<JsonApi::Number>().Int32Value();
    int fromIndex = info[1].As<JsonApi::Number>().Int32Value();
    int toIndex   = info[2].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.reorderVisualEffect");
    {
        // Bug 1 fix: see Timeline_AddVisualEffect above.
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<ReorderVisualEffectCommand>(trackId, fromIndex, toIndex),
            *g_timeline);
    }
    g_previewDirty = true;
    log.done();
}

// timeline_setTrackVisualEffectChainOrder(trackId, newOrder[])
void Timeline_SetTrackVisualEffectChainOrder(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_setTrackVisualEffectChainOrder(trackId, newOrder[])")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    JsonApi::Array arr = info[1].As<JsonApi::Array>();
    std::vector<int> newOrder;
    newOrder.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        JsonApi::Value val = arr[i];
        if (!val.IsNumber()) {
            JsonApi::TypeError::New(env, "newOrder must be an array of numbers")
                .ThrowAsJavaScriptException();
            return;
        }
        newOrder.push_back(val.As<JsonApi::Number>().Int32Value());
    }
    BridgeCallLog log("timeline.setTrackVisualEffectChainOrder");
    {
        // Bug 1 fix: see Timeline_AddVisualEffect above.
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<SetTrackVfxChainOrderCommand>(trackId, newOrder, *g_timeline),
            *g_timeline);
    }
    g_previewDirty = true;
    log.done();
}

// timeline_setVisualEffectParam(trackId, effectIndex, paramIndex, value)
void Timeline_SetVisualEffectParam(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 4 || !info[0].IsNumber() || !info[1].IsNumber()
                          || !info[2].IsNumber() || !info[3].IsNumber()) {
        JsonApi::TypeError::New(env,
            "timeline_setVisualEffectParam(trackId, effectIndex, paramIndex, value)")
            .ThrowAsJavaScriptException();
        return;
    }
    int   trackId     = info[0].As<JsonApi::Number>().Int32Value();
    int   effectIndex = info[1].As<JsonApi::Number>().Int32Value();
    int   paramIndex  = info[2].As<JsonApi::Number>().Int32Value();
    float value       = info[3].As<JsonApi::Number>().FloatValue();
    BridgeCallLog log("timeline.setVisualEffectParam");
    {
        // Bug 1 fix: see Timeline_AddVisualEffect above.
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<SetVisualEffectParamCommand>(trackId, effectIndex,
                                                         paramIndex, value, *g_timeline),
            *g_timeline);
    }
    g_previewDirty = true;
    log.done();
}

// timeline_setVisualEffectBypassed(trackId, effectIndex, bypassed)
void Timeline_SetVisualEffectBypassed(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsBoolean()) {
        JsonApi::TypeError::New(env,
            "timeline_setVisualEffectBypassed(trackId, effectIndex, bypassed)")
            .ThrowAsJavaScriptException();
        return;
    }
    int  trackId     = info[0].As<JsonApi::Number>().Int32Value();
    int  effectIndex = info[1].As<JsonApi::Number>().Int32Value();
    bool bypassed    = info[2].As<JsonApi::Boolean>().Value();
    BridgeCallLog log("timeline.setVisualEffectBypassed");
    {
        // Bug 1 fix: see Timeline_AddVisualEffect above.
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<SetVisualEffectBypassedCommand>(trackId, effectIndex,
                                                            bypassed, *g_timeline),
            *g_timeline);
    }
    g_previewDirty = true;
    log.done();
}

// timeline_setVisualEffectChainPreviewMuted(trackId, muted)
// Preview-only whole-chain mute for the chroma-key eyedropper. Deliberately
// bypasses UndoManager (no undo entry) and Timeline's serialized chain state
// (no save/load effect, no export effect — see Timeline::
// setVisualEffectChainPreviewMuted and FrameCollector's applyPreviewEffectMute).
// Replaces the eyedropper's old per-effect setVisualEffectBypassed loop, which
// left an undoable mute/unmute pair in the stack for every effect on every pick.
void Timeline_SetVisualEffectChainPreviewMuted(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsBoolean()) {
        JsonApi::TypeError::New(env,
            "timeline_setVisualEffectChainPreviewMuted(trackId, muted)")
            .ThrowAsJavaScriptException();
        return;
    }
    int  trackId = info[0].As<JsonApi::Number>().Int32Value();
    bool muted   = info[1].As<JsonApi::Boolean>().Value();
    BridgeCallLog log("timeline.setVisualEffectChainPreviewMuted");
    {
        // Same locking discipline as every other visual-effect-chain mutator:
        // see Timeline_AddVisualEffect above and the FrameCollector.h note on
        // CellFrameRequest::visualChain — collectRequests reads chain state
        // (and now this flag) under this same lock in the preview tick loop.
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_timeline->setVisualEffectChainPreviewMuted(trackId, muted);
    }
    g_previewDirty = true;
    log.done();
}

// timeline_getVisualEffectChain(trackId) → array of {type, bypassed, params[]}
JsonApi::Value Timeline_GetVisualEffectChain(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_getVisualEffectChain(trackId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const auto* chain = g_timeline->getVisualEffectChain(trackId);
    if (!chain) return JsonApi::Array::New(env, 0);
    return visualChainToJs(env, *chain);
}

// timeline_autoTrimClip(clipId, thresholdDb) →
//   { success, trimmed, newOffset?, newDuration?, reason? }
// Detects the silence this clip plays first — measured over the clip's own
// source window, from whichever end of it plays first — and removes it: the
// window loses that much, and the duration shrinks to match.
// The clip's timeline position is NOT touched — audible content now begins at
// the clip's left edge.
JsonApi::Value Timeline_AutoTrimClip(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager || !sampleBank || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_autoTrimClip(clipId: number, thresholdDb: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    int   clipId      = info[0].As<JsonApi::Number>().Int32Value();
    float thresholdDb = static_cast<float>(info[1].As<JsonApi::Number>().DoubleValue());
    BridgeCallLog log("timeline.autoTrimClip");

    auto makeFailure = [&](const char* reason) {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, false));
        o.Set("reason",  JsonApi::String::New(env, reason));
        log.done(reason);
        return o;
    };

    const Clip* clip = g_timeline->getClip(clipId);
    if (!clip)                     return makeFailure("clip not found");
    const int sampleId = audioEngine->getMixEngine().getSampleIdForRegion(clip->regionId);
    if (sampleId < 0)              return makeFailure("sample not loaded");

    // The silence that matters is the silence THIS CLIP plays first, so it is
    // measured over the clip's own source window — where it starts in the
    // sample (syllable start + regionOffset, exactly as
    // MixEngine::buildClipCacheKey places it) and how much source it consumes
    // (duration / stretchRatio). Measuring from sample 0 and adding the result
    // to regionOffset trimmed an already-trimmed clip a second time, and cut
    // into any clip that started past the sample's opening silence (the right
    // half of a split, a syllable clip, a clip trimmed by hand).
    const double bpm        = audioEngine->getTransport().getBPM();
    const double bufferRate = sampleBank->getSampleBufferRate(sampleId);
    if (!(bpm > 0.0) || !(bufferRate > 0.0)) return makeFailure("invalid sample");

    double windowStartSec = xleth::anchoring::ticksToSeconds(
        std::max<int64_t>(0, clip->regionOffset.ticks), bpm);
    if (clip->syllableIndex >= 0) {
        const SampleRegion* region = g_timeline->getRegion(clip->regionId);
        if (region && clip->syllableIndex < static_cast<int>(region->syllables.size()))
            windowStartSec += region->syllables[static_cast<size_t>(clip->syllableIndex)].startTime;
    }
    const double windowLengthSec =
        xleth::anchoring::ticksToSeconds(clip->duration.ticks, bpm)
        / xleth::anchoring::effectiveStretchRatio(clip->stretchRatio);

    const int64_t windowStart  = static_cast<int64_t>(std::floor(windowStartSec * bufferRate));
    const int64_t windowLength = static_cast<int64_t>(std::llround(windowLengthSec * bufferRate));

    // A reversed clip plays its window backwards: what it plays first is the
    // END of the window, so that is the end the silence is counted from.
    const bool reversed = clip->reversed;
    int64_t silenceSamples = sampleBank->countEdgeSilence(
        sampleId, thresholdDb, windowStart, windowLength, reversed);
    if (silenceSamples < 0)        return makeFailure("invalid sample");

    // Samples → ticks at the buffer's own rate.
    int64_t silenceTicks = 0;
    if (silenceSamples > 0) {
        // AV_ROUND_ZERO keeps the truncation of the old double expression, so
        // the trim never eats a partial tick of audio.
        silenceTicks = RenderClock::sampleToPPQ(
            silenceSamples, static_cast<int>(std::llround(bufferRate)), bpm, AV_ROUND_ZERO);
    }

    if (silenceTicks <= 0) {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, true));
        o.Set("trimmed", JsonApi::Number::New(env, 0));
        log.done("trimmed=0");
        return o;
    }

    // silenceTicks came from a sample count, so it is a SOURCE-domain length. The
    // regionOffset advances by that, but the duration is TIMELINE-domain: skipping
    // silenceTicks of source removes silenceTicks * stretchRatio of timeline, so a
    // stretched clip must shrink by the scaled amount to leave its audible content
    // ending where it did (see model/ClipSourceAnchor.h). Equal at unity ratio.
    int64_t durationTrimTicks =
        xleth::anchoring::timelineTicksForSourceTicks(silenceTicks, clip->stretchRatio);

    // Clamp so at least a minimal audible tail remains (1/32 note ≈ 120 ticks).
    constexpr int64_t kMinClipTicks = 120;
    if (durationTrimTicks >= clip->duration.ticks - kMinClipTicks) {
        durationTrimTicks = std::max<int64_t>(0, clip->duration.ticks - kMinClipTicks);
        silenceTicks = xleth::anchoring::sourceTicksForTimelineTicks(
            durationTrimTicks, clip->stretchRatio);
    }

    std::cout << "[AutoTrim] clipId=" << clipId
              << " silence=" << silenceSamples << " samples ("
              << silenceTicks << " source ticks, "
              << durationTrimTicks << " timeline ticks at "
              << clip->stretchRatio << "x)\n" << std::flush;

    // Forward clip: the window's start moves past the silence. Reversed clip:
    // the silence is at the window's end, so the window only gets shorter.
    g_undoManager->execute(
        std::make_unique<AutoTrimClipCommand>(clipId, reversed ? 0 : silenceTicks, durationTrimTicks),
        *g_timeline);
    if (audioEngine) audioEngine->getMixEngine().invalidateClipCache(clipId, "autoTrimClip");

    // Re-read clip state for return payload.
    const Clip* updated = g_timeline->getClip(clipId);
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("success",     JsonApi::Boolean::New(env, true));
    o.Set("trimmed",     JsonApi::Number::New(env, static_cast<double>(silenceTicks)));
    if (updated) {
        o.Set("newOffset",   JsonApi::Number::New(env, static_cast<double>(updated->regionOffset.ticks)));
        o.Set("newDuration", JsonApi::Number::New(env, static_cast<double>(updated->duration.ticks)));
        // Post-state, so the renderer splices this one clip in.
        o.Set("clip", clipToJs(env, *updated));
    }
    log.done("trimmed=" + std::to_string(silenceTicks));
    return o;
}

// timeline_addRegion({ sourceId?, name, label?, startTime?, endTime?, audioFilePath? }) → id
JsonApi::Value Timeline_AddRegion(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_addRegion({ name, label?, sourceId?, startTime?, endTime?, audioFilePath? })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.addRegion");

    SampleRegion region = jsToRegion(info[0].As<JsonApi::Object>());
    g_undoManager->execute(std::make_unique<AddRegionCommand>(region), *g_timeline);

    auto regions = g_timeline->getAllRegions();
    int newId = regions.empty() ? -1 : regions.back()->id;
    log.done(std::to_string(newId));
    return JsonApi::Number::New(env, newId);
}

// timeline_modifyRegion(id, { name?, label?, startTime?, endTime?, ... })
void Timeline_ModifyRegion(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_modifyRegion(id: number, region: object)")
            .ThrowAsJavaScriptException();
        return;
    }
    int id = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.modifyRegion");

    // Snapshot the region's trim range before executing so we can detect
    // whether a proxy-invalidating change occurred (startTime/endTime).
    double oldStartTime = 0.0, oldEndTime = 0.0;
    bool hadRegion = false;
    if (const SampleRegion* prev = g_timeline->getRegion(id)) {
        oldStartTime = prev->startTime;
        oldEndTime   = prev->endTime;
        hadRegion    = true;
    }

    // Patch semantics: start from the stored region so unparsed fields survive.
    SampleRegion newState = jsToRegion(info[1].As<JsonApi::Object>(),
                                       g_timeline->getRegion(id));
    g_undoManager->execute(
        std::make_unique<ModifyRegionCommand>(id, newState, *g_timeline),
        *g_timeline);
    // The patch can carry slot (sampler) settings. Rebuild this region's
    // samplers if it did; a rename or a label change rebuilds nothing.
    refreshStaleSamplers();

    // If the quote's trim window changed, any existing proxy no longer maps
    // to the right source range — invalidate it and, if the region is still
    // referenced by a clip on a non-Chorus/non-Crash cell, schedule a fresh
    // transcode with the new bounds.
    if (hadRegion) {
        const SampleRegion* now = g_timeline->getRegion(id);
        if (now && (now->startTime != oldStartTime || now->endTime != oldEndTime)) {
            invalidateRegionProxy(id);
            // NOTE: invalidateRegionProxy releases syncEventsMutex before
            // returning — safe to call maybeEnqueueRegionProxy after.
            // maybeEnqueueRegionProxy does NOT take syncEventsMutex today
            // (reads region data lock-free, delegates to ProxyManager which
            // has its own internal mutex). If that ever changes, this
            // ordering will deadlock — keep the two calls sequential and
            // unlocked, or refactor into one helper that takes the lock
            // exactly once.
            const GridLayout& gl = g_timeline->getGridLayout();
            std::unordered_set<int> fullscreenTracks;
            for (const auto& fl : gl.fullscreenLayers) {
                if (fl.trackId >= 0 && !fl.hasBox) fullscreenTracks.insert(fl.trackId);
            }
            for (const Clip* c : g_timeline->getAllClips()) {
                if (!c || c->regionId != id) continue;
                // Skip clips on tracks referenced by any fullscreen layer —
                // those tracks always stream the original, never the proxy.
                if (fullscreenTracks.count(c->trackId)) continue;
                maybeEnqueueRegionProxy(id, c->trackId);
                break;  // dedup in ProxyManager; one trigger is enough
            }
        }
    }

    log.done();
}

// timeline_setSyllables(id, syllables[]) — undoable
void Timeline_SetSyllables(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_setSyllables(id: number, syllables: array)")
            .ThrowAsJavaScriptException();
        return;
    }
    int id = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.setSyllables");

    JsonApi::Array arr = info[1].As<JsonApi::Array>();
    std::vector<SampleRegion::Syllable> syllables;
    syllables.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        if (arr.Get(i).IsObject())
            syllables.push_back(jsToSyllable(arr.Get(i).As<JsonApi::Object>()));
    }

    g_undoManager->execute(
        std::make_unique<SetSyllablesCommand>(id, std::move(syllables), *g_timeline),
        *g_timeline);
    // A processed clip renders from its syllable's start; unmoved ones keep their buffer.
    refreshAllClipCaches();
    log.done(std::to_string(arr.Length()));
}

// timeline_getSyllables(id) → syllables[]
JsonApi::Value Timeline_GetSyllables(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_getSyllables(id: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int id = info[0].As<JsonApi::Number>().Int32Value();

    const SampleRegion* r = g_timeline->getRegion(id);
    if (!r) return JsonApi::Array::New(env, 0);

    JsonApi::Array arr = JsonApi::Array::New(env, r->syllables.size());
    for (size_t i = 0; i < r->syllables.size(); ++i)
        arr.Set((uint32_t)i, syllableToJs(env, r->syllables[i]));
    return arr;
}

// timeline_removeRegion(id)
void Timeline_RemoveRegion(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_removeRegion(id: number)").ThrowAsJavaScriptException();
        return;
    }
    int id = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.removeRegion");
    // Same as removeTrack: only drags whose clip uses the region going away.
    for (auto it = g_clipControlEdits.begin(); it != g_clipControlEdits.end(); ) {
        const Clip* editedClip = g_timeline->getClip(it->second.clipId);
        if (!editedClip || editedClip->regionId == id) {
            restoreClipControlEditSession(it->second);
            it = g_clipControlEdits.erase(it);
        } else {
            ++it;
        }
    }
    g_undoManager->execute(std::make_unique<RemoveRegionCommand>(id, *g_timeline), *g_timeline);
    // Drop the samplers that played it (playback and preview); they used to
    // keep sounding from their own PCM copy. Undo rebuilds them.
    refreshStaleSamplers();
    log.done();
}

// ─────────────────────────────────────────────────────────────────────────────
// Phase 1 — Undo / Redo
// ─────────────────────────────────────────────────────────────────────────────

JsonApi::Value Undo_Undo(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_undoManager || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("undo.undo");
    restoreAndClearClipControlEdit();
    restoreAndClearColorGradeEdits();
    bool ok;
    {
        // Undo may touch GridLayout (grid-slot/chorus/crash/preview-fps commands) —
        // hold syncEventsMutex so the video thread sees consistent state.
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        ok = g_undoManager->undo(*g_timeline);
    }
    // Sync transport BPM in case a SetBPMCommand was undone
    if (ok && audioEngine)
        audioEngine->getTransport().setBPM(g_timeline->getBPM());
    // Re-sync the loop trap in case a SetLoopRegionCommand (or BPM change) was undone.
    if (ok) syncTransportLoopFromTimeline();
    // Patterns may have been restored/mutated — rebuild samplers to stay in sync.
    if (ok) rebuildAllSamplers();
    if (ok) refreshAllClipCaches();
    // Routing commands (routes, sends, sidechain) may have been undone: re-sync
    // the sidechain key buses and the live latency snapshot. Idempotent.
    if (ok && isInitialised()) audioEngine->refreshLivePresentationLatency();
    log.done(ok ? "true" : "false (nothing to undo)");
    return JsonApi::Boolean::New(env, ok);
}

JsonApi::Value Undo_Redo(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_undoManager || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("undo.redo");
    restoreAndClearClipControlEdit();
    restoreAndClearColorGradeEdits();
    bool ok;
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        ok = g_undoManager->redo(*g_timeline);
    }
    if (ok && audioEngine)
        audioEngine->getTransport().setBPM(g_timeline->getBPM());
    if (ok) syncTransportLoopFromTimeline();
    if (ok) rebuildAllSamplers();
    if (ok) refreshAllClipCaches();
    if (ok && isInitialised()) audioEngine->refreshLivePresentationLatency();
    log.done(ok ? "true" : "false (nothing to redo)");
    return JsonApi::Boolean::New(env, ok);
}

// undo_beginGroup(label?) → token
// Everything recorded until the matching undo_endGroup(token) becomes ONE undo
// entry. For gestures that take several calls (a bulk pitch shift, a bulk
// delete of pattern blocks): one Ctrl+Z reverses the gesture, and a gesture
// larger than the history cap can still be undone in full. See
// UndoManager::beginGroup for why an abandoned group cannot stay open.
JsonApi::Value Undo_BeginGroup(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_undoManager) return JsonApi::Number::New(env, 0);
    std::string label;
    if (info.Length() > 0 && info[0].IsString())
        label = info[0].As<JsonApi::String>().Utf8Value();
    return JsonApi::Number::New(env, g_undoManager->beginGroup(std::move(label)));
}

// undo_setGesture(active) → undefined
// The pointer went down (true) or up (false) anywhere in the app. One press is one
// undo entry for whatever live control it drags. See UndoManager, "Live edits".
JsonApi::Value Undo_SetGesture(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (g_undoManager && info.Length() > 0 && info[0].IsBoolean())
        g_undoManager->setGesture(info[0].As<JsonApi::Boolean>().Value());
    return env.Undefined();
}

// undo_endGroup(token) → bool  (false: that group was already closed)
JsonApi::Value Undo_EndGroup(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_undoManager || info.Length() < 1 || !info[0].IsNumber())
        return JsonApi::Boolean::New(env, false);
    const int token = info[0].As<JsonApi::Number>().Int32Value();
    return JsonApi::Boolean::New(env, g_undoManager->endGroup(token));
}

JsonApi::Value Undo_CanUndo(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_undoManager) return JsonApi::Boolean::New(env, false);
    return JsonApi::Boolean::New(env, g_undoManager->canUndo());
}

JsonApi::Value Undo_CanRedo(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_undoManager) return JsonApi::Boolean::New(env, false);
    return JsonApi::Boolean::New(env, g_undoManager->canRedo());
}

JsonApi::Value Undo_GetUndoDescription(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_undoManager) return JsonApi::String::New(env, "");
    return JsonApi::String::New(env, g_undoManager->getUndoDescription());
}

JsonApi::Value Undo_GetRedoDescription(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_undoManager) return JsonApi::String::New(env, "");
    return JsonApi::String::New(env, g_undoManager->getRedoDescription());
}

// ─────────────────────────────────────────────────────────────────────────────
// Phase 1 — Audio (MixEngine)
// ─────────────────────────────────────────────────────────────────────────────

// audio_mapRegionToSample(regionId, sampleBankId) — links a Timeline region to
// a SampleBank slot so MixEngine can play timeline clips.
void Audio_MapRegionToSample(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_mapRegionToSample(regionId: number, sampleBankId: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    int regionId    = info[0].As<JsonApi::Number>().Int32Value();
    int sampleBankId = info[1].As<JsonApi::Number>().Int32Value();
    std::cout << "[Bridge] → audio.mapRegionToSample region=" << regionId
              << " sample=" << sampleBankId << "\n" << std::flush;
    audioEngine->getMixEngine().mapRegionToSample(regionId, sampleBankId);
    // Samplers copy their PCM: rebuild the ones this remap just made stale.
    refreshStaleSamplers();
}

// audio_loadSourceRegion(filePath, startTime, endTime) → sampleId
// Decodes a time range from any media file via FFmpeg and stores in SampleBank.
JsonApi::Value Audio_LoadSourceRegion(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return JsonApi::Number::New(env, -1);
    }
    if (info.Length() < 3 || !info[0].IsString() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_loadSourceRegion(filePath: string, startTime: number, endTime: number)")
            .ThrowAsJavaScriptException();
        return JsonApi::Number::New(env, -1);
    }

    std::string filePath = info[0].As<JsonApi::String>().Utf8Value();
    double startTime     = info[1].As<JsonApi::Number>().DoubleValue();
    double endTime       = info[2].As<JsonApi::Number>().DoubleValue();

    BridgeCallLog log("audio.loadSourceRegion");
    int id = sampleBank->loadSampleFromSource(filePath, startTime, endTime,
                                               audioEngine->getSampleRate());
    triggerMipmapGeneration(id, filePath, /*saveXlpeak=*/false);
    log.done(std::to_string(id));
    return JsonApi::Number::New(env, id);
}

JsonApi::Value jsonToValue(JsonApi::Env env, const nlohmann::json& value)
{
    if (value.is_null())
        return env.Null();
    if (value.is_boolean())
        return JsonApi::Boolean::New(env, value.get<bool>());
    if (value.is_number_integer())
        return JsonApi::Number::New(env, static_cast<double>(value.get<int64_t>()));
    if (value.is_number_unsigned())
        return JsonApi::Number::New(env, static_cast<double>(value.get<uint64_t>()));
    if (value.is_number_float())
        return JsonApi::Number::New(env, value.get<double>());
    if (value.is_string())
        return JsonApi::String::New(env, value.get<std::string>());
    if (value.is_array())
    {
        JsonApi::Array arr = JsonApi::Array::New(env, value.size());
        for (std::size_t i = 0; i < value.size(); ++i)
            arr.Set(static_cast<uint32_t>(i), jsonToValue(env, value[i]));
        return arr;
    }

    JsonApi::Object obj = JsonApi::Object::New(env);
    for (auto it = value.begin(); it != value.end(); ++it) {
        if (it.key() == JsonApi::detail::kType) continue;   // see opaqueJsonToValue
        obj.Set(it.key(), jsonToValue(env, it.value()));
    }
    return obj;
}
// ── VST3 plugin scanner ──────────────────────────────────────────────────────

// Returns the directory that contains this .node module (xleth_native.node).
// Used to locate xleth-plugin-scanner.exe which is deployed as a sibling.
static juce::File getThisModuleDir()
{
    if (const char* supportDir = std::getenv("XLETH_ENGINE_SUPPORT_DIR")) {
        const juce::File configured(juce::String::fromUTF8(supportDir));
        if (configured.isDirectory()) return configured;
    }
#ifdef _WIN32
    wchar_t path[MAX_PATH] = {};
    HMODULE hm = nullptr;
    ::GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&getThisModuleDir),
        &hm);
    ::GetModuleFileNameW(hm, path, MAX_PATH);
    return juce::File(juce::String(path)).getParentDirectory();
#else
    return juce::File::getSpecialLocation(
               juce::File::currentApplicationFile).getParentDirectory();
#endif
}

// ── Plugin scan pipeline (P1, docs/PLUGIN_HOSTING_LOG.md) ────────────────────
// All manifest-dispatched (ui/rpc-manifest.js). Search paths are engine-owned
// (%APPDATA%\Xleth\plugin-settings.json); the scan never takes paths.

static juce::File pluginScannerExe()
{
    return getThisModuleDir().getChildFile("xleth-plugin-scanner.exe");
}

static JsonApi::Object pluginOk(JsonApi::Env env, const juce::String& error)
{
    auto obj = JsonApi::Object::New(env);
    obj.Set("ok", JsonApi::Boolean::New(env, error.isEmpty()));
    if (error.isNotEmpty())
        obj.Set("error", JsonApi::String::New(env, error.toStdString()));
    return obj;
}

// audio_scanPlugins(opts?: { mode?: 'incremental'|'full', retryFailed?: bool })
//   → { ok: bool, error?: 'scan-in-progress'|'scanner-missing'|'bad-mode' }
// Starts an async scan of the persisted search paths. Default mode: incremental.
JsonApi::Value Audio_ScanPlugins(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    PluginRegistry::ScanOptions opts;
    if (info.Length() >= 1 && info[0].IsObject()) {
        const auto o = info[0].As<JsonApi::Object>();
        const auto mode = o.Get("mode");
        if (mode.IsString()) {
            const auto m = mode.As<JsonApi::String>().Utf8Value();
            if (m == "full")             opts.mode = PluginRegistry::ScanMode::Full;
            else if (m == "incremental") opts.mode = PluginRegistry::ScanMode::Incremental;
            else                         return pluginOk(env, "bad-mode");
        }
        const auto retry = o.Get("retryFailed");
        if (retry.IsBoolean())
            opts.retryFailed = retry.As<JsonApi::Boolean>().Value();
    }

    auto& registry = audioEngine->getMixEngine().getPluginRegistry();
    return pluginOk(env, registry.scanPlugins(pluginScannerExe(), opts));
}

// audio_cancelPluginScan() → { ok: true, wasScanning: bool }
// The partial results are merged into the previous list (never a wipe).
JsonApi::Value Audio_CancelPluginScan(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    auto& registry = audioEngine->getMixEngine().getPluginRegistry();
    const bool was = registry.isScanning();
    registry.cancelScan();
    auto obj = pluginOk(env, {});
    obj.Set("wasScanning", JsonApi::Boolean::New(env, was));
    return obj;
}

// audio_getScanProgress() → { scanning, done, scanned (= done, legacy), total,
//   current, skippedUnchanged, skippedFailed, failedNew, failedCount,
//   cancelled, mode }
JsonApi::Value Audio_GetScanProgress(const JsonApi::CallbackInfo& info)
{
    IPC_TIME_START;
    IPC_GAP_CHECK("audio_getScanProgress");
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const auto p = audioEngine->getMixEngine().getPluginRegistry().getScanProgress();
    auto obj = JsonApi::Object::New(env);
    obj.Set("scanning",         JsonApi::Boolean::New(env, p.scanning));
    obj.Set("done",             JsonApi::Number::New(env,  p.done));
    obj.Set("scanned",          JsonApi::Number::New(env,  p.done));
    obj.Set("total",            JsonApi::Number::New(env,  p.total));
    obj.Set("current",          JsonApi::String::New(env,  p.current.toStdString()));
    obj.Set("skippedUnchanged", JsonApi::Number::New(env,  p.skippedUnchanged));
    obj.Set("skippedFailed",    JsonApi::Number::New(env,  p.skippedFailed));
    obj.Set("failedNew",        JsonApi::Number::New(env,  p.failedNew));
    obj.Set("failedCount",      JsonApi::Number::New(env,  p.failedCount));
    obj.Set("cancelled",        JsonApi::Boolean::New(env, p.cancelled));
    obj.Set("mode",             JsonApi::String::New(env,  p.mode.toStdString()));
    IPC_TIME_END("audio_getScanProgress");
    return obj;
}

// audio_getPluginSearchPaths()
//   → { [format]: { defaults: string[], user: string[], useDefaults: bool } }
JsonApi::Value Audio_GetPluginSearchPaths(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const auto& registry = audioEngine->getMixEngine().getPluginRegistry();
    auto toArray = [&](const juce::StringArray& a) {
        auto arr = JsonApi::Array::New(env, (size_t)a.size());
        for (int i = 0; i < a.size(); ++i)
            arr.Set((uint32_t)i, JsonApi::String::New(env, a[i].toStdString()));
        return arr;
    };
    auto out = JsonApi::Object::New(env);
    for (const auto& fmt : registry.getFormatNames()) {
        const auto fp = registry.getSearchPaths(fmt);
        auto f = JsonApi::Object::New(env);
        f.Set("defaults",    toArray(registry.getDefaultSearchPaths(fmt)));
        f.Set("user",        toArray(fp.user));
        f.Set("useDefaults", JsonApi::Boolean::New(env, fp.useDefaults));
        out.Set(fmt.toStdString(), f);
    }
    return out;
}

// audio_setPluginSearchPaths(format: string, user: string[], useDefaults: bool)
//   → { ok, error?: 'scan-in-progress'|'unknown-format'|'bad-args'|'write-failed' }
JsonApi::Value Audio_SetPluginSearchPaths(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsString() || !info[1].IsArray())
        return pluginOk(env, "bad-args");

    const juce::String format(info[0].As<JsonApi::String>().Utf8Value());
    juce::StringArray user;
    const auto arr = info[1].As<JsonApi::Array>();
    for (uint32_t i = 0; i < arr.Length(); ++i)
        if (arr.Get(i).IsString())
            user.add(juce::String(arr.Get(i).As<JsonApi::String>().Utf8Value()));
    const bool useDefaults = info.Length() >= 3 && info[2].IsBoolean()
                               ? info[2].As<JsonApi::Boolean>().Value() : true;

    auto& registry = audioEngine->getMixEngine().getPluginRegistry();
    return pluginOk(env, registry.setSearchPaths(format, user, useDefaults));
}

// audio_retryFailedPlugins(paths: string[] | 'all')
//   → { ok, removed: number, error?: 'scan-in-progress'|'scanner-missing'|'nothing-to-retry'|'bad-args' }
// Removes those failure entries and runs an incremental scan limited to them.
JsonApi::Value Audio_RetryFailedPlugins(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    bool all = false;
    juce::StringArray paths;
    if (info.Length() >= 1 && info[0].IsString()
        && info[0].As<JsonApi::String>().Utf8Value() == "all") {
        all = true;
    } else if (info.Length() >= 1 && info[0].IsArray()) {
        const auto arr = info[0].As<JsonApi::Array>();
        for (uint32_t i = 0; i < arr.Length(); ++i)
            if (arr.Get(i).IsString())
                paths.add(juce::String(arr.Get(i).As<JsonApi::String>().Utf8Value()));
    } else {
        return pluginOk(env, "bad-args");
    }

    int removed = 0;
    auto& registry = audioEngine->getMixEngine().getPluginRegistry();
    auto obj = pluginOk(env, registry.retryFailed(pluginScannerExe(), paths, all, removed));
    obj.Set("removed", JsonApi::Number::New(env, removed));
    return obj;
}

// The JSON-string plugin-list RPC was removed in P5 (docs/PLUGIN_HOSTING_LOG.md):
// audio_getPluginLibrary is the plugin list, and nothing called the old one.

// audio_getFailedPlugins() → JSON string: the PERSISTED failure list
// (%APPDATA%\Xleth\plugin-scan-failures.json), each entry
// { filePath (legacy, = path), path, format, reason, fileTime, firstSeen,
//   lastAttempt, attempts }.
JsonApi::Value Audio_GetFailedPlugins(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const juce::String json =
        audioEngine->getMixEngine().getPluginRegistry().getFailuresAsJSON();
    return JsonApi::String::New(env, json.toStdString());
}

// audio_getPluginLibrary() → {
//   entries: [{ stableId, legacyId, format, name, vendor, version, rawCategory,
//               isInstrument, numInputs, numOutputs, fileOrIdentifier, fileTime }],
//   failures:    [{ format, path, reason, fileTime, firstSeen, lastAttempt, attempts }],
//   quarantined: [{ format, uniqueId, deprecatedUid, name, vendor, fileOrIdentifier,
//                   phase, context, crashedAt, crashes }] }
// P4 (docs/PLUGIN_HOSTING_LOG.md). A real object (structured clone across the
// worker's 'advanced' IPC), not a JSON string. stableId is
// "<format>:<uniqueIdHex>:<deprecatedUidHex>" (path-free); legacyId is
// createIdentifierString() (path-hashed). rawCategory is PluginDescription::
// category untouched — the renderer's taxonomy interprets it. fileTime is ms
// since epoch. Family grouping and user metadata live in the renderer / main.
JsonApi::Value Audio_GetPluginLibrary(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const auto& registry = audioEngine->getMixEngine().getPluginRegistry();

    nlohmann::json entries = nlohmann::json::array();
    const auto snapshot = registry.getKnownPluginsSnapshot();
    for (const auto& d : snapshot->getTypes())
    {
        entries.push_back({
            {"stableId",         PluginRegistry::stableIdFor(d).toStdString()},
            {"legacyId",         d.createIdentifierString().toStdString()},
            {"format",           d.pluginFormatName.toStdString()},
            {"name",             d.name.toStdString()},
            {"vendor",           d.manufacturerName.toStdString()},
            {"version",          d.version.toStdString()},
            {"rawCategory",      d.category.toStdString()},
            {"isInstrument",     d.isInstrument},
            {"numInputs",        d.numInputChannels},
            {"numOutputs",       d.numOutputChannels},
            {"fileOrIdentifier", d.fileOrIdentifier.toStdString()},
            {"fileTime",         (int64_t)d.lastFileModTime.toMilliseconds()},
        });
    }

    nlohmann::json failures = nlohmann::json::array();
    for (const auto& f : registry.getFailures())
    {
        failures.push_back({
            {"format",      f.format.toStdString()},
            {"path",        f.path.toStdString()},
            {"reason",      f.reason.toStdString()},
            {"fileTime",    (int64_t)f.fileTime},
            {"firstSeen",   f.firstSeen.toStdString()},
            {"lastAttempt", f.lastAttempt.toStdString()},
            {"attempts",    f.attempts},
        });
    }

    nlohmann::json quarantined = nlohmann::json::array();
    for (const auto& q : registry.getQuarantine())
    {
        quarantined.push_back({
            {"format",           q.format.toStdString()},
            {"uniqueId",         q.uniqueId.toStdString()},
            {"deprecatedUid",    q.deprecatedUid.toStdString()},
            {"name",             q.name.toStdString()},
            {"vendor",           q.vendor.toStdString()},
            {"fileOrIdentifier", q.fileOrIdentifier.toStdString()},
            {"phase",            q.phase.toStdString()},
            {"context",          q.context.toStdString()},
            {"crashedAt",        q.crashedAt.toStdString()},
            {"crashes",          q.crashes},
        });
    }

    nlohmann::json out = {
        {"entries",     std::move(entries)},
        {"failures",    std::move(failures)},
        {"quarantined", std::move(quarantined)},
    };
    return jsonToValue(env, out);
}

// audio_setMainWindowHandle(hwndHex: string) → void
// Called once from main.js after the BrowserWindow is created.
JsonApi::Value Audio_SetMainWindowHandle(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (info.Length() < 1 || !info[0].IsString())
    {
        JsonApi::TypeError::New(env, "audio_setMainWindowHandle(hwndHex: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const std::string hexStr = info[0].As<JsonApi::String>().Utf8Value();
    uintptr_t hwnd = 0;
    try { hwnd = (uintptr_t)std::stoull(hexStr, nullptr, 16); } catch (...) {}

#ifdef _WIN32
    g_mainXlethHwnd.store(hwnd);
#endif

    std::fprintf(stderr, "[HWND] Main window handle: 0x%llX\n",
                 (unsigned long long)hwnd);

    if (audioEngine && hwnd != 0)
        audioEngine->getMixEngine().setMainWindowHandle(hwnd);

    return env.Undefined();
}

// ── Plugin editor windows ─────────────────────────────────────────────────────

// audio_openPluginEditor(trackId, nodeId) → { hasEditor: boolean }
// For a third-party plugin hasEditor=true means the editor host was launched
// (or is already opening/open); follow audio_getPluginEditorStatus to "open".
// trackId = -1 for master chain.
// hasEditor = true if the editor window was opened (or was already open),
//             false if the plugin has no GUI.
// On failure an additive `error` names why; 'no-editor' (P6) = the plugin
// has no editor at all (CLAP until P7), so no editor host was spawned.
JsonApi::Value Audio_OpenPluginEditor(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_openPluginEditor(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.openPluginEditor");

    const bool opened = audioEngine->getMixEngine().openPluginEditor(trackId, nodeId);

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("hasEditor", JsonApi::Boolean::New(env, opened));
    // P2: additive error code on failure — 'protocol-mismatch' means a stale
    // xleth-editor-host.exe next to a fresh .node (rebuild: bridge-clean).
    if (!opened) {
        const std::string err = audioEngine->getMixEngine().getLastEditorOpenError();
        if (!err.empty())
            result.Set("error", JsonApi::String::New(env, err));
    }
    log.done(std::to_string(trackId) + " node=" + std::to_string(nodeId)
             + " hasEditor=" + (opened ? "true" : "false"));
    return result;
}

// audio_closePluginEditor(trackId, nodeId) → boolean
JsonApi::Value Audio_ClosePluginEditor(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_closePluginEditor(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.closePluginEditor");

    const bool wasOpen = audioEngine->getMixEngine().isPluginEditorOpen(trackId, nodeId);
    audioEngine->getMixEngine().closePluginEditor(trackId, nodeId);
    log.done(std::to_string(trackId) + " node=" + std::to_string(nodeId));
    return JsonApi::Boolean::New(env, wasOpen);
}

// audio_closeAllPluginEditors() → void
JsonApi::Value Audio_CloseAllPluginEditors(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("audio.closeAllPluginEditors");
    audioEngine->getMixEngine().closeAllPluginEditors();
    log.done();
    return env.Undefined();
}

// audio_isPluginEditorOpen(trackId, nodeId) → boolean
JsonApi::Value Audio_IsPluginEditorOpen(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_isPluginEditorOpen(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();
    return JsonApi::Boolean::New(env,
        audioEngine->getMixEngine().isPluginEditorOpen(trackId, nodeId));
}

// audio_getPluginEditorStatus(trackId, nodeId)
//   → { status: 'opening'|'open'|'failed'|'closed', error?: string }
JsonApi::Value Audio_GetPluginEditorStatus(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_getPluginEditorStatus(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();
    std::string error;
    const std::string status =
        audioEngine->getMixEngine().getPluginEditorStatus(trackId, nodeId, error);

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("status", JsonApi::String::New(env, status));
    if (!error.empty())
        result.Set("error", JsonApi::String::New(env, error));
    return result;
}

// ── Missing-plugin helpers ────────────────────────────────────────────────────

// audio_getMissingPlugins() → JSON string
// Returns array of { trackId, nodeId, pluginId, pluginName, pluginVendor, filePath }.
// trackId == -1 means master chain.
// Enrichment (pluginName/pluginVendor/filePath) is done in MixEngine::getMissingPluginsJSON().
JsonApi::Value Audio_GetMissingPlugins(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("audio.getMissingPlugins");
    const std::string json = audioEngine->getMixEngine().getMissingPluginsJSON();
    log.done();
    return JsonApi::String::New(env, json);
}

// audio_retryMissingPlugin(trackId: number, nodeId: number) → { success: boolean }
JsonApi::Value Audio_RetryMissingPlugin(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_retryMissingPlugin(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.retryMissingPlugin");

    const bool ok = audioEngine->getMixEngine().tryResolvePlugin(trackId, nodeId);

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("success", JsonApi::Boolean::New(env, ok));
    log.done("trackId=" + std::to_string(trackId) + " nodeId=" + std::to_string(nodeId)
             + " success=" + (ok ? "true" : "false"));
    return result;
}

// audio_removeAllMissing() → void
JsonApi::Value Audio_RemoveAllMissing(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("audio.removeAllMissing");
    audioEngine->getMixEngine().removeAllMissingPlugins();
    log.done();
    return env.Undefined();
}

// audio_resetCrashedPlugin(trackId, nodeId) → boolean
// Attempts to recover a VST node that crashed inside processBlock.
// Returns true if the plugin is healthy again, false if it still faults.
JsonApi::Value Audio_ResetCrashedPlugin(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_resetCrashedPlugin(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.resetCrashedPlugin");

    // Close any open editor first — if the plugin crashed, the editor may hold
    // dangling pointers into crashed state.  Reopening happens lazily on demand.
    audioEngine->getMixEngine().closePluginEditor(trackId, nodeId);

    const bool ok = audioEngine->getMixEngine().resetCrashedPlugin(trackId, nodeId);
    log.done("trackId=" + std::to_string(trackId) + " nodeId=" + std::to_string(nodeId)
             + " success=" + (ok ? "true" : "false"));
    return JsonApi::Boolean::New(env, ok);
}

// ── Load-crash breadcrumb + quarantine (P2, docs/PLUGIN_HOSTING_LOG.md) ──────
// Both manifest-dispatched (ui/rpc-manifest.js).

// audio_getLastLoadCrash() → { version, pid, format, name, vendor,
//   fileOrIdentifier, uniqueId, deprecatedUid, phase, context, ts,
//   quarantined: true } | null
// The breadcrumb of the third-party load that killed the previous engine,
// recovered (and quarantined) at engine start. Consuming it clears it, so the
// UI shows one notice per crash.
JsonApi::Value Audio_GetLastLoadCrash(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    auto& registry = audioEngine->getMixEngine().getPluginRegistry();
    const auto crash = registry.takeLastLoadCrash();
    if (!crash.isObject())
        return env.Null();
    const auto parsed = nlohmann::json::parse(juce::JSON::toString(crash).toStdString(),
                                              nullptr, /*allow_exceptions=*/false);
    if (parsed.is_discarded() || !parsed.is_object())
        return env.Null();
    std::fprintf(stderr, "[PluginHost] load-crash notice consumed: \"%s\" (%s)\n",
                 parsed.value("name", std::string()).c_str(),
                 parsed.value("phase", std::string()).c_str());
    return jsonToValue(env, parsed);
}

// audio_unquarantinePlugin(format: string, uniqueId: string|number,
//                          deprecatedUid: string|number)
//   → { ok: true, removed: boolean, resolved: number, failed: number }
//   | { ok: false, error: 'bad-args' }
// uniqueId/deprecatedUid: lower-case hex strings as reported by
// audio_getMissingPlugins / audio_getLastLoadCrash (a number is converted).
// Removes the quarantine entry, then retries every placeholder of that plugin
// through the existing tryResolvePlugin path (breadcrumb context
// "resolveMissing" — a repeat crash re-quarantines it).
JsonApi::Value Audio_UnquarantinePlugin(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    auto uidArg = [&](size_t i, juce::String& out) -> bool {
        if (info.Length() <= i) return false;
        if (info[i].IsString()) {
            out = PluginRegistry::normaliseUidHex(juce::String(info[i].As<JsonApi::String>().Utf8Value()));
            return out.isNotEmpty();
        }
        if (info[i].IsNumber()) {
            out = juce::String::toHexString(info[i].As<JsonApi::Number>().Int32Value()).toLowerCase();
            return true;
        }
        return false;
    };
    juce::String uid, depUid;
    if (info.Length() < 3 || !info[0].IsString() || !uidArg(1, uid) || !uidArg(2, depUid))
        return pluginOk(env, "bad-args");
    const juce::String format(info[0].As<JsonApi::String>().Utf8Value());
    BridgeCallLog log("audio.unquarantinePlugin");

    auto& mix      = audioEngine->getMixEngine();
    auto& registry = mix.getPluginRegistry();
    const bool removed = registry.unquarantine(format, uid, depUid);

    int resolved = 0, failed = 0;
    const auto missing = nlohmann::json::parse(mix.getMissingPluginsJSON(), nullptr, false);
    if (missing.is_array()) {
        for (const auto& m : missing) {
            if (m.value("pluginFormat", std::string()) != format.toStdString()) continue;
            if (PluginRegistry::normaliseUidHex(juce::String(m.value("uniqueId", std::string()))) != uid) continue;
            if (PluginRegistry::normaliseUidHex(juce::String(m.value("deprecatedUid", std::string()))) != depUid) continue;
            const int trackId = m.value("trackId", -2);
            const int nodeId  = m.value("nodeId", -1);
            if (trackId < -1 || nodeId < 0) continue;
            if (mix.tryResolvePlugin(trackId, nodeId)) ++resolved; else ++failed;
        }
    }

    auto obj = pluginOk(env, {});
    obj.Set("removed",  JsonApi::Boolean::New(env, removed));
    obj.Set("resolved", JsonApi::Number::New(env, resolved));
    obj.Set("failed",   JsonApi::Number::New(env, failed));
    log.done((format + " " + uid + "/" + depUid).toStdString()
             + " removed=" + (removed ? "true" : "false")
             + " resolved=" + std::to_string(resolved) + " failed=" + std::to_string(failed));
    return obj;
}

// ── Phase 2 render scoping helpers ───────────────────────────────────────────

// End of the last meaningful event (last clip / last pattern block) in ticks.
static int64_t computeFullTimelineEndTick(const Timeline& tl)
{
    int64_t endTick = 0;
    for (const auto* c : tl.getAllClips())
        if (c) endTick = std::max(endTick, (c->position + c->duration).ticks);
    for (const auto* b : tl.getAllPatternBlocks())
        if (b) endTick = std::max(endTick, (b->position + b->duration).ticks);
    return endTick;
}

// Resolve the render scope from the project LoopRegion (the user-facing source
// of truth). The legacy renderer "Start Bar / End Bar" inputs, if supplied, are
// honoured ONLY as a debug-only override of the region bounds — never in normal
// user exports. The override is parsed behind XLETH_DEBUG; note the real
// user-facing gate is the renderer hiding those inputs outside
// import.meta.env.DEV, because XLETH_DEBUG is defined unconditionally in this
// project's native build.
static xleth::RenderScope resolveExportScope(const Timeline& tl,
                                             bool hasStartBeat, double startBeat,
                                             bool hasEndBeat, double endBeat)
{
    xleth::RenderScopeOverride dbg;
#ifdef XLETH_DEBUG
    if (hasStartBeat || hasEndBeat) {
        const double sB = hasStartBeat ? startBeat : 0.0;
        const double eB = hasEndBeat   ? endBeat   : -1.0;
        if (eB > sB) {   // a real explicit range — treat as a debug bounds repoint
            dbg.active    = true;
            dbg.startTick = RenderClock::beatsToPPQ(sB);
            dbg.endTick   = RenderClock::beatsToPPQ(eB);
            std::fprintf(stderr,
                "[LoopRegion] debug bounds override active: [%lld,%lld) ticks\n",
                (long long)dbg.startTick, (long long)dbg.endTick);
        }
    }
#else
    (void)hasStartBeat; (void)startBeat; (void)hasEndBeat; (void)endBeat;
#endif
    return xleth::computeRenderScope(tl.getLoopRegion(),
                                     computeFullTimelineEndTick(tl), dbg);
}

// ── Audio export (offline render to WAV/MP3/FLAC) ────────────────────────────

// audio_exportStart({ outputPath, format, sampleRate, bitDepth, mp3Bitrate,
//                     flacLevel }) → bool
// Render scope derives from the project LoopRegion (Phase 2). startBeat/endBeat,
// if present, are a debug-only bounds override (see resolveExportScope).
JsonApi::Value Audio_ExportStart(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !sampleBank) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return JsonApi::Boolean::New(env, false);
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env, "audio_exportStart({...config})").ThrowAsJavaScriptException();
        return JsonApi::Boolean::New(env, false);
    }
    if (g_exportRunning.load()) {
        return JsonApi::Boolean::New(env, false); // already running
    }

    JsonApi::Object o = info[0].As<JsonApi::Object>();

    AudioExporter::Config cfg;
    if (o.Has("outputPath")) cfg.outputPath = o.Get("outputPath").As<JsonApi::String>().Utf8Value();
    if (cfg.outputPath.empty()) {
        JsonApi::TypeError::New(env, "outputPath required").ThrowAsJavaScriptException();
        return JsonApi::Boolean::New(env, false);
    }

    if (o.Has("format")) {
        std::string fmt = o.Get("format").As<JsonApi::String>().Utf8Value();
        if (fmt == "mp3")       cfg.format = AudioExporter::Format::MP3;
        else if (fmt == "flac") cfg.format = AudioExporter::Format::FLAC;
        else                    cfg.format = AudioExporter::Format::WAV;
    }
    if (o.Has("sampleRate")) cfg.sampleRate = o.Get("sampleRate").As<JsonApi::Number>().Int32Value();
    if (o.Has("bitDepth"))   cfg.bitDepth   = o.Get("bitDepth").As<JsonApi::Number>().Int32Value();
    if (o.Has("mp3Bitrate")) cfg.mp3Bitrate = o.Get("mp3Bitrate").As<JsonApi::Number>().Int32Value();
    if (o.Has("flacLevel"))  cfg.flacLevel  = o.Get("flacLevel").As<JsonApi::Number>().Int32Value();

    // Loudness normalisation (opt-in; absent fields keep AudioExporter::Config's
    // off-by-default values, so a caller that omits all four gets byte-identical
    // behaviour to pre-normalization exports).
    if (o.Has("normalizationEnabled")) cfg.normalizationEnabled = o.Get("normalizationEnabled").As<JsonApi::Boolean>().Value();
    if (o.Has("targetLufs"))           cfg.targetLufs           = o.Get("targetLufs").As<JsonApi::Number>().DoubleValue();
    if (o.Has("maxDbtp"))              cfg.maxDbtp              = o.Get("maxDbtp").As<JsonApi::Number>().DoubleValue();
    if (o.Has("allowUpwardGain"))      cfg.allowUpwardGain      = o.Get("allowUpwardGain").As<JsonApi::Boolean>().Value();

    // Phase 2: render scope is derived from the project LoopRegion. startBeat /
    // endBeat (if present) are a debug-only bounds override, not a user range.
    {
        const bool hasS = o.Has("startBeat");
        const bool hasE = o.Has("endBeat");
        const double sB = hasS ? o.Get("startBeat").As<JsonApi::Number>().DoubleValue() : 0.0;
        const double eB = hasE ? o.Get("endBeat").As<JsonApi::Number>().DoubleValue()   : 0.0;
        const auto scope = resolveExportScope(*g_timeline, hasS, sB, hasE, eB);
        cfg.startBeat = RenderClock::ppqToBeats(scope.captureStartTick);
        cfg.endBeat   = RenderClock::ppqToBeats(scope.captureEndTick);
        // Absolute window warms up from tick 0 (warmUpStartTick) so in-flight
        // notes / effect tails survive into the first captured sample.
        cfg.warmUpStartBeat = scope.scoped
            ? RenderClock::ppqToBeats(scope.warmUpStartTick)
            : -1.0;   // full timeline: legacy latency-only pre-roll
        // Mix at the session rate and resample the finished render to the file
        // rate — same reasoning as video_exportStart (the mix must be the one
        // on the speakers, whatever rate the file is written at). The audio
        // dialog defaults to 44.1 kHz, so on a 48 kHz device this is the common
        // case, not a corner. XLETH_EXPORT_MIX_AT_OUTPUT_RATE=1 restores the old
        // re-prepare-at-the-file-rate behaviour for A/B.
        {
            const int sessionRate = static_cast<int>(std::lround(audioEngine->getSampleRate()));
            const bool mixAtOutputRate = std::getenv("XLETH_EXPORT_MIX_AT_OUTPUT_RATE") != nullptr;
            cfg.mixSampleRate = (!mixAtOutputRate && sessionRate > 0) ? sessionRate : 0;
        }
        // Tail policy from the project LoopRegion (built at the MIX rate, which
        // is what the exporter counts its samples in). hardCut → no tail;
        // tailClamp → ring out effects past the capture end; wrap (Phase 3B) →
        // fold the post-end tail onto the region head for a seamless loop.
        // resolveTailPlanForScope fails wrap CLOSED to tailClamp for a
        // non-scoped (full-timeline) render — there is no region head to fold.
        const int srForTail = cfg.renderRate();
        cfg.tail = xleth::resolveTailPlanForScope(g_timeline->getLoopRegion(),
                                                  static_cast<double>(srForTail),
                                                  scope.scoped);
        std::fprintf(stderr,
            "[RenderScope] audio scoped=%s capture=[%.3f,%.3f) warmUpBeat=%.3f "
            "tail=%s capSamples=%lld\n",
            scope.scoped ? "true" : "false",
            cfg.startBeat, cfg.endBeat, cfg.warmUpStartBeat,
            xleth::tailRenderModeName(cfg.tail.mode),
            (long long)cfg.tail.maxTailSamples);
    }

    // Reset state
    {
        std::lock_guard<std::mutex> lk(g_exportStateMutex);
        g_exportProgress.running    = true;
        g_exportProgress.percent    = 0.0f;
        g_exportProgress.phase      = "rendering";
        g_exportProgress.outputPath = cfg.outputPath;
        g_exportProgress.error.clear();
        g_exportProgress.hasNormalizationReport = false;
    }
    g_exportCancel.store(false);
    g_exportRunning.store(true);

    // Join the prior thread handle before replacing it. The g_exportRunning
    // guard above means that export has already finished (its body clears
    // the flag as its last statement), so this returns at once; it used to
    // detach, which also worked, but Shutdown now joins the same handle and
    // one policy is easier to keep correct than two.
    if (g_exportThread && g_exportThread->joinable()) {
        g_exportThread->join();
    }

    // Suspend audio device callback so the render thread has exclusive
    // MixEngine access — prevents concurrent processBlock() races that
    // corrupt pattern-track sampler state and timing.
    audioEngine->suspendCallback();

    // Prepare the MixEngine HERE, on the host bridge main thread, which is also the
    // JUCE message thread (ScopedJuceInitialiser_GUI was created on it).
    // JUCE's AudioProcessorGraph::prepareToPlay() only builds its render
    // sequence synchronously when called from the message thread; from any
    // other thread it defers via triggerAsyncUpdate().  If we called prepare()
    // inside the spawned thread, processBlock() would fire with a stale render
    // sequence whose settings don't match, causing JUCE to call audio.clear()
    // on every track buffer that has an effect chain — silencing the export.
    {
        auto& mixer = audioEngine->getMixEngine();
        const int sr = cfg.renderRate();   // the MIX rate (session rate by default)
        mixer.setNonRealtime(true);
        mixer.prepare(static_cast<double>(sr), 4096);
        // Make sure the clip render cache is warm at the mix rate so pitched/
        // stretched clips hit the cache (which applies pitch) instead of the
        // rate-corrected-but-pitchless raw fallback. Must run after prepare()
        // so cache keys are built at that rate, on the message thread, before
        // the render thread spawns. At the session rate the entries the live
        // engine rendered are still valid, so this normally re-renders nothing.
        // The Clip-mode transform table is
        // published first, with no settle, so the shifted renders are keyed
        // (and awaited) on the transform the export will actually play.
        mixer.prepareSourceTransformsForExport();
        refreshAllClipCaches();
        waitForClipCachesReady(15000);
        settleSamplersForExport();
    }

    g_exportThread = std::make_unique<std::thread>([cfg]() {
        std::cout << "[Bridge] → audio.export start path=" << cfg.outputPath << "\n" << std::flush;

        auto& mixer = audioEngine->getMixEngine();
        // setNonRealtime(true) and prepare() already called on the message
        // thread above — do NOT repeat here (would re-trigger async rebuild).

        AudioExporter exporter;
        AudioExporter::NormalizationReport normReport;
        bool ok = false;
        // The live callback is suspended, so every block the counter sees from here is the export's.
        const std::uint64_t clippedBefore = mixer.getMasterClippedSamples();
        try {
            ok = exporter.exportAudio(
                *g_timeline,
                *sampleBank,
                mixer,
                cfg,
                [](float p) {
                    std::lock_guard<std::mutex> lk(g_exportStateMutex);
                    g_exportProgress.percent = p;
                    g_exportProgress.phase = (p < 0.7f) ? "rendering" : "encoding";
                },
                g_exportCancel,
                &normReport
            );
        } catch (const std::exception& e) {
            std::lock_guard<std::mutex> lk(g_exportStateMutex);
            g_exportProgress.error = e.what();
            ok = false;
        } catch (...) {
            std::lock_guard<std::mutex> lk(g_exportStateMutex);
            g_exportProgress.error = "unknown exception";
            ok = false;
        }

        // Restore MixEngine state and resume audio device callback. resumeCallback()
        // re-runs audioDeviceAboutToStart -> MixEngine::prepare() with the LIVE
        // device settings, but it runs here on the EXPORT thread, so each effect
        // chain's AudioProcessorGraph only gets a *deferred* render-sequence
        // rebuild. Flag the restore so the message thread re-prepares for real;
        // resuming here regardless keeps the device running either way.
        const std::uint64_t clippedInExport = mixer.getMasterClippedSamples() - clippedBefore;
        mixer.setNonRealtime(false);
        audioEngine->resumeCallback();
        g_exportPendingRealtimeRestore.store(true, std::memory_order_release);

        {
            std::lock_guard<std::mutex> lk(g_exportStateMutex);
            g_exportProgress.clippedSamples = clippedInExport;
            if (g_exportCancel.load())      g_exportProgress.phase = "cancelled";
            else if (ok)                    { g_exportProgress.phase = "done"; g_exportProgress.percent = 1.0f; }
            else if (g_exportProgress.phase != "cancelled") g_exportProgress.phase = "error";
            g_exportProgress.running = false;

            if (ok && !g_exportCancel.load() && cfg.normalizationEnabled) {
                g_exportProgress.hasNormalizationReport = true;
                g_exportProgress.normalizationApplied   = normReport.applied;
                g_exportProgress.normalizationMeasuredIntegratedLufs = normReport.measuredIntegratedLufs;
                g_exportProgress.normalizationMeasuredTruePeakDbtp   = normReport.measuredTruePeakDbtp;
                g_exportProgress.normalizationLoudnessGainDb         = normReport.loudnessGainDb;
                g_exportProgress.normalizationPeakSafetyGainDb       = normReport.peakSafetyGainDb;
                g_exportProgress.normalizationFinalPredictedIntegratedLufs = normReport.finalPredictedIntegratedLufs;
                g_exportProgress.normalizationFinalPredictedTruePeakDbtp   = normReport.finalPredictedTruePeakDbtp;
            } else {
                g_exportProgress.hasNormalizationReport = false;
            }
        }
        g_exportRunning.store(false);

        std::cout << "[Bridge] ← audio.export " << (ok ? "done" : "stopped") << "\n" << std::flush;
    });

    return JsonApi::Boolean::New(env, true);
}

// audio_exportGetProgress() → { running, percent, phase, outputPath, error }
JsonApi::Value Audio_ExportGetProgress(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    // Message-thread half of the export teardown. The export thread sets the
    // flag before it clears `running`, so any poll that observes a finished
    // export also observes the flag. Re-preparing here (on the message thread)
    // rebuilds each effect chain's render sequence synchronously, which is what
    // the export thread's own resumeCallback() could not do.
    if (g_exportPendingRealtimeRestore.load(std::memory_order_acquire)
        && !g_exportRunning.load()
        && g_exportPendingRealtimeRestore.exchange(false, std::memory_order_acq_rel)
        && audioEngine != nullptr)
    {
        audioEngine->getMixEngine().prepare(audioEngine->getSampleRate(),
                                            audioEngine->getBufferSize());
        // Back at the live rate: re-submit the clip caches against it. A no-op
        // when the export mixed at the session rate; the repair when it did not.
        refreshAllClipCaches();
    }

    JsonApi::Object o = JsonApi::Object::New(env);
    std::lock_guard<std::mutex> lk(g_exportStateMutex);
    o.Set("running",    JsonApi::Boolean::New(env, g_exportProgress.running));
    o.Set("percent",    JsonApi::Number::New(env, g_exportProgress.percent));
    o.Set("phase",      JsonApi::String::New(env, g_exportProgress.phase));
    o.Set("outputPath", JsonApi::String::New(env, g_exportProgress.outputPath));
    o.Set("error",      JsonApi::String::New(env, g_exportProgress.error));
    o.Set("clippedSamples", JsonApi::Number::New(env, static_cast<double>(g_exportProgress.clippedSamples)));
    if (g_exportProgress.hasNormalizationReport) {
        JsonApi::Object norm = JsonApi::Object::New(env);
        norm.Set("applied",                        JsonApi::Boolean::New(env, g_exportProgress.normalizationApplied));
        norm.Set("measuredIntegratedLufs",         JsonApi::Number::New (env, g_exportProgress.normalizationMeasuredIntegratedLufs));
        norm.Set("measuredTruePeakDbtp",           JsonApi::Number::New (env, g_exportProgress.normalizationMeasuredTruePeakDbtp));
        norm.Set("loudnessGainDb",                 JsonApi::Number::New (env, g_exportProgress.normalizationLoudnessGainDb));
        norm.Set("peakSafetyGainDb",                JsonApi::Number::New (env, g_exportProgress.normalizationPeakSafetyGainDb));
        norm.Set("finalPredictedIntegratedLufs",   JsonApi::Number::New (env, g_exportProgress.normalizationFinalPredictedIntegratedLufs));
        norm.Set("finalPredictedTruePeakDbtp",     JsonApi::Number::New (env, g_exportProgress.normalizationFinalPredictedTruePeakDbtp));
        o.Set("normalization", norm);
    }
    return o;
}

// audio_exportCancel() → bool
JsonApi::Value Audio_ExportCancel(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    g_exportCancel.store(true);
    return JsonApi::Boolean::New(env, true);
}

// ── Video export (offline A/V render via OfflineRenderer) ────────────────────

// Message thread. Points MixEngine back at the live timeline after a video
// export (or a failed start) and, when edits landed during the export, rebuilds
// the MixEngine state their handlers could only derive from the frozen copy.
// Called with the device callback still suspended, so the swap cannot race the
// audio thread.
static void restoreLiveTimelineAfterExport(const char* why) {
    if (!g_mixOnExportTimeline) return;
    g_mixOnExportTimeline = false;
    const bool edited = g_timelineEditedDuringExport;
    g_timelineEditedDuringExport = false;
    if (!audioEngine || !g_timeline) return;
    auto& mix = audioEngine->getMixEngine();
    mix.setTimeline(g_timeline.get());   // also resyncs track slots + envelope/LFO definitions
    if (edited) {
        mix.rebuildAllSamplers();
        mix.syncSidechainTargetBuses();
        mix.refreshAutomationPlan();
    }
    std::fprintf(stderr, "[ExportSnapshot] MixEngine back on the live timeline (%s)%s\n",
                 why, edited ? "; edits made during the export resynced" : "");
}

// video_exportStart({ outputPath, videoCodec, hwEncoder, width, height,
//                     fpsNum, fpsDen, crf, videoBitrate,
//                     audioCodec, sampleRate, audioBitrate,
//                     startBeat, endBeat,
//                     useSourceMedia /* bool, default true — when false the
//                                       render reads DNxHR proxy media instead
//                                       of original-source files. Final export
//                                       must leave this true so CRF/bitrate
//                                       settings operate on full-quality
//                                       pixels. */ }) → bool
JsonApi::Value Video_ExportStart(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    // Auto-init GPU device if not yet created (UI doesn't expose GPU selection yet)
    if (!g_gpuDevice) {
        g_gpuDevice = std::make_unique<GpuDeviceManager>();
        if (g_gpuDevice->detectAdapters()) {
            int defaultIdx = g_gpuDevice->getDefaultAdapterIndex();
            g_gpuDevice->createDevice(defaultIdx >= 0 ? defaultIdx : -1);
        }
    }

    if (!isInitialised() || !g_timeline || !g_gpuDevice) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return JsonApi::Boolean::New(env, false);
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env, "video_exportStart({...config})").ThrowAsJavaScriptException();
        return JsonApi::Boolean::New(env, false);
    }

    // Reject if already running
    if (g_videoRenderer && g_videoRenderer->isRunning()) {
        return JsonApi::Boolean::New(env, false);
    }

    // [ExportSnapshot] Freeze the model for this export (spec Ruling 7). Every
    // read below, the render thread's OfflineRenderer AND its MixEngine blocks,
    // goes to this copy, so an edit made while the export runs (move a clip,
    // edit notes, add a track) can neither race it nor change its output.
    // Taken under the model lock so it never sees a half-applied edit. Data
    // only: media, decoders and caches live outside Timeline. Ids are kept, so
    // every id-keyed engine cache stays valid against the copy.
    FrozenTimelineCopy frozen;
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        frozen = makeFrozenTimelineCopy(*g_timeline);
    }
    const Timeline& exportTimeline = *frozen.timeline;
    std::fprintf(stderr,
        "[ExportSnapshot] froze the timeline for export in %.2f ms "
        "(%zu clips, %zu tracks, %zu patterns, %zu blocks)\n",
        frozen.copyMs, exportTimeline.getAllClips().size(),
        exportTimeline.getAllTracks().size(), exportTimeline.getAllPatterns().size(),
        exportTimeline.getAllPatternBlocks().size());

    JsonApi::Object o = info[0].As<JsonApi::Object>();

    ExportSettings settings;
    if (o.Has("outputPath")) settings.outputPath = o.Get("outputPath").As<JsonApi::String>().Utf8Value();
    if (settings.outputPath.empty()) {
        JsonApi::TypeError::New(env, "outputPath required").ThrowAsJavaScriptException();
        return JsonApi::Boolean::New(env, false);
    }

    // Video codec
    if (o.Has("videoCodec")) {
        std::string vc = o.Get("videoCodec").As<JsonApi::String>().Utf8Value();
        if      (vc == "h264")   settings.videoCodec = ExportSettings::VideoCodec::H264;
        else if (vc == "h265")   settings.videoCodec = ExportSettings::VideoCodec::H265;
        else if (vc == "av1")    settings.videoCodec = ExportSettings::VideoCodec::AV1;
        else if (vc == "dnxhd")  settings.videoCodec = ExportSettings::VideoCodec::DNXHD;
        else if (vc == "prores") settings.videoCodec = ExportSettings::VideoCodec::PRORES;
        else                     settings.videoCodec = ExportSettings::VideoCodec::MPEG4;
    }
    if (o.Has("hwEncoder")) settings.hwEncoderName = o.Get("hwEncoder").As<JsonApi::String>().Utf8Value();
    if (o.Has("videoMode")) {
        std::string vm = o.Get("videoMode").As<JsonApi::String>().Utf8Value();
        if      (vm == "software") settings.videoMode = ExportSettings::VideoMode::Software;
        else if (vm == "hardware") settings.videoMode = ExportSettings::VideoMode::Hardware;
        else                       settings.videoMode = ExportSettings::VideoMode::Auto;
    }
    if (o.Has("width"))     settings.width     = o.Get("width").As<JsonApi::Number>().Int32Value();
    if (o.Has("height"))    settings.height    = o.Get("height").As<JsonApi::Number>().Int32Value();
    if (o.Has("fpsNum"))    settings.fpsNum    = o.Get("fpsNum").As<JsonApi::Number>().Int32Value();
    if (o.Has("fpsDen"))    settings.fpsDen    = o.Get("fpsDen").As<JsonApi::Number>().Int32Value();
    // Canvas fit (how the project canvas maps when the export aspect differs).
    // Absent / unknown → Stretch, which is the legacy fill behavior.
    if (o.Has("fitMode") && o.Get("fitMode").IsString()) {
        std::string fm = o.Get("fitMode").As<JsonApi::String>().Utf8Value();
        if      (fm == "crop") settings.fitMode = ExportSettings::FitMode::Crop;
        else if (fm == "bars") settings.fitMode = ExportSettings::FitMode::Bars;
        else                   settings.fitMode = ExportSettings::FitMode::Stretch;
    }
    // Rate-control mode is explicit (UI sends "crf" or "bitrate"). When absent we
    // leave the struct default (CRF) and rely on the crf<0 sentinel for legacy
    // callers. This is what stops the CRF default from leaking into bitrate-mode
    // exports and silently overriding the requested bitrate.
    if (o.Has("rateControl")) {
        std::string rcs = o.Get("rateControl").As<JsonApi::String>().Utf8Value();
        settings.rateControl = (rcs == "bitrate")
            ? ExportSettings::RateControl::Bitrate
            : ExportSettings::RateControl::CRF;
    }
    if (o.Has("crf"))       settings.crf       = o.Get("crf").As<JsonApi::Number>().Int32Value();
    if (o.Has("videoBitrate")) settings.videoBitrate = o.Get("videoBitrate").As<JsonApi::Number>().Int64Value();

    // Audio codec
    if (o.Has("audioCodec")) {
        std::string ac = o.Get("audioCodec").As<JsonApi::String>().Utf8Value();
        if      (ac == "opus")      settings.audioCodec = ExportSettings::AudioCodec::OPUS;
        else if (ac == "flac")      settings.audioCodec = ExportSettings::AudioCodec::FLAC;
        else if (ac == "pcm_s16le") settings.audioCodec = ExportSettings::AudioCodec::PCM_S16LE;
        else                        settings.audioCodec = ExportSettings::AudioCodec::AAC;
    }
    if (o.Has("sampleRate"))   settings.sampleRate   = o.Get("sampleRate").As<JsonApi::Number>().Int32Value();
    if (o.Has("audioBitrate")) settings.audioBitrate  = o.Get("audioBitrate").As<JsonApi::Number>().Int32Value();

    // Render input: default true → original source media. UI sets this
    // explicitly; engine struct also defaults to true so a missing field is
    // safe. Set false only for a deliberate preview-quality export.
    if (o.Has("useSourceMedia"))
        settings.useSourceMedia = o.Get("useSourceMedia").As<JsonApi::Boolean>().Value();

    // Phase 2: render scope is derived from the project LoopRegion. startBeat /
    // endBeat (if present) are a debug-only bounds override, not a user range.
    const bool hasStartBeat = o.Has("startBeat");
    const bool hasEndBeat   = o.Has("endBeat");
    const double startBeatArg = hasStartBeat ? o.Get("startBeat").As<JsonApi::Number>().DoubleValue() : 0.0;
    const double endBeatArg   = hasEndBeat   ? o.Get("endBeat").As<JsonApi::Number>().DoubleValue()   : 0.0;
    const auto scope = resolveExportScope(exportTimeline, hasStartBeat, startBeatArg,
                                          hasEndBeat, endBeatArg);

    // ── Mix rate vs. encode rate ─────────────────────────────────────────────
    // settings.sampleRate is the rate of the ENCODED audio (what the dialog's
    // "Sample rate" means). The engine does NOT render at it: it renders at the
    // rate the session is running — the rate the user has been listening at —
    // and the muxer resamples the finished master. Re-preparing the whole
    // engine at the export rate made the export a different mix from the one
    // on the speakers: the pitch/stretch engines place note onsets differently
    // at 44.1 kHz than at 48 kHz (measured: up to ~17 ms per pitched clip), a
    // plugin's latency in samples no longer matched the PDC it was measured
    // for, and every clip cache had to be re-rendered at the new rate before
    // the export could even start. One rate for the mix removes all three.
    // XLETH_EXPORT_MIX_AT_OUTPUT_RATE=1 restores the old behaviour for A/B.
    {
        const int sessionRate = static_cast<int>(std::lround(audioEngine->getSampleRate()));
        const bool mixAtOutputRate = std::getenv("XLETH_EXPORT_MIX_AT_OUTPUT_RATE") != nullptr;
        settings.mixSampleRate = (!mixAtOutputRate && sessionRate > 0)
            ? sessionRate : settings.sampleRate;
    }
    const int mixRate = settings.audioInputRate();

    // Convert ticks → samples AT THE MIX RATE. Four distinct concepts (spec §5):
    // warm-up start, capture start, capture end, and the output timestamp
    // (always 0).
    const double bpm = exportTimeline.getBPM();
    const double sampleRate = static_cast<double>(mixRate);
    const int64_t startSample = RenderClock::ppqToSample(scope.captureStartTick, mixRate, bpm);
    const int64_t endSample   = RenderClock::ppqToSample(scope.captureEndTick,   mixRate, bpm);
    // Scoped absolute window warms up from tick 0; full timeline / unscoped uses
    // legacy latency-only pre-roll (warm-up == capture start).
    const int64_t warmUpStartSample = scope.scoped
        ? RenderClock::ppqToSample(scope.warmUpStartTick, mixRate, bpm)
        : startSample;

    std::fprintf(stderr,
        "[RenderScope] video scoped=%s capture=[%lld,%lld) warmUpSample=%lld outputStart=0 "
        "mixRate=%d encodeRate=%d\n",
        scope.scoped ? "true" : "false",
        (long long)startSample, (long long)endSample, (long long)warmUpStartSample,
        mixRate, settings.sampleRate);

    if (endSample <= startSample) {
        JsonApi::Error::New(env, "Export range is empty (endSample <= startSample)").ThrowAsJavaScriptException();
        return JsonApi::Boolean::New(env, false);
    }

    // Suspend audio device callback so the render thread has exclusive
    // MixEngine access — prevents concurrent processBlock() races that
    // corrupt pattern-track sampler state and timing.
    audioEngine->suspendCallback();
    g_audioSuspendedForExport.store(true);

    // Audio half of the freeze. With the device callback suspended the render
    // thread is MixEngine's only reader, so its timeline can be swapped here
    // (before prepare(), which also clears the latency-reset flag setTimeline
    // raises). Restored on the message thread when the export ends.
    audioEngine->getMixEngine().setTimeline(frozen.timeline.get());
    g_mixOnExportTimeline = true;
    g_timelineEditedDuringExport = false;

    // [PreviewUnify] Pause GPU preview to avoid D3D11 context contention
    g_previewPauseForExport.store(true);

    // Prepare the MixEngine on the message thread before the render thread
    // starts — same reason as Audio_ExportStart above.  512 matches the
    // OfflineRenderer's kBufferSize constant.  The OfflineRenderer will call
    // prepare() again inside renderImpl() on the render thread; because the
    // params are identical, JUCE's signature check skips a redundant rebuild
    // so the render sequence built here remains valid for the first block.
    {
        auto& mixer = audioEngine->getMixEngine();
        mixer.setNonRealtime(true);
        mixer.prepare(static_cast<double>(mixRate), 512);
        // Make sure every processed clip has its cache entry before the render
        // thread starts, so pitched/stretched clips hit the cache rather than
        // the pitchless raw fallback. At the session rate the entries the live
        // engine already rendered are still valid (the cache key depends on the
        // prepared rate, and that has not changed), so this is normally a no-op
        // instead of a re-render of the whole project. Message thread, before
        // the render thread spawns.
        mixer.prepareSourceTransformsForExport();
        refreshAllClipCaches();
        waitForClipCachesReady(15000);
        settleSamplersForExport();
    }

    // Create the renderer (destroys any prior instance — joins its thread via dtor)
    g_videoRenderer = std::make_unique<OfflineRenderer>(
        exportTimeline,
        audioEngine->getMixEngine(),
        *g_gpuDevice
    );

    // Resolution-aware render proxies are cached/generated in the project proxies
    // dir (same as preview proxies). Enables fast-export (useSourceMedia=false);
    // ignored for full-quality export.
    // The previous export's copy dies here, after the renderer that referenced it.
    g_exportTimeline = frozen.timeline;

    if (g_projectManager)
        g_videoRenderer->setProxiesDir(g_projectManager->getProxiesDir());

    // Tail policy from the project LoopRegion (built at the MIX rate — `sampleRate`
    // above — because that is the rate the renderer counts its samples in).
    // Must be set before startRender (captured by the render thread). hardCut → no
    // tail; tailClamp → ring out effects + freeze last video frame; wrap (Phase
    // 3B) → fold the post-end audio tail onto the region head (video is NOT frozen
    // or extended). resolveTailPlanForScope fails wrap CLOSED to tailClamp for a
    // non-scoped (full-timeline) render.
    {
        const auto tailPlan = xleth::resolveTailPlanForScope(
            exportTimeline.getLoopRegion(), sampleRate, scope.scoped);
        g_videoRenderer->setTailRenderPlan(tailPlan);
        std::fprintf(stderr,
            "[RenderScope] video tail=%s capSamples=%lld holdSamples=%lld\n",
            xleth::tailRenderModeName(tailPlan.mode),
            (long long)tailPlan.maxTailSamples, (long long)tailPlan.holdSamples);
    }

    bool ok = g_videoRenderer->startRender(startSample, endSample, warmUpStartSample, settings);
    if (!ok) {
        JsonApi::Error::New(env, "Failed to start video render").ThrowAsJavaScriptException();
        g_videoRenderer.reset();
        restoreLiveTimelineAfterExport("export failed to start");
        audioEngine->resumeCallback();
        g_audioSuspendedForExport.store(false);
        return JsonApi::Boolean::New(env, false);
    }

    std::fprintf(stderr, "[Bridge] → video.export start path=%s range=%lld–%lld samples\n",
                 settings.outputPath.c_str(), (long long)startSample, (long long)endSample);
    return JsonApi::Boolean::New(env, true);
}

// video_exportGetProgress() → { running, percentage, phase, currentFrame,
//                                totalFrames, speed, eta, error, complete, failed }
JsonApi::Value Video_ExportGetProgress(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    JsonApi::Object o = JsonApi::Object::New(env);

    if (!g_videoRenderer) {
        o.Set("running",      JsonApi::Boolean::New(env, false));
        o.Set("percentage",   JsonApi::Number::New(env, 0.0));
        o.Set("phase",        JsonApi::Number::New(env, 0));
        o.Set("currentFrame", JsonApi::Number::New(env, 0));
        o.Set("totalFrames",  JsonApi::Number::New(env, 0));
        o.Set("speed",        JsonApi::Number::New(env, 0.0));
        o.Set("eta",          JsonApi::Number::New(env, 0.0));
        o.Set("error",        JsonApi::String::New(env, ""));
        o.Set("complete",     JsonApi::Boolean::New(env, false));
        o.Set("failed",       JsonApi::Boolean::New(env, false));
        return o;
    }

    const auto& p = g_videoRenderer->getProgress();
    const bool isRunning = g_videoRenderer->isRunning();

    // Resume audio device callback once the render thread has stopped
    if (!isRunning && g_audioSuspendedForExport.exchange(false)) {
        restoreLiveTimelineAfterExport("export finished");
        audioEngine->resumeCallback();
        std::fprintf(stderr, "[Bridge] Audio callback resumed after video export\n");

        // resumeCallback() re-prepared the engine at the live device settings.
        // Re-submit the clip caches against that rate: a no-op when the export
        // mixed at the session rate (every key already has its entry), and the
        // repair when it did not (XLETH_EXPORT_MIX_AT_OUTPUT_RATE) — otherwise
        // the first playback after such an export would start every pitched
        // clip on the unprocessed fallback until its miss was noticed.
        refreshAllClipCaches();

        // [PreviewUnify] Resume GPU preview compositing
        g_previewPauseForExport.store(false);
    }

    o.Set("running",      JsonApi::Boolean::New(env, isRunning));
    o.Set("percentage",   JsonApi::Number::New(env, static_cast<double>(p.percentage.load())));
    o.Set("phase",        JsonApi::Number::New(env, p.phase.load()));
    o.Set("currentFrame", JsonApi::Number::New(env, static_cast<double>(p.currentFrame.load())));
    o.Set("totalFrames",  JsonApi::Number::New(env, static_cast<double>(p.totalFrames.load())));
    o.Set("speed",        JsonApi::Number::New(env, static_cast<double>(p.speedMultiplier.load())));
    o.Set("eta",          JsonApi::Number::New(env, static_cast<double>(p.etaSeconds.load())));
    o.Set("error",                JsonApi::String::New(env, p.getError()));
    o.Set("videoEncoderName",     JsonApi::String::New(env, p.getVideoEncoderName()));
    o.Set("videoEncoderFallback", JsonApi::Boolean::New(env, p.videoEncoderFallback.load()));
    o.Set("complete",             JsonApi::Boolean::New(env, p.complete.load()));
    o.Set("failed",               JsonApi::Boolean::New(env, p.failed.load()));

    return o;
}

// video_exportCancel() → bool
JsonApi::Value Video_ExportCancel(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (g_videoRenderer) {
        g_videoRenderer->requestCancel();
        return JsonApi::Boolean::New(env, true);
    }
    return JsonApi::Boolean::New(env, false);
}

// video_computeDurationSeconds(startBeat, endBeat) → number
// Phase 3A: the estimate now derives from the SAME render scope the real export
// uses — the project LoopRegion (via resolveExportScope) — plus the tail policy.
// In production the manual Start/End Bar inputs are hidden, so the renderer sends
// (0, -1); those reach here as a debug-only bounds override that is inert outside
// XLETH_DEBUG, so the estimate reflects the scoped loop region (not the full
// timeline) and is NOT driven by stale hidden manual-bar values.
//
// The real tail length is unknown before render, so the estimate adds the tail
// CAP (tailMaxSeconds) for tailClamp; hardCut adds nothing. wrap (Phase 3B) also
// adds NOTHING: its tail folds back into the region head, so the exported file is
// exactly the region length — the cap is internal working audio, not output.
// NOTE: Assumes constant tempo. Update if tempo automation lands.
JsonApi::Value Video_ComputeDurationSeconds(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) return JsonApi::Number::New(env, 0.0);

    const bool   hasS = info.Length() >= 1 && info[0].IsNumber();
    const bool   hasE = info.Length() >= 2 && info[1].IsNumber();
    const double sB   = hasS ? info[0].As<JsonApi::Number>().DoubleValue() : 0.0;
    const double eB   = hasE ? info[1].As<JsonApi::Number>().DoubleValue() : -1.0;

    const double bpm = g_timeline->getBPM();
    if (bpm <= 0.0) return JsonApi::Number::New(env, 0.0);

    // Same scope resolution as the export start paths (LoopRegion-derived; debug
    // bounds override only under XLETH_DEBUG with an explicit eB > sB).
    const auto scope = resolveExportScope(*g_timeline, hasS, sB, hasE, eB);
    const double captureBeats =
        RenderClock::ppqToBeats(scope.captureEndTick - scope.captureStartTick);
    double seconds = std::max(0.0, captureBeats * 60.0 / bpm);

    // Add the tail cap (rate cancels: maxTailSamples / sr == tailMaxSeconds).
    // Scope-aware so wrap (which folds, adding no duration) stays region-length,
    // and a non-scoped wrap fall-back (→ tailClamp) is estimated with the cap.
    constexpr double kNominalSr = 48000.0;
    const auto tail = xleth::resolveTailPlanForScope(
        g_timeline->getLoopRegion(), kNominalSr, scope.scoped);
    if (tail.mode == xleth::TailRenderMode::TailClamp)
        seconds += static_cast<double>(tail.maxTailSamples) / kNominalSr;

    return JsonApi::Number::New(env, seconds);
}

// ── Sample Export / Swap ──────────────────────────────────────────────────────

// Probe audio stream info (native sample rate + duration) via FFmpeg.
// Returns { 44100, 0.0 } on failure.
// (Struct + forward declaration live above Project_Load — see ~line 2724.)
ProbedAudioInfo probeAudioInfo(const std::string& filePath)
{
    ProbedAudioInfo out{ 44100, 0.0 };
    AVFormatContext* fmt = nullptr;
    if (xleth::openMediaFile(&fmt, filePath.c_str()) < 0)
        return out;
    if (avformat_find_stream_info(fmt, nullptr) >= 0) {
        if (fmt->duration != AV_NOPTS_VALUE)
            out.duration = static_cast<double>(fmt->duration) / AV_TIME_BASE;
        for (unsigned int i = 0; i < fmt->nb_streams; ++i) {
            if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
                out.sampleRate = fmt->streams[i]->codecpar->sample_rate;
                break;
            }
        }
    }
    avformat_close_input(&fmt);
    return out;
}

namespace {

// Append a WAV smpl chunk (root note) to an existing WAV file, then update
// the RIFF size field at offset 4. The smpl chunk is 44 bytes (8 hdr + 36 data).
void appendSmplChunk(const juce::File& file, int rootNote, double sampleRate)
{
    if (rootNote < 0 || !file.existsAsFile()) return;

    juce::FileOutputStream fout(file, 0); // 0 = unbuffered, supports setPosition
    if (!fout.openedOk()) return;

    const int64_t fileSize = file.getSize();

    auto writeLe32 = [&](uint32_t v) {
        uint8_t b[4] = { (uint8_t)v, (uint8_t)(v>>8), (uint8_t)(v>>16), (uint8_t)(v>>24) };
        fout.write(b, 4);
    };

    // Append smpl chunk at end
    fout.setPosition(fileSize);
    fout.write("smpl", 4);
    writeLe32(36);                                                // chunk data size
    writeLe32(0);                                                 // Manufacturer
    writeLe32(0);                                                 // Product
    writeLe32(sampleRate > 0
        ? static_cast<uint32_t>(1000000000.0 / sampleRate) : 0); // Sample Period (ns)
    writeLe32(static_cast<uint32_t>(rootNote));                   // MIDI Unity Note
    writeLe32(0);                                                 // MIDI Pitch Fraction
    writeLe32(0);                                                 // SMPTE Format
    writeLe32(0);                                                 // SMPTE Offset
    writeLe32(0);                                                 // Num Sample Loops
    writeLe32(0);                                                 // Sampler Data

    // Update RIFF size at offset 4: new RIFF size = (fileSize + 44) - 8
    const uint32_t newRiffSize = static_cast<uint32_t>(fileSize - 8 + 44);
    fout.setPosition(4);
    writeLe32(newRiffSize);
    fout.flush();
}

} // namespace

// audio_exportRegion(regionId) → { success, path, duration }
// Decodes the region audio at native source sample rate and writes it to
// exports/{SourceName}_{Label}_{RegionName}.wav. Appends a smpl chunk if
// region.rootNote >= 0.
JsonApi::Value Audio_ExportRegion(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    auto fail = [&](const char* msg) -> JsonApi::Value {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, false));
        o.Set("error",   JsonApi::String::New(env, msg));
        return o;
    };

    if (!isInitialised() || !g_timeline || !sampleBank || !g_projectManager)
        return fail("Engine not initialised.");
    if (info.Length() < 1 || !info[0].IsNumber())
        return fail("audio_exportRegion(regionId: number)");
    if (!g_projectManager->hasProjectDir())
        return fail("No project directory — save project first.");

    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.exportRegion");

    const SampleRegion* region = g_timeline->getRegion(regionId);
    if (!region) return fail("Region not found.");

    const SourceMedia* source = g_timeline->getSource(region->sourceId);
    if (!source) return fail("Source not found for region.");

    // Build filename using the caller-supplied naming format (default: sampleNameOnly).
    const std::string format = (info.Length() >= 2 && info[1].IsString())
        ? info[1].As<JsonApi::String>().Utf8Value()
        : "sampleNameOnly";
    const std::string srcStem = juce::File(juce::String(source->fileName))
                                     .getFileNameWithoutExtension()
                                     .toStdString();
    const std::string labelStr = sampleLabelToString(region->label);
    std::string filename = buildExportFilename(srcStem, labelStr, region->name, format);

    const std::string outputPath = g_projectManager->getExportsDir() + "/" + filename;

    // Swap-aware: if the region has swapped-in audio (edited via Sample Sandbox and
    // applied through Swap Audio), export THAT file in full rather than re-decoding
    // the original source at [startTime, endTime] — mirrors Audio_LoadRegionAudio.
    int sampleId = -1;
    int nativeRate = 0;
    if (region->hasSwappedAudio && !region->swappedAudioPath.empty()) {
        const auto probed = probeAudioInfo(region->swappedAudioPath);
        nativeRate = probed.sampleRate;
        const double endT = probed.duration > 0.0 ? probed.duration : 3600.0;
        sampleId = sampleBank->loadSampleFromSource(
            region->swappedAudioPath, 0.0, endT, static_cast<double>(nativeRate));
    } else {
        // Probe the source's native sample rate — export at native rate, no resampling.
        nativeRate = probeAudioInfo(source->filePath).sampleRate;
        // Decode region audio with nativeRate as target so SWR is a no-op (src==dst).
        sampleId = sampleBank->loadSampleFromSource(
            source->filePath, region->startTime, region->endTime,
            static_cast<double>(nativeRate));
    }
    if (sampleId < 0) return fail("Audio decode failed.");

    const juce::AudioBuffer<float>* buf = sampleBank->getSample(sampleId);
    if (!buf || buf->getNumSamples() == 0) return fail("Empty audio buffer.");

    // Write WAV using JUCE (clean, cross-platform, handles format correctly)
    juce::WavAudioFormat wavFmt;
    auto outFile = juce::File(juce::String(outputPath)); // auto avoids most-vexing-parse
    // JUCE opens an existing file at its END: re-exporting the same name appended
    // after the old WAV, whose header still said the old length (issue #26).
    if (outFile.existsAsFile() && !outFile.deleteFile()) return fail("Cannot replace the existing export.");
    auto outStream = outFile.createOutputStream();
    if (!outStream || !outStream->openedOk())
        return fail("Cannot create output file.");

    std::unique_ptr<juce::AudioFormatWriter> writer(
        wavFmt.createWriterFor(
            outStream.release(),                          // WavAudioFormat takes ownership
            static_cast<double>(nativeRate),
            static_cast<unsigned int>(buf->getNumChannels()),
            16, {}, 0));
    if (!writer) return fail("WAV writer creation failed.");

    writer->writeFromAudioSampleBuffer(*buf, 0, buf->getNumSamples());
    writer.reset(); // flush + close file

    // Append smpl chunk with root note (file must be closed first)
    // Slot 0 is the region's own audio, which is what this export writes.
    if (region->slot(0).rootNote >= 0)
        appendSmplChunk(outFile, region->slot(0).rootNote, static_cast<double>(nativeRate));

    // Actual written duration, not the (possibly stale, swap-agnostic) region span.
    const double duration = static_cast<double>(buf->getNumSamples()) / nativeRate;
    log.done(filename);

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("success",  JsonApi::Boolean::New(env, true));
    result.Set("path",     JsonApi::String::New(env, outputPath));
    result.Set("duration", JsonApi::Number::New(env, duration));
    return result;
}

// audio_swapRegionAudio(regionId, processedFilePath) → { success, swappedPath }
// Copies the processed WAV to swapped/, loads it into SampleBank at engine rate,
// remaps the region in MixEngine, and sets region.hasSwappedAudio = true.
JsonApi::Value Audio_SwapRegionAudio(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    auto fail = [&](const char* msg) -> JsonApi::Value {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, false));
        o.Set("error",   JsonApi::String::New(env, msg));
        return o;
    };

    if (!isInitialised() || !g_timeline || !sampleBank || !audioEngine || !g_projectManager)
        return fail("Engine not initialised.");
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString())
        return fail("audio_swapRegionAudio(regionId: number, processedFilePath: string)");
    if (!g_projectManager->hasProjectDir())
        return fail("No project directory — save project first.");

    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    const std::string srcPath = info[1].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("audio.swapRegionAudio");

    SampleRegion* region = g_timeline->getRegionMutable(regionId);
    if (!region) return fail("Region not found.");

    auto srcFile = juce::File(juce::String(srcPath));
    if (!srcFile.existsAsFile()) return fail("Processed file not found.");

    // Copy to swapped/ as r<regionId>_<name>: two regions swapped from same-named
    // files each keep their own copy (issue #26). A file already in place is kept.
    const std::string prefix = "r" + std::to_string(regionId) + "_";
    std::string destName = srcFile.getFileName().toStdString();
    if (destName.rfind(prefix, 0) != 0) destName = prefix + destName;
    const std::string destPath = g_projectManager->getSwappedDir() + "/" + destName;
    auto destFile = juce::File(juce::String(destPath));
    if (destFile != srcFile) {
        if (destFile.existsAsFile()) destFile.deleteFile();
        if (!srcFile.copyFileTo(destFile)) return fail("File copy to swapped/ failed.");
    }

    // Load swapped audio at engine rate. Probe real file duration first —
    // passing a huge endTime (e.g. 999999.0) makes SampleBank reserve a buffer
    // sized for that duration, which blows the allocator.
    const auto probed = probeAudioInfo(destPath);
    const double endT = probed.duration > 0.0 ? probed.duration : 3600.0;
    const double engineRate = g_timeline->getSampleRate();
    const int sampleId = sampleBank->loadSampleFromSource(destPath, 0.0, endT, engineRate);
    if (sampleId < 0) return fail("Failed to decode swapped audio.");
    triggerMipmapGeneration(sampleId, destPath, /*saveXlpeak=*/true);

    audioEngine->getMixEngine().mapRegionToSample(regionId, sampleId);
    refreshSamplerForRegion(regionId);

    region->swappedAudioPath        = destPath;
    region->hasSwappedAudio         = true;
    region->swappedAudioDurationSec = probed.duration > 0.0 ? probed.duration : 0.0;

    log.done(destFile.getFileName().toStdString());

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("success",     JsonApi::Boolean::New(env, true));
    result.Set("swappedPath", JsonApi::String::New(env, destPath));
    return result;
}

// audio_revertRegionAudio(regionId) → { success }
// Reloads the original region audio from its source file, remaps it in
// MixEngine, and clears region.hasSwappedAudio.
JsonApi::Value Audio_RevertRegionAudio(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    auto fail = [&](const char* msg) -> JsonApi::Value {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, false));
        o.Set("error",   JsonApi::String::New(env, msg));
        return o;
    };

    if (!isInitialised() || !g_timeline || !sampleBank || !audioEngine)
        return fail("Engine not initialised.");
    if (info.Length() < 1 || !info[0].IsNumber())
        return fail("audio_revertRegionAudio(regionId: number)");

    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.revertRegionAudio");

    SampleRegion* region = g_timeline->getRegionMutable(regionId);
    if (!region) return fail("Region not found.");

    const SourceMedia* source = g_timeline->getSource(region->sourceId);
    if (!source) return fail("Source not found for region.");

    const double engineRate = g_timeline->getSampleRate();
    const int sampleId = sampleBank->loadSampleFromSource(
        source->filePath, region->startTime, region->endTime, engineRate);
    if (sampleId < 0) return fail("Failed to decode original audio.");
    triggerMipmapGeneration(sampleId, source->filePath, /*saveXlpeak=*/false);

    audioEngine->getMixEngine().mapRegionToSample(regionId, sampleId);
    refreshSamplerForRegion(regionId);

    region->swappedAudioPath        = "";
    region->hasSwappedAudio         = false;
    region->swappedAudioDurationSec = 0.0;

    log.done(region->name);

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("success", JsonApi::Boolean::New(env, true));
    return result;
}

// audio_loadRegionAudio(regionId) → sampleId
// Swap-aware: decodes from the region's swappedAudioPath if hasSwappedAudio is
// set, otherwise from the region's source at [startTime, endTime]. Loads into
// SampleBank and maps the region → sample in MixEngine. Returns -1 on failure.
JsonApi::Value Audio_LoadRegionAudio(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !sampleBank || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return JsonApi::Number::New(env, -1);
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_loadRegionAudio(regionId: number)")
            .ThrowAsJavaScriptException();
        return JsonApi::Number::New(env, -1);
    }

    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.loadRegionAudio");

    const SampleRegion* region = g_timeline->getRegion(regionId);
    if (!region) {
        log.done("no region");
        return JsonApi::Number::New(env, -1);
    }

    const double engineRate = audioEngine->getSampleRate();
    int sampleId = -1;

    RegionAudioOrigin want;
    if (!regionAudioOriginFor(*region, engineRate, want)) {
        const bool swapped = region->hasSwappedAudio && !region->swappedAudioPath.empty();
        if (!swapped && !g_timeline->getSource(region->sourceId)) { log.done("no source"); return JsonApi::Number::New(env, -1); }
        log.done("decode failed");
        return JsonApi::Number::New(env, -1);
    }
    // The waveform mipmap follows the same file; only swapped audio (a file of
    // its own) keeps a .xlpeak sidecar.
    const std::string& mipmapSourcePath = want.path;
    const bool mipmapSaveXlpeak = want.toContainerEnd;

    // Already holding exactly this? (project_load decoded it, or an earlier
    // call did.) Then there is nothing to decode, nothing to remap and no clip
    // render to invalidate — only the waveform mipmap may still be missing,
    // and asking for it twice is harmless. See g_regionAudioOrigin.
    {
        const int mapped = audioEngine->getMixEngine().getSampleIdForRegionSlot(regionId, 0);
        const auto have = g_regionAudioOrigin.find(regionId);
        if (mapped >= 0 && have != g_regionAudioOrigin.end()
            && have->second.sampleId == mapped && have->second.sameSource(want)
            && sampleBank->getSample(mapped) != nullptr)
        {
            triggerMipmapGeneration(mapped, mipmapSourcePath, mipmapSaveXlpeak);
            log.done(std::to_string(mapped) + " (already loaded)");
            return JsonApi::Number::New(env, mapped);
        }
    }

    {
        SampleBank::SourceRequest req;
        req.filePath       = want.path;
        req.startTimeSec   = want.startTimeSec;
        req.endTimeSec     = want.endTimeSec;
        req.toContainerEnd = want.toContainerEnd;
        req.sampleRate     = want.sampleRate;
        sampleId = sampleBank->loadSamplesFromSources({ req }, engineRate).front();
    }

    if (sampleId < 0) { log.done("decode failed"); return JsonApi::Number::New(env, -1); }
    triggerMipmapGeneration(sampleId, mipmapSourcePath, mipmapSaveXlpeak);

    audioEngine->getMixEngine().mapRegionToSample(regionId, sampleId);
    want.sampleId = sampleId;
    g_regionAudioOrigin[regionId] = want;
    // Samplers copy their PCM: rebuild the ones this remap just made stale.
    refreshStaleSamplers();

    // Now that this region's audio is mapped, warm clip caches for any clips
    // referencing it that have non-identity processing params (pitch/stretch/reverse).
    // This is critical for project reload — refreshAllClipCaches() runs before
    // region audio is loaded, so clips miss their initial cache warm.
    {
        auto& mix = audioEngine->getMixEngine();
        for (const Clip* c : g_timeline->getAllClips()) {
            if (!c || c->regionId != regionId) continue;
            if (mix.clipNeedsCacheRender(*c)) mix.invalidateClipCache(c->id, "audio_loadRegionAudio");
        }
    }

    log.done(std::to_string(sampleId));
    return JsonApi::Number::New(env, sampleId);
}

// ─── Sample slots (layers) ───────────────────────────────────────────────────
// Slot 0 always plays the region's own audio, so it has no dedicated loader —
// changing it is what audio_swapRegionAudio already does, and that path is
// untouched by these handlers. Slots 1..7 own an independent file copied into
// the project's slots/ directory.
//
// Every one of these mutates the Timeline through UndoManager
// (SetSamplerSettingsCommand carries the whole slot vector), so add / remove /
// retarget are all undoable in one step.

// Copy `srcPath` into the project's slots/ dir, decode it into SampleBank, and
// register it for {regionId, slotIndex}. Returns the destination path, or an
// empty string on failure (with `err` set).
static std::string installSlotAudio(int regionId, int slotIndex,
                                    const std::string& srcPath,
                                    std::string& err)
{
    if (!g_projectManager || !g_projectManager->hasProjectDir()) {
        err = "No project directory — save project first.";
        return {};
    }
    if (!sampleBank || !audioEngine || !g_timeline) {
        err = "Engine not initialised.";
        return {};
    }

    auto srcFile = juce::File(juce::String(srcPath));
    if (!srcFile.existsAsFile()) { err = "Audio file not found."; return {}; }

    // Namespace the copy by region+slot so two slots that load the same file
    // (or the same slot reloaded) never collide in slots/.
    const std::string destName = "r" + std::to_string(regionId)
                               + "_s" + std::to_string(slotIndex) + "_"
                               + srcFile.getFileName().toStdString();
    const std::string destPath = g_projectManager->getSlotsDir() + "/" + destName;

    auto destFile = juce::File(juce::String(destPath));
    destFile.getParentDirectory().createDirectory();
    if (destFile.existsAsFile()) destFile.deleteFile();
    if (!srcFile.copyFileTo(destFile)) { err = "File copy to slots/ failed."; return {}; }

    // Probe first: passing a huge endTime makes SampleBank reserve a buffer for
    // that duration, which blows the allocator.
    const auto probed = probeAudioInfo(destPath);
    const double endT = probed.duration > 0.0 ? probed.duration : 3600.0;
    const double engineRate = audioEngine->getSampleRate();

    const int sampleId = sampleBank->loadSampleFromSource(destPath, 0.0, endT, engineRate);
    if (sampleId < 0) { err = "Failed to decode slot audio."; return {}; }
    triggerMipmapGeneration(sampleId, destPath, /*saveXlpeak=*/true);

    audioEngine->getMixEngine().mapRegionSlotToSample(regionId, slotIndex, sampleId);
    return destPath;
}

// timeline_addSampleSlot(regionId, filePath) → { success, slotIndex?, error? }
// Appends a new layer carrying its own audio. Fails when the region already
// holds MAX_SAMPLE_SLOTS layers.
JsonApi::Value Timeline_AddSampleSlot(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    auto fail = [&](const char* msg) -> JsonApi::Value {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, false));
        o.Set("error",   JsonApi::String::New(env, msg));
        return o;
    };

    if (!isInitialised() || !g_timeline || !g_undoManager) return fail("Engine not initialised.");
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString())
        return fail("timeline_addSampleSlot(regionId: number, filePath: string)");

    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    const std::string srcPath = info[1].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("timeline.addSampleSlot");

    const SampleRegion* r = g_timeline->getRegion(regionId);
    if (!r) return fail("Region not found.");
    if (r->slotCount() >= MAX_SAMPLE_SLOTS) return fail("All 8 slots are in use.");

    const int newIndex = r->slotCount();

    std::string err;
    const std::string destPath = installSlotAudio(regionId, newIndex, srcPath, err);
    if (destPath.empty()) return fail(err.c_str());

    SamplerSettings s = samplerSettingsFromRegion(*r);
    SampleSlot slot;
    slot.audioFilePath = destPath;
    slot.name = juce::File(juce::String(destPath)).getFileNameWithoutExtension().toStdString();
    // A fresh layer starts neutral: same root note as slot 0 so it plays in
    // unison until the user tunes it.
    slot.rootNote = r->slot(0).rootNote;
    s.slots.push_back(std::move(slot));

    g_undoManager->execute(
        std::make_unique<SetSamplerSettingsCommand>(regionId, s, *g_timeline), *g_timeline);
    refreshSamplerForRegion(regionId);

    log.done("slot " + std::to_string(newIndex));

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success",   JsonApi::Boolean::New(env, true));
    out.Set("slotIndex", JsonApi::Number::New(env, newIndex));
    return out;
}

// timeline_removeSampleSlot(regionId, slotIndex) → { success, error? }
// Slot 0 cannot be removed — it IS the region's own sample.
JsonApi::Value Timeline_RemoveSampleSlot(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    auto fail = [&](const char* msg) -> JsonApi::Value {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, false));
        o.Set("error",   JsonApi::String::New(env, msg));
        return o;
    };

    if (!isInitialised() || !g_timeline || !g_undoManager) return fail("Engine not initialised.");
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber())
        return fail("timeline_removeSampleSlot(regionId: number, slotIndex: number)");

    const int regionId  = info[0].As<JsonApi::Number>().Int32Value();
    const int slotIndex = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.removeSampleSlot");

    const SampleRegion* r = g_timeline->getRegion(regionId);
    if (!r) return fail("Region not found.");
    if (slotIndex <= 0) return fail("Slot 1 holds the region's own sample and cannot be removed.");
    if (slotIndex >= r->slotCount()) return fail("Slot index out of range.");

    SamplerSettings s = samplerSettingsFromRegion(*r);
    s.slots.erase(s.slots.begin() + slotIndex);
    if (s.slots.empty()) s.slots.emplace_back();

    g_undoManager->execute(
        std::make_unique<SetSamplerSettingsCommand>(regionId, s, *g_timeline), *g_timeline);

    // Removing a slot shifts every higher slot down by one, so the whole
    // {regionId, slot} → SampleBank table for this region is rebuilt from the
    // post-command slot list rather than patched.
    auto& mix = audioEngine->getMixEngine();
    mix.unmapAllRegionSlots(regionId);
    if (const SampleRegion* updated = g_timeline->getRegion(regionId)) {
        for (int i = 1; i < updated->slotCount(); ++i) {
            const std::string& path = updated->slot(i).audioFilePath;
            if (path.empty()) continue;
            std::string err;
            installSlotAudio(regionId, i, path, err);
        }
    }
    refreshSamplerForRegion(regionId);

    log.done("slot " + std::to_string(slotIndex));

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success", JsonApi::Boolean::New(env, true));
    return out;
}

// timeline_setSlotAudio(regionId, slotIndex, filePath) → { success, error? }
// Retargets one layer's audio, leaving that slot's tuning/level/trim/loop —
// and every other slot — untouched. Slot 0 is rejected: swapping the region's
// own audio is audio_swapRegionAudio's job.
JsonApi::Value Timeline_SetSlotAudio(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    auto fail = [&](const char* msg) -> JsonApi::Value {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, false));
        o.Set("error",   JsonApi::String::New(env, msg));
        return o;
    };

    if (!isInitialised() || !g_timeline || !g_undoManager) return fail("Engine not initialised.");
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsString())
        return fail("timeline_setSlotAudio(regionId: number, slotIndex: number, filePath: string)");

    const int regionId  = info[0].As<JsonApi::Number>().Int32Value();
    const int slotIndex = info[1].As<JsonApi::Number>().Int32Value();
    const std::string srcPath = info[2].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("timeline.setSlotAudio");

    const SampleRegion* r = g_timeline->getRegion(regionId);
    if (!r) return fail("Region not found.");
    if (slotIndex <= 0) return fail("Use audio_swapRegionAudio to change slot 1's audio.");
    if (slotIndex >= r->slotCount()) return fail("Slot index out of range.");

    std::string err;
    const std::string destPath = installSlotAudio(regionId, slotIndex, srcPath, err);
    if (destPath.empty()) return fail(err.c_str());

    SamplerSettings s = samplerSettingsFromRegion(*r);
    // Audio only — the slot keeps every setting it already had.
    s.slots[static_cast<size_t>(slotIndex)].audioFilePath = destPath;
    s.slots[static_cast<size_t>(slotIndex)].name =
        juce::File(juce::String(destPath)).getFileNameWithoutExtension().toStdString();

    g_undoManager->execute(
        std::make_unique<SetSamplerSettingsCommand>(regionId, s, *g_timeline), *g_timeline);
    refreshSamplerForRegion(regionId);

    log.done("slot " + std::to_string(slotIndex));

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success", JsonApi::Boolean::New(env, true));
    return out;
}

// Render slot 0's own audio to a standalone WAV in the project's slots/ dir.
// Slot 0 has no file of its own when the region is unswapped — its PCM is
// decoded on the fly from the source at [startTime, endTime] — so duplicating
// it needs a real file to feed installSlotAudio the same way slots 1..7
// already have one. Caller deletes the returned staging file once
// installSlotAudio has copied it into its final namespaced destination.
static std::string renderRegionAudioToTempFile(int regionId, std::string& err)
{
    if (!g_timeline || !sampleBank || !g_projectManager) { err = "Engine not initialised."; return {}; }
    const SampleRegion* region = g_timeline->getRegion(regionId);
    if (!region) { err = "Region not found."; return {}; }
    const SourceMedia* source = g_timeline->getSource(region->sourceId);
    if (!source) { err = "Source not found for region."; return {}; }

    const int nativeRate = probeAudioInfo(source->filePath).sampleRate;
    const int sampleId = sampleBank->loadSampleFromSource(
        source->filePath, region->startTime, region->endTime,
        static_cast<double>(nativeRate));
    if (sampleId < 0) { err = "Audio decode failed."; return {}; }

    const juce::AudioBuffer<float>* buf = sampleBank->getSample(sampleId);
    if (!buf || buf->getNumSamples() == 0) { err = "Empty audio buffer."; return {}; }

    const std::string tempPath = g_projectManager->getSlotsDir() + "/_dup_stage_"
                                + std::to_string(regionId) + ".wav";
    auto outFile = juce::File(juce::String(tempPath));
    outFile.getParentDirectory().createDirectory();
    if (outFile.existsAsFile()) outFile.deleteFile();
    auto outStream = outFile.createOutputStream();
    if (!outStream || !outStream->openedOk()) { err = "Cannot create staging file."; return {}; }

    juce::WavAudioFormat wavFmt;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wavFmt.createWriterFor(
            outStream.release(), static_cast<double>(nativeRate),
            static_cast<unsigned int>(buf->getNumChannels()), 16, {}, 0));
    if (!writer) { err = "WAV writer creation failed."; return {}; }
    writer->writeFromAudioSampleBuffer(*buf, 0, buf->getNumSamples());
    writer.reset();  // flush + close before the caller reads it back

    return tempPath;
}

// timeline_duplicateSampleSlot(regionId, sourceSlotIndex) → { success, slotIndex?, error? }
// Appends a new layer that is a full copy of an existing one: a fresh copy of
// its audio file AND every tuning/level/trim/loop/MANGLE/PREP/destructive-flag
// setting the source slot carries — everything but the mute/solo flags, so the
// new layer starts audible even if the one it was copied from was soloed.
// Slot 0's audio has no standalone file of its own (its PCM comes from the
// region, decoded on the fly), so duplicating it renders that audio to a WAV
// first — the swapped file directly if the region has one, otherwise a fresh
// decode of the region's own [startTime, endTime] range from source.
JsonApi::Value Timeline_DuplicateSampleSlot(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    auto fail = [&](const char* msg) -> JsonApi::Value {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, false));
        o.Set("error",   JsonApi::String::New(env, msg));
        return o;
    };

    if (!isInitialised() || !g_timeline || !g_undoManager) return fail("Engine not initialised.");
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber())
        return fail("timeline_duplicateSampleSlot(regionId: number, sourceSlotIndex: number)");

    const int regionId        = info[0].As<JsonApi::Number>().Int32Value();
    const int sourceSlotIndex = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.duplicateSampleSlot");

    const SampleRegion* r = g_timeline->getRegion(regionId);
    if (!r) return fail("Region not found.");
    if (sourceSlotIndex < 0 || sourceSlotIndex >= r->slotCount())
        return fail("Source slot index out of range.");
    if (r->slotCount() >= MAX_SAMPLE_SLOTS) return fail("All 8 slots are in use.");

    const int newIndex = r->slotCount();

    std::string err;
    bool stagedTempFile = false;
    std::string srcPath;
    if (sourceSlotIndex == 0) {
        if (r->hasSwappedAudio && !r->swappedAudioPath.empty()) {
            srcPath = r->swappedAudioPath;
        } else {
            srcPath = renderRegionAudioToTempFile(regionId, err);
            if (srcPath.empty()) return fail(err.c_str());
            stagedTempFile = true;
        }
    } else {
        srcPath = r->slot(sourceSlotIndex).audioFilePath;
        if (srcPath.empty()) return fail("Source slot has no audio file.");
    }

    const std::string destPath = installSlotAudio(regionId, newIndex, srcPath, err);
    if (stagedTempFile) juce::File(juce::String(srcPath)).deleteFile();
    if (destPath.empty()) return fail(err.c_str());

    SamplerSettings s = samplerSettingsFromRegion(*r);
    SampleSlot slot = r->slot(sourceSlotIndex);   // full copy: tuning/level/trim/loop/mangle/prep/flags
    slot.audioFilePath = destPath;
    slot.name = slot.name.empty()
        ? juce::File(juce::String(destPath)).getFileNameWithoutExtension().toStdString()
        : slot.name + " copy";
    slot.mute = false;
    slot.solo = false;
    s.slots.push_back(std::move(slot));

    g_undoManager->execute(
        std::make_unique<SetSamplerSettingsCommand>(regionId, s, *g_timeline), *g_timeline);
    refreshSamplerForRegion(regionId);

    log.done("slot " + std::to_string(newIndex) + " <- " + std::to_string(sourceSlotIndex));

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success",   JsonApi::Boolean::New(env, true));
    out.Set("slotIndex", JsonApi::Number::New(env, newIndex));
    return out;
}

// audio_probeAudioDuration(filePath) → number (seconds, 0 on failure)
// Needed by UI to fetch waveform peaks from a swapped audio file.
JsonApi::Value Audio_ProbeAudioDuration(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (info.Length() < 1 || !info[0].IsString()) {
        JsonApi::TypeError::New(env, "audio_probeAudioDuration(filePath: string)")
            .ThrowAsJavaScriptException();
        return JsonApi::Number::New(env, 0.0);
    }
    const std::string path = info[0].As<JsonApi::String>().Utf8Value();
    return JsonApi::Number::New(env, probeAudioInfo(path).duration);
}

// ─── Sample Video Export / Swap ─────────────────────────────────────────────
// Mirrors the Sample Audio Export/Swap feature above, but for the VIDEO stream
// only — the region's audio (audioFilePath / swappedAudioPath) is never
// touched by any of these three functions.

// Find a clip referencing regionId on a non-fullscreen track and (re)schedule
// its proxy transcode. Same clip-selection logic as timeline_modifyRegion's
// trim-change branch (XlethEngineService.cpp, Timeline_ModifyRegion) — kept as
// a private helper here since both Swap and Revert Video need it.
static void reenqueueRegionProxy(int regionId, bool forceRetranscode = false) {
    if (!g_timeline) return;
    const GridLayout& gl = g_timeline->getGridLayout();
    std::unordered_set<int> fullscreenTracks;
    for (const auto& fl : gl.fullscreenLayers) {
        if (fl.trackId >= 0 && !fl.hasBox) fullscreenTracks.insert(fl.trackId);
    }
    for (const Clip* c : g_timeline->getAllClips()) {
        if (!c || c->regionId != regionId) continue;
        if (fullscreenTracks.count(c->trackId)) continue;
        maybeEnqueueRegionProxy(regionId, c->trackId, forceRetranscode);
        break;  // dedup in ProxyManager; one trigger is enough
    }
}

// Mux a VIDEO-ONLY file (already fully encoded, e.g. by
// ProxyTranscoder::transcodeSectionHQX) together with a separately-decoded PCM
// audio buffer into one output .mov. The video stream is STREAM-COPIED — it is
// already final-quality DNxHR, so re-decoding/re-encoding it here would only
// cost time and generation loss for nothing. The audio buffer is freshly
// encoded to PCM_S16LE: lossless, and needs no swr resampling since the caller
// decodes the buffer at exactly `audioSampleRate` already. audioBuffer may be
// nullptr/empty (source had no decodable audio) — the output is then a valid,
// playable video-only .mov.
static bool muxVideoSectionWithAudio(const std::string& videoOnlyPath,
                                     const juce::AudioBuffer<float>* audioBuffer,
                                     double audioSampleRate,
                                     const std::string& outputPath)
{
    AVFormatContext* inFmt          = nullptr;
    AVFormatContext* outFmt         = nullptr;
    AVCodecContext*  audEnc         = nullptr;
    AVFrame*         audFrame       = nullptr;
    AVPacket*        pkt            = av_packet_alloc();
    bool             headerWritten  = false;
    int              inVideoIdx     = -1;
    AVStream*        outVideoStream = nullptr;
    AVStream*        outAudioStream = nullptr;

    auto cleanup = [&]() {
        if (headerWritten && outFmt) av_write_trailer(outFmt);
        if (pkt)      av_packet_free(&pkt);
        if (audFrame) av_frame_free(&audFrame);
        if (audEnc)   avcodec_free_context(&audEnc);
        if (outFmt) {
            if (!(outFmt->oformat->flags & AVFMT_NOFILE) && outFmt->pb)
                avio_closep(&outFmt->pb);
            avformat_free_context(outFmt);
        }
        if (inFmt) avformat_close_input(&inFmt);
    };

    if (xleth::openMediaFile(&inFmt, videoOnlyPath.c_str()) < 0) {
        std::cerr << "[Video Export] Failed to reopen encoded video for muxing: "
                  << videoOnlyPath << "\n";
        cleanup(); return false;
    }
    if (avformat_find_stream_info(inFmt, nullptr) < 0) { cleanup(); return false; }
    inVideoIdx = av_find_best_stream(inFmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (inVideoIdx < 0) {
        std::cerr << "[Video Export] No video stream in encoded section\n";
        cleanup(); return false;
    }
    AVStream* inVideoStream = inFmt->streams[inVideoIdx];

    if (avformat_alloc_output_context2(&outFmt, nullptr, "mov", outputPath.c_str()) < 0 || !outFmt) {
        cleanup(); return false;
    }

    outVideoStream = avformat_new_stream(outFmt, nullptr);
    if (!outVideoStream ||
        avcodec_parameters_copy(outVideoStream->codecpar, inVideoStream->codecpar) < 0) {
        cleanup(); return false;
    }
    outVideoStream->codecpar->codec_tag = 0;   // let the mov muxer pick its own fourcc
    outVideoStream->time_base = inVideoStream->time_base;

    // Open + validate the PCM encoder BEFORE calling avformat_new_stream for it —
    // once a stream is added to outFmt there is no API to remove it, so on the
    // (unlikely) chance avcodec_open2 fails we must not have created the stream
    // yet, or avformat_write_header would choke on a stream with no codecpar.
    const bool wantAudio = audioBuffer && audioBuffer->getNumSamples() > 0 && audioSampleRate > 0.0;
    if (wantAudio) {
        const AVCodec* audCodec = avcodec_find_encoder(AV_CODEC_ID_PCM_S16LE);
        if (!audCodec) {
            std::cerr << "[Video Export] PCM_S16LE encoder unavailable — exporting video-only\n";
        } else {
            AVCodecContext* trialEnc = avcodec_alloc_context3(audCodec);
            trialEnc->sample_fmt  = AV_SAMPLE_FMT_S16;
            trialEnc->sample_rate = static_cast<int>(audioSampleRate);
            trialEnc->time_base   = AVRational{ 1, trialEnc->sample_rate };
            av_channel_layout_default(&trialEnc->ch_layout, audioBuffer->getNumChannels());
            if (outFmt->oformat->flags & AVFMT_GLOBALHEADER)
                trialEnc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

            if (avcodec_open2(trialEnc, audCodec, nullptr) < 0) {
                std::cerr << "[Video Export] PCM encoder open failed — exporting video-only\n";
                avcodec_free_context(&trialEnc);
            } else {
                outAudioStream = avformat_new_stream(outFmt, nullptr);
                if (outAudioStream &&
                    avcodec_parameters_from_context(outAudioStream->codecpar, trialEnc) >= 0) {
                    audEnc = trialEnc;   // ownership transferred
                    outAudioStream->time_base = audEnc->time_base;
                } else {
                    outAudioStream = nullptr;
                    avcodec_free_context(&trialEnc);
                }
            }
        }
    }

    if (!(outFmt->oformat->flags & AVFMT_NOFILE) &&
        avio_open(&outFmt->pb, outputPath.c_str(), AVIO_FLAG_WRITE) < 0) {
        cleanup(); return false;
    }
    if (avformat_write_header(outFmt, nullptr) < 0) { cleanup(); return false; }
    headerWritten = true;

    // ── Stream-copy every video packet ────────────────────────────────────
    {
        AVPacket* vpkt = av_packet_alloc();
        while (vpkt && av_read_frame(inFmt, vpkt) >= 0) {
            if (vpkt->stream_index == inVideoIdx) {
                vpkt->stream_index = outVideoStream->index;
                av_packet_rescale_ts(vpkt, inVideoStream->time_base, outVideoStream->time_base);
                av_interleaved_write_frame(outFmt, vpkt);
            }
            av_packet_unref(vpkt);
        }
        if (vpkt) av_packet_free(&vpkt);
    }

    // ── Encode + write the PCM audio (if any) ─────────────────────────────
    if (outAudioStream && audEnc) {
        audFrame = av_frame_alloc();
        const int channels     = audioBuffer->getNumChannels();
        const int totalSamples = audioBuffer->getNumSamples();
        constexpr int kChunk   = 4096;
        std::vector<int16_t> interleaved(static_cast<size_t>(kChunk) * channels);
        int64_t samplePos = 0;

        auto drainAudioPackets = [&]() {
            while (true) {
                int rc = avcodec_receive_packet(audEnc, pkt);
                if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) break;
                if (rc < 0) break;
                pkt->stream_index = outAudioStream->index;
                av_packet_rescale_ts(pkt, audEnc->time_base, outAudioStream->time_base);
                av_interleaved_write_frame(outFmt, pkt);
                av_packet_unref(pkt);
            }
        };

        for (int offset = 0; offset < totalSamples && audFrame; offset += kChunk) {
            const int n = std::min(kChunk, totalSamples - offset);
            for (int ch = 0; ch < channels; ++ch) {
                const float* src = audioBuffer->getReadPointer(ch, offset);
                for (int i = 0; i < n; ++i) {
                    const float s = std::clamp(src[i], -1.0f, 1.0f);
                    interleaved[static_cast<size_t>(i) * channels + ch] =
                        static_cast<int16_t>(std::lround(s * 32767.0f));
                }
            }
            av_frame_unref(audFrame);
            audFrame->nb_samples  = n;
            audFrame->format      = AV_SAMPLE_FMT_S16;
            audFrame->sample_rate = audEnc->sample_rate;
            av_channel_layout_copy(&audFrame->ch_layout, &audEnc->ch_layout);
            if (av_frame_get_buffer(audFrame, 0) < 0) break;
            if (av_frame_make_writable(audFrame) < 0) break;
            std::memcpy(audFrame->data[0], interleaved.data(),
                        static_cast<size_t>(n) * channels * sizeof(int16_t));
            audFrame->pts = samplePos;
            samplePos += n;

            if (avcodec_send_frame(audEnc, audFrame) < 0) break;
            drainAudioPackets();
        }
        avcodec_send_frame(audEnc, nullptr);   // flush
        drainAudioPackets();
    }

    cleanup();
    return true;
}

// video_exportRegion(regionId) → { success, path, duration }
// Re-encodes the region's TRIMMED section — decoded from the ORIGINAL source
// (never the DNxHR proxy) — to a DNxHR HQX .mov at exports/
// {SourceName}_{Label}_{RegionName}.mov, at source resolution/frame rate,
// including the section's audio. A frame-accurate cut needs a real re-encode:
// the original is almost always inter-frame (H.264 YouTube rips etc.), so a
// stream/file copy can only land on GOP boundaries, not the user's exact trim.
JsonApi::Value Video_ExportRegion(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    auto fail = [&](const char* msg) -> JsonApi::Value {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, false));
        o.Set("error",   JsonApi::String::New(env, msg));
        return o;
    };

    if (!isInitialised() || !g_timeline || !sampleBank || !g_projectManager)
        return fail("Engine not initialised.");
    if (info.Length() < 1 || !info[0].IsNumber())
        return fail("video_exportRegion(regionId: number)");
    if (!g_projectManager->hasProjectDir())
        return fail("No project directory — save project first.");

    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("video.exportRegion");

    const SampleRegion* region = g_timeline->getRegion(regionId);
    if (!region) return fail("Region not found.");

    const SourceMedia* source = g_timeline->getSource(region->sourceId);
    if (!source) return fail("Source not found for region.");
    if (!source->hasVideo) return fail("Region's source has no video stream.");

    auto srcFile = juce::File(juce::String(source->filePath));
    if (!srcFile.existsAsFile()) return fail("Original source video not found.");

    // ── Trim → absolute source-time cut range ─────────────────────────────
    // region->startTime/endTime bound the region's decode buffer in SOURCE-
    // FILE seconds. Within that buffer, smpStart/smpLength are a FINER trim
    // (Sampler panel drag handles) expressed in ENGINE-BUFFER SAMPLES — i.e.
    // samples of the buffer decoded at the engine's OWN sample rate, which is
    // whatever the audio device negotiated, NOT a fixed 44.1/48 kHz (that
    // exact assumption has shipped a pitch bug in this codebase before — see
    // srFactor in the clip export path). We therefore MEASURE the engine rate
    // at call time and convert smpStart/smpLength → seconds using it:
    //     offsetSec   = smpStart  / engineRate
    //     lengthSec   = smpLength / engineRate     (smpLength == 0 ⇒ to the end)
    //     cutInSec    = region->startTime + offsetSec
    //     cutOutSec   = smpLength > 0 ? cutInSec + lengthSec : region->endTime
    const double engineRate = g_timeline->getSampleRate();
    double cutInSec  = region->startTime;
    double cutOutSec = region->endTime;
    if (engineRate > 0.0) {
        cutInSec = region->startTime + static_cast<double>(region->slot(0).smpStart) / engineRate;
        if (region->slot(0).smpLength > 0) {
            cutOutSec = cutInSec
                      + static_cast<double>(region->slot(0).smpLength) / engineRate;
        }
    }
    cutInSec  = std::clamp(cutInSec,  region->startTime, region->endTime);
    cutOutSec = std::clamp(cutOutSec, cutInSec,           region->endTime);
    if (cutOutSec <= cutInSec) return fail("Trimmed section is empty.");

    std::cout << "[Video Export] region=" << regionId
              << " engineRate=" << engineRate << "Hz"
              << " smpStart=" << region->slot(0).smpStart
              << " smpLength=" << region->slot(0).smpLength
              << " -> cut [" << cutInSec << ", " << cutOutSec << ") of "
              << source->filePath << "\n";

    const std::string format = (info.Length() >= 2 && info[1].IsString())
        ? info[1].As<JsonApi::String>().Utf8Value()
        : "sampleNameOnly";
    const std::string srcStem = srcFile.getFileNameWithoutExtension().toStdString();
    const std::string labelStr = sampleLabelToString(region->label);
    std::string filename = buildExportFilename(srcStem, labelStr, region->name, format, "mov");

    const std::string outputPath = g_projectManager->getExportsDir() + "/" + filename;
    const std::string tempVideoPath = outputPath + ".video.tmp.mov";
    juce::File(juce::String(tempVideoPath)).deleteFile();   // stale leftover from a crashed run

    // ── Video: re-encode the exact section, native resolution, DNxHR HQX ──
    if (!ProxyTranscoder::transcodeSectionHQX(source->filePath, tempVideoPath, cutInSec, cutOutSec)) {
        juce::File(juce::String(tempVideoPath)).deleteFile();
        return fail("Video section encode failed.");
    }

    // ── Audio: decode the same section at the source's native rate ────────
    // (mirrors Audio_ExportRegion — native rate, no resampling artifacts)
    const int nativeRate = probeAudioInfo(source->filePath).sampleRate;
    const juce::AudioBuffer<float>* audioBuf = nullptr;
    const int audioSampleId = sampleBank->loadSampleFromSource(
        source->filePath, cutInSec, cutOutSec, static_cast<double>(nativeRate));
    if (audioSampleId >= 0) audioBuf = sampleBank->getSample(audioSampleId);
    if (!audioBuf || audioBuf->getNumSamples() == 0)
        std::cerr << "[Video Export] No audio decoded for section — exporting video-only.\n";

    // ── Mux video (stream-copy) + audio (fresh PCM encode) into one .mov ──
    auto destFile = juce::File(juce::String(outputPath));
    if (destFile.existsAsFile()) destFile.deleteFile();
    const bool muxOk = muxVideoSectionWithAudio(
        tempVideoPath, audioBuf, static_cast<double>(nativeRate), outputPath);
    juce::File(juce::String(tempVideoPath)).deleteFile();
    if (!muxOk) return fail("Mux failed.");

    const double duration = cutOutSec - cutInSec;
    log.done(filename);

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("success",  JsonApi::Boolean::New(env, true));
    result.Set("path",     JsonApi::String::New(env, outputPath));
    result.Set("duration", JsonApi::Number::New(env, duration));
    return result;
}

// video_swapRegionVideo(regionId, replacementFilePath) → { success, swappedPath, durationMismatch }
// Copies the replacement file to swapped/, probes its duration via VideoDecoder,
// then rebinds the region's VIDEO stream ONLY through a single ModifyRegionCommand
// (undoable — mirrors the trim-edit path in Timeline_ModifyRegion). The
// replacement is transcoded through the same on-demand proxy path a normal
// import uses (maybeEnqueueRegionProxy → ProxyTranscoder::transcodeRange), so
// there is no separate/duplicated transcode code. audioFilePath and
// swappedAudioPath are never read or written.
JsonApi::Value Video_SwapRegionVideo(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    auto fail = [&](const char* msg) -> JsonApi::Value {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, false));
        o.Set("error",   JsonApi::String::New(env, msg));
        return o;
    };

    if (!isInitialised() || !g_timeline || !g_undoManager || !g_projectManager)
        return fail("Engine not initialised.");
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString())
        return fail("video_swapRegionVideo(regionId: number, replacementFilePath: string)");
    if (!g_projectManager->hasProjectDir())
        return fail("No project directory — save project first.");

    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    const std::string srcPath = info[1].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("video.swapRegionVideo");

    const SampleRegion* region = g_timeline->getRegion(regionId);
    if (!region) return fail("Region not found.");

    auto srcFile = juce::File(juce::String(srcPath));
    if (!srcFile.existsAsFile()) return fail("Replacement file not found.");

    // Probe the replacement BEFORE copying so a non-video file is rejected
    // without touching disk state.
    VideoDecoder probe;
    if (!probe.open(srcPath) || probe.getWidth() <= 0 || probe.getHeight() <= 0) {
        probe.close();
        return fail("Replacement file has no readable video stream.");
    }
    const double replacementDuration = probe.getDuration();
    const double replacementFps      = probe.getFPS();
    const int    replacementWidth    = probe.getWidth();
    const int    replacementHeight   = probe.getHeight();
    probe.close();

    // Copy into swapped/, prefixed so it never collides with a swapped-audio
    // file of the same basename (they share the project's swapped/ dir).
    const std::string destPath = g_projectManager->getSwappedDir() + "/video_"
                                 + std::to_string(regionId) + "_"
                                 + srcFile.getFileName().toStdString();
    auto destFile = juce::File(juce::String(destPath));
    if (destFile.existsAsFile()) destFile.deleteFile();
    if (!srcFile.copyFileTo(destFile)) return fail("File copy to swapped/ failed.");

    // Duration rule: never time-stretch, never resize the clip. If the
    // replacement's own duration differs from the region's timeline duration
    // by more than one frame, clamp playback to the ORIGINAL duration and
    // report the mismatch so the caller can warn the user.
    const double originalDuration = region->getDuration();
    const double fps = replacementFps > 0.0 ? replacementFps
                      : 30.0; // fallback if probe couldn't determine fps
    const double frameSeconds = 1.0 / fps;
    const bool mismatch = std::abs(replacementDuration - originalDuration) > frameSeconds;

    // Snapshot the FULL current region, mutate only the video-swap fields, and
    // commit through UndoManager as one operation — a single undo restores the
    // previous video binding (proxy fields included), nothing else changes.
    SampleRegion newState = *region;
    newState.swappedVideoPath             = destPath;
    newState.hasSwappedVideo              = true;
    newState.swappedVideoDurationSec      = replacementDuration;
    newState.swappedVideoDurationMismatch = mismatch;
    newState.swappedVideoWidth            = replacementWidth;
    newState.swappedVideoHeight           = replacementHeight;

    g_undoManager->execute(
        std::make_unique<ModifyRegionCommand>(regionId, newState, *g_timeline),
        *g_timeline);

    // The old proxy (if any) was transcoded from the OLD video source — drop it
    // and schedule a fresh one from the swapped file via the normal on-demand
    // proxy pipeline (maybeEnqueueRegionProxy reads region->swappedVideoPath
    // when hasSwappedVideo is set).
    invalidateRegionProxy(regionId);
    reenqueueRegionProxy(regionId, /*forceRetranscode=*/true);

    // The regenerated proxy reuses the SAME on-disk path (<proxiesDir>/<regionId>.mxf,
    // keyed by regionId, not content), so the live-preview GPU frame cache
    // (keyed on path+frameIndex) could otherwise keep serving decoded frames
    // from the video we just replaced. A full clear is cheap (frames are
    // re-decoded lazily on next preview tick) and guarantees no stale frames.
    {
        std::lock_guard<std::mutex> lock(g_previewCompositorMutex);
        if (g_previewRenderCache) g_previewRenderCache->clear();
    }

    log.done(destFile.getFileName().toStdString());

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("success",          JsonApi::Boolean::New(env, true));
    result.Set("swappedPath",      JsonApi::String::New(env, destPath));
    result.Set("durationMismatch", JsonApi::Boolean::New(env, mismatch));
    result.Set("replacementDurationSec", JsonApi::Number::New(env, replacementDuration));
    result.Set("originalDurationSec",    JsonApi::Number::New(env, originalDuration));
    return result;
}

// video_revertRegionVideo(regionId) → { success }
// Clears the video swap and returns the region to streaming its original
// source video, through the same single-command UndoManager path as swap.
JsonApi::Value Video_RevertRegionVideo(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    auto fail = [&](const char* msg) -> JsonApi::Value {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, false));
        o.Set("error",   JsonApi::String::New(env, msg));
        return o;
    };

    if (!isInitialised() || !g_timeline || !g_undoManager)
        return fail("Engine not initialised.");
    if (info.Length() < 1 || !info[0].IsNumber())
        return fail("video_revertRegionVideo(regionId: number)");

    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("video.revertRegionVideo");

    const SampleRegion* region = g_timeline->getRegion(regionId);
    if (!region) return fail("Region not found.");

    SampleRegion newState = *region;
    newState.swappedVideoPath             = "";
    newState.hasSwappedVideo              = false;
    newState.swappedVideoDurationSec      = 0.0;
    newState.swappedVideoDurationMismatch = false;

    g_undoManager->execute(
        std::make_unique<ModifyRegionCommand>(regionId, newState, *g_timeline),
        *g_timeline);

    invalidateRegionProxy(regionId);
    reenqueueRegionProxy(regionId, /*forceRetranscode=*/true);

    {
        std::lock_guard<std::mutex> lock(g_previewCompositorMutex);
        if (g_previewRenderCache) g_previewRenderCache->clear();
    }

    log.done(region->name);

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("success", JsonApi::Boolean::New(env, true));
    return result;
}

// ── Phase 1B — SourcePlayer (Sample Picker preview) ─────────────────────────

// source_loadSource(filePath) → { success, duration }
JsonApi::Value Source_LoadSource(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsString()) {
        JsonApi::TypeError::New(env, "source_loadSource(filePath: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    std::string path = info[0].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("source.loadSource");

    auto& sp = audioEngine->getSourcePlayer();
    const double sampleRate = audioEngine->getSampleRate();
    bool skipped = sp.isCurrentSource(path, sampleRate);
    bool ok = sp.loadSource(path, sampleRate);

    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("success",  JsonApi::Boolean::New(env, ok));
    o.Set("duration", JsonApi::Number::New(env, ok ? sp.getDuration() : 0.0));
    o.Set("skipped",  JsonApi::Boolean::New(env, skipped && ok));
    log.done(ok ? (skipped ? "skipped" : "ok") : "failed");
    return o;
}

// source_playSource(startTime)
void Source_PlaySource(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    double startTime = 0.0;
    if (info.Length() >= 1 && info[0].IsNumber())
        startTime = info[0].As<JsonApi::Number>().DoubleValue();
    audioEngine->getSourcePlayer().play(startTime);
}

// source_playRegionPreview(startTime, endTime)
JsonApi::Value Source_PlayRegionPreview(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "source_playRegionPreview(startTime: number, endTime: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const double startTime = info[0].As<JsonApi::Number>().DoubleValue();
    const double endTime = info[1].As<JsonApi::Number>().DoubleValue();
    if (!std::isfinite(startTime) || !std::isfinite(endTime)) {
        JsonApi::RangeError::New(env, "startTime and endTime must be finite")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    BridgeCallLog log("source.playRegionPreview");
    auto& sp = audioEngine->getSourcePlayer();
    const uint64_t seq = sp.playRegionPreview(startTime, endTime);

    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("started", JsonApi::Boolean::New(env, seq != 0));
    o.Set("seq", JsonApi::Number::New(env, static_cast<double>(seq)));
    o.Set("duration", JsonApi::Number::New(env, std::max(0.0, endTime - startTime)));
    if (seq == 0) {
        o.Set("reason", JsonApi::String::New(env, sp.isLoaded() ? "invalidRange" : "notLoaded"));
    }
    log.done(seq != 0 ? "ok" : "ignored");
    return o;
}

// source_pauseSource()
void Source_PauseSource(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    audioEngine->getSourcePlayer().pause();
}

// source_resumeSource()
void Source_ResumeSource(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    audioEngine->getSourcePlayer().resume();
}

// source_seekSource(timeSeconds)
void Source_SeekSource(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "source_seekSource(timeSeconds: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    audioEngine->getSourcePlayer().seek(info[0].As<JsonApi::Number>().DoubleValue());
}

// source_stopSource()
void Source_StopSource(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    audioEngine->getSourcePlayer().stop();
}

// source_getPosition() → number (seconds)
JsonApi::Value Source_GetPosition(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) return JsonApi::Number::New(env, 0.0);
    return JsonApi::Number::New(env, audioEngine->getSourcePlayer().getPosition());
}

// source_isPlaying() → boolean
JsonApi::Value Source_IsPlaying(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) return JsonApi::Boolean::New(env, false);
    return JsonApi::Boolean::New(env, audioEngine->getSourcePlayer().isPlaying());
}

// source_unloadSource()
void Source_UnloadSource(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    audioEngine->getSourcePlayer().unloadSource();
}

// ── Phase 1B — FrameServer (fast frame extraction for SamplePicker) ─────────

// video_openSource(sourceId) → { success, width, height, fps, duration }
JsonApi::Value Video_OpenSource(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_frameServer || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "video_openSource(sourceId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    int sourceId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("video.openSource");

    bool ok = g_frameServer->openSourceFromTimeline(sourceId, *g_timeline);

    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("success", JsonApi::Boolean::New(env, ok));
    if (ok) {
        auto si = g_frameServer->getSourceInfo(sourceId);
        o.Set("width",    JsonApi::Number::New(env, si.width));
        o.Set("height",   JsonApi::Number::New(env, si.height));
        o.Set("fps",      JsonApi::Number::New(env, si.fps));
        o.Set("duration", JsonApi::Number::New(env, si.duration));
    }
    log.done(ok ? "ok" : "failed");
    return o;
}

// video_closeSource(sourceId)
void Video_CloseSource(const JsonApi::CallbackInfo& info)
{
    if (!g_frameServer) return;
    if (info.Length() < 1 || !info[0].IsNumber()) return;
    int sourceId = info[0].As<JsonApi::Number>().Int32Value();
    g_frameServer->closeSource(sourceId);
}

// video_getFrame(sourceId, timeSeconds, [maxWidth], [maxHeight], [quality])
//   → Buffer (JPEG bytes) or null
JsonApi::Value Video_GetFrame(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_frameServer) return env.Null();

    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env,
            "video_getFrame(sourceId, timeSeconds, [maxWidth], [maxHeight], [quality])")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    int    sourceId = info[0].As<JsonApi::Number>().Int32Value();
    double time     = info[1].As<JsonApi::Number>().DoubleValue();
    int    maxW     = (info.Length() > 2 && info[2].IsNumber()) ? info[2].As<JsonApi::Number>().Int32Value() : 480;
    int    maxH     = (info.Length() > 3 && info[3].IsNumber()) ? info[3].As<JsonApi::Number>().Int32Value() : 270;
    int    quality  = (info.Length() > 4 && info[4].IsNumber()) ? info[4].As<JsonApi::Number>().Int32Value() : 75;

    std::vector<uint8_t> jpeg = g_frameServer->getFrameJPEG(sourceId, time, maxW, maxH, quality);

    if (jpeg.empty()) return env.Null();

    return JsonApi::Buffer<uint8_t>::Copy(env, jpeg.data(), jpeg.size());
}

// video_requestPreviewFrameAtTimelinePosition({ beat } | { ticks } | { seconds })
// Schedules one stopped-transport preview render at the requested project time.
JsonApi::Value Video_RequestPreviewFrameAtTimelinePosition(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env,
            "video_requestPreviewFrameAtTimelinePosition({ beat } | { ticks } | { seconds })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    JsonApi::Object pos = info[0].As<JsonApi::Object>();
    const bool hasBeat = pos.Has("beat") && pos.Get("beat").IsNumber();
    const bool hasTicks = pos.Has("ticks") && pos.Get("ticks").IsNumber();
    const bool hasSeconds = pos.Has("seconds") && pos.Get("seconds").IsNumber();
    const int shapeCount = (hasBeat ? 1 : 0) + (hasTicks ? 1 : 0) + (hasSeconds ? 1 : 0);
    if (shapeCount != 1) {
        JsonApi::TypeError::New(env,
            "preview position must contain exactly one numeric field: beat, ticks, or seconds")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    Transport& t = audioEngine->getTransport();
    const int sampleRate = static_cast<int>(std::llround(t.getSampleRate()));
    const double bpm = t.getBPM();
    if (sampleRate <= 0 || bpm <= 0.0) {
        JsonApi::RangeError::New(env, "invalid transport timing state").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    int64_t targetSample = 0;
    const char* inputKind = "unknown";
    if (hasBeat) {
        const double beat = pos.Get("beat").As<JsonApi::Number>().DoubleValue();
        if (!std::isfinite(beat)) {
            JsonApi::RangeError::New(env, "beat must be finite").ThrowAsJavaScriptException();
            return env.Undefined();
        }
        targetSample = RenderClock::beatToSample(beat, sampleRate, bpm);
        inputKind = "beat";
    } else if (hasTicks) {
        const double ticksValue = pos.Get("ticks").As<JsonApi::Number>().DoubleValue();
        if (!std::isfinite(ticksValue)) {
            JsonApi::RangeError::New(env, "ticks must be finite").ThrowAsJavaScriptException();
            return env.Undefined();
        }
        const int64_t ticks = static_cast<int64_t>(std::llround(std::max(0.0, ticksValue)));
        targetSample = RenderClock::ppqToSample(ticks, sampleRate, bpm);
        inputKind = "ticks";
    } else {
        const double seconds = pos.Get("seconds").As<JsonApi::Number>().DoubleValue();
        if (!std::isfinite(seconds)) {
            JsonApi::RangeError::New(env, "seconds must be finite").ThrowAsJavaScriptException();
            return env.Undefined();
        }
        targetSample = RenderClock::secondsToSample(std::max(0.0, seconds), sampleRate);
        inputKind = "seconds";
    }
    if (targetSample < 0) targetSample = 0;

    const bool isPlaying = t.isPlaying();
    uint64_t seq = g_latestStoppedPreviewSeq.load(std::memory_order_acquire);
    if (!isPlaying) seq = requestStoppedPreview(targetSample);

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("accepted", JsonApi::Boolean::New(env, !isPlaying));
    out.Set("isPlaying", JsonApi::Boolean::New(env, isPlaying));
    out.Set("seq", JsonApi::Number::New(env, static_cast<double>(seq)));
    out.Set("sample", JsonApi::Number::New(env, static_cast<double>(targetSample)));
    out.Set("inputKind", JsonApi::String::New(env, inputKind));
    out.Set("timingPath", JsonApi::String::New(env,
        hasSeconds ? "RenderClock::secondsToSample -> FrameCollector::collectRequests(projectStartSample)"
                   : "RenderClock::beatToSample/ppqToSample -> FrameCollector::collectRequests(projectStartSample)"));
    return out;
}

// ─────────────────────────────────────────────────────────────────────────────
// Module initialisation
// ─────────────────────────────────────────────────────────────────────────────


// FFmpeg routes every demuxer/decoder diagnostic through one process-wide
// logger. On hosts whose GPU has no AV1 decode block (typical of integrated
// GPUs), libavcodec's native AV1 decoder probes for a hardware path, fails, and
// emits the same benign three-line "software fallback" sequence on every decoder
// flush — which our seek-heavy preview path triggers constantly:
//
//   [av1 @ …] Your platform doesn't support hardware accelerated AV1 decoding.
//   [av1 @ …] Failed to get pixel format.
//   [av1 @ …] Get current frame error
//
// The fallback is harmless (decode proceeds in software), but it floods the
// engine log. This callback drops exactly that hwaccel-probe chatter and
// forwards everything else to FFmpeg's default handler unchanged, so genuine
// decode/mux errors still surface.
static void xlethFfmpegLogCallback(void* avcl, int level, const char* fmt, va_list args)
{
    if (fmt != nullptr)
    {
        static const char* const kSuppressedSubstrings[] = {
            "doesn't support hardware accelerated",  // hwaccel unavailable for this codec
            "Failed to get pixel format",            // get_format() returned no usable fmt
            "Get current frame error",               // decoder bailout following the above
        };
        for (const char* needle : kSuppressedSubstrings)
            if (std::strstr(fmt, needle) != nullptr)
                return;
    }

    av_log_default_callback(avcl, level, fmt, args);
}

XlethEngineService& XlethEngineService::getInstance()
{
    // Install the FFmpeg log filter exactly once, before any media is opened.
    // Function-local static initialisation is guaranteed run-once and thread-safe.
    static const bool ffmpegLogFilterInstalled = [] {
        av_log_set_callback(xlethFfmpegLogCallback);
        return true;
    }();
    (void) ffmpegLogFilterInstalled;

    static XlethEngineService instance;
    return instance;
}

// XLETH_VERIFY_TIMELINE_SNAPSHOT=1: after every RPC, check that the timeline
// copy the audio thread plays from still matches the live timeline. A
// mismatch names an edit path that changed the timeline without republishing
// (MixEngine::refreshTimelineSnapshot), i.e. an edit the audio never hears.
static void verifyTimelineSnapshotAfter(const std::string& method)
{
    static const bool enabled = [] {
        const char* v = std::getenv("XLETH_VERIFY_TIMELINE_SNAPSHOT");
        return v != nullptr && v[0] == '1';
    }();
    if (!enabled || !audioEngine) return;
    const std::string diff = audioEngine->getMixEngine().verifyTimelineSnapshot();
    if (!diff.empty())
        std::fprintf(stderr, "[TimelineSnapshotVerify] MISMATCH after %s: %.600s\n",
                     method.c_str(), diff.c_str());
}

nlohmann::json XlethEngineService::dispatch(const std::string& method,
                                            const nlohmann::json& args)
{
    struct VerifyAfter {
        const std::string& method;
        ~VerifyAfter() { verifyTimelineSnapshotAfter(method); }
    } verifyAfter { method };

    JsonApi::CallbackInfo info(args);

    // ── Manifest-generated dispatch (AUDIT.md S1) ────────────────────────────
    // One branch per line of XlethRpcDispatch.inc, generated from
    // ui/rpc-manifest.js (regenerate: node scripts/generate-rpc-registries.js).
    // Identical shape to the hand-written chain below; as methods migrate to
    // the manifest their hand-written line here is deleted.
#define XLETH_RPC_VALUE(name, Handler) \
    if (method == name) return Handler(info).raw();
#define XLETH_RPC_VOID(name, Handler) \
    if (method == name) { Handler(info); return JsonApi::Env{}.Undefined().raw(); }
#include "XlethRpcDispatch.inc"
#undef XLETH_RPC_VALUE
#undef XLETH_RPC_VOID

    if (method == "initialize") return Initialize(info).raw();
    if (method == "shutdown") { Shutdown(info); return JsonApi::Env{}.Undefined().raw(); }
    if (method == "getVideoDuration") return GetVideoDuration(info).raw();
    if (method == "setBPM") { SetBPM(info); return JsonApi::Env{}.Undefined().raw(); }
    if (method == "getCurrentFrame") return GetCurrentFrame(info).raw();
    if (method == "getFrameBuffer") return GetFrameBuffer(info).raw();
    if (method == "initFrameOutput") return InitFrameOutput(info).raw();
    if (method == "initVideoSharedMemory") return InitVideoSharedMemory(info).raw();
    // project_create / project_save / project_saveAs / project_hasProjectDir /
    // project_importSource / project_removeSource / project_validateMedia /
    // project_relinkSource / project_relinkRegionAudio / project_getInfo /
    // project_isDirty / project_isExportRunning dispatch from the manifest
    // (XlethRpcDispatch.inc, AUDIT.md S1 slice 3). project_load / project_newBlank
    // stay here — the engine call is a pure pass-through, but their electron-main
    // handlers own the renderer broadcast + autosave restart.
    if (method == "project_load") return Project_Load(info).raw();
    if (method == "project_newBlank") return Project_NewBlank(info).raw();
    if (method == "timeline_addClipsBatch") return Timeline_AddClipsBatch(info).raw();
    if (method == "timeline_pasteClipsBatch") return Timeline_PasteClipsBatch(info).raw();
    if (method == "timeline_moveClipsBatch") return Timeline_MoveClipsBatch(info).raw();
    if (method == "timeline_removeClipsBatch") return Timeline_RemoveClipsBatch(info).raw();
    if (method == "timeline_autoTrimClip") return Timeline_AutoTrimClip(info).raw();
    if (method == "timeline_spliceClipsAtPlayhead") return Timeline_SpliceClipsAtPlayhead(info).raw();
    if (method == "timeline_createSnapshot") return Timeline_CreateSnapshot(info).raw();
    if (method == "timeline_duplicateSnapshot") return Timeline_DuplicateSnapshot(info).raw();
    if (method == "timeline_deleteSnapshot") return Timeline_DeleteSnapshot(info).raw();
    if (method == "timeline_renameSnapshot") return Timeline_RenameSnapshot(info).raw();
    if (method == "timeline_setActiveSnapshot") return Timeline_SetActiveSnapshot(info).raw();
    if (method == "timeline_listSnapshots") return Timeline_ListSnapshots(info).raw();
    if (method == "timeline_addCue") return Timeline_AddCue(info).raw();
    if (method == "timeline_moveCue") return Timeline_MoveCue(info).raw();
    if (method == "timeline_removeCue") return Timeline_RemoveCue(info).raw();
    if (method == "timeline_listCues") return Timeline_ListCues(info).raw();
    if (method == "timeline_setCueTransition") return Timeline_SetCueTransition(info).raw();
    if (method == "timeline_getDefaultSnapshot") return Timeline_GetDefaultSnapshot(info).raw();
    if (method == "timeline_getGridLayout") return Timeline_GetGridLayout(info).raw();
    if (method == "timeline_setGridLayout") { Timeline_SetGridLayout(info); return JsonApi::Env{}.Undefined().raw(); }
    if (method == "timeline_assignTrackToGrid") { Timeline_AssignTrackToGrid(info); return JsonApi::Env{}.Undefined().raw(); }
    if (method == "timeline_assignTrackToGridWithZOrder") { Timeline_AssignTrackToGridWithZOrder(info); return JsonApi::Env{}.Undefined().raw(); }
    if (method == "timeline_removeTrackFromGrid") { Timeline_RemoveTrackFromGrid(info); return JsonApi::Env{}.Undefined().raw(); }
    if (method == "timeline_setFullscreenLayers") { Timeline_SetFullscreenLayers(info); return JsonApi::Env{}.Undefined().raw(); }
    if (method == "timeline_setPlacementZOrder") { Timeline_SetPlacementZOrder(info); return JsonApi::Env{}.Undefined().raw(); }
    if (method == "timeline_setPreviewFps") { Timeline_SetPreviewFps(info); return JsonApi::Env{}.Undefined().raw(); }
    if (method == "timeline_moveNotesBatch") { Timeline_MoveNotesBatch(info); return JsonApi::Env{}.Undefined().raw(); }
    if (method == "timeline_addNotesBatch") return Timeline_AddNotesBatch(info).raw();
    if (method == "timeline_editPatternNotes") return Timeline_EditPatternNotes(info).raw();
    if (method == "timeline_quantizeClipsBatch") return Timeline_QuantizeClipsBatch(info).raw();
    if (method == "timeline_resizeNotesBatch") { Timeline_ResizeNotesBatch(info); return JsonApi::Env{}.Undefined().raw(); }
    if (method == "timeline_previewNote") { Timeline_PreviewNote(info); return JsonApi::Env{}.Undefined().raw(); }
    if (method == "preview_setEnabled") return Preview_SetEnabled(info).raw();
    // DEPRECATED: use getTransportState instead.
    if (method == "transport_getState") return GetTransportState(info).raw();
    if (method == "cache_getWorldActiveJobs") return Cache_GetWorldActiveJobIds(info).raw();
    if (method == "engine_setGlobalStretchMethod") { Engine_SetGlobalStretchMethod(info); return JsonApi::Env{}.Undefined().raw(); }
    if (method == "engine_getGlobalStretchMethod") return Engine_GetGlobalStretchMethod(info).raw();
    if (method == "engine_setGlobalFormantPreserve") { Engine_SetGlobalFormantPreserve(info); return JsonApi::Env{}.Undefined().raw(); }
    if (method == "engine_getGlobalFormantPreserve") return Engine_GetGlobalFormantPreserve(info).raw();
    // Most audio pass-throughs (loadSample, mapRegionToSample, loadSourceRegion,
    // peak meters, realtime-diagnostics reset/get, performance telemetry, mixer
    // volume/pan/spread + master volume, output-device get/set) dispatch from the
    // manifest (XlethRpcDispatch.inc, S1 slice 5). Hand-written below: the excluded
    // setRealtimeDiagnosticsEnabled, deprecated performance aliases, and the
    // canonical capture lifecycle exports.
    if (method == "audio_setRealtimeDiagnosticsEnabled") return Audio_SetRealtimeDiagnosticsEnabled(info).raw();
    // DEPRECATED: use audio_getAudioPerformanceTelemetry instead.
    if (method == "getAudioPerformanceTelemetry") return Audio_GetAudioPerformanceTelemetry(info).raw();
    // DEPRECATED: use audio_startAudioPerformanceCapture instead.
    if (method == "startAudioPerformanceCapture") return Audio_StartAudioPerformanceCapture(info).raw();
    if (method == "audio_startAudioPerformanceCapture") return Audio_StartAudioPerformanceCapture(info).raw();
    // DEPRECATED: use audio_stopAudioPerformanceCapture instead.
    if (method == "stopAudioPerformanceCapture") return Audio_StopAudioPerformanceCapture(info).raw();
    if (method == "audio_stopAudioPerformanceCapture") return Audio_StopAudioPerformanceCapture(info).raw();
    // DEPRECATED: use audio_exportAudioPerformanceCaptureReport instead.
    if (method == "exportAudioPerformanceCaptureReport") return Audio_ExportAudioPerformanceCaptureReport(info).raw();
    if (method == "audio_exportAudioPerformanceCaptureReport") return Audio_ExportAudioPerformanceCaptureReport(info).raw();
    // DEPRECATED: use audio_captureAudioPerformanceReport instead.
    if (method == "captureAudioPerformanceReport") return Audio_CaptureAudioPerformanceReport(info).raw();
    if (method == "audio_captureAudioPerformanceReport") return Audio_CaptureAudioPerformanceReport(info).raw();
    if (method == "audio_setTestDeviceOutputLatencySamplesForDiagnostics") return Audio_SetTestDeviceOutputLatencySamplesForDiagnostics(info).raw();
    if (method == "audio_exportStart") return Audio_ExportStart(info).raw();
    if (method == "video_exportStart") return Video_ExportStart(info).raw();
    if (method == "video_computeDurationSeconds") return Video_ComputeDurationSeconds(info).raw();
    if (method == "audio_exportRegion") return Audio_ExportRegion(info).raw();
    if (method == "audio_swapRegionAudio") return Audio_SwapRegionAudio(info).raw();
    if (method == "audio_loadRegionAudio") return Audio_LoadRegionAudio(info).raw();
    if (method == "audio_probeAudioDuration") return Audio_ProbeAudioDuration(info).raw();
    if (method == "audio_revertRegionAudio") return Audio_RevertRegionAudio(info).raw();
    if (method == "video_exportRegion") return Video_ExportRegion(info).raw();
    if (method == "video_swapRegionVideo") return Video_SwapRegionVideo(info).raw();
    if (method == "video_revertRegionVideo") return Video_RevertRegionVideo(info).raw();
    if (method == "audio_setEffectVisualizationEnabled") return Audio_SetEffectVisualizationEnabled(info).raw();
    if (method == "audio_drainEffectVizFrames") return Audio_DrainEffectVizFrames(info).raw();
    // Graph-mode routing (wires + graph-owned effects FXG.3-b / params FXG.4-a /
    // hydrate-sync-adopt FXG.3-d, track + master) dispatches from the generated
    // XlethRpcDispatch.inc at the top of this function (AUDIT.md S1 slice 7).
    if (method == "audio_setMainWindowHandle") return Audio_SetMainWindowHandle(info).raw();
    // DEPRECATED: use getSyncStats instead.
    if (method == "sync_getStats") return GetSyncStats(info).raw();
    if (method == "source_loadSource") return Source_LoadSource(info).raw();
    if (method == "source_playSource") { Source_PlaySource(info); return JsonApi::Env{}.Undefined().raw(); }
    if (method == "source_playRegionPreview") return Source_PlayRegionPreview(info).raw();
    if (method == "source_pauseSource") { Source_PauseSource(info); return JsonApi::Env{}.Undefined().raw(); }
    if (method == "source_resumeSource") { Source_ResumeSource(info); return JsonApi::Env{}.Undefined().raw(); }
    if (method == "source_seekSource") { Source_SeekSource(info); return JsonApi::Env{}.Undefined().raw(); }
    if (method == "source_stopSource") { Source_StopSource(info); return JsonApi::Env{}.Undefined().raw(); }
    if (method == "source_getPosition") return Source_GetPosition(info).raw();
    if (method == "source_isPlaying") return Source_IsPlaying(info).raw();
    if (method == "source_unloadSource") { Source_UnloadSource(info); return JsonApi::Env{}.Undefined().raw(); }
    if (method == "video_openSource") return Video_OpenSource(info).raw();
    if (method == "video_closeSource") { Video_CloseSource(info); return JsonApi::Env{}.Undefined().raw(); }
    if (method == "video_getFrame") return Video_GetFrame(info).raw();
    if (method == "video_requestPreviewFrameAtTimelinePosition") return Video_RequestPreviewFrameAtTimelinePosition(info).raw();
    if (method == "waveform_getRegionPeaks") return Waveform_GetRegionPeaks(info).raw();
    if (method == "waveform_getRawSamples") return Waveform_GetRawSamples(info).raw();
    if (method == "waveform_getFilePeaks") return Waveform_GetFilePeaks(info).raw();
    if (method == "waveform_getClipPeaks") return Waveform_GetClipPeaks(info).raw();
    if (method == "gpu_setAdapter") return Gpu_SetAdapter(info).raw();
    if (method == "diag_getVisualPreviewDiagnostic") return Diag_GetVisualPreviewDiagnostic(info).raw();
    if (method == "diag_getSamplerState") return Diag_GetSamplerState(info).raw();
    if (method == "diag_getBankStats") return Diag_GetBankStats(info).raw();
    if (method == "hwenc_refresh") return HwEnc_Refresh(info).raw();
    if (method == "midi_parseSummary") return Midi_ParseSummary(info).raw();
    if (method == "midi_importFull") return Midi_ImportFull(info).raw();
    if (method == "midi_executeImport") { Midi_ExecuteImport(info); return JsonApi::Env{}.Undefined().raw(); }
    if (method == "midi_getReimportTargets") return Midi_GetReimportTargets(info).raw();
    throw std::runtime_error("Unknown engine command: " + method);
}
