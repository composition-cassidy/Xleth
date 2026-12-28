// XlethSvcVideoThread.cpp — the preview's video thread: its loop, start and stop, the event list and the resolution scale.

#include "Transport.h"
#include "XlethDebug.h"
#include "model/Timeline.h"
#include "render/CanvasFit.h"
#include "render/FrameCache.h"          // RenderFrameCache
#include "render/FrameCollector.h"
#include "render/LandingRenderer.h"             // landing carry, shared with the export seam
#include "render/PresentationClockSmoother.h"
#include "render/RenderClock.h"
#include "render/SnapshotTransitionRenderer.h"  // snapshot transition preview seam (Slice 3b)
#include "render/VideoEventBuilder.h"
#include "render/VisualFrameDiagnostics.h"  // opt-in pixel-content instrumentation
#include "util/PerfProbe.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcHelpers.h"
#include "service/XlethSvcPoster.h"
#include "service/XlethSvcProxy.h"
#include "service/XlethSvcVideoThread.h"

using namespace xleth::svc;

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
void applyPreviewResolutionScaleInternal(float scale)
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
void rebuildVideoEventsFromClips() {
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

void startVideoThread()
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

void stopVideoThread()
{
    std::fprintf(stderr, "[BridgeShutdown] stopping video thread\n");
    videoRunning = false;
    if (videoThread.joinable())
        videoThread.join();
    std::fprintf(stderr, "[BridgeShutdown] video thread stopped\n");
}
