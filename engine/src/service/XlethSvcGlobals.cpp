// XlethSvcGlobals.cpp — the one definition of every variable declared in
// XlethSvcGlobals.h.
//
// DO NOT reorder these and DO NOT move any of them to another file: this is the
// order they are constructed in, and the reverse is the order they are destroyed
// in at process exit. See the header.

#include "service/XlethSvcGlobals.h"

namespace xleth::svc {

std::unique_ptr<juce::ScopedJuceInitialiser_GUI> juceInit;
std::unique_ptr<SampleBank>  sampleBank;
std::unique_ptr<AudioEngine> audioEngine;
std::unique_ptr<FrameCache>  frameCache;
std::unique_ptr<WaveformMipmapCache> g_mipmapCache;
std::unique_ptr<Timeline>       g_timeline;
std::unique_ptr<UndoManager>    g_undoManager;
std::unique_ptr<ProjectManager> g_projectManager;
std::unique_ptr<xleth::sandbox::SandboxCore>     g_sandboxCore;
std::unique_ptr<xleth::sandbox::SandboxRenderer> g_sandboxRenderer;
std::unique_ptr<xleth::sandbox::SandboxSpectrogramAnalyzer> g_sandboxSpectrogram;
std::unique_ptr<xleth::sandbox::SandboxPitchTrackAnalyzer> g_sandboxPitchTrack;

std::map<uint32_t, ClipControlEditSession> g_clipControlEdits;
uint32_t g_nextClipControlEditSessionId = 1;

std::unique_ptr<FrameServer> g_frameServer;
std::unique_ptr<ProxyManager> g_proxyManager;
std::unique_ptr<SyncManager> syncManager;
std::thread       videoThread;
std::atomic<bool> videoRunning{false};
std::atomic<uint64_t> videoThreadCompletedTicks{0};
std::atomic<bool> g_previewDirty{false};  // set by bridge functions to force a re-render while stopped
std::atomic<bool> g_videoEventsDirty{false};
std::atomic<uint64_t> g_latestStoppedPreviewSeq{0};
std::atomic<uint64_t> g_pendingStoppedPreviewSeq{0};
std::atomic<uint64_t> g_publishedStoppedPreviewSeq{0};
std::atomic<uint64_t> g_discardedStoppedPreviewSeq{0};
std::atomic<int64_t>  g_pendingStoppedPreviewSample{0};
std::atomic<bool>     g_previewAnimResetOnStop{false};  // set by Stop, taken by the video thread
std::recursive_mutex syncEventsMutex;
FrameOutput frameOutput;
std::unique_ptr<GpuDeviceManager> g_gpuDevice;
std::unique_ptr<GridCompositor>     g_previewCompositor;
std::unique_ptr<RenderFrameCache>   g_previewRenderCache;
std::unique_ptr<RenderVideoDecoder> g_previewRenderDecoder;
std::unique_ptr<AnimationManager>   g_previewAnimMgr;
std::unique_ptr<FrameCollector>     g_previewCollector;
std::unique_ptr<xleth::LandingRenderer> g_previewLanding;
std::unique_ptr<xleth::echo::MixEngineDelayResolver> g_previewEchoResolver;
std::atomic<uint64_t> g_echoSeekEpoch{0};
std::mutex          g_previewCompositorMutex;
std::atomic<bool>   g_previewCompositorReady{false};
std::atomic<bool>   g_previewPauseForExport{false};
std::atomic<bool>   g_previewPauseForVisibility{false};   // Phase 7
std::atomic<bool>   g_previewPauseForPosterLoad{false};
PreviewDiagCounters g_previewDiag;

std::unique_ptr<HwEncoderDetector> g_hwEncoderDetector;

float g_previewResolutionScale = 1.0f;  // 1.0 / 0.75 / 0.5 / 0.25
bool  g_previewEffectsBypass   = false;
bool  g_previewPosterMode      = true;
std::atomic<bool> g_previewResolutionAutoMode{true};
std::atomic<int>  g_previewGovernorPendingLevel{-1};

std::mutex g_posterPrepassMtx;
int        g_posterPrepassTotal     = 0;   // cell thumbnails enqueued this run
int        g_posterPrepassCompleted = 0;   // results installed this run (ok OR fail)
std::atomic<bool> g_posterPrepassActive{false};
std::unordered_set<long long> g_posterPrepassPending;
int   g_previewProxyTargetHeight = 720;

std::mutex    statsMutex;
StatsSnapshot statsSnapshot;
std::mutex                   g_exportStateMutex;
ExportProgressSnapshot       g_exportProgress;
std::atomic<bool>            g_exportCancel{false};
std::atomic<bool>            g_exportRunning{false};
std::unique_ptr<std::thread> g_exportThread;
std::atomic<bool>            g_exportPendingRealtimeRestore{false};
std::shared_ptr<const Timeline> g_exportTimeline;
bool g_mixOnExportTimeline = false;
bool g_timelineEditedDuringExport = false;
std::unique_ptr<OfflineRenderer> g_videoRenderer;
std::atomic<bool>                g_audioSuspendedForExport{false};

std::mutex   g_audioTraceMutex;
std::ofstream g_audioTraceFile;
bool         g_audioTraceInit = false;
std::thread       g_audioHealthThread;
std::atomic<bool> g_audioHealthStop{false};

std::unordered_map<int, RegionAudioOrigin> g_regionAudioOrigin;

std::unordered_set<std::string> g_unopenableProxyPaths;

std::shared_ptr<const LensRoamSnapshot> g_lensRoamSnapshot;   // guarded by syncEventsMutex
LensRoamSnapshot::Counts                g_lensRoamLoggedCounts;
bool                                    g_lensRoamEverLogged = false;
nlohmann::json                          g_motionViewState;

std::shared_ptr<const xleth::grade::ColorGradeSnapshot> g_colorGradeSnapshot;   // guarded by syncEventsMutex
xleth::grade::Lut3DLibrary g_gradeLuts;          // RPC thread, under syncEventsMutex
std::atomic<bool> g_gradeCompare{false};

std::vector<ColorGradeEditSession> g_colorGradeEdits;

std::unordered_map<int, CachedGradeAnalysis> g_gradeAnalysisBySource;

std::mutex               g_retiredProxyMtx;
std::vector<std::string> g_retiredProxyPending;   // guarded by g_retiredProxyMtx

std::unordered_set<int> g_posterEnqueued;
std::unordered_set<int> g_proxyEnqueuedRegions;

std::unordered_map<int,int> g_genFailCount;   // sourceId -> consecutive failures
std::unordered_set<int>     g_genDisabled;     // sources with generation off
std::unordered_set<long long> g_thumbnailEnqueued;
std::unordered_set<int> g_sourcePreviewEnqueued;

std::atomic<bool> g_purgeOnClose{false};

std::mutex  g_lastPurgeMtx;
PurgeReport g_lastPurge;

int g_sandboxSwapSerial = 1;

std::mutex g_audioPerformanceCaptureMutex;
AudioPerformanceCaptureState g_audioPerformanceCapture;
nlohmann::json g_lastAudioPerformanceCaptureReport;
std::string g_lastAudioPerformanceCaptureJsonPath;
std::string g_lastAudioPerformanceCaptureMarkdownPath;
std::thread g_audioPerformanceCaptureDrainThread;
std::atomic<bool> g_audioPerformanceCaptureDrainStop{false};

#ifdef _WIN32
std::atomic<uintptr_t> g_mainXlethHwnd{0};
#endif

} // namespace xleth::svc
