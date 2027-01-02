// XlethSvcProxy.cpp — Preview proxy status and codec RPC handlers, and building, installing and retiring proxies.

#include "ProxyTranscoder.h"
#include "model/Timeline.h"
#include "project/ProjectManager.h"
#include "project/ProxyManager.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcHelpers.h"
#include "service/XlethSvcEvents.h"
#include "service/XlethSvcPoster.h"
#include "service/XlethSvcProxy.h"
#include "service/XlethSvcRegionMedia.h"

using namespace xleth::svc;

// The height a source's preview proxy should have: min(target, srcHeight), even,
// >=2. Never upscales. Proxies hold the picture as filmed.
// shortcut: one filmed upright and turned to landscape gets a narrow proxy, size it by the turned height if that looks soft.
int previewProxyHeightFor(const SourceMedia& src) {
    return std::max(2, std::min(g_previewProxyTargetHeight, src.filmedHeight()) & ~1);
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
void demoteUnopenableProxies(const std::vector<std::string>& paths) {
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

void retireSupersededProxy(const std::string& path) {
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
void sweepRetiredProxies() {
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
void invalidateRegionProxy(int regionId) {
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

// Request a proxy transcode for a region that just landed on a
// non-Chorus/non-Crash cell. No-op if:
//   • region has no video source
//   • a usable proxy file is already on disk
// Takes syncEventsMutex (recursive) while it reads and edits the region; the
// enqueue itself goes to ProxyManager (which has its own internal mutex).
// forceRetranscode: set when the region's INPUT video changed (swap/revert) so
// an existing region proxy — which then holds the PREVIOUS video — is
// re-transcoded instead of being accepted as an already-good proxy.
//
// allowMigration: set only by the project-open pass (enqueueAllRegionProxies).
// When the proxy-codec setting is H.264 and the region's proxy on disk is a
// legacy intra one, the legacy proxy stays engaged and an H.264 re-encode is
// queued beside it; drainProxyResults swaps to it and retires the old file.
void maybeEnqueueRegionProxy(int regionId, int trackId,
                                    bool forceRetranscode,
                                    bool allowMigration) {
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
    const int inputW = useSwap ? r->swappedVideoWidth  : src->filmedWidth();
    const int inputH = useSwap ? r->swappedVideoHeight : src->filmedHeight();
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
// whose proxy is already on disk). It takes syncEventsMutex once per region,
// and the transcodes run off-thread. The lazy video-tick trigger remains as a
// fallback for clips added afterward.
//
// allowMigration=true only from project open: see maybeEnqueueRegionProxy.
void enqueueAllRegionProxies(bool allowMigration) {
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
void drainProxyResults() {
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
        std::string inputPath;
    };
    std::vector<Ready> ready;
    ready.reserve(results.size());

    for (auto& r : results) {
        Ready out{ r.regionId, r.ok, r.outputPath, r.startTime, r.endTime, r.migration, r.inputPath };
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
    std::vector<std::pair<int, std::string>> outdated;  // {region, proxy of a file it no longer draws}
    {
    std::lock_guard<std::recursive_mutex> lk(syncEventsMutex);
    for (auto& r : ready) {
        SampleRegion* region = g_timeline ? g_timeline->getRegionMutable(r.regionId) : nullptr;
        if (!region) continue;

        const SourceMedia* source = g_timeline->getSource(region->sourceId);
        const bool swapped = region->hasSwappedVideo && !region->swappedVideoPath.empty();
        if (!source || r.inputPath != (swapped ? region->swappedVideoPath : source->filePath)) {
            outdated.emplace_back(r.regionId, r.outputPath);
            continue;
        }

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
    // The job's file is on disk under the region's one proxy name: replace it.
    for (const auto& [regionId, path] : outdated) {
        if (ProxyTranscoder::fileExistsUtf8(path))
            tryDeleteProxyFile(path);  // takes the compositor lock: none held here
        std::lock_guard<std::recursive_mutex> lk(syncEventsMutex);
        reenqueueRegionProxy(regionId, /*forceRetranscode=*/true);
    }
}

static constexpr int kGenMaxFailures = 2;

// True if generation is disabled for this source (hit the failure cap).
bool genDisabled(int sourceId) {
    return g_genDisabled.count(sourceId) > 0;
}

// Record a generation failure; disable the source after kGenMaxFailures and log
// once. Caller must hold syncEventsMutex.
void noteGenFailure(int sourceId) {
    if (g_genDisabled.count(sourceId) > 0) return;
    const int c = ++g_genFailCount[sourceId];
    if (c >= kGenMaxFailures) {
        g_genDisabled.insert(sourceId);
        std::cerr << "[Gen] generation disabled for source=" << sourceId
                  << ": " << c << " consecutive failures — poster/proxy/thumbnail "
                     "jobs stopped this session; preview uses live decode\n";
        xleth::events::reportError("proxy", "No preview file could be made for source "
                                            + std::to_string(sourceId) + ".");
    }
}

// Any successful generation clears the streak. Caller must hold syncEventsMutex.
void noteGenSuccess(int sourceId) {
    g_genFailCount.erase(sourceId);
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
void maybeEnqueueSourcePreviewProxy(int sourceId) {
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
        static_cast<int>(std::lround(static_cast<double>(src->filmedWidth()) * h / src->filmedHeight())), h);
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
void drainSourcePreviewResults() {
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

        // Built from the file the source pointed at before a relink: the new
        // file needs its own.
        if (r.inputPath != src->filePath) {
            g_sourcePreviewEnqueued.erase(r.sourceId);
            maybeEnqueueSourcePreviewProxy(r.sourceId);
            continue;
        }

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
