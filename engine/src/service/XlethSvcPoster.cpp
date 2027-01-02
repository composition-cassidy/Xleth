// XlethSvcPoster.cpp — Poster warm-up RPC handlers, and building and installing posters and cell thumbnails.

#include "ProxyTranscoder.h"
#include "SyncManager.h"
#include "model/Timeline.h"
#include "project/ProjectManager.h"
#include "project/ProxyManager.h"

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcProxy.h"
#include "service/XlethSvcPoster.h"

using namespace xleth::svc;

static inline long long thumbKey(int sourceId, int bucket) {
    return (static_cast<long long>(sourceId) << 32)
         | static_cast<unsigned int>(bucket + 1);
}

// UTF-8-safe file existence check. std::filesystem on Windows interprets a
// narrow std::string as the ANSI codepage, so a poster sidecar whose name has
// non-ANSI Unicode (e.g. the fullwidth colon in "BFDIA 7： Intruder Alert
// .xlposter.jpg") is reported MISSING even when present. That false-missing was
// silently failing the poster install below, leaving posterReady=false and the
// preview stuck on slow live decode. Convert to a wide path on Windows so the
// lookup matches what the generator (and FFmpeg) actually wrote.
bool posterFileExists(const std::string& path) {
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
void maybeEnqueueSourcePoster(int sourceId) {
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
            g_previewDirty   = true;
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
void buildPosterPrepass() {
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
            g_previewDirty   = true;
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
            g_previewDirty = true;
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
void maybeEnqueueCellThumbnail(int sourceId, double sourceStartTime) {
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
        // This tick's picture was collected before this still was known, so a
        // stopped preview needs one more. Once per still: it is in memory now.
        g_previewDirty = true;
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
void drainSourcePosterResults() {
    if (!g_proxyManager) return;

    std::vector<ProxyManager::PosterResult> results =
        g_proxyManager->drainPosterResults();
    if (results.empty()) return;

    std::lock_guard<std::recursive_mutex> lk(syncEventsMutex);
    bool anyInstalled = false;
    for (auto& r : results) {
        SourceMedia* src = g_timeline ? g_timeline->getSourceMutable(r.sourceId) : nullptr;
        if (!src) continue;

        // Made from the file the source pointed at before a relink: install
        // nothing, and let the new file ask again.
        const bool stale = r.inputPath != src->filePath;
        if (stale) {
            if (r.frameBucket >= 0) g_thumbnailEnqueued.erase(thumbKey(r.sourceId, r.frameBucket));
            else                    g_posterEnqueued.erase(r.sourceId);
        }
        const bool ok = !stale && r.ok && !r.outputPath.empty()
                        && posterFileExists(r.outputPath);

        if (r.frameBucket >= 0) {
            // ── Per-cell thumbnail (Fix 2) ────────────────────────────────────
            if (ok) {
                src->thumbnailPaths[r.frameBucket] = r.outputPath;
                anyInstalled = true;
                noteGenSuccess(r.sourceId);
                std::cout << "[Poster] thumbnail ready source=" << r.sourceId
                          << " bucket=" << r.frameBucket << " -> " << r.outputPath << "\n";
            } else if (!stale) {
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
        } else if (!stale) {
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
