// XlethSvcGlobals.h — every variable the engine service shares between handlers.
//
// INTERNAL header (engine/src/service/, not engine/include/): the public
// XlethEngineService.h exposes no engine types, this one names them freely.
//
// Everything here is DECLARED (extern) only. The one definition of each variable
// is in XlethSvcGlobals.cpp. Never put a static or anonymous-namespace variable in
// this header: every file that includes it would silently get its own copy, and
// the engine would run with two versions of its state.
//
// Order matters. The definitions stay in one file, in the order below, because
// the objects refer to each other (the renderer to the timeline, the preview
// resolver to MixEngine, SyncManager to the audio engine) and whatever Shutdown()
// did not release is destroyed in reverse order when the process exits.
//
// LOCK ORDERS (checked against the code at 6b4acdd; keep them):
//   1. syncEventsMutex -> g_previewCompositorMutex. One nesting site, the video
//      tick (videoThreadBody). The self-heal sweeps there take syncEventsMutex
//      again under the compositor lock; that is safe only because the tick
//      already holds it and it is recursive. Never take syncEventsMutex first
//      time under g_previewCompositorMutex.
//   2. syncEventsMutex -> g_posterPrepassMtx (buildPosterPrepass,
//      drainSourcePosterResults). Never the reverse.
//   3. g_previewCompositorMutex -> g_lastPurgeMtx (purgeClosingProject).
//   4. UndoManager takes syncEventsMutex around every mutation (see
//      UndoManager::setMutationMutex), so execute / undo / redo count as taking
//      it: never call them while holding any other mutex declared here.
//   Every other mutex here is a leaf: no handler locks a second one of these under
//   statsMutex, g_exportStateMutex, g_audioTraceMutex, g_retiredProxyMtx,
//   g_lastPurgeMtx, g_posterPrepassMtx or g_audioPerformanceCaptureMutex.

#pragma once

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#endif

#include "AudioEngine.h"
#include "FrameCache.h"
#include "SampleBank.h"
#include "SyncManager.h"
#include "audio/MixEngine.h"
#include "audio/WaveformMipmap.h"
#include "commands/UndoManager.h"
#include "model/ColorGrade.h"
#include "model/LensRoam.h"
#include "model/Timeline.h"
#include "project/ProjectManager.h"
#include "project/ProxyManager.h"
#include "project/RegenerableFiles.h"
#include "render/AnimationManager.h"
#include "render/FrameCache.h"          // RenderFrameCache
#include "render/FrameCollector.h"
#include "render/GpuDeviceManager.h"
#include "render/GridCompositor.h"
#include "render/HwEncoderDetector.h"
#include "render/LandingRenderer.h"
#include "render/MixEngineDelayResolver.h"
#include "render/OfflineRenderer.h"
#include "render/RenderVideoDecoder.h"
#include "sandbox/SandboxCore.h"
#include "sandbox/SandboxPitchTrack.h"
#include "sandbox/SandboxRenderer.h"
#include "sandbox/SandboxSpectrogram.h"
#include "video/FrameOutput.h"
#include "video/FrameServer.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <nlohmann/json.hpp>

namespace xleth::svc {

// ─────────────────────────────────────────────────────────────────────────────
// Global engine state
// ─────────────────────────────────────────────────────────────────────────────

// JUCE must be initialised before any JUCE objects are created and torn down
// last. ScopedJuceInitialiser_GUI also initialises COM on Windows which is
// required by JUCE's Windows audio device layer.
extern std::unique_ptr<juce::ScopedJuceInitialiser_GUI> juceInit;

extern std::unique_ptr<SampleBank>  sampleBank;
extern std::unique_ptr<AudioEngine> audioEngine;
extern std::unique_ptr<FrameCache>  frameCache;

// Waveform mipmap cache — multi-resolution peak data for waveform display.
// Keyed by std::to_string(sampleBankId). Accessible from host bridge bindings.
extern std::unique_ptr<WaveformMipmapCache> g_mipmapCache;

// Phase 1 — data model, undo, project
extern std::unique_ptr<Timeline>       g_timeline;
extern std::unique_ptr<UndoManager>    g_undoManager;
extern std::unique_ptr<ProjectManager> g_projectManager;

// Sample Sandbox (SB-1 model/renderer; SB-2 bridge in XlethSvcSandbox.cpp). Mirrors g_timeline's
// lifetime — constructed alongside it, torn down alongside it.
extern std::unique_ptr<xleth::sandbox::SandboxCore>     g_sandboxCore;
extern std::unique_ptr<xleth::sandbox::SandboxRenderer> g_sandboxRenderer;
// P3-1 spectrogram cache. Content-hash keyed (see SandboxSpectrogram.h), so
// it needs no coordination with g_sandboxRenderer's own cache beyond sharing
// its teardown points.
extern std::unique_ptr<xleth::sandbox::SandboxSpectrogramAnalyzer> g_sandboxSpectrogram;

// AUTOTUNE detection-pass cache (pitch curve + note segmentation). Keyed by
// sourceBufferId, not content hash — see SandboxPitchTrack.h for why that
// differs from the spectrogram cache above.
extern std::unique_ptr<xleth::sandbox::SandboxPitchTrackAnalyzer> g_sandboxPitchTrack;

// Clip gain/fade drags are previewed directly on the model so the audio engine
// can audition them without flooding undo history.  There is deliberately only
// one session: renderer messages are ordered, and the monotonically increasing
// id lets us reject late animation-frame previews after commit/cancel.
struct ClipControlEditSession {
    uint32_t sessionId = 0;
    int clipId = -1;
    float initialVelocity = 1.0f;
    float initialFadeInPercent = 0.0f;
    float initialFadeOutPercent = 0.0f;
};

// Concurrent sessions, keyed by sessionId. A multi-clip volume/fade drag opens
// one session per selected clip and commits them independently, so a single
// global session would have each `begin` roll back and discard the previous
// one — leaving every clip but the last with a stale id that can never commit.
// At most one session per clip; renderer messages are ordered, and the
// monotonically increasing id still rejects late previews after commit/cancel.
extern std::map<uint32_t, ClipControlEditSession> g_clipControlEdits;
extern uint32_t g_nextClipControlEditSessionId;

// Phase 1B — FrameServer (fast frame extraction for SamplePicker)
extern std::unique_ptr<FrameServer> g_frameServer;

// There is deliberately NO per-region or per-source legacy VideoDecoder kept
// for project media any more. Each finished region proxy used to get one,
// opened on the VIDEO thread (a blocking avformat/avcodec open, 5-50 ms — a
// dropped frame per proxy that landed during playback) and then never decoded
// from: SyncManager stopped decoding at Issue 10 and nothing else read the map.
// All it did was pin a file handle and a codec context per region for the whole
// session. Every project video source got one too, purely as a "has video"
// flag for the event builder. The preview decodes through RenderVideoDecoder,
// which opens what it needs when it needs it and closes what goes idle.

extern std::unique_ptr<ProxyManager> g_proxyManager;

extern std::unique_ptr<SyncManager> syncManager;

// ── Video thread ──────────────────────────────────────────────────────────
extern std::thread       videoThread;
extern std::atomic<bool> videoRunning;
extern std::atomic<uint64_t> videoThreadCompletedTicks;
extern std::atomic<bool> g_previewDirty;  // set by bridge functions to force a re-render while stopped
// Set when SyncManager's VideoEvent list has been dropped and needs rebuilding
// before the preview can render anything.
//
// The video tick gates ALL rendering on `!events.empty()`, and
// rebuildVideoEventsFromClips() used to run in exactly one place: transport
// play(). So loading a project (or clearing / new-project), each of which calls
// clearEvents(), left the preview unable to draw a single frame until the user
// pressed play — and because the gate sits downstream of g_previewDirty, every
// parameter edit made while paused was silently swallowed: the dirty flag was
// consumed, the empty-events gate rejected the render, and nothing refreshed.
// The video thread now rebuilds on demand when this is set.
extern std::atomic<bool> g_videoEventsDirty;
extern std::atomic<uint64_t> g_latestStoppedPreviewSeq;
extern std::atomic<uint64_t> g_pendingStoppedPreviewSeq;
extern std::atomic<uint64_t> g_publishedStoppedPreviewSeq;
extern std::atomic<uint64_t> g_discardedStoppedPreviewSeq;
extern std::atomic<int64_t>  g_pendingStoppedPreviewSample;
extern std::atomic<bool>     g_previewAnimResetOnStop;  // set by Stop, taken by the video thread

// The MODEL lock. Despite the name it guards two things, for one reader:
//
//   1. the Timeline, against the video thread. The preview looks up tracks,
//      regions and sources on every frame; the RPC thread is the only writer.
//      Every undoable mutation takes this lock inside UndoManager (see
//      UndoManager::setMutationMutex), and the few mutations that bypass the
//      undo stack — project load / new / clear, source import and removal,
//      proxy bookkeeping — take it by hand.
//   2. publication of SyncManager's event list (a pointer swap).
//
// The video thread holds it only for the part of a tick that READS the model:
// resolving the layout, collecting cell requests, the self-heal sweeps. It is
// released before decode, composite and readback — those work on copies and on
// an immutable event snapshot — so an edit never waits on a slow frame.
//
// Recursive: handlers that already hold it call UndoManager::execute, which
// takes it again, and several helpers lock it themselves whether or not their
// caller did. Lock order is always syncEventsMutex -> g_previewCompositorMutex.
//
// The per-tick beat query is deliberately NOT under this lock — see
// SyncManager::currentBeatPosition().
extern std::recursive_mutex syncEventsMutex;

// ── Frame output (double-buffered, lock-free) ─────────────────────────────
extern FrameOutput frameOutput;

// ── GPU device (D3D11 — adapter enum + device for decode/composite) ──────
extern std::unique_ptr<GpuDeviceManager> g_gpuDevice;

// [PreviewUnify] GPU compositor pipeline for real-time preview
extern std::unique_ptr<GridCompositor>     g_previewCompositor;
extern std::unique_ptr<RenderFrameCache>   g_previewRenderCache;
extern std::unique_ptr<RenderVideoDecoder> g_previewRenderDecoder;
extern std::unique_ptr<AnimationManager>   g_previewAnimMgr;
extern std::unique_ptr<FrameCollector>     g_previewCollector;
// Landing carry for the preview tick (docs/XLETH_LANDING_SPEC.md). Video thread
// only; lives and dies with the collector it drives.
extern std::unique_ptr<xleth::LandingRenderer> g_previewLanding;

// Visual Echo delay binding for the preview tick. Holds a raw MixEngine
// reference, so it is constructed only once the audio engine exists and is torn
// down with the collector that points at it.
extern std::unique_ptr<xleth::echo::MixEngineDelayResolver> g_previewEchoResolver;

// Bumped on every transport SEEK. The video tick compares it against the epoch
// it last acted on and flushes the compositor's echo rings when they differ,
// so a jump does not leave the previous position's pixels trailing behind the
// new one.
//
// An epoch counter rather than a bare flag because the seek arrives on the
// bridge thread while the flush must happen on the video thread, between two
// composites: a flag could be set and cleared twice between two ticks and the
// second seek would be missed. Deliberately NOT bumped on a loop wrap — see
// GridCompositor::flushEchoRings for why an echo must survive one.
extern std::atomic<uint64_t> g_echoSeekEpoch;

extern std::mutex          g_previewCompositorMutex;
extern std::atomic<bool>   g_previewCompositorReady;
extern std::atomic<bool>   g_previewPauseForExport;
extern std::atomic<bool>   g_previewPauseForVisibility;   // Phase 7
// Poster prepass hold (Option B): true while the one-poster-per-source cache is
// still warming AND the user has pressed Play. Holds the VIDEO compositor only —
// the audio transport keeps running, so audio plays while the preview shows the
// UI "Loading sample previews" overlay. Cleared when the prepass drains (see
// drainSourcePosterResults) or when the user skips to live (PosterPrepass_Skip).
extern std::atomic<bool>   g_previewPauseForPosterLoad;

// ── Visual preview diagnostic counters ───────────────────────────────────────
// Lightweight instrumentation to support Settings → Graphics → Export Visual
// Preview Diagnostic Log. Read by Diag_GetVisualPreviewDiagnostic on the JS
// thread, written by the video thread; all counters are std::atomic.
struct PreviewDiagCounters {
    std::atomic<uint64_t> videoTickCount        {0};
    std::atomic<uint64_t> compositorPathEntered {0};
    // ── Render-gate per-term truth counts (written video thread, read JS thread)
    // Each counter increments once per video tick when that term evaluates true,
    // independently of the gate's short-circuit. Whichever counter is ~0 relative
    // to videoTickCount is the term that keeps the compositor shut during playback.
    std::atomic<uint64_t> gateIsPlayingTrueTicks    {0};
    std::atomic<uint64_t> gateEventsNonEmptyTicks   {0};
    std::atomic<uint64_t> gateForceRenderTicks      {0};
    std::atomic<uint64_t> gatePreviewPausedTicks    {0};
    std::atomic<uint64_t> gateBlockReachedTicks  {0};  // outer if-block entered (audioEngine && syncManager && frameOutput.isInitialized())
    std::atomic<uint64_t> gateBlockSkippedNoInit {0};  // outer if-condition was false
    std::atomic<uint64_t> compositeFrameCount   {0};
    std::atomic<uint64_t> readbackValidCount    {0};
    std::atomic<uint64_t> readbackNotReadyCount {0};
    std::atomic<uint64_t> readbackInvalidCount  {0};
    std::atomic<uint64_t> canvasCopyCount       {0};
    std::atomic<uint64_t> blackFrameCount       {0};
    std::atomic<uint64_t> initInitFailures      {0};
    std::atomic<int32_t>  lastReadbackHRESULT   {0};  // S_OK(0) or failing HRESULT
    std::atomic<int32_t>  lastDeviceRemovedReason {0};
    std::atomic<int>      lastReadbackFailureStage {0};
    std::atomic<int>      lastReadbackMapType   {0};
    std::atomic<int>      lastReadbackMapFlags  {0};
    std::atomic<int>      lastReadbackRowPitch  {0};
    std::atomic<uint64_t> lastReadbackExpectedBytes {0};
    std::atomic<uint64_t> lastReadbackActualCopyBytes {0};
    std::atomic<bool>     lastReadbackDimensionsMatch {false};
    std::atomic<int>      lastReadbackSourceWidth {0};
    std::atomic<int>      lastReadbackSourceHeight {0};
    std::atomic<int>      lastReadbackSourceFormat {0};
    std::atomic<int>      lastReadbackSourceSampleCount {0};
    std::atomic<int>      lastReadbackStagingWidth {0};
    std::atomic<int>      lastReadbackStagingHeight {0};
    std::atomic<int>      lastReadbackStagingFormat {0};
    std::atomic<int>      lastReadbackStagingUsage {0};
    std::atomic<int>      lastReadbackStagingCPUAccessFlags {0};
    std::atomic<int>      lastReadbackStagingBindFlags {0};
    std::atomic<int>      lastReadbackStagingMiscFlags {0};
    std::atomic<int>      lastReadbackStagingSampleCount {0};
    std::atomic<int>      lastReadbackWidth     {0};
    std::atomic<int>      lastReadbackHeight    {0};
    std::atomic<int>      lastRequestCount      {0};
    std::atomic<int>      lastDecodeMissCount   {0};
    // ── Collector content counters (per preview tick) ────────────────────────
    std::atomic<int>      lastActiveVisualEvents {0};  // events fed to collectRequests
    std::atomic<int>      lastDedupKeyCount      {0};  // unique decode keys (frames needed)
    std::atomic<int>      lastCacheHitCount      {0};  // keys already in render cache
    std::atomic<int>      lastDecodeSuccessCount {0};  // misses decoded → texture this tick
    std::atomic<int>      lastDecodeFailCount    {0};  // misses that produced no texture
    std::atomic<int>      lastPreviewTimeMs      {0};  // compositor `time` used (ms)
    std::atomic<int>      lastLayoutColumns     {0};
    std::atomic<int>      lastLayoutRows        {0};
    std::atomic<int>      lastCompositorWidth   {0};
    std::atomic<int>      lastCompositorHeight  {0};
    std::atomic<int>      lastInitW             {0};
    std::atomic<int>      lastInitH             {0};
    // ── Readback policy + timing diagnostics ─────────────────────────────────
    std::atomic<int>      readbackPolicyActive       {0};  // 0=FastImmediate 1=AsyncQueued
    std::atomic<int>      readbackPolicySwitchReason  {0};  // PolicySwitchReason enum (see below)
    std::atomic<uint64_t> droppedPendingFrames        {0};
    std::atomic<int>      pendingSlotsCount           {0};
    std::atomic<int32_t>  lastReadbackUs              {0};  // last readback() call duration (µs)
    std::atomic<int32_t>  avgReadbackUs               {0};  // windowed average (µs)
    std::atomic<int32_t>  maxReadbackUs               {0};  // peak since start
    // ── Preview-tick per-stage wall-clock timing (µs, video thread) ──────────
    // INSTRUMENTATION ONLY. Each stage keeps last / windowed-avg / peak in µs so
    // the dominant cost of a slow preview tick is unambiguous. Stage 5 (readback)
    // reuses lastReadbackUs/avgReadbackUs/maxReadbackUs above — no separate field.
    std::atomic<int32_t>  lastCollectUs    {0};  // 1. collectRequests
    std::atomic<int32_t>  avgCollectUs     {0};
    std::atomic<int32_t>  maxCollectUs     {0};
    std::atomic<int32_t>  lastResolveUs    {0};  // 2. deduplicate + resolveFrames (cache resolve)
    std::atomic<int32_t>  avgResolveUs     {0};
    std::atomic<int32_t>  maxResolveUs     {0};
    std::atomic<int32_t>  lastDecodeUs     {0};  // 3. decode-miss loop
    std::atomic<int32_t>  avgDecodeUs      {0};
    std::atomic<int32_t>  maxDecodeUs      {0};
    std::atomic<int32_t>  lastCompositeUs  {0};  // 4. compositeFrame (GPU submit)
    std::atomic<int32_t>  avgCompositeUs   {0};
    std::atomic<int32_t>  maxCompositeUs   {0};
    std::atomic<int32_t>  lastSwizzleUs    {0};  // 6. CPU swizzle + shared-memory copy
    std::atomic<int32_t>  avgSwizzleUs     {0};
    std::atomic<int32_t>  maxSwizzleUs     {0};
    std::atomic<int32_t>  lastTickUs       {0};  // 7. whole tick (collect → shm copy)
    std::atomic<int32_t>  avgTickUs        {0};
    std::atomic<int32_t>  maxTickUs        {0};
    // Real-wall-clock delivered throughput + per-tick active cell count.
    std::atomic<int32_t>  deliveredFps     {0};  // frames written to shm in the last real second
    std::atomic<int32_t>  lastCellCount    {0};  // active cells (render requests) this tick
    std::atomic<int32_t>  maxCellCount     {0};  // peak active cells since start
    // Cumulative SyncManager blocking-decode call count (mirrors
    // SyncManager::getDecodeAttemptCount() every tick). Structurally 0 since
    // Issue 10 retired the compositor path — SyncManager holds no decoder at
    // all now. Kept because the perf gate asserts the field exists and reads 0.
    // MUST stay 0 for the
    // lifetime of a .node (bridge/XLETH_CORE_ONLY) process — see the getter's
    // doc comment in SyncManager.h and bridge/test_perf_regression.js, which
    // asserts on this field.
    std::atomic<int32_t>  syncManagerDecodeCount {0};
    // Wall-clock cost of the syncManager->currentBeatPosition() call itself
    // (µs). No longer includes a syncEventsMutex acquire — the beat query runs
    // lock-free (Issue 10). Distinct from lastTickUs/
    // avgTickUs/maxTickUs above, which time a LATER, separate stage (the
    // compositor pipeline, collect->shm copy) that only starts after the beat
    // query has already returned. Added alongside syncManagerDecodeCount
    // to give bridge/test_perf_regression.js a direct budget on this call —
    // see [[project_preview_fps_synctick_dead_decode]].
    std::atomic<int32_t>  lastVideoTickUs  {0};
    std::atomic<int32_t>  avgVideoTickUs   {0};
    std::atomic<int32_t>  maxVideoTickUs   {0};
    // 1b. The per-tick proxy/poster self-heal pass between collect and resolve.
    // Used to be the one stretch of the tick no stage timer covered, which is
    // how a per-event disk probe in it hid inside lastTickUs unattributed.
    std::atomic<int32_t>  lastSelfHealUs   {0};
    std::atomic<int32_t>  avgSelfHealUs    {0};
    std::atomic<int32_t>  maxSelfHealUs    {0};
    // Playback cadence, counted per frame PUBLISHED to shm while playing
    // (stopped-preview renders excluded). A frame index equal to the previous
    // one is a repeat — a whole composite + readback that showed nothing new.
    // A jump of more than one is (gap - 1) skipped frames; jumps outside
    // [0, kCadenceSeekGap] are seeks / loop wraps and are not counted.
    std::atomic<int64_t>  cadencePublished {0};
    std::atomic<int64_t>  cadenceRepeated  {0};
    std::atomic<int64_t>  cadenceSkipped   {0};
    // Age of the published frame against the audio being presented at the
    // moment of publication (µs): livePresentation - frameProjectSample. This
    // is the engine's share of A/V offset; the renderer adds its own after.
    std::atomic<int32_t>  lastFrameAgeUs   {0};
    std::atomic<int32_t>  avgFrameAgeUs    {0};
    std::atomic<int32_t>  maxFrameAgeUs    {0};
    // Playback decode budgeting (cumulative): misses pushed past a tick's
    // decode budget, cells composited from their last drawn frame because
    // theirs was not decoded yet, and deferred misses decoded in idle time.
    std::atomic<int64_t>  deferredDecodes  {0};
    std::atomic<int64_t>  heldCellFrames   {0};
    std::atomic<int64_t>  idleDecodes      {0};
};
extern PreviewDiagCounters g_previewDiag;

enum class PolicySwitchReason : int {
    None           = 0,
    FatalInvalids  = 1,   // too many fatal readback failures in a window
    MapStallTooSlow = 2,  // avgMs > threshold (blocking Map too slow)
    PoorYield      = 3    // valid frames < 25% of compositor ticks in a window
};

// ── Hardware encoder detection (NVENC/AMF/QSV probing) ──────────────────
extern std::unique_ptr<HwEncoderDetector> g_hwEncoderDetector;

// ── Preview performance settings (workstation-local, NOT per-project) ────────
// Persisted in xleth-settings.json via the existing settings store; the engine
// holds a live copy so it can resize the compositor and set the bypass flag.
extern float g_previewResolutionScale;  // 1.0 / 0.75 / 0.5 / 0.25
extern bool  g_previewEffectsBypass;
// Poster fast-preview mode (PREVIEW-ONLY). When true, grid cells bind each
// source's cached poster frame instead of live-decoding per frame; flip +
// opacity still apply, fullscreen layers stay live. Default ON. Never reaches
// the render/export path (OfflineRenderer calls collectRequests with the
// default posterMode=false).
extern bool  g_previewPosterMode;

// ── Adaptive preview-resolution governor (RENDER_PERF_AUDIT.txt Finding 8) ───
// Supported levels, low → high. g_previewResolutionAutoMode is true whenever
// the governor (in videoThreadBody) is allowed to step g_previewResolutionScale
// on its own; a manual Timeline_SetPreviewResolutionScale call clears it, and
// only an explicit Timeline_SetPreviewResolutionAutoMode(true) sets it back.
// g_previewGovernorPendingLevel is how the governor's decision (made on the
// video thread while g_previewCompositorMutex is already held further down
// this same tick) reaches applyPreviewResolutionScaleInternal(), which takes
// that mutex itself: the pending level is applied at the TOP of the next
// tick, before the mutex is (re-)acquired, so it never tries to re-lock a
// mutex this thread already holds.
extern std::atomic<bool> g_previewResolutionAutoMode;
extern std::atomic<int>  g_previewGovernorPendingLevel;

// ── Poster prepass counters (Option B warm-on-engage) ────────────────────────
// One base poster per video source on the timeline. Counters are monotonic for
// the CURRENT prepass run and guarded by g_posterPrepassMtx. active=true while a
// run is in flight (used by the Play gate and the UI overlay). Lock order is
// always syncEventsMutex → g_posterPrepassMtx; never the reverse.
extern std::mutex g_posterPrepassMtx;
extern int        g_posterPrepassTotal;   // cell thumbnails enqueued this run
extern int        g_posterPrepassCompleted;   // results installed this run (ok OR fail)
extern std::atomic<bool> g_posterPrepassActive;
// Exact set of PER-CELL (source,bucket) thumbnail keys THIS run is still waiting
// on (thumbKey()). Poster mode shows each grid cell its OWN representative frame,
// so the warm-up hold must wait for every distinct cell thumbnail across the
// whole timeline — not one frame per source. Tracking the exact key set (rather
// than counting results) keeps the per-tick self-heal — which can also enqueue
// cell thumbnails — from overshooting completed and releasing the video hold
// early. Base posters are a per-source fallback and are NOT tracked here.
// Guarded by g_posterPrepassMtx.
extern std::unordered_set<long long> g_posterPrepassPending;

// Whole-source preview-proxy target height (PREVIEW-ONLY). On first preview use
// of a source, the engine builds ONE small all-intra proxy of the ENTIRE source
// downscaled to min(this, srcHeight) (aspect-preserved). 720 is the default;
// 480 is exposed for very weak machines (smaller files, even cheaper decode).
// Changing it (Timeline_SetPreviewProxyHeight) re-resolves every source against
// the new height so a fresh proxy is built/engaged at the new size.
extern int   g_previewProxyTargetHeight;

// ── Sync stats snapshot ───────────────────────────────────────────────────
struct StatsSnapshot {
    double avgDriftMs  = 0.0;
    double maxDriftMs  = 0.0;
    int    frameDrops  = 0;
    double cacheHitRate = 0.0;
};
extern std::mutex    statsMutex;
extern StatsSnapshot statsSnapshot;

// ── Audio export state (accessed from bridge thread + export worker thread) ─
struct ExportProgressSnapshot {
    bool        running    = false;
    float       percent    = 0.0f;
    std::string phase;         // "rendering" | "encoding" | "done" | "error" | "cancelled" | ""
    std::string outputPath;
    std::string error;

    // Populated on the success path only (see Audio_ExportStart); left at
    // hasNormalizationReport = false for a normalization-off, error, or
    // cancelled render.
    bool   hasNormalizationReport      = false;
    bool   normalizationApplied        = false;
    double normalizationMeasuredIntegratedLufs = 0.0;
    double normalizationMeasuredTruePeakDbtp   = 0.0;
    double normalizationLoudnessGainDb         = 0.0;
    double normalizationPeakSafetyGainDb       = 0.0;
    double normalizationFinalPredictedIntegratedLufs = 0.0;
    double normalizationFinalPredictedTruePeakDbtp   = 0.0;
    // Samples the master's safety clamp cut flat during the render (success path).
    std::uint64_t clippedSamples = 0;
};
extern std::mutex                   g_exportStateMutex;
extern ExportProgressSnapshot       g_exportProgress;
extern std::atomic<bool>            g_exportCancel;
extern std::atomic<bool>            g_exportRunning;
extern std::unique_ptr<std::thread> g_exportThread;
// Set by the export thread when it finishes; consumed on the MESSAGE thread by
// Audio_ExportGetProgress. The export re-prepares every effect chain at the
// export sample rate / 4096-sample blocks, and only a message-thread
// prepareToPlay() rebuilds AudioProcessorGraph's render sequence synchronously
// (see Audio_ExportStart). Restoring the live device settings from the export
// thread would leave that rebuild pending forever, so JUCE clears every track
// buffer that owns an effect chain — the track goes silent until some other
// message-thread rebuild (e.g. re-adding an effect) happens to fix it.
extern std::atomic<bool>            g_exportPendingRealtimeRestore;

// ── Video export (offline A/V render via OfflineRenderer) ───────────────
// ── Export timeline snapshot (spec Ruling 7: export reads a frozen copy) ─────
// The frozen copy the running (or last) video export reads, video AND audio.
// Declared BEFORE g_videoRenderer so it is destroyed AFTER it: the renderer
// holds a reference to it. All three are message-thread only.
extern std::shared_ptr<const Timeline> g_exportTimeline;
// True while MixEngine reads the export copy instead of g_timeline.
extern bool g_mixOnExportTimeline;
// An UndoManager edit landed while MixEngine was on the copy. The handlers of
// such edits could only derive MixEngine state from the copy, so the restore
// rebuilds it from the live timeline.
extern bool g_timelineEditedDuringExport;
extern std::unique_ptr<OfflineRenderer> g_videoRenderer;
extern std::atomic<bool>                g_audioSuspendedForExport;

// Audio-health diagnostic trace. See the block comment above
// XlethEngineService::audioTrace in XlethEngineService.cpp.
extern std::mutex   g_audioTraceMutex;
extern std::ofstream g_audioTraceFile;
extern bool         g_audioTraceInit;

extern std::thread       g_audioHealthThread;
extern std::atomic<bool> g_audioHealthStop;

// ── Region audio provenance ──────────────────────────────────────────────────
// What the SampleBank entry mapped as a region's own (slot 0) audio was decoded
// from. project_load decodes every region; the timeline UI then asks for every
// region again through audio_loadRegionAudio as it mounts. That second pass
// used to re-decode all of it (and, at a different rate than the load had
// used, re-render every processed clip) — ~25 ms per region of message-thread
// time right after a project opens, with the first copy left in the bank.
// Recording what each mapping came from lets audio_loadRegionAudio recognise
// "this region already holds exactly what you are asking for" and return it.
// Anything that maps a region by another route (swap, sandbox publish) simply
// stops matching, and the next request decodes as before.
struct RegionAudioOrigin
{
    std::string path;
    double      startTimeSec   = 0.0;
    double      endTimeSec     = 0.0;   // ignored when toContainerEnd
    bool        toContainerEnd = false;
    double      sampleRate     = 0.0;
    int         sampleId       = -1;

    bool sameSource(const RegionAudioOrigin& o) const
    {
        return path == o.path && startTimeSec == o.startTimeSec && toContainerEnd == o.toContainerEnd
            && (toContainerEnd || endTimeSec == o.endTimeSec) && sampleRate == o.sampleRate;
    }
};
extern std::unordered_map<int, RegionAudioOrigin> g_regionAudioOrigin;

// Proxy files the preview decoder could not open this session. A demoted proxy
// is still ON DISK, and every path that engages proxies trusts an existing
// file: the whole-source self-heal re-engages one it finds on each sweep, and a
// region enqueue short-circuits to "already on disk". Without this set a bad
// file would be re-engaged and re-demoted twice a second, blinking its cells.
// The file is deliberately not deleted — an open can fail for reasons that
// pass (a scanner holding the file, handle exhaustion), and a whole-source
// proxy is minutes of encoding. It is simply left alone until the next project
// open, or until it is rebuilt. Guarded by syncEventsMutex.
extern std::unordered_set<std::string> g_unopenableProxyPaths;

// Lens/Roam snapshot. See publishLensRoamSnapshot in XlethSvcLensRoam.cpp.
extern std::shared_ptr<const LensRoamSnapshot> g_lensRoamSnapshot;   // guarded by syncEventsMutex
extern LensRoamSnapshot::Counts                g_lensRoamLoggedCounts;
extern bool                                    g_lensRoamEverLogged;

// Motion view UI state (design R19): opaque renderer JSON saved in project.json
// under "motionView". null or a non-empty object. Message (RPC) thread only.
// See project_setMotionViewState; cleared by shutdown, project_newBlank and
// replaced by every successful project_load.
extern nlohmann::json                          g_motionViewState;

// Color Grade snapshot. See publishColorGradeSnapshot in XlethSvcColorGrade.cpp.
extern std::shared_ptr<const xleth::grade::ColorGradeSnapshot> g_colorGradeSnapshot;   // guarded by syncEventsMutex
extern xleth::grade::Lut3DLibrary g_gradeLuts;          // RPC thread, under syncEventsMutex
// Hold-to-compare (preview only): the picture with every grade off. Read by
// the video tick, written by the RPC thread. Never reaches an export.
extern std::atomic<bool> g_gradeCompare;

// ── Live edit sessions ───────────────────────────────────────────────────────
// Dragging a grade control has to move the picture, in playback and while
// paused, and still be ONE undo step. So a drag does not go through the undo
// stack: colorGrade_preview writes the grade straight into the timeline (under
// the model lock) and remembers what was there before the first write. The
// release (colorGrade_commit) rolls back to that remembered value and then
// runs one real command from it to the final value. Escape
// (colorGrade_cancel) just rolls back.
//
// One session per target; several can be open at once (a Source and a Layer
// panel side by side). RPC thread only.
struct ColorGradeEditSession {
    xleth::grade::Level level = xleth::grade::Level::Source;
    int                 id    = 0;
    ColorGrade          baseline;
};
extern std::vector<ColorGradeEditSession> g_colorGradeEdits;

// Source analyses for the Auto helper and the Source-level histogram, keyed by
// source id and remembered with the file they were made from, so a relinked
// source is analysed again. RPC thread only.
struct CachedGradeAnalysis {
    std::string                 filePath;
    xleth::grade::GradeAnalysis analysis;
};
extern std::unordered_map<int, CachedGradeAnalysis> g_gradeAnalysisBySource;

// Superseded-proxy retirement. See tryDeleteProxyFile in XlethSvcProxy.cpp.
extern std::mutex               g_retiredProxyMtx;
extern std::vector<std::string> g_retiredProxyPending;   // guarded by g_retiredProxyMtx

// ── Lazy poster self-heal ─────────────────────────────────────────────────────
// Sources whose poster extraction has already been attempted this session
// (success OR failure). Prevents the video thread from re-spawning an ffmpeg
// poster job every tick for a source whose poster cannot be produced (e.g.
// ffmpeg CLI missing). Touched only while holding syncEventsMutex.
extern std::unordered_set<int> g_posterEnqueued;

// Regions for which a preview-time proxy self-heal was already attempted this
// session. The edit-time trigger (maybeEnqueueRegionProxy on clip CRUD) only
// fires for newly placed cells; projects opened with existing cells never had
// it called. This guard lets the video loop attempt a proxy exactly once per
// active region without re-statting the disk every tick. Touched only while
// holding syncEventsMutex.
extern std::unordered_set<int> g_proxyEnqueuedRegions;

// ── Failed-generation backoff (Fix 1) ─────────────────────────────────────────
// Generation can legitimately fail for a source (e.g. a codec this build cannot
// decode even with hwaccel). Without a cap, ProxyManager would keep enqueuing
// ~one job per active region/cell every session and the workers would churn
// forever for nothing, making playback WORSE than plain live decode. So we count
// consecutive poster/proxy/thumbnail failures per source and, after
// kGenMaxFailures, disable ALL further generation for that source this session.
// Any success resets the streak. Touched only while holding syncEventsMutex.

extern std::unordered_map<int,int> g_genFailCount;   // sourceId -> consecutive failures
extern std::unordered_set<int>     g_genDisabled;     // sources with generation off

// One attempt per (sourceId, frameBucket) per session for per-offset thumbnails
// (Fix 2). Mirrors g_posterEnqueued but keyed by source+bucket. Touched only
// while holding syncEventsMutex.
extern std::unordered_set<long long> g_thumbnailEnqueued;

// One whole-source preview-proxy build attempt per source per session. Mirrors
// g_posterEnqueued. Cleared when the target height changes (so the new size is
// rebuilt) and on project new/load. Touched only while holding syncEventsMutex.
extern std::unordered_set<int> g_sourcePreviewEnqueued;

// Purge-on-close. See the "Regenerable-file lifecycle" block above Shutdown() in
// XlethEngineService.cpp.
extern std::atomic<bool> g_purgeOnClose;

struct PurgeReport {
    bool                          valid = false;
    std::string                   projectDir;
    xleth::project::RegenResult   result;
};
extern std::mutex  g_lastPurgeMtx;
extern PurgeReport g_lastPurge;

// Monotonic within the process. Every swap writes a NEW file rather than
// overwriting the region's previous one: undo restores the PREVIOUS binding,
// and if that binding was itself a swap, its file has to still be on disk.
extern int g_sandboxSwapSerial;

struct AudioPerformanceCaptureOptions
{
    int durationSeconds = 10;
    std::string outputDir;
    bool includeJson = true;
    bool includeMarkdown = true;
    bool strict = false;
    std::string label;
};

struct AudioPerformanceCaptureState
{
    bool active = false;
    AudioPerformanceCaptureOptions options;
    std::string capturedAtIso;
    std::chrono::steady_clock::time_point startedAt;
    MixEngine::RealtimeDiagnosticsSnapshot startSnapshot;
    bool previousDiagnosticsEnabled = false;
    int64_t startRawPositionSamples = 0;
    int64_t startPresentationPositionSamples = 0;
    bool startPlaying = false;
    uint64_t minTimingSequence = 1;
    uint64_t accumulatedTimingSampleCount = 0;
    uint64_t accumulatorOverflowDrops = 0;
};

extern std::mutex g_audioPerformanceCaptureMutex;
extern AudioPerformanceCaptureState g_audioPerformanceCapture;
extern nlohmann::json g_lastAudioPerformanceCaptureReport;
extern std::string g_lastAudioPerformanceCaptureJsonPath;
extern std::string g_lastAudioPerformanceCaptureMarkdownPath;
extern std::thread g_audioPerformanceCaptureDrainThread;
extern std::atomic<bool> g_audioPerformanceCaptureDrainStop;

// ── Main window HWND (for VST editor parenting) ───────────────────────────────
//
// Stored here so Audio_SetMainWindowHandle can also push the value into the
// MixEngine; MixEngine then passes it to EditorProcessCoordinator so each
// editor-host.exe can call SetWindowLongPtrW(GWLP_HWNDPARENT).

#ifdef _WIN32
extern std::atomic<uintptr_t> g_mainXlethHwnd;
#endif

} // namespace xleth::svc
