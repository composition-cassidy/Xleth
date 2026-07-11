// XlethSvcGlobals.cpp — the ONE definition of every engine-service global.
//
// S2 Stage 1. Every name below used to be a variable in the XlethEngineService.cpp
// anonymous namespace, or one of the five scattered file-scope static clusters.
// They are defined here, exactly once, in their original relative order.
//
// DO NOT reorder and DO NOT split these definitions across translation units.
// The order is the static construction order; reverse of it is the static
// destruction order, which is the backstop to XlethEngineService::Shutdown()
// (juceInit destroyed last for COM; g_videoRenderer/syncManager torn down before
// the g_timeline/MixEngine/g_gpuDevice/frameCache they reference). See
// docs/S2_SPLIT_PLAN.md §2c.

#include "service/XlethSvcGlobals.h"

namespace xleth::svc {

// ── Main block (was: anonymous namespace, XlethEngineService.cpp) ──────────
std::unique_ptr<juce::ScopedJuceInitialiser_GUI> juceInit;

std::unique_ptr<SampleBank>  sampleBank;
std::unique_ptr<AudioEngine> audioEngine;
std::unique_ptr<FrameCache>  frameCache;

std::unique_ptr<WaveformMipmapCache> g_mipmapCache;

std::unique_ptr<Timeline>       g_timeline;
std::unique_ptr<UndoManager>    g_undoManager;
std::unique_ptr<ProjectManager> g_projectManager;

std::unique_ptr<FrameServer> g_frameServer;

std::deque<std::unique_ptr<VideoDecoder>> decoderOwner;
std::vector<VideoDecoder*>                decoderPtrs;

std::unordered_map<int, std::unique_ptr<VideoDecoder>> regionDecoderOwner;
std::unordered_map<int, VideoDecoder*>                 regionDecoderPtrs;

std::unique_ptr<ProxyManager> g_proxyManager;

std::unique_ptr<SyncManager> syncManager;

std::thread       videoThread;
std::atomic<bool> videoRunning{false};
std::atomic<uint64_t> videoThreadCompletedTicks{0};
std::atomic<bool> g_previewDirty{false};
std::atomic<uint64_t> g_latestStoppedPreviewSeq{0};
std::atomic<uint64_t> g_pendingStoppedPreviewSeq{0};
std::atomic<uint64_t> g_publishedStoppedPreviewSeq{0};
std::atomic<uint64_t> g_discardedStoppedPreviewSeq{0};
std::atomic<int64_t>  g_pendingStoppedPreviewSample{0};

std::mutex syncEventsMutex;

FrameOutput frameOutput;

std::unique_ptr<GpuDeviceManager> g_gpuDevice;

std::unique_ptr<GridCompositor>     g_previewCompositor;
std::unique_ptr<RenderFrameCache>   g_previewRenderCache;
std::unique_ptr<RenderVideoDecoder> g_previewRenderDecoder;
std::unique_ptr<AnimationManager>   g_previewAnimMgr;
std::unique_ptr<FrameCollector>     g_previewCollector;

std::mutex          g_previewCompositorMutex;
std::atomic<bool>   g_previewCompositorReady{false};
std::atomic<bool>   g_previewPauseForExport{false};
std::atomic<bool>   g_previewPauseForVisibility{false};

PreviewDiagCounters g_previewDiag;

std::unique_ptr<HwEncoderDetector> g_hwEncoderDetector;

float g_previewResolutionScale = 1.0f;
bool  g_previewEffectsBypass   = false;
bool  g_previewPosterMode      = true;
int   g_previewProxyTargetHeight = 720;

std::unordered_map<int, ScalerEntry> scalerCache;

std::mutex    statsMutex;
StatsSnapshot statsSnapshot;

std::mutex                   g_exportStateMutex;
ExportProgressSnapshot       g_exportProgress;
std::atomic<bool>            g_exportCancel{false};
std::atomic<bool>            g_exportRunning{false};
std::unique_ptr<std::thread> g_exportThread;

std::unique_ptr<OfflineRenderer> g_videoRenderer;
std::atomic<bool>                g_audioSuspendedForExport{false};

// ── Audio-health diagnostic trace statics (was: anon namespace @ ~644) ─────
std::mutex   g_audioTraceMutex;
std::ofstream g_audioTraceFile;
bool         g_audioTraceInit = false;

std::thread       g_audioHealthThread;
std::atomic<bool> g_audioHealthStop{false};

// ── Poster/proxy/thumbnail self-heal sets (was: file-scope statics @ ~1552) ─
std::unordered_set<int> g_posterEnqueued;
std::unordered_set<int> g_proxyEnqueuedRegions;
std::unordered_map<int,int> g_genFailCount;
std::unordered_set<int>     g_genDisabled;
std::unordered_set<long long> g_thumbnailEnqueued;
std::unordered_set<int> g_sourcePreviewEnqueued;

// ── Audio performance capture statics (was: anon namespace @ ~10272) ───────
std::mutex g_audioPerformanceCaptureMutex;
AudioPerformanceCaptureState g_audioPerformanceCapture;
nlohmann::json g_lastAudioPerformanceCaptureReport;
std::string g_lastAudioPerformanceCaptureJsonPath;
std::string g_lastAudioPerformanceCaptureMarkdownPath;
std::thread g_audioPerformanceCaptureDrainThread;
std::atomic<bool> g_audioPerformanceCaptureDrainStop{false};

// ── Main window HWND (was: file-scope static @ ~12636) ─────────────────────
#ifdef _WIN32
std::atomic<uintptr_t> g_mainXlethHwnd{0};
#endif

}  // namespace xleth::svc
