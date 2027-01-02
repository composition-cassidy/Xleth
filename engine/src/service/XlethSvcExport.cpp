// XlethSvcExport.cpp — Audio and video export, progress, cancel and duration RPC handlers and the helpers only they use.

#include "export/AudioExporter.h"
#include "export/ExportNaming.h"
#include "export/FFmpegMuxer.h"       // ExportSettings
#include "model/TimelineSnapshot.h"
#include "render/OfflineRenderer.h"
#include "render/RenderClock.h"
#include "render/RenderScope.h"
#include "XlethDebug.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcHelpers.h"
#include "service/XlethSvcEvents.h"
#include "service/XlethSvcExport.h"

using namespace xleth::svc;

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
            else if (g_exportProgress.phase != "cancelled") {
                g_exportProgress.phase = "error";
                if (!exporter.openError().empty()) g_exportProgress.error = exporter.openError();
            }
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

    xleth::events::restart("export:progress");
    return JsonApi::Boolean::New(env, true);
}

static void restoreLiveTimelineAfterExport(const char* why);

// Message thread. Puts live audio and the preview back after an export that has
// ended. tick() calls this, so it happens whether or not the UI asks for progress.
void finishExports()
{
    // Message-thread half of the audio export's teardown. The export thread sets the
    // flag before it clears g_exportRunning, so whoever sees a finished
    // export also sees the flag. Re-preparing here (on the message thread)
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

    // Resume audio device callback once the video render thread has stopped
    if (g_videoRenderer && !g_videoRenderer->isRunning() && g_audioSuspendedForExport.exchange(false)) {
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

        // [PreviewUnify] Resume GPU preview compositing, and draw what was asked for
        // during the export.
        g_previewPauseForExport.store(false);
        g_previewDirty.store(true);
    }
}

bool exportBusy()
{
    return g_exportRunning.load() || g_exportPendingRealtimeRestore.load()
        || g_audioSuspendedForExport.load() || (g_videoRenderer && g_videoRenderer->isRunning());
}

// audio_exportGetProgress() → { running, percent, phase, outputPath, error }
// `running` is false only once live audio is back.
JsonApi::Value Audio_ExportGetProgress(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    const bool running = g_exportRunning.load();   // before finishExports(), which acts on it
    finishExports();

    JsonApi::Object o = JsonApi::Object::New(env);
    std::lock_guard<std::mutex> lk(g_exportStateMutex);
    o.Set("running",    JsonApi::Boolean::New(env, running));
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
        g_previewPauseForExport.store(false);
        return JsonApi::Boolean::New(env, false);
    }

    std::fprintf(stderr, "[Bridge] → video.export start path=%s range=%lld–%lld samples\n",
                 settings.outputPath.c_str(), (long long)startSample, (long long)endSample);
    xleth::events::restart("video-export:progress");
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

    finishExports();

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
