#include "Timeline.h"
#include "AutomationEnvelope.h"
#include "SamplerLegacyMigration.h"
#include "XlethDebug.h"
#include "render/GridRectMath.h"   // slotCanvasRect: the one slot -> canvas rect
#include "render/LandingMath.h"    // edgeFromRect / growFromRect
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <set>
#include <unordered_map>

namespace {
int sanitizeProjectGlobalStretchMethod(int method) {
    switch (static_cast<StretchMethod>(method)) {
        case StretchMethod::PSOLA:
        case StretchMethod::Rubber:
        case StretchMethod::WSOLA:
        case StretchMethod::PhaseVocoder:
        case StretchMethod::WORLD:
        case StretchMethod::XlethMono:
        case StretchMethod::XlethSpeech:
        case StretchMethod::XlethMonoPlus:
        case StretchMethod::XlethSpeechPlus:
            return method;
        case StretchMethod::Global:
        default:
            return static_cast<int>(StretchMethod::PSOLA);
    }
}
}

// ─── SourceMedia JSON (defined here; no separate SourceMedia.h/.cpp) ──────────

static void sourceToJson(nlohmann::json& j, const SourceMedia& s) {
    j = nlohmann::json{
        {"id",          s.id},
        {"filePath",    s.filePath},
        {"proxyPath",   s.proxyPath},
        {"fileName",    s.fileName},
        {"width",       s.width},
        {"height",      s.height},
        {"fps",         s.fps},
        {"fpsNum",      s.fpsNum},
        {"fpsDen",      s.fpsDen},
        {"duration",    s.duration},
        {"totalFrames", s.totalFrames},
        {"hasVideo",    s.hasVideo},
        {"proxyReady",  s.proxyReady},
        {"posterPath",  s.posterPath},
        {"posterReady", s.posterReady},
        {"previewProxyPath",   s.previewProxyPath},
        {"previewProxyReady",  s.previewProxyReady},
        {"previewProxyHeight", s.previewProxyHeight}
    };
    // Source Color Grade. Written only when it is not the default.
    if (!s.colorGrade.isDefault())
        j["colorGrade"] = xleth::grade::colorGradeToJson(s.colorGrade);
}

static void sourceFromJson(const nlohmann::json& j, SourceMedia& s) {
    j.at("id").get_to(s.id);
    j.at("filePath").get_to(s.filePath);
    j.at("proxyPath").get_to(s.proxyPath);
    j.at("fileName").get_to(s.fileName);
    j.at("width").get_to(s.width);
    j.at("height").get_to(s.height);
    j.at("fps").get_to(s.fps);
    // Exact frame rate — ADDITIVE to the legacy float, which is still written so
    // older builds can read projects written by this one. Absent in projects
    // saved before the field existed; rateFromSource() reconstructs the rational
    // from the float in that case, so a zero here is not an error.
    s.fpsNum = j.value("fpsNum", 0);
    s.fpsDen = j.value("fpsDen", 0);
    j.at("duration").get_to(s.duration);
    j.at("totalFrames").get_to(s.totalFrames);
    j.at("hasVideo").get_to(s.hasVideo);
    j.at("proxyReady").get_to(s.proxyReady);
    // Poster fields are newer than the original schema — read defensively so
    // projects written before poster preview mode still load. posterReady is
    // re-validated against disk by the caller, so a stale `true` is harmless.
    s.posterPath  = j.value("posterPath", std::string{});
    s.posterReady = j.value("posterReady", false);
    // Whole-source preview proxy — newer than the original schema; read
    // defensively. previewProxyReady is re-validated against disk by the loader
    // (ProjectManager::resolveMediaPaths), so a stale `true` is harmless.
    s.previewProxyPath   = j.value("previewProxyPath", std::string{});
    s.previewProxyReady  = j.value("previewProxyReady", false);
    s.previewProxyHeight = j.value("previewProxyHeight", 0);
    // Source Color Grade. Missing = neutral.
    s.colorGrade = j.contains("colorGrade")
        ? xleth::grade::colorGradeFromJson(j.at("colorGrade")) : ColorGrade{};
}

// ─── Constructor ──────────────────────────────────────────────────────────────

Timeline::Timeline(double bpm, double sampleRate, int timeSigNum, int timeSigDen)
    : m_bpm(bpm), m_sampleRate(sampleRate),
      m_timeSigNum(timeSigNum), m_timeSigDen(timeSigDen),
      m_nextId(1)
{
    m_gridSnapshots.push_back(
        makeGridSnapshot(m_gridLayout, m_activeSnapshotId, m_activeSnapshotName));
    std::cout << "[Timeline] Created new timeline: BPM=" << bpm
              << ", SR=" << sampleRate
              << ", TimeSig=" << timeSigNum << "/" << timeSigDen << "\n";
}

int Timeline::getNextId() {
    return m_nextId++;
}

// ─── Sources ──────────────────────────────────────────────────────────────────

int Timeline::addSource(SourceMedia media) {
    media.id = getNextId();
    m_sources[media.id] = media;
    std::cout << "[Timeline] Added source id=" << media.id
              << " fileName=\"" << media.fileName << "\""
              << " path=\"" << media.filePath << "\""
              << " " << media.width << "x" << media.height
              << " fps=" << media.fps << "\n";
    return media.id;
}

const SourceMedia* Timeline::getSource(int id) const {
    auto it = m_sources.find(id);
    return (it != m_sources.end()) ? &it->second : nullptr;
}

SourceMedia* Timeline::getSourceMutable(int id) {
    auto it = m_sources.find(id);
    return (it != m_sources.end()) ? &it->second : nullptr;
}

std::vector<const SourceMedia*> Timeline::getAllSources() const {
    std::vector<const SourceMedia*> out;
    out.reserve(m_sources.size());
    for (const auto& [id, src] : m_sources)
        out.push_back(&src);
    return out;
}

bool Timeline::removeSource(int id) {
    auto it = m_sources.find(id);
    if (it == m_sources.end()) {
        std::cout << "[Timeline] ERROR removeSource: id=" << id << " not found\n";
        return false;
    }
    std::cout << "[Timeline] Removed source id=" << id
              << " fileName=\"" << it->second.fileName << "\"\n";
    m_sources.erase(it);
    return true;
}

// ─── Regions ──────────────────────────────────────────────────────────────────

int Timeline::addRegion(SampleRegion region) {
    region.id = getNextId();
    m_regions[region.id] = region;
    std::cout << "[Timeline] Added region id=" << region.id
              << " name=\"" << region.name << "\""
              << " label=" << sampleLabelToString(region.label)
              << " sourceId=" << region.sourceId
              << " audio=\"" << region.audioFilePath << "\""
              << " syllables=" << region.syllables.size() << "\n";
    return region.id;
}

const SampleRegion* Timeline::getRegion(int id) const {
    auto it = m_regions.find(id);
    return (it != m_regions.end()) ? &it->second : nullptr;
}

SampleRegion* Timeline::getRegionMutable(int id) {
    auto it = m_regions.find(id);
    return (it != m_regions.end()) ? &it->second : nullptr;
}

std::vector<const SampleRegion*> Timeline::getAllRegions() const {
    std::vector<const SampleRegion*> out;
    out.reserve(m_regions.size());
    for (const auto& [id, r] : m_regions)
        out.push_back(&r);
    return out;
}

std::vector<SampleRegion*> Timeline::getAllRegionsMutable() {
    std::vector<SampleRegion*> out;
    out.reserve(m_regions.size());
    for (auto& [id, r] : m_regions)
        out.push_back(&r);
    return out;
}

bool Timeline::removeRegion(int id) {
    auto it = m_regions.find(id);
    if (it == m_regions.end()) {
        std::cout << "[Timeline] ERROR removeRegion: id=" << id << " not found\n";
        return false;
    }
    std::cout << "[Timeline] Removed region id=" << id
              << " name=\"" << it->second.name << "\"\n";
    m_regions.erase(it);
    return true;
}

std::vector<const SampleRegion*> Timeline::getRegionsByLabel(SampleLabel label) const {
    std::vector<const SampleRegion*> out;
    for (const auto& [id, r] : m_regions)
        if (r.label == label)
            out.push_back(&r);
    return out;
}

// ─── Tracks ───────────────────────────────────────────────────────────────────

int Timeline::addTrack(TrackInfo track) {
    track.id = getNextId();
    m_tracks[track.id] = track;
    m_trackRootOrder.push_back({TrackLayoutItem::Kind::Track, track.id});
    syncTrackOrdersFromLayout();
    std::cout << "[Timeline] Added track id=" << track.id
              << " name=\"" << track.name << "\""
              << " order=" << track.order
              << " vol=" << track.volume << " pan=" << track.pan << "\n";
    return track.id;
}

const TrackInfo* Timeline::getTrack(int id) const {
    auto it = m_tracks.find(id);
    return (it != m_tracks.end()) ? &it->second : nullptr;
}

TrackInfo* Timeline::getTrackMutable(int id) {
    auto it = m_tracks.find(id);
    return (it != m_tracks.end()) ? &it->second : nullptr;
}

std::vector<const TrackInfo*> Timeline::getAllTracks() const {
    std::vector<const TrackInfo*> out;
    out.reserve(m_tracks.size());
    for (const auto& [id, t] : m_tracks)
        out.push_back(&t);
    std::stable_sort(out.begin(), out.end(), [](const TrackInfo* a, const TrackInfo* b) {
        if (a->order != b->order)
            return a->order < b->order;
        return a->id < b->id;
    });
    return out;
}

bool Timeline::setTrackOrder(const std::vector<int>& requestedOrder) {
    if (requestedOrder.size() != m_tracks.size())
        return false;
    // Clones stay directly under their source (see setTrackLayout).
    const std::vector<int> trackIdsInOrder = clones::withClonesAfterSources(requestedOrder, *this);
    if (trackIdsInOrder.size() != m_tracks.size())
        return false;

    std::set<int> seen;
    for (int trackId : trackIdsInOrder) {
        if (m_tracks.find(trackId) == m_tracks.end() || !seen.insert(trackId).second)
            return false;
    }

    // Preserve folder membership for legacy callers. Member order follows the
    // supplied flat list; each non-empty folder is emitted when its first member
    // appears. Empty folders retain their previous root slot.
    std::map<int, int> folderByTrack;
    for (const auto& [folderId, folder] : m_trackFolders)
        for (int trackId : folder.trackIds)
            folderByTrack[trackId] = folderId;

    std::map<int, std::vector<int>> reorderedMembers;
    for (int trackId : trackIdsInOrder) {
        auto fit = folderByTrack.find(trackId);
        if (fit != folderByTrack.end())
            reorderedMembers[fit->second].push_back(trackId);
    }
    for (auto& [folderId, folder] : m_trackFolders)
        if (!folder.trackIds.empty())
            folder.trackIds = reorderedMembers[folderId];

    std::vector<TrackLayoutItem> nextRoot;
    std::set<int> emittedFolders;
    for (int trackId : trackIdsInOrder) {
        auto fit = folderByTrack.find(trackId);
        if (fit == folderByTrack.end()) {
            nextRoot.push_back({TrackLayoutItem::Kind::Track, trackId});
        } else if (emittedFolders.insert(fit->second).second) {
            nextRoot.push_back({TrackLayoutItem::Kind::Folder, fit->second});
        }
    }
    for (size_t i = 0; i < m_trackRootOrder.size(); ++i) {
        const auto& item = m_trackRootOrder[i];
        auto fit = m_trackFolders.find(item.id);
        if (item.kind != TrackLayoutItem::Kind::Folder || fit == m_trackFolders.end()
            || !fit->second.trackIds.empty())
            continue;
        nextRoot.insert(nextRoot.begin() + std::min(i, nextRoot.size()), item);
    }
    m_trackRootOrder = std::move(nextRoot);
    syncTrackOrdersFromLayout();
    return true;
}

bool Timeline::removeTrack(int id) {
    auto it = m_tracks.find(id);
    if (it == m_tracks.end()) {
        std::cout << "[Timeline] ERROR removeTrack: id=" << id << " not found\n";
        return false;
    }
    std::cout << "[Timeline] Removed track id=" << id
              << " name=\"" << it->second.name << "\"\n";
    m_tracks.erase(it);
    m_trackRootOrder.erase(
        std::remove_if(m_trackRootOrder.begin(), m_trackRootOrder.end(),
            [id](const TrackLayoutItem& item) {
                return item.kind == TrackLayoutItem::Kind::Track && item.id == id;
            }),
        m_trackRootOrder.end());
    for (auto& [folderId, folder] : m_trackFolders) {
        folder.trackIds.erase(std::remove(folder.trackIds.begin(), folder.trackIds.end(), id),
                              folder.trackIds.end());
    }
    syncTrackOrdersFromLayout();
    return true;
}

TrackLayout Timeline::getTrackLayout() const {
    TrackLayout layout;
    layout.rootOrder = m_trackRootOrder;
    layout.folders.reserve(m_trackFolders.size());
    std::set<int> emitted;
    for (const auto& item : m_trackRootOrder) {
        if (item.kind != TrackLayoutItem::Kind::Folder) continue;
        auto it = m_trackFolders.find(item.id);
        if (it != m_trackFolders.end() && emitted.insert(item.id).second)
            layout.folders.push_back(it->second);
    }
    for (const auto& [folderId, folder] : m_trackFolders)
        if (emitted.insert(folderId).second)
            layout.folders.push_back(folder);
    return layout;
}

bool Timeline::validateTrackLayout(const TrackLayout& layout, bool requireKnownFolders) const {
    std::map<int, const TrackFolder*> folders;
    for (const auto& folder : layout.folders) {
        if (folder.id <= 0 || folder.name.find_first_not_of(" \t\r\n") == std::string::npos
            || m_tracks.count(folder.id) != 0
            || !folders.emplace(folder.id, &folder).second)
            return false;
    }
    if (requireKnownFolders) {
        if (folders.size() != m_trackFolders.size()) return false;
        for (const auto& [folderId, folder] : folders)
            if (m_trackFolders.count(folderId) == 0) return false;
    }

    std::set<int> seenFolders;
    std::set<int> seenTracks;
    for (const auto& item : layout.rootOrder) {
        if (item.kind == TrackLayoutItem::Kind::Track) {
            if (m_tracks.find(item.id) == m_tracks.end() || !seenTracks.insert(item.id).second)
                return false;
        } else {
            auto fit = folders.find(item.id);
            if (fit == folders.end() || !seenFolders.insert(item.id).second)
                return false;
            for (int trackId : fit->second->trackIds) {
                if (m_tracks.find(trackId) == m_tracks.end() || !seenTracks.insert(trackId).second)
                    return false;
            }
        }
    }
    return seenFolders.size() == folders.size() && seenTracks.size() == m_tracks.size();
}

bool Timeline::setTrackLayout(const TrackLayout& layout) {
    // Clones (model/Clone.h) always sit directly under their source: an edit
    // that moves a source carries its Clones. A no-op without Clones.
    const TrackLayout grouped = clones::withClonesAfterSources(layout, *this);
    if (!validateTrackLayout(grouped)) return false;
    return restoreTrackLayout(grouped);
}

bool Timeline::restoreTrackLayout(const TrackLayout& layout) {
    if (!validateTrackLayout(layout, false)) return false;
    m_trackFolders.clear();
    for (const auto& folder : layout.folders) {
        m_trackFolders.emplace(folder.id, folder);
        m_nextId = std::max(m_nextId, folder.id + 1);
    }
    m_trackRootOrder = layout.rootOrder;
    syncTrackOrdersFromLayout();
    return true;
}

int Timeline::createTrackFolder(std::string name, const std::vector<int>& trackIds,
                                int rootIndex) {
    if (name.find_first_not_of(" \t\r\n") == std::string::npos) return -1;
    std::set<int> requested;
    for (int trackId : trackIds) {
        if (m_tracks.find(trackId) == m_tracks.end() || !requested.insert(trackId).second)
            return -1;
    }

    for (auto& [folderId, folder] : m_trackFolders) {
        folder.trackIds.erase(
            std::remove_if(folder.trackIds.begin(), folder.trackIds.end(),
                [&requested](int trackId) { return requested.count(trackId) != 0; }),
            folder.trackIds.end());
    }
    m_trackRootOrder.erase(
        std::remove_if(m_trackRootOrder.begin(), m_trackRootOrder.end(),
            [&requested](const TrackLayoutItem& item) {
                return item.kind == TrackLayoutItem::Kind::Track
                    && requested.count(item.id) != 0;
            }),
        m_trackRootOrder.end());

    TrackFolder folder;
    folder.id = getNextId();
    folder.name = std::move(name);
    folder.trackIds = trackIds;
    m_trackFolders.emplace(folder.id, folder);
    const size_t insertAt = static_cast<size_t>(std::clamp(rootIndex, 0,
        static_cast<int>(m_trackRootOrder.size())));
    m_trackRootOrder.insert(m_trackRootOrder.begin() + insertAt,
                            {TrackLayoutItem::Kind::Folder, folder.id});
    syncTrackOrdersFromLayout();
    return folder.id;
}

bool Timeline::setTrackFolderName(int folderId, const std::string& name) {
    auto it = m_trackFolders.find(folderId);
    if (it == m_trackFolders.end()
        || name.find_first_not_of(" \t\r\n") == std::string::npos) return false;
    it->second.name = name;
    return true;
}

bool Timeline::setTrackFolderCollapsed(int folderId, bool collapsed) {
    auto it = m_trackFolders.find(folderId);
    if (it == m_trackFolders.end()) return false;
    it->second.collapsed = collapsed;
    return true;
}

bool Timeline::removeTrackFolder(int folderId) {
    auto fit = m_trackFolders.find(folderId);
    if (fit == m_trackFolders.end()) return false;
    auto rootIt = std::find_if(m_trackRootOrder.begin(), m_trackRootOrder.end(),
        [folderId](const TrackLayoutItem& item) {
            return item.kind == TrackLayoutItem::Kind::Folder && item.id == folderId;
        });
    if (rootIt == m_trackRootOrder.end()) return false;
    const size_t index = static_cast<size_t>(std::distance(m_trackRootOrder.begin(), rootIt));
    m_trackRootOrder.erase(rootIt);
    std::vector<TrackLayoutItem> ungrouped;
    ungrouped.reserve(fit->second.trackIds.size());
    for (int trackId : fit->second.trackIds)
        ungrouped.push_back({TrackLayoutItem::Kind::Track, trackId});
    m_trackRootOrder.insert(m_trackRootOrder.begin() + index, ungrouped.begin(), ungrouped.end());
    m_trackFolders.erase(fit);
    syncTrackOrdersFromLayout();
    return true;
}

void Timeline::syncTrackOrdersFromLayout() {
    int order = 0;
    for (const auto& item : m_trackRootOrder) {
        if (item.kind == TrackLayoutItem::Kind::Track) {
            auto it = m_tracks.find(item.id);
            if (it != m_tracks.end()) it->second.order = order++;
            continue;
        }
        auto fit = m_trackFolders.find(item.id);
        if (fit == m_trackFolders.end()) continue;
        for (int trackId : fit->second.trackIds) {
            auto it = m_tracks.find(trackId);
            if (it != m_tracks.end()) it->second.order = order++;
        }
    }
    // Single choke point for every track add/remove/reorder — see
    // getTrackTopologyGeneration().
    m_trackTopologyGeneration.fetch_add(1, std::memory_order_relaxed);
}

void Timeline::rebuildFlatTrackLayout() {
    m_trackFolders.clear();
    m_trackRootOrder.clear();
    std::vector<const TrackInfo*> ordered;
    ordered.reserve(m_tracks.size());
    for (const auto& [id, track] : m_tracks) ordered.push_back(&track);
    std::stable_sort(ordered.begin(), ordered.end(), [](const TrackInfo* a, const TrackInfo* b) {
        return a->order != b->order ? a->order < b->order : a->id < b->id;
    });
    for (const TrackInfo* track : ordered)
        m_trackRootOrder.push_back({TrackLayoutItem::Kind::Track, track->id});
    syncTrackOrdersFromLayout();
}

// ─── Clips ────────────────────────────────────────────────────────────────────

int Timeline::addClip(Clip clip) {
    if (m_tracks.find(clip.trackId) == m_tracks.end()) {
        std::cout << "[Timeline] ERROR addClip: trackId=" << clip.trackId << " not found\n";
        return -1;
    }
    if (m_regions.find(clip.regionId) == m_regions.end()) {
        std::cout << "[Timeline] ERROR addClip: regionId=" << clip.regionId << " not found\n";
        return -1;
    }
    // A clip has to have length, start at or after zero, and read from at or
    // after the start of its region. None of these is ever a legitimate value,
    // and each one breaks arithmetic further down (zero-length source windows,
    // reads before the buffer). No project on disk carries one; refusing here
    // means a caller's bad arithmetic cannot create the first.
    if (clip.duration.ticks <= 0 || clip.position.ticks < 0 || clip.regionOffset.ticks < 0) {
        std::cout << "[Timeline] ERROR addClip: invalid geometry position="
                  << clip.position.ticks << " duration=" << clip.duration.ticks
                  << " regionOffset=" << clip.regionOffset.ticks << "\n";
        return -1;
    }
    normalizeClipFadePercents(clip);
    clip.id = getNextId();
    m_clips[clip.id] = clip;
    m_clipTopologyGeneration.fetch_add(1, std::memory_order_relaxed);
    if (!inBulkEdit()) {
        std::cout << "[Timeline] Added clip id=" << clip.id
                  << " trackId=" << clip.trackId
                  << " regionId=" << clip.regionId
                  << " position=" << clip.position.ticks
                  << " duration=" << clip.duration.ticks
                  << " syllable=" << clip.syllableIndex
                  << " vel=" << clip.velocity << "\n";
    }
#ifdef XLETH_DEBUG
    // Log the clip AS STORED in m_clips — catches "bridge received it correctly
    // but the copy-in clobbered/defaulted it" failures. Safe from this call site:
    // Timeline::addClip is only invoked by AddClipCommand::execute on the Node
    // main thread (via the bridge handler); the audio thread only reads clips.
    const Clip& stored = m_clips[clip.id];
    if (!inBulkEdit()) {
        fprintf(stderr,
            "[Timeline_ClipConstruct] stored id=%d trackId=%d regionId=%d "
            "pos=%lld dur=%lld regionOffset=%lld syll=%d vel=%.3f "
            "pitchOffset=%d pitchCents=%d reversed=%d stretchRatio=%.3f "
            "stretchMethod=%d formantPreserve=%d "
            "fadeIn=%.2f fadeOut=%.2f bezierIn=[%.2f,%.2f,%.2f,%.2f] "
            "bezierOut=[%.2f,%.2f,%.2f,%.2f]\n",
            stored.id, stored.trackId, stored.regionId,
            (long long)stored.position.ticks, (long long)stored.duration.ticks,
            (long long)stored.regionOffset.ticks, stored.syllableIndex, stored.velocity,
            stored.pitchOffset, stored.pitchOffsetCents,
            stored.reversed ? 1 : 0, stored.stretchRatio,
            (int)stored.stretchMethod, stored.formantPreserve ? 1 : 0,
            stored.fadeInPercent, stored.fadeOutPercent,
            stored.fadeInX1, stored.fadeInY1, stored.fadeInX2, stored.fadeInY2,
            stored.fadeOutX1, stored.fadeOutY1, stored.fadeOutX2, stored.fadeOutY2);
    }
#endif
    // Contract: after addClip returns, the clip is stored AND its render
    // state is queued. MixEngine::invalidateClipCache is async (ThreadPool)
    // and short-circuits cheaply on identity clips, so this call is always
    // safe to make unconditionally.
    if (m_clipCacheInvalidator) {
        m_clipCacheInvalidator(clip.id, "addClip");
    }
#ifdef XLETH_DEBUG
    if (!inBulkEdit()) {
        fprintf(stderr,
            "[CacheQueue] addClip clip=%d enqueued "
            "(stretch=%.3f reversed=%d pitch=%d cents=%d)\n",
            clip.id, clip.stretchRatio, clip.reversed ? 1 : 0,
            clip.pitchOffset, clip.pitchOffsetCents);
        fflush(stderr);
    }
#endif
    return clip.id;
}

const Clip* Timeline::getClip(int id) const {
    auto it = m_clips.find(id);
    return (it != m_clips.end()) ? &it->second : nullptr;
}

Clip* Timeline::getClipMutable(int id) {
    auto it = m_clips.find(id);
    if (it == m_clips.end()) return nullptr;
    // Commands (QuantizeClipsBatchCommand, TimelineCommands, etc.) mutate
    // position/duration/trackId straight through this pointer, bypassing
    // moveClip/resizeClip/resizeClipLeft entirely. Since Timeline can't see
    // what the caller does with it, treat every call as a potential
    // topology change — see getClipTopologyGeneration().
    m_clipTopologyGeneration.fetch_add(1, std::memory_order_relaxed);
    return &it->second;
}

std::vector<const Clip*> Timeline::getAllClips() const {
    std::vector<const Clip*> out;
    out.reserve(m_clips.size());
    for (const auto& [id, c] : m_clips)
        out.push_back(&c);
    return out;
}

bool Timeline::removeClip(int id) {
    auto it = m_clips.find(id);
    if (it == m_clips.end()) {
        std::cout << "[Timeline] ERROR removeClip: id=" << id << " not found\n";
        return false;
    }
    if (!inBulkEdit()) {
        XLETH_RENDER_LOG(std::cout << "[Timeline] Removed clip id=" << id
                  << " trackId=" << it->second.trackId
                  << " position=" << it->second.position.ticks << "\n");
    }
    m_clips.erase(it);
    m_clipTopologyGeneration.fetch_add(1, std::memory_order_relaxed);
    return true;
}

std::vector<const Clip*> Timeline::getClipsOnTrack(int trackId) const {
    std::vector<const Clip*> out;
    for (const auto& [id, c] : m_clips)
        if (c.trackId == trackId)
            out.push_back(&c);
    return out;
}

std::vector<const Clip*> Timeline::getClipsInRange(TickTime start, TickTime end) const {
    std::vector<const Clip*> out;
    for (const auto& [id, c] : m_clips)
        if (!(c.position < start) && c.position < end)  // position in [start, end)
            out.push_back(&c);
    return out;
}

bool Timeline::moveClip(int clipId, int newTrackId, TickTime newPosition) {
    auto it = m_clips.find(clipId);
    if (it == m_clips.end()) {
        std::cout << "[Timeline] ERROR moveClip: id=" << clipId << " not found\n";
        return false;
    }
    auto trackIt = m_tracks.find(newTrackId);
    if (trackIt == m_tracks.end()) {
        std::cout << "[Timeline] ERROR moveClip: trackId="
                  << newTrackId << " not found\n";
        return false;
    }
    // Clips live only on Clip tracks — refuse a cross-move onto a Pattern
    // track (pattern tracks exchange PatternBlocks, not Clips).
    if (trackIt->second.type == TrackInfo::Type::Pattern) {
        std::cout << "[Timeline] ERROR moveClip: trackId=" << newTrackId
                  << " is a Pattern track; clips cannot move onto pattern tracks\n";
        return false;
    }
    if (newPosition.ticks < 0) {
        std::cout << "[Timeline] ERROR moveClip: id=" << clipId
                  << " negative position " << newPosition.ticks << "\n";
        return false;
    }
    int oldTrackId  = it->second.trackId;
    TickTime oldPos = it->second.position;
    it->second.trackId  = newTrackId;
    it->second.position = newPosition;
    m_clipTopologyGeneration.fetch_add(1, std::memory_order_relaxed);
    if (!inBulkEdit()) {
        std::cout << "[Timeline] Moved clip id=" << clipId
                  << " track " << oldTrackId << "→" << newTrackId
                  << " pos " << oldPos.ticks << "→" << newPosition.ticks << "\n";
    }
    return true;
}

bool Timeline::resizeClip(int clipId, TickTime newDuration) {
    auto it = m_clips.find(clipId);
    if (it == m_clips.end()) {
        std::cout << "[Timeline] ERROR resizeClip: id=" << clipId << " not found\n";
        return false;
    }
    if (newDuration.ticks <= 0) {
        std::cout << "[Timeline] ERROR resizeClip: id=" << clipId
                  << " non-positive duration " << newDuration.ticks << "\n";
        return false;
    }
    TickTime oldDur = it->second.duration;
    it->second.duration = newDuration;
    m_clipTopologyGeneration.fetch_add(1, std::memory_order_relaxed);
    std::cout << "[Timeline] Resized clip id=" << clipId
              << " from=" << oldDur.ticks
              << " to=" << newDuration.ticks << "\n";
    return true;
}

bool Timeline::resizeClipLeft(int clipId, TickTime newPosition,
                               TickTime newDuration, TickTime newRegionOffset) {
    auto it = m_clips.find(clipId);
    if (it == m_clips.end()) {
        std::cout << "[Timeline] ERROR resizeClipLeft: id=" << clipId << " not found\n";
        return false;
    }
    if (newDuration.ticks <= 0 || newPosition.ticks < 0 || newRegionOffset.ticks < 0) {
        std::cout << "[Timeline] ERROR resizeClipLeft: id=" << clipId
                  << " invalid geometry position=" << newPosition.ticks
                  << " duration=" << newDuration.ticks
                  << " regionOffset=" << newRegionOffset.ticks << "\n";
        return false;
    }
    it->second.position     = newPosition;
    it->second.duration     = newDuration;
    it->second.regionOffset = newRegionOffset;
    m_clipTopologyGeneration.fetch_add(1, std::memory_order_relaxed);
    std::cout << "[Timeline] ResizeClipLeft id=" << clipId
              << " pos=" << newPosition.ticks
              << " dur=" << newDuration.ticks
              << " offset=" << newRegionOffset.ticks << "\n";
    return true;
}

// ─── Patterns ─────────────────────────────────────────────────────────────────

int Timeline::addPattern(Pattern pattern) {
    if (pattern.regionId >= 0 && m_regions.find(pattern.regionId) == m_regions.end()) {
        std::cout << "[Timeline] ERROR addPattern: regionId="
                  << pattern.regionId << " not found\n";
        return -1;
    }
    pattern.id = getNextId();
    m_patterns[pattern.id] = pattern;
    std::cout << "[Timeline] Added pattern id=" << pattern.id
              << " name=\"" << pattern.name << "\""
              << " regionId=" << pattern.regionId
              << " length=" << pattern.length.ticks
              << " notes=" << pattern.notes.size() << "\n";
    return pattern.id;
}

const Pattern* Timeline::getPattern(int id) const {
    auto it = m_patterns.find(id);
    return (it != m_patterns.end()) ? &it->second : nullptr;
}

Pattern* Timeline::getPatternMutable(int id) {
    auto it = m_patterns.find(id);
    return (it != m_patterns.end()) ? &it->second : nullptr;
}

bool Timeline::removePattern(int id) {
    auto it = m_patterns.find(id);
    if (it == m_patterns.end()) {
        std::cout << "[Timeline] ERROR removePattern: id=" << id << " not found\n";
        return false;
    }
    std::cout << "[Timeline] Removed pattern id=" << id
              << " name=\"" << it->second.name << "\"\n";
    m_patterns.erase(it);
    return true;
}

// ─── PatternBlocks ────────────────────────────────────────────────────────────

// A pattern block is fully identified, musically, by {track, pattern, position}.
// Two blocks agreeing on all three are not "two blocks" in any audible sense:
// MixEngine::findActivePatternBlocks pushes BOTH into activeBlocks_, and
// triggerPatternNotes then runs once per active block against the SAME
// {trackId, regionId} sampler -- so every note fires twice, at the same tick,
// on the same voice pool. The result is a doubled (+6 dB) retrigger of every
// note and 2x voice consumption, which reads as "the sample breaks up" rather
// than as a duplicated block. Nothing legitimate produces this shape, so the
// invariant is enforced at the two doors into m_patternBlocks:
// addPatternBlock (new edits) and restorePatternBlock (project load).
static int findDuplicatePatternBlockId(
    const std::map<int, PatternBlock>& blocks, const PatternBlock& candidate)
{
    for (const auto& [id, b] : blocks) {
        if (id == candidate.id) continue;   // restoring a block over itself is fine
        if (b.trackId == candidate.trackId
            && b.patternId == candidate.patternId
            && b.position.ticks == candidate.position.ticks)
            return id;
    }
    return -1;
}

int Timeline::addPatternBlock(PatternBlock block) {
    if (m_tracks.find(block.trackId) == m_tracks.end()) {
        std::cout << "[Timeline] ERROR addPatternBlock: trackId="
                  << block.trackId << " not found\n";
        return -1;
    }
    if (m_patterns.find(block.patternId) == m_patterns.end()) {
        std::cout << "[Timeline] ERROR addPatternBlock: patternId="
                  << block.patternId << " not found\n";
        return -1;
    }
    // Reject an exact {track, pattern, position} duplicate. See
    // findDuplicatePatternBlockId: stacking one would double-trigger every
    // note through a single shared sampler. This deliberately returns -1
    // rather than the existing block's id -- AddPatternBlockCommand::undo
    // removes whatever id execute() hands back, so returning the pre-existing
    // id would make a later undo delete a block the command never created.
    if (const int dupId = findDuplicatePatternBlockId(m_patternBlocks, block);
        dupId >= 0) {
        std::cout << "[Timeline] addPatternBlock: rejected duplicate of block id="
                  << dupId << " (trackId=" << block.trackId
                  << " patternId=" << block.patternId
                  << " position=" << block.position.ticks << ")\n";
        return -1;
    }

    block.id = getNextId();
    m_patternBlocks[block.id] = block;
    std::cout << "[Timeline] Added patternBlock id=" << block.id
              << " trackId=" << block.trackId
              << " patternId=" << block.patternId
              << " position=" << block.position.ticks
              << " duration=" << block.duration.ticks
              << " offset=" << block.offset.ticks << "\n";
    return block.id;
}

const PatternBlock* Timeline::getPatternBlock(int id) const {
    auto it = m_patternBlocks.find(id);
    return (it != m_patternBlocks.end()) ? &it->second : nullptr;
}

PatternBlock* Timeline::getPatternBlockMutable(int id) {
    auto it = m_patternBlocks.find(id);
    return (it != m_patternBlocks.end()) ? &it->second : nullptr;
}

std::vector<const PatternBlock*> Timeline::getAllPatternBlocks() const {
    std::vector<const PatternBlock*> out;
    out.reserve(m_patternBlocks.size());
    for (const auto& [id, b] : m_patternBlocks)
        out.push_back(&b);
    return out;
}

std::vector<const PatternBlock*> Timeline::getPatternBlocksOnTrack(int trackId) const {
    std::vector<const PatternBlock*> out;
    for (const auto& [id, b] : m_patternBlocks)
        if (b.trackId == trackId)
            out.push_back(&b);
    return out;
}

std::vector<const PatternBlock*> Timeline::getPatternBlocksInRange(TickTime start, TickTime end) const {
    std::vector<const PatternBlock*> out;
    for (const auto& [id, b] : m_patternBlocks)
        if (!(b.position < start) && b.position < end)  // position in [start, end)
            out.push_back(&b);
    return out;
}

bool Timeline::removePatternBlock(int id) {
    auto it = m_patternBlocks.find(id);
    if (it == m_patternBlocks.end()) {
        std::cout << "[Timeline] ERROR removePatternBlock: id=" << id << " not found\n";
        return false;
    }
    std::cout << "[Timeline] Removed patternBlock id=" << id
              << " trackId=" << it->second.trackId
              << " position=" << it->second.position.ticks << "\n";
    m_patternBlocks.erase(it);
    return true;
}

bool Timeline::movePatternBlock(int id, int newTrackId, TickTime newPosition) {
    auto it = m_patternBlocks.find(id);
    if (it == m_patternBlocks.end()) {
        std::cout << "[Timeline] ERROR movePatternBlock: id=" << id << " not found\n";
        return false;
    }
    if (m_tracks.find(newTrackId) == m_tracks.end()) {
        std::cout << "[Timeline] ERROR movePatternBlock: trackId="
                  << newTrackId << " not found\n";
        return false;
    }
    // A move can land a block exactly on top of another with the same
    // {track, pattern, position} -- the same stacked-duplicate shape
    // addPatternBlock rejects, reached by dragging instead of by adding.
    // Refuse the move so the block stays where it was rather than silently
    // becoming a double-trigger. See findDuplicatePatternBlockId.
    PatternBlock probe = it->second;
    probe.trackId  = newTrackId;
    probe.position = newPosition;
    if (const int dupId = findDuplicatePatternBlockId(m_patternBlocks, probe);
        dupId >= 0) {
        std::cout << "[Timeline] movePatternBlock: id=" << id
                  << " refused -- would stack onto block id=" << dupId
                  << " (trackId=" << newTrackId
                  << " patternId=" << probe.patternId
                  << " position=" << newPosition.ticks << ")\n";
        return false;
    }

    int oldTrackId = it->second.trackId;
    TickTime oldPos = it->second.position;
    it->second.trackId  = newTrackId;
    it->second.position = newPosition;
    std::cout << "[Timeline] Moved patternBlock id=" << id
              << " track " << oldTrackId << "→" << newTrackId
              << " pos " << oldPos.ticks << "→" << newPosition.ticks << "\n";
    return true;
}

bool Timeline::resizePatternBlock(int id, TickTime newDuration) {
    auto it = m_patternBlocks.find(id);
    if (it == m_patternBlocks.end()) {
        std::cout << "[Timeline] ERROR resizePatternBlock: id=" << id << " not found\n";
        return false;
    }
    if (newDuration.ticks <= 0) {
        std::cout << "[Timeline] ERROR resizePatternBlock: id=" << id
                  << " non-positive duration " << newDuration.ticks << "\n";
        return false;
    }
    TickTime oldDur = it->second.duration;
    it->second.duration = newDuration;
    std::cout << "[Timeline] Resized patternBlock id=" << id
              << " from=" << oldDur.ticks
              << " to=" << newDuration.ticks << "\n";
    return true;
}

bool Timeline::resizePatternBlockLeft(int id, TickTime newPosition, TickTime newDuration, TickTime newOffset) {
    auto it = m_patternBlocks.find(id);
    if (it == m_patternBlocks.end()) {
        std::cout << "[Timeline] ERROR resizePatternBlockLeft: id=" << id << " not found\n";
        return false;
    }
    if (newDuration.ticks <= 0 || newPosition.ticks < 0) {
        std::cout << "[Timeline] ERROR resizePatternBlockLeft: id=" << id
                  << " invalid geometry position=" << newPosition.ticks
                  << " duration=" << newDuration.ticks << "\n";
        return false;
    }
    it->second.position = newPosition;
    it->second.duration = newDuration;
    it->second.offset   = newOffset;
    std::cout << "[Timeline] Left-resized patternBlock id=" << id
              << " pos=" << newPosition.ticks
              << " dur=" << newDuration.ticks
              << " offset=" << newOffset.ticks << "\n";
    return true;
}

bool Timeline::setPatternBlockLoopEnabled(int id, bool enabled) {
    auto it = m_patternBlocks.find(id);
    if (it == m_patternBlocks.end()) {
        std::cout << "[Timeline] ERROR setPatternBlockLoopEnabled: id=" << id << " not found\n";
        return false;
    }
    it->second.loopEnabled = enabled;
    std::cout << "[Timeline] patternBlock id=" << id
              << " loopEnabled=" << (enabled ? "true" : "false") << "\n";
    return true;
}

// ─── Pattern notes ────────────────────────────────────────────────────────────

// Derived state: pattern.length is the extent of the rightmost note end,
// rounded up to the nearest whole bar (960 PPQ * 4 = 3840 ticks), min 1 bar.
// Cascades the new length to any PatternBlocks whose duration was equal to
// the old length (i.e. were in-sync / untrimmed by the user).
void Timeline::recalcPatternLength(int patternId) {
    auto it = m_patterns.find(patternId);
    if (it == m_patterns.end()) return;
    Pattern& pat = it->second;

    constexpr int64_t BAR_TICKS = 3840; // 960 PPQ * 4 beats
    int64_t rightmost = 0;
    for (const auto& n : pat.notes) {
        const int64_t end = n.position.ticks + n.duration.ticks;
        if (end > rightmost) rightmost = end;
    }
    int64_t bars = (rightmost + BAR_TICKS - 1) / BAR_TICKS;
    if (bars < 1) bars = 1;
    const int64_t oldLength = pat.length.ticks;
    const int64_t newLength = bars * BAR_TICKS;
    if (newLength == oldLength) return;
    pat.length.ticks = newLength;

    std::cout << "[Timeline] recalcPatternLength pattern=" << patternId
              << " old=" << oldLength << " new=" << newLength << "\n";

    cascadeBlockDurations(patternId, oldLength, newLength);
}

void Timeline::cascadeBlockDurations(int patternId, int64_t oldLength, int64_t newLength) {
    for (auto& [blockId, block] : m_patternBlocks) {
        if (block.patternId != patternId) continue;
        if (block.duration.ticks == oldLength) {
            block.duration.ticks = newLength;
            std::cout << "[Timeline] cascadeBlockDurations block=" << blockId
                      << " dur " << oldLength << " -> " << newLength << "\n";
        }
    }
}

int Timeline::addNoteToPattern(int patternId, PatternNote note) {
    auto it = m_patterns.find(patternId);
    if (it == m_patterns.end()) {
        std::cout << "[Timeline] ERROR addNoteToPattern: patternId="
                  << patternId << " not found\n";
        return -1;
    }
    note.id = it->second.nextNoteId++;
    it->second.notes.push_back(note);
    std::cout << "[Timeline] Added note id=" << note.id
              << " to pattern=" << patternId
              << " pitch=" << note.pitch
              << " pos=" << note.position.ticks
              << " dur=" << note.duration.ticks
              << " vel=" << note.velocity << "\n";
    recalcPatternLength(patternId);
    return note.id;
}

bool Timeline::addNotesToPatternBulk(int patternId, std::vector<PatternNote>& notes) {
    auto it = m_patterns.find(patternId);
    if (it == m_patterns.end()) {
        std::cout << "[Timeline] ERROR addNotesToPatternBulk: patternId="
                  << patternId << " not found\n";
        return false;
    }
    if (notes.empty()) {
        return true;
    }

    Pattern& pattern = it->second;
    pattern.notes.reserve(pattern.notes.size() + notes.size());
    for (auto& note : notes) {
        note.id = pattern.nextNoteId++;
        pattern.notes.push_back(note);
    }

    std::cout << "[Timeline] Added " << notes.size()
              << " notes to pattern=" << patternId
              << " (bulk)\n";
    recalcPatternLength(patternId);
    return true;
}

// See the header for why this is not clear + addNotesToPatternBulk: the block
// duration cascade must observe exactly ONE length transition.
bool Timeline::replacePatternNotes(int patternId, std::vector<PatternNote>& notes) {
    auto it = m_patterns.find(patternId);
    if (it == m_patterns.end()) {
        std::cout << "[Timeline] ERROR replacePatternNotes: patternId="
                  << patternId << " not found\n";
        return false;
    }

    Pattern& pattern = it->second;
    const size_t oldCount = pattern.notes.size();

    // Fresh ids continue the pattern's own counter rather than restarting at 1,
    // so an id never refers to two different notes across the swap (piano-roll
    // selections and any in-flight edit sessions key off note ids).
    pattern.notes.clear();
    pattern.notes.reserve(notes.size());
    for (auto& note : notes) {
        note.id = pattern.nextNoteId++;
        pattern.notes.push_back(note);
    }

    std::cout << "[Timeline] replacePatternNotes pattern=" << patternId
              << " " << oldCount << " -> " << notes.size() << " notes\n";

    recalcPatternLength(patternId);
    return true;
}

bool Timeline::setPatternNotesKeepIds(int patternId, std::vector<PatternNote>& notes) {
    auto it = m_patterns.find(patternId);
    if (it == m_patterns.end()) {
        std::cout << "[Timeline] ERROR setPatternNotesKeepIds: patternId="
                  << patternId << " not found\n";
        return false;
    }
    Pattern& pattern = it->second;
    // Kept ids first, so a fresh id can never collide with one still in use.
    for (const auto& n : notes) {
        if (n.id > 0 && n.id >= pattern.nextNoteId) pattern.nextNoteId = n.id + 1;
    }
    for (auto& n : notes) {
        if (n.id <= 0) n.id = pattern.nextNoteId++;
    }
    pattern.notes = notes;
    std::cout << "[Timeline] setPatternNotesKeepIds pattern=" << patternId
              << " notes=" << notes.size() << "\n";
    recalcPatternLength(patternId);
    return true;
}

bool Timeline::restorePatternNotes(int patternId,
                                   const std::vector<PatternNote>& notes,
                                   int nextNoteId,
                                   TickTime length) {
    auto it = m_patterns.find(patternId);
    if (it == m_patterns.end()) {
        std::cout << "[Timeline] ERROR restorePatternNotes: patternId="
                  << patternId << " not found\n";
        return false;
    }

    Pattern& pattern = it->second;
    pattern.notes  = notes;
    pattern.length = length;
    // Never walk the counter backwards: ids handed out since the snapshot may
    // still be referenced elsewhere, and reusing one would alias two notes.
    if (nextNoteId > pattern.nextNoteId) pattern.nextNoteId = nextNoteId;

    std::cout << "[Timeline] restorePatternNotes pattern=" << patternId
              << " notes=" << notes.size()
              << " length=" << length.ticks << " (no cascade)\n";
    return true;
}

bool Timeline::removeNoteFromPattern(int patternId, int noteId) {
    auto it = m_patterns.find(patternId);
    if (it == m_patterns.end()) {
        std::cout << "[Timeline] ERROR removeNoteFromPattern: patternId="
                  << patternId << " not found\n";
        return false;
    }
    auto& notes = it->second.notes;
    auto nit = std::find_if(notes.begin(), notes.end(),
        [noteId](const PatternNote& n) { return n.id == noteId; });
    if (nit == notes.end()) {
        std::cout << "[Timeline] ERROR removeNoteFromPattern: noteId="
                  << noteId << " not found in pattern=" << patternId << "\n";
        return false;
    }
    notes.erase(nit);
    std::cout << "[Timeline] Removed note id=" << noteId
              << " from pattern=" << patternId << "\n";
    recalcPatternLength(patternId);
    return true;
}

bool Timeline::moveNote(int patternId, int noteId, TickTime newPosition, int newPitch) {
    auto it = m_patterns.find(patternId);
    if (it == m_patterns.end()) return false;
    for (auto& n : it->second.notes) {
        if (n.id == noteId) {
            n.position = newPosition;
            n.pitch    = newPitch;
            std::cout << "[Timeline] Moved note id=" << noteId
                      << " in pattern=" << patternId
                      << " pos=" << newPosition.ticks
                      << " pitch=" << newPitch << "\n";
            recalcPatternLength(patternId);
            return true;
        }
    }
    return false;
}

bool Timeline::resizeNote(int patternId, int noteId, TickTime newDuration) {
    auto it = m_patterns.find(patternId);
    if (it == m_patterns.end()) return false;
    for (auto& n : it->second.notes) {
        if (n.id == noteId) {
            n.duration = newDuration;
            std::cout << "[Timeline] Resized note id=" << noteId
                      << " in pattern=" << patternId
                      << " dur=" << newDuration.ticks << "\n";
            recalcPatternLength(patternId);
            return true;
        }
    }
    return false;
}

bool Timeline::setNoteVelocity(int patternId, int noteId, float velocity) {
    auto it = m_patterns.find(patternId);
    if (it == m_patterns.end()) return false;
    for (auto& n : it->second.notes) {
        if (n.id == noteId) {
            n.velocity = velocity;
            std::cout << "[Timeline] Set note id=" << noteId
                      << " in pattern=" << patternId
                      << " vel=" << velocity << "\n";
            return true;
        }
    }
    return false;
}

// ─── Track type / sampler ─────────────────────────────────────────────────────

bool Timeline::convertToPatternTrack(int trackId) {
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) {
        std::cout << "[Timeline] ERROR convertToPatternTrack: trackId="
                  << trackId << " not found\n";
        return false;
    }
    it->second.type = TrackInfo::Type::Pattern;
    std::cout << "[Timeline] Converted track id=" << trackId << " to Pattern\n";
    return true;
}

bool Timeline::convertToClipTrack(int trackId) {
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) {
        std::cout << "[Timeline] ERROR convertToClipTrack: trackId="
                  << trackId << " not found\n";
        return false;
    }
    it->second.type = TrackInfo::Type::Clip;
    std::cout << "[Timeline] Converted track id=" << trackId << " to Clip\n";
    return true;
}

bool Timeline::setTrackVideoFlipConfig(int trackId, const VideoFlipConfig& config) {
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) {
        std::cout << "[Timeline] ERROR setTrackVideoFlipConfig: trackId="
                  << trackId << " not found\n";
        return false;
    }
    it->second.videoFlipConfig = config;
    std::cout << "[Timeline] Set track id=" << trackId
              << " videoFlipConfig(enabled=" << config.enabled
              << " states=" << config.states.size()
              << " modifier=" << videoFlipModifierTypeToString(config.modifier.type)
              << " startIdx=" << config.startStateIndex << ")\n";
    return true;
}

bool Timeline::setTrackVideoHoldLastFrame(int trackId, bool hold) {
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) {
        std::cout << "[Timeline] ERROR setTrackVideoHoldLastFrame: trackId="
                  << trackId << " not found\n";
        return false;
    }
    it->second.videoHoldLastFrame = hold;
    std::cout << "[Timeline] Set track id=" << trackId
              << " videoHoldLastFrame=" << (hold ? "true" : "false") << "\n";
    return true;
}

bool Timeline::setTrackVideoHoldLastFrameThresholdBeats(int trackId, double thresholdBeats) {
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) {
        std::cout << "[Timeline] ERROR setTrackVideoHoldLastFrameThresholdBeats: trackId="
                  << trackId << " not found\n";
        return false;
    }
    // Any negative (or non-finite) input collapses to the single canonical
    // "unlimited" sentinel so the render path only ever tests `< 0`.
    const double normalized = (std::isfinite(thresholdBeats) && thresholdBeats >= 0.0)
                            ? thresholdBeats
                            : TrackInfo::kHoldLastFrameThresholdUnlimited;
    it->second.videoHoldLastFrameThresholdBeats = normalized;
    std::cout << "[Timeline] Set track id=" << trackId
              << " videoHoldLastFrameThresholdBeats=";
    if (normalized < 0.0) std::cout << "unlimited\n";
    else                  std::cout << normalized << "\n";
    return true;
}

bool Timeline::setTrackVideoHoldBehavior(int trackId, bool smart, bool keepPlaying) {
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) {
        std::cout << "[Timeline] ERROR setTrackVideoHoldBehavior: trackId="
                  << trackId << " not found\n";
        return false;
    }
    it->second.videoHoldSmart       = smart;
    it->second.videoHoldKeepPlaying = keepPlaying;
    std::cout << "[Timeline] Set track id=" << trackId
              << " videoHoldSmart=" << (smart ? "true" : "false")
              << " videoHoldKeepPlaying=" << (keepPlaying ? "true" : "false") << "\n";
    return true;
}

bool Timeline::setTrackFxMode(int trackId, TrackFxMode mode) {
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) {
        std::cout << "[Timeline] ERROR setTrackFxMode: trackId="
                  << trackId << " not found\n";
        return false;
    }
    it->second.fxMode = mode;
    std::cout << "[Timeline] Set track id=" << trackId
              << " fxMode=" << trackFxModeToString(mode) << "\n";
    return true;
}

bool Timeline::setTrackGraphState(int trackId, const nlohmann::json& graphState) {
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) {
        std::cout << "[Timeline] ERROR setTrackGraphState: trackId="
                  << trackId << " not found\n";
        return false;
    }
    if (graphState.is_null()) {
        it->second.hasGraphState = false;
        it->second.graphState = nlohmann::json();
    } else {
        it->second.hasGraphState = true;
        it->second.graphState = graphState;
    }
    std::cout << "[Timeline] Set track id=" << trackId
              << " graphState=" << (it->second.hasGraphState ? "present" : "cleared") << "\n";
    return true;
}

bool Timeline::setTrackCornerRadius(int trackId, float radius) {
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) {
        std::cout << "[Timeline] ERROR setTrackCornerRadius: trackId=" << trackId << " not found\n";
        return false;
    }
    it->second.cornerRadius = radius;
    std::cout << "[Timeline] Set track id=" << trackId << " cornerRadius=" << radius << "\n";
    return true;
}

bool Timeline::setTrackGapScaleOverride(int trackId, float gapScale) {
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) {
        std::cout << "[Timeline] ERROR setTrackGapScaleOverride: trackId=" << trackId << " not found\n";
        return false;
    }
    it->second.gapScaleOverride = gapScale;
    std::cout << "[Timeline] Set track id=" << trackId << " gapScaleOverride=" << gapScale << "\n";
    return true;
}

bool Timeline::setTrackSubdivisionFactor(int trackId, int factor) {
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) {
        std::cout << "[Timeline] ERROR setTrackSubdivisionFactor: trackId=" << trackId << " not found\n";
        return false;
    }
    if (factor != 1 && factor != 2 && factor != 4 && factor != 8) {
        std::cout << "[Timeline] ERROR setTrackSubdivisionFactor: invalid factor=" << factor
                  << " (must be 1, 2, 4, or 8)\n";
        return false;
    }
    it->second.subdivisionFactor = factor;
    std::cout << "[Timeline] Set track id=" << trackId << " subdivisionFactor=" << factor << "\n";
    return true;
}

bool Timeline::setTrackColor(int trackId,
                             TrackColorMode mode,
                             int slot,
                             const std::string& customColor) {
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) {
        std::cout << "[Timeline] ERROR setTrackColor: trackId=" << trackId << " not found\n";
        return false;
    }
    // Sanitize: PaletteSlot needs slot 1..16; Custom needs valid #RRGGBB.
    // Any other combination falls back to Auto with cleared slot/custom so
    // corrupted callers cannot leave the project in a bad state.
    const std::string customNorm = normalizeTrackCustomColor(customColor);
    if (mode == TrackColorMode::PaletteSlot && slot >= 1 && slot <= 16) {
        it->second.trackColorMode   = TrackColorMode::PaletteSlot;
        it->second.trackColorSlot   = slot;
        it->second.trackColorCustom.clear();
    } else if (mode == TrackColorMode::Custom && !customNorm.empty()) {
        it->second.trackColorMode   = TrackColorMode::Custom;
        it->second.trackColorSlot   = 0;
        it->second.trackColorCustom = customNorm;
    } else {
        it->second.trackColorMode   = TrackColorMode::Auto;
        it->second.trackColorSlot   = 0;
        it->second.trackColorCustom.clear();
    }
    std::cout << "[Timeline] Set track id=" << trackId
              << " trackColorMode=" << trackColorModeToString(it->second.trackColorMode)
              << " trackColorSlot=" << it->second.trackColorSlot
              << " trackColorCustom=" << it->second.trackColorCustom << "\n";
    return true;
}

bool Timeline::setTrackBounceSettings(int trackId, const BounceSettings& settings) {
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) {
        std::cout << "[Timeline] ERROR setTrackBounceSettings: trackId=" << trackId << " not found\n";
        return false;
    }
    it->second.bounce = settings;
    std::cout << "[Timeline] Set track id=" << trackId
              << " bounce.enabled=" << settings.enabled
              << " dir=" << settings.directionDeg
              << " dist=" << settings.distance << "\n";
    return true;
}

bool Timeline::setTrackZoomPanRotSettings(int trackId, const ZoomPanRotSettings& settings) {
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) return false;

    // Authored curves are captured BEFORE the assignment, because `settings`
    // arrives from the scalar UI with an empty/derived tracks block and would
    // otherwise silently flatten a hand-authored animation to a 2-key ramp.
    // That silent-clobber shape is the failure mode this guard exists to
    // prevent — the write is not a no-op (the scalars DO update), it just
    // refuses to discard curves the scalars cannot express, and says so.
    const bool wasAuthored = it->second.zoomPanRot.tracks.authored;
    ZprTracks preserved;
    if (wasAuthored) preserved = it->second.zoomPanRot.tracks;

    it->second.zoomPanRot = settings;

    if (wasAuthored) {
        it->second.zoomPanRot.tracks = std::move(preserved);
        std::fprintf(stderr,
            "[ParamTrack] track %d: scalar zoomPanRot write applied, but the "
            "authored keyframe curves were KEPT — the scalars cannot represent "
            "them. Edit the keyframes to change the animation.\n", trackId);
    } else {
        // The scalars are the edit surface; the tracks are what playback reads.
        // Rebuilding here — the single choke point for every scalar write,
        // including undo/redo, which replays through this same setter — is what
        // stops the two representations from desyncing.
        buildZprTracks(it->second.zoomPanRot.tracks, it->second.zoomPanRot);
    }
    return true;
}

bool Timeline::setTrackZprTracks(int trackId, const ZprTracks& tracks) {
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) return false;
    // Trusts tracks.authored as given rather than forcing true: undo/redo
    // replay a PRIOR ZprTracks snapshot through this same setter (via
    // SetTrackZprTracksCommand), which may legitimately be a non-authored
    // (derived) snapshot from before the first keyframe edit — forcing true
    // here would make undoing the very first authoring commit unable to
    // restore the pre-authoring state. zprTracksFromJson (the RPC entry
    // point for a genuine new user edit) is what stamps authored=true.
    it->second.zoomPanRot.tracks = tracks;
    return true;
}

bool Timeline::setTrackPingPongSettings(int trackId, const PingPongSettings& settings) {
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) return false;
    it->second.pingPong = settings;
    return true;
}

bool Timeline::setTrackSlideNoteEffectSettings(int trackId, const SlideNoteEffectSettings& settings) {
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) return false;
    it->second.slideNoteEffect = settings;
    // Same rebuild-on-write contract as setTrackZoomPanRotSettings above, with
    // the same authored-curve guard: the slide ZPR now has a full keyframe
    // editor of its own, so a write carrying authored curves must keep them
    // rather than flattening the animation back to a 2-key ramp.
    if (!it->second.slideNoteEffect.zoomPanRot.tracks.authored) {
        buildZprTracks(it->second.slideNoteEffect.zoomPanRot.tracks,
                       it->second.slideNoteEffect.zoomPanRot);
    }
    return true;
}

bool Timeline::setTrackNoteFadeSettings(int trackId, const NoteFadeSettings& settings) {
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) return false;
    it->second.noteFade = settings;
    return true;
}

bool Timeline::setNoteSlide(int patternId, int noteId, bool isSlide, float curveCx, float curveCy) {
    auto it = m_patterns.find(patternId);
    if (it == m_patterns.end()) return false;
    for (auto& n : it->second.notes) {
        if (n.id == noteId) {
            n.isSlide      = isSlide;
            n.slideCurveCx = curveCx;
            n.slideCurveCy = curveCy;
            return true;
        }
    }
    return false;
}

// ─── Visual Effect Chain ──────────────────────────────────────────────────────

int Timeline::addVisualEffect(int trackId, VisualEffect::Type type)
{
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) return -1;
    auto& chain = it->second.visualEffectChain;
    if (static_cast<int>(chain.size()) >= 16) return -1;  // enforce max chain length

    VisualEffect fx;
    // A uid never handed out in this session, and above every uid already in the chain
    // (a chain copied from another track brings its own).
    {
        int next = it->second.nextFxUid;
        for (const VisualEffect& c : chain) next = std::max(next, c.uid + 1);
        fx.uid = next;
        it->second.nextFxUid = next + 1;
    }
    fx.type     = type;
    fx.bypassed = false;
    // Initialize sensible defaults per effect type
    std::fill(std::begin(fx.params), std::end(fx.params), 0.0f);
    switch (type) {
        case VisualEffect::Type::Desaturation:
            fx.params[0] = 1.0f;   // full desaturation by default
            break;
        case VisualEffect::Type::Tint:
            fx.params[0] = 1.0f;   // r (warm sepia)
            fx.params[1] = 0.85f;  // g
            fx.params[2] = 0.6f;   // b
            fx.params[3] = 0.5f;   // strength
            fx.params[4] = 0.15f;  // lightnessFloor (keeps blacks black)
            fx.params[5] = 1.0f;   // lightnessCeiling (tints everything above floor)
            break;
        case VisualEffect::Type::BrightnessContrast:
            fx.params[0] = 0.0f;   // brightness (neutral)
            fx.params[1] = 0.0f;   // contrast (neutral)
            break;
        case VisualEffect::Type::TVSimulator:
            fx.params[0] = 0.5f;    // intensity
            fx.params[1] = 1.0f;    // rollSpeed
            fx.params[2] = 0.3f;    // scanlineAlpha
            fx.params[3] = 0.003f;  // chromaOffset
            fx.params[4] = 0.0f;    // staticNoise (off by default)
            fx.params[5] = 2.0f;    // jitterFreq
            fx.params[6] = 0.0f;    // colorBleed (off by default)
            break;
        case VisualEffect::Type::ZoomPanRotation:
            fx.params[0]  = 1.0f;       // startZoom
            fx.params[1]  = 1.0f;       // targetZoom
            fx.params[2]  = 0.0f;       // startPanX
            fx.params[3]  = 0.0f;       // startPanY
            fx.params[4]  = 0.0f;       // targetPanX
            fx.params[5]  = 0.0f;       // targetPanY
            fx.params[6]  = 0.0f;       // startRotation (degrees)
            fx.params[7]  = 0.0f;       // targetRotation (degrees)
            fx.params[8]  = 300.0f;     // durationMs
            fx.params[9]  = 1.0f;       // zoomEasing (1=EaseOut)
            fx.params[10] = 1.0f;       // panEasing
            fx.params[11] = 1.0f;       // rotEasing
            fx.params[12] = 1.70158f;   // overshoot
            break;
        case VisualEffect::Type::ChromaKey:
            // Standard digital chroma-key green (#00B140). Picked so that
            // adding the effect to a track whose video is NOT a green screen is
            // very close to a no-op: with an all-zero params[] the key colour
            // would default to black, whose CbCr sits at the origin, and a
            // tolerance of 0 would then key out every desaturated pixel —
            // greys, whites and blacks would punch holes in ordinary footage.
            fx.params[0] = 0.0f;    // keyR
            fx.params[1] = 0.694f;  // keyG
            fx.params[2] = 0.251f;  // keyB
            fx.params[3] = 0.10f;   // tolerance (core)
            fx.params[4] = 0.22f;   // softness  (edge; must stay > tolerance)
            fx.params[5] = 0.50f;   // spill suppression
            fx.params[6] = 0.0f;    // matte choke  (output px, off)
            fx.params[7] = 0.0f;    // edge blur    (output px, off)
            break;
        case VisualEffect::Type::Outline:
            // White, 3 px, hard. White rather than black so the stroke reads
            // against the dark backdrop a keyed cutout usually sits on, and a
            // non-zero thickness so the effect is visible the moment it is added
            // — with thickness 0 the shader early-returns the source untouched
            // and the effect would look broken rather than neutral.
            fx.params[0] = 1.0f;    // colorR
            fx.params[1] = 1.0f;    // colorG
            fx.params[2] = 1.0f;    // colorB
            fx.params[3] = 3.0f;    // thickness (cell px)
            fx.params[4] = 0.0f;    // softness  (hard edge)
            fx.params[5] = 1.0f;    // opacity
            fx.params[6] = 0.95f;   // alphaThreshold — see the note on VisualEffect
            break;
        case VisualEffect::Type::DropShadow:
            // Black, 8 px down-right, slightly soft, Multiply at 60%. Deliberately
            // a conventional shadow rather than a neutral one: size 0 keeps the
            // silhouette's exact shape, and a shadow with distance 0 AND size 0
            // would sit entirely behind the cell and look like nothing happened.
            fx.params[0] = 0.0f;    // colorR
            fx.params[1] = 0.0f;    // colorG
            fx.params[2] = 0.0f;    // colorB
            fx.params[3] = 8.0f;    // distance (cell px)
            fx.params[4] = 45.0f;   // angle° — 0 = right, clockwise, so 45 = down-right
            fx.params[5] = 0.0f;    // size (inflate off — same shape as the subject)
            fx.params[6] = 0.35f;   // softness (feather)
            fx.params[7] = 0.60f;   // opacity
            fx.params[8] = 1.0f;    // blendMode = Multiply
            fx.params[9] = 0.95f;   // alphaThreshold — see the note on VisualEffect
            break;
        case VisualEffect::Type::VisualEcho:
            // Unbound on add (delayNodeId = -1): the effect does nothing until
            // the user points it at a Delay on this track. Deliberate — an echo
            // that auto-grabbed "the first Delay it finds" would silently
            // re-target itself whenever the audio chain was reordered.
            //
            // The remaining defaults describe a visible-but-tasteful trail so
            // that the moment a Delay IS bound the effect reads as working:
            // four repeats, a decay that follows the Delay's own feedback, and a
            // slight shrink so the trail recedes rather than just dimming.
            fx.params[0] = 4.0f;    // taps
            fx.params[1] = 0.65f;   // decay (ignored while followFeedback is on)
            fx.params[2] = -1.0f;   // delayNodeId — UNBOUND
            fx.params[3] = 0.20f;   // scaleTrail
            fx.params[4] = 0.0f;    // flipMode = None
            fx.params[5] = 0.0f;    // drift
            fx.params[6] = 0.0f;    // blendMode = Normal
            fx.params[7] = 1.0f;    // followFeedback = on
            break;
        default:
            break;
    }
    chain.push_back(fx);
    return static_cast<int>(chain.size()) - 1;
}

bool Timeline::removeVisualEffect(int trackId, int effectIndex)
{
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) return false;
    auto& chain = it->second.visualEffectChain;
    if (effectIndex < 0 || effectIndex >= static_cast<int>(chain.size())) return false;
    chain.erase(chain.begin() + effectIndex);
    return true;
}

bool Timeline::reorderVisualEffect(int trackId, int fromIndex, int toIndex)
{
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) return false;
    auto& chain = it->second.visualEffectChain;
    int sz = static_cast<int>(chain.size());
    if (fromIndex < 0 || fromIndex >= sz) return false;
    if (toIndex   < 0 || toIndex   >= sz) return false;
    if (fromIndex == toIndex) return true;

    VisualEffect moved = chain[fromIndex];
    chain.erase(chain.begin() + fromIndex);
    // Adjust toIndex if it shifted due to the erase
    int insertAt = (toIndex > fromIndex) ? toIndex - 1 : toIndex;
    chain.insert(chain.begin() + insertAt, moved);
    return true;
}

bool Timeline::setTrackVisualEffectChainOrder(int trackId, const std::vector<int>& newOrder)
{
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) return false;
    auto& chain = it->second.visualEffectChain;
    int sz = static_cast<int>(chain.size());
    if (static_cast<int>(newOrder.size()) != sz) return false;
    std::vector<bool> seen(sz, false);
    for (int idx : newOrder) {
        if (idx < 0 || idx >= sz || seen[idx]) return false;
        seen[idx] = true;
    }
    std::vector<VisualEffect> reordered;
    reordered.reserve(sz);
    for (int idx : newOrder) reordered.push_back(chain[idx]);
    chain = std::move(reordered);
    return true;
}

bool Timeline::setVisualEffectParam(int trackId, int effectIndex, int paramIndex, float value)
{
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) return false;
    auto& chain = it->second.visualEffectChain;
    if (effectIndex < 0 || effectIndex >= static_cast<int>(chain.size())) return false;
    if (paramIndex  < 0 || paramIndex  >= 16) return false;
    chain[effectIndex].params[paramIndex] = value;
    return true;
}

bool Timeline::setVisualEffectBypassed(int trackId, int effectIndex, bool bypassed)
{
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) return false;
    auto& chain = it->second.visualEffectChain;
    if (effectIndex < 0 || effectIndex >= static_cast<int>(chain.size())) return false;
    chain[effectIndex].bypassed = bypassed;
    return true;
}

bool Timeline::insertVisualEffectAt(int trackId, int index, const VisualEffect& fx)
{
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) return false;
    auto& chain = it->second.visualEffectChain;
    if (index < 0 || index > static_cast<int>(chain.size())) return false;
    chain.insert(chain.begin() + index, fx);
    if (chain[index].uid <= 0) {
        int next = it->second.nextFxUid;
        for (const VisualEffect& c : chain) next = std::max(next, c.uid + 1);
        chain[index].uid = next;
        it->second.nextFxUid = next + 1;
    }
    return true;
}

const std::vector<VisualEffect>* Timeline::getVisualEffectChain(int trackId) const
{
    auto it = m_tracks.find(trackId);
    if (it == m_tracks.end()) return nullptr;
    return &it->second.visualEffectChain;
}

bool Timeline::setVisualEffectChainPreviewMuted(int trackId, bool muted)
{
    if (m_tracks.find(trackId) == m_tracks.end()) return false;
    if (muted) m_previewMutedChainTrackIds.insert(trackId);
    else       m_previewMutedChainTrackIds.erase(trackId);
    return true;
}

bool Timeline::isVisualEffectChainPreviewMuted(int trackId) const
{
    return m_previewMutedChainTrackIds.count(trackId) != 0;
}

// ─── Transport ────────────────────────────────────────────────────────────────

void Timeline::setBPM(double bpm) {
    m_bpm = bpm;
    std::cout << "[Timeline] Set BPM=" << bpm << "\n";
}

void Timeline::setSampleRate(double sr) {
    m_sampleRate = sr;
    std::cout << "[Timeline] Set SampleRate=" << sr << "\n";
}

void Timeline::setLoopRegion(const LoopRegion& region, int64_t minLengthTicks) {
    // Mutation-layer invariant enforcement: zero/negative length is unreachable.
    m_loopRegion = normalizeLoopRegion(region, minLengthTicks);
#ifdef XLETH_DEBUG
    std::cout << "[LoopRegion] set start=" << m_loopRegion.startTick
              << " end=" << m_loopRegion.endTick
              << " enabled=" << (m_loopRegion.loopEnabled ? 1 : 0)
              << " minLen=" << minLengthTicks << "\n";
#endif
}

void Timeline::setTimeSignature(int numerator, int denominator) {
    m_timeSigNum = numerator;
    m_timeSigDen = denominator;
    std::cout << "[Timeline] Set TimeSig=" << numerator << "/" << denominator << "\n";
}

void Timeline::setDeclickMs(double ms) {
    m_declickMs = (ms < 0.0) ? 0.0 : (ms > 5.0) ? 5.0 : ms;
}

// ─── Grid Layout ──────────────────────────────────────────────────────────────

void Timeline::syncActiveToVector() {
    auto it = std::find_if(m_gridSnapshots.begin(), m_gridSnapshots.end(),
        [&](const GridSnapshot& s) { return s.id == m_activeSnapshotId; });
    if (it == m_gridSnapshots.end()) return;

    // eventActions are deliberately absent from the flat bridge DTO. Preserve
    // opaque actions for matching placements when a DTO mutation rebuilds them.
    for (auto& slot : m_gridLayout.slots) {
        if (!slot.eventActions.empty()) continue;
        auto old = std::find_if(it->slots.begin(), it->slots.end(),
            [&](const GridSlot& s) { return s.trackId == slot.trackId; });
        if (old != it->slots.end()) slot.eventActions = old->eventActions;
    }
    std::vector<bool> used(it->fullscreenLayers.size(), false);
    for (auto& layer : m_gridLayout.fullscreenLayers) {
        for (size_t i = 0; i < it->fullscreenLayers.size(); ++i) {
            const auto& old = it->fullscreenLayers[i];
            if (!used[i] && old.trackId == layer.trackId
                && old.placement == layer.placement) {
                used[i] = true;
                if (layer.eventActions.empty())
                    layer.eventActions = old.eventActions;
                break;
            }
        }
    }
    *it = makeGridSnapshot(m_gridLayout, it->id, it->name);
}

void Timeline::materializeActive() {
    auto it = std::find_if(m_gridSnapshots.begin(), m_gridSnapshots.end(),
        [&](const GridSnapshot& s) { return s.id == m_activeSnapshotId; });
    if (it == m_gridSnapshots.end()) {
        if (m_gridSnapshots.empty()) {
            m_activeSnapshotId = generateSnapshotId();
            m_activeSnapshotName = "Base";
            m_gridSnapshots.push_back(
                makeGridSnapshot(m_gridLayout, m_activeSnapshotId, m_activeSnapshotName));
            it = m_gridSnapshots.begin();
        } else {
            // Invalid persisted activeSnapshotId clamps to the first entry.
            it = m_gridSnapshots.begin();
            m_activeSnapshotId = it->id;
        }
    }
    m_activeSnapshotName = it->name;
    applyGridSnapshot(m_gridLayout, *it);
}

std::string Timeline::createGridSnapshot(bool cloneActive, const std::string& name) {
    GridSnapshot snap;
    if (cloneActive) {
        auto active = std::find_if(m_gridSnapshots.begin(), m_gridSnapshots.end(),
            [&](const GridSnapshot& s) { return s.id == m_activeSnapshotId; });
        snap = (active != m_gridSnapshots.end())
             ? *active : makeGridSnapshot(m_gridLayout, {}, {});
    } else {
        snap.columns = m_gridLayout.columns;
        snap.rows = m_gridLayout.rows;
        snap.gapScale = m_gridLayout.gapScale;
    }
    snap.id = generateSnapshotId();
    snap.name = name;
    m_gridSnapshots.push_back(std::move(snap));
    m_activeSnapshotId = m_gridSnapshots.back().id;
    m_activeSnapshotName = m_gridSnapshots.back().name;
    materializeActive();
    return m_activeSnapshotId;
}

bool Timeline::renameGridSnapshot(const std::string& id, const std::string& name) {
    auto it = std::find_if(m_gridSnapshots.begin(), m_gridSnapshots.end(),
        [&](const GridSnapshot& s) { return s.id == id; });
    if (it == m_gridSnapshots.end()) return false; // unknown id: zero mutation
    it->name = name; // duplicate display names are intentionally allowed
    if (id == m_activeSnapshotId) m_activeSnapshotName = name;
    return true;
}

bool Timeline::deleteGridSnapshot(const std::string& id) {
    auto it = std::find_if(m_gridSnapshots.begin(), m_gridSnapshots.end(),
        [&](const GridSnapshot& s) { return s.id == id; });
    if (it == m_gridSnapshots.end()) return false; // unknown id: zero mutation
    if (m_gridSnapshots.size() == 1) return false; // block last-snapshot deletion
    const bool deletingActive = id == m_activeSnapshotId;
    m_gridSnapshots.erase(it);
    // Prune every cue that referenced the deleted snapshot so the render-path
    // resolver never sees a dangling id (it tolerates one, but we don't keep it).
    m_gridCues.erase(std::remove_if(m_gridCues.begin(), m_gridCues.end(),
        [&](const GridCue& cue) { return cue.snapshotId == id; }),
        m_gridCues.end());
    // If the deleted snapshot was the default ("Base"), re-point the default to
    // the first survivor so gridLayoutAt keeps a valid explicit fallback.
    if (id == m_defaultSnapshotId && !m_gridSnapshots.empty())
        m_defaultSnapshotId = m_gridSnapshots.front().id;
    if (deletingActive) {
        // Active deletion selects the first survivor and rematerializes its DTO.
        m_activeSnapshotId = m_gridSnapshots.front().id;
        m_activeSnapshotName = m_gridSnapshots.front().name;
        materializeActive();
    }
    return true;
}

bool Timeline::setActiveGridSnapshot(const std::string& id) {
    auto it = std::find_if(m_gridSnapshots.begin(), m_gridSnapshots.end(),
        [&](const GridSnapshot& s) { return s.id == id; });
    if (it == m_gridSnapshots.end()) return false; // unknown id: zero mutation
    m_activeSnapshotId = it->id;
    m_activeSnapshotName = it->name;
    materializeActive();
    return true;
}

const GridSnapshot* Timeline::findSnapshot(const std::string& id) const {
    if (id.empty()) return nullptr;
    for (const auto& s : m_gridSnapshots)
        if (s.id == id) return &s;
    return nullptr;
}

// ── Time-based snapshot resolution (RENDER path only) ─────────────────────────
GridLayout Timeline::gridLayoutAt(TickTime t) const {
    // Start from the flat active layout: this seeds the GLOBAL fields
    // (canvas*, previewFps) — identical regardless of tick — which do NOT live
    // on snapshots. The arrangement portion is then overwritten below by the
    // resolved snapshot (or left as the active arrangement if nothing resolves).
    // This is a value copy the caller (render thread) owns outright; we never
    // return a reference into m_gridLayout.
    GridLayout out = m_gridLayout;

    // applyGridSnapshot overwrites ONLY the arrangement (columns/rows/gapScale/
    // slots/fullscreenLayers), leaving the global fields seeded above untouched.
    // GridSlot/FullscreenLayer eventActions ride along via the snapshot copy.
    if (const GridSnapshot* chosen = snapshotAt(t)) applyGridSnapshot(out, *chosen);
    return out;
}

const GridSnapshot* Timeline::snapshotAt(TickTime t) const {
    // Walk cues in ascending tick order, keeping the LAST cue whose tick <= t
    // that still resolves to a live snapshot. A cue pointing at a deleted
    // snapshot is skipped (treated as absent), so the previous valid cue wins.
    const GridSnapshot* chosen = nullptr;
    for (const auto& cue : m_gridCues) {
        if (cue.tick > t) break;                 // cues are sorted; no later match
        if (const GridSnapshot* s = findSnapshot(cue.snapshotId))
            chosen = s;
    }

    // No cue at/before t (or all such cues dangled) → the default ("Base")
    // snapshot, falling back to the first live snapshot when the default id is
    // absent or dangling.
    if (!chosen) {
        chosen = findSnapshot(m_defaultSnapshotId);
        if (!chosen && !m_gridSnapshots.empty())
            chosen = &m_gridSnapshots.front();
    }
    return chosen;
}

void Timeline::addGridCue(TickTime tick, const std::string& snapshotId) {
    auto pos = std::lower_bound(m_gridCues.begin(), m_gridCues.end(), tick,
        [](const GridCue& c, TickTime tk) { return c.tick < tk; });
    if (pos != m_gridCues.end() && pos->tick == tick)
        pos->snapshotId = snapshotId;            // replace the cue at this exact tick
    else
        m_gridCues.insert(pos, GridCue{ tick, snapshotId });
}

bool Timeline::moveGridCue(TickTime oldTick, TickTime newTick) {
    auto pos = std::lower_bound(m_gridCues.begin(), m_gridCues.end(), oldTick,
        [](const GridCue& c, TickTime tk) { return c.tick < tk; });
    if (pos == m_gridCues.end() || !(pos->tick == oldTick)) return false;
    if (oldTick == newTick) return true;         // no-op move
    // Move the WHOLE cue: its snapshot, its transition and its landings all
    // belong to the boundary, so they travel with it. (Before landings this
    // moved the snapshotId alone and silently dropped the transition — see
    // docs/XLETH_LANDING_AUDIT.md, D1.)
    GridCue moved = std::move(*pos);
    m_gridCues.erase(pos);
    moved.tick = newTick;
    auto dst = std::lower_bound(m_gridCues.begin(), m_gridCues.end(), newTick,
        [](const GridCue& c, TickTime tk) { return c.tick < tk; });
    if (dst != m_gridCues.end() && dst->tick == newTick)
        *dst = std::move(moved);                 // collision: the moved cue replaces it
    else
        m_gridCues.insert(dst, std::move(moved));
    return true;
}

bool Timeline::removeGridCue(TickTime tick) {
    auto pos = std::lower_bound(m_gridCues.begin(), m_gridCues.end(), tick,
        [](const GridCue& c, TickTime tk) { return c.tick < tk; });
    if (pos == m_gridCues.end() || !(pos->tick == tick)) return false;
    m_gridCues.erase(pos);
    return true;
}

void Timeline::setCueTransition(TickTime cueTick, const SnapshotTransition& tr) {
    auto pos = std::lower_bound(m_gridCues.begin(), m_gridCues.end(), cueTick,
        [](const GridCue& c, TickTime tk) { return c.tick < tk; });
    if (pos == m_gridCues.end() || !(pos->tick == cueTick)) return;  // no cue here
    pos->transition = tr;
    pos->transition.normalize();
}

// ── Time-based transition resolution (RENDER path only) ───────────────────────
Timeline::ResolvedTransition Timeline::transitionAt(TickTime t) const {
    ResolvedTransition out;

    // Cues are tick-sorted; scan for the LATEST-pinned enabled window that
    // contains t. "Latest wins" mirrors gridLayoutAt so overlapping windows
    // resolve consistently. We take a value copy of the winning cue's transition
    // fields — never a pointer into m_gridCues — before touching layouts.
    const GridCue* winner = nullptr;
    for (const auto& cue : m_gridCues) {
        if (!cue.transition.enabled) continue;
        const TickTime start{ cue.tick.ticks - cue.transition.startOffsetTicks };
        const TickTime end  { cue.tick.ticks + cue.transition.endOffsetTicks };
        if (t >= start && t <= end)
            winner = &cue;                       // keep scanning; later pin overrides
    }
    if (!winner) return out;                     // active stays false

    // Copy scalar fields by value, then release the pointer conceptually: the
    // gridLayoutAt calls below only read stable snapshot/cue data.
    const SnapshotTransition tr = winner->transition;
    out.active         = true;
    out.pinTick        = winner->tick;
    out.startTick      = TickTime{ winner->tick.ticks - tr.startOffsetTicks };
    out.endTick        = TickTime{ winner->tick.ticks + tr.endOffsetTicks };
    out.type           = tr.type;
    out.geomAngleDeg   = tr.geomAngleDeg;
    out.edgeSoftness   = tr.edgeSoftness;
    out.zoomAmount     = tr.zoomAmount;
    out.dissolveGrainPx = tr.dissolveGrainPx;
    out.radialOriginX = tr.radialOriginX;
    out.radialOriginY = tr.radialOriginY;
    out.pixelateMaxBlockPx = tr.pixelateMaxBlockPx;
    out.glitchIntensity = tr.glitchIntensity;
    out.glitchBlockPx = tr.glitchBlockPx;
    out.blurRadiusPx = tr.blurRadiusPx;
    out.displacementAmount = tr.displacementAmount;
    out.displacementScale = tr.displacementScale;
    out.effectSeed = tr.effectSeed;
    out.startToPinEasing = tr.startToPinEasing;
    out.pinToEndEasing   = tr.pinToEndEasing;

    // Outgoing = the arrangement just BEFORE the pin; incoming = at the pin. Each
    // resolves through gridLayoutAt (by value), so layoutA/layoutB carry their own
    // columns/rows/gapScale.
    out.layoutA = gridLayoutAt(TickTime{ winner->tick.ticks - 1 });
    out.layoutB = gridLayoutAt(winner->tick);
    return out;
}

// ── Landings (docs/XLETH_LANDING_SPEC.md) ─────────────────────────────────────
namespace {

// Where a track is placed in a snapshot, as the compositor would draw it.
struct PlacedRect {
    enum class As { None, Slot, Fullscreen };
    As                   as = As::None;
    xleth::landing::Rect rect;              // the DRAWN rect (placement, then gap)
    float                unitW = 0.0f;      // the placement before the gap: Roam's unit
    float                unitH = 0.0f;
    const GridSlot*      slot = nullptr;    // valid while the snapshot is; As::Slot only
};

// Reads the snapshot in place: no allocation, nothing copied but floats.
// A grid slot wins over a fullscreen layer (a track is one or the other by
// construction). A fullscreen layer fills the canvas.
PlacedRect placedRectIn(const GridSnapshot& snap, int trackId, float trackGapOverride) {
    PlacedRect out;
    for (const GridSlot& s : snap.slots) {
        if (s.trackId != trackId) continue;
        float ux = 0.0f, uy = 0.0f;
        xleth::slotCellRect(s.gridX, s.gridY, s.spanX, s.spanY,
                            snap.columns, snap.rows, ux, uy, out.unitW, out.unitH);
        xleth::slotCanvasRect(s.gridX, s.gridY, s.spanX, s.spanY,
                              snap.columns, snap.rows,
                              xleth::effectiveSlotGap(snap.gapScale, trackGapOverride),
                              out.rect.x, out.rect.y, out.rect.w, out.rect.h);
        out.as   = PlacedRect::As::Slot;
        out.slot = &s;
        return out;
    }
    for (const FullscreenLayer& fl : snap.fullscreenLayers) {
        if (fl.trackId != trackId) continue;
        out.as    = PlacedRect::As::Fullscreen;
        out.rect  = fl.hasBox ? xleth::landing::Rect{ fl.boxX, fl.boxY, fl.boxW, fl.boxH }
                              : xleth::landing::Rect{ 0.0f, 0.0f, 1.0f, 1.0f };
        out.unitW = 1.0f;
        out.unitH = 1.0f;
        return out;
    }
    return out;
}

} // namespace

void Timeline::setCueLandings(TickTime cueTick, const std::vector<TrackLanding>& landings) {
    auto pos = std::lower_bound(m_gridCues.begin(), m_gridCues.end(), cueTick,
        [](const GridCue& c, TickTime tk) { return c.tick < tk; });
    if (pos == m_gridCues.end() || !(pos->tick == cueTick)) return;  // no cue here
    pos->landings = landings;
    sanitizeTrackLandings(pos->landings);
}

bool Timeline::reflowCueLandings(TickTime cueTick, int64_t leadInTicks) {
    auto pos = std::lower_bound(m_gridCues.begin(), m_gridCues.end(), cueTick,
        [](const GridCue& c, TickTime tk) { return c.tick < tk; });
    if (pos == m_gridCues.end() || !(pos->tick == cueTick)) return false;

    const GridSnapshot* snapB = findSnapshot(pos->snapshotId);
    const GridSnapshot* snapA = snapshotAt(TickTime{ cueTick.ticks - 1 });
    if (!snapB || !snapA) return false;

    std::vector<TrackLanding> next = pos->landings;
    for (const GridSlot& slot : snapB->slots) {
        const TrackInfo* trk = getTrack(slot.trackId);
        if (!trk) continue;                                  // slot of a deleted track
        const PlacedRect to   = placedRectIn(*snapB, slot.trackId, trk->gapScaleOverride);
        const PlacedRect from = placedRectIn(*snapA, slot.trackId, trk->gapScaleOverride);
        if (to.as != PlacedRect::As::Slot) continue;
        if (from.as == PlacedRect::As::None) continue;       // in B but not in A: left alone
        if (from.rect.x == to.rect.x && from.rect.y == to.rect.y
            && from.rect.w == to.rect.w && from.rect.h == to.rect.h)
            continue;                                        // does not move

        TrackLanding landing;
        landing.trackId     = slot.trackId;
        landing.leadInTicks = leadInTicks;
        landing.from        = TrackLanding::From::WhereItWas;
        auto same = std::find_if(next.begin(), next.end(),
            [&](const TrackLanding& l) { return l.trackId == slot.trackId; });
        if (same != next.end()) *same = landing;
        else                    next.push_back(landing);
    }
    // Existing landings come first, so when the cue is already full it is the
    // newly found tracks that the cap turns away.
    sanitizeTrackLandings(next);
    pos->landings = std::move(next);
    return true;
}

// ── Time-based landing resolution (RENDER path only) ──────────────────────────
Timeline::ResolvedLandings Timeline::landingsAt(TickTime t) const {
    ResolvedLandings out;

    // Latest pin first, so the first cue whose window holds t is the winner
    // ("latest pin wins", like transitionAt).
    for (size_t i = m_gridCues.size(); i-- > 0; ) {
        const GridCue& cue = m_gridCues[i];
        if (cue.landings.empty()) continue;

        const int64_t pin      = cue.tick.ticks;
        const int64_t carryEnd = pin + (cue.transition.enabled
                                            ? cue.transition.endOffsetTicks : 0);
        if (t.ticks >= carryEnd) continue;                               // window is half-open
        if (t.ticks < pin - TrackLanding::kMaxLeadInTicks) continue;     // cannot have started

        // Ruling 11: the cue's snapshot is gone -> nothing to land into.
        const GridSnapshot* snapB = findSnapshot(cue.snapshotId);
        if (!snapB) continue;
        const GridSnapshot* snapA = snapshotAt(TickTime{ pin - 1 });

        // A landing cannot start before snapshot A exists: clamp the lead-in at
        // the previous cue that still resolves (a dangling cue is absent, as
        // everywhere else), or at 0 when there is none.
        int64_t floorTick = 0;
        for (size_t j = i; j-- > 0; ) {
            if (findSnapshot(m_gridCues[j].snapshotId)) {
                floorTick = m_gridCues[j].tick.ticks;
                break;
            }
        }
        floorTick = std::min(floorTick, pin);

        int     count       = 0;
        int64_t windowStart = pin;
        for (const TrackLanding& stored : cue.landings) {
            if (count >= TrackLanding::kMaxLandingsPerCue) break;

            const TrackInfo* trk = getTrack(stored.trackId);
            if (!trk) continue;                                          // deleted track
            const PlacedRect to = placedRectIn(*snapB, stored.trackId, trk->gapScaleOverride);
            if (to.as != PlacedRect::As::Slot) continue;                 // no slot in B

            // Stored data is already normalized by every writer; normalizing the
            // copy keeps the resolver safe against a hand-built cue all the same.
            TrackLanding l = stored;
            l.normalize();

            ResolvedLanding& r = out.items[count];
            r = ResolvedLanding{};
            r.trackId = l.trackId;
            r.toX = to.rect.x;  r.toY = to.rect.y;  r.toW = to.rect.w;  r.toH = to.rect.h;
            r.toUnitW = to.unitW;
            r.toUnitH = to.unitH;

            xleth::landing::Rect from;
            float fromUnitW = 0.0f, fromUnitH = 0.0f;
            bool  resolvedFrom = false;
            if (l.from == TrackLanding::From::Custom) {
                from = xleth::landing::Rect{ l.customX, l.customY, l.customW, l.customH };
                fromUnitW = l.customW;
                fromUnitH = l.customH;
                resolvedFrom = true;
            } else if (l.from == TrackLanding::From::WhereItWas && snapA) {
                const PlacedRect was =
                    placedRectIn(*snapA, l.trackId, trk->gapScaleOverride);
                if (was.as != PlacedRect::As::None) {
                    from = was.rect;
                    fromUnitW = was.unitW;
                    fromUnitH = was.unitH;
                    resolvedFrom = true;
                }
                // Not in A: fall back to Grow below.
            } else if (l.from == TrackLanding::From::Edge) {
                // A pure translation: the cell keeps its size, so Roam's unit
                // is the destination's all the way in.
                from = xleth::landing::edgeFromRect(to.rect, l.edgeAngleDeg);
                fromUnitW = to.unitW;
                fromUnitH = to.unitH;
                resolvedFrom = true;
            }
            if (!resolvedFrom) from = xleth::landing::growFromRect(to.rect);

            r.fromX = from.x;  r.fromY = from.y;  r.fromW = from.w;  r.fromH = from.h;
            r.fromUnitW   = fromUnitW;
            r.fromUnitH   = fromUnitH;
            r.fromOpacity = l.fromOpacity;
            r.easing      = l.easing;
            r.startTick   = TickTime{ std::max(pin - l.leadInTicks, floorTick) };

            r.slotGridX   = to.slot->gridX;
            r.slotGridY   = to.slot->gridY;
            r.slotSpanX   = to.slot->spanX;
            r.slotSpanY   = to.slot->spanY;
            r.slotOpacity = to.slot->opacity;
            r.slotZOrder  = to.slot->zOrder;

            windowStart = std::min(windowStart, r.startTick.ticks);
            ++count;
        }

        // The window opens with the earliest landing that actually resolved.
        if (count == 0 || t.ticks < windowStart) continue;

        out.count        = count;
        out.pinTick      = cue.tick;
        out.carryEndTick = TickTime{ carryEnd };
        out.columns      = snapB->columns;
        out.rows         = snapB->rows;
        out.gapScale     = snapB->gapScale;
        return out;
    }

    out.count = 0;
    return out;
}

// ── Free layers (project schema v11) ──────────────────────────────────────────
Timeline::FreeLayerMigration Timeline::migrateToFreeLayers() {
    using xleth::keycurve::BezierHandles;
    using xleth::keycurve::Interp;
    using xleth::landing::Rect;
    FreeLayerMigration stats;

    const GridSnapshot* base = findSnapshot(m_defaultSnapshotId);
    if (!base && !m_gridSnapshots.empty()) base = &m_gridSnapshots.front();
    if (!base) return stats;

    // The arrangement over time: the default snapshot from the start, then
    // every cue that still resolves (a dangling cue is absent, as it always was).
    struct State { int64_t tick; const GridSnapshot* snap; const GridCue* cue; };
    std::vector<State> states{ { 0, base, nullptr } };
    for (const GridCue& cue : m_gridCues) {
        const GridSnapshot* s = findSnapshot(cue.snapshotId);
        if (!s) continue;
        if (cue.tick.ticks <= 0) { states[0].snap = s; continue; }   // in effect from the start
        states.push_back({ cue.tick.ticks, s, &cue });
    }
    const int n = static_cast<int>(states.size());

    // Cue transitions. Each keeps its window, cut where it would run into the
    // cue before or after it. `tr` stays null for a hard cut.
    struct Window { const SnapshotTransition* tr = nullptr; int64_t start = 0, end = 0; };
    std::vector<Window> W(static_cast<size_t>(n));
    for (int i = 1; i < n; ++i) {
        const SnapshotTransition& tr = states[i].cue->transition;
        if (!tr.enabled) continue;
        const int64_t pin = states[i].tick;
        int64_t start = std::max(pin - std::max<int64_t>(tr.startOffsetTicks, 0), states[i - 1].tick);
        if (W[i - 1].tr) start = std::min(pin, std::max(start, W[i - 1].end + 1));
        int64_t end = pin + std::max<int64_t>(tr.endOffsetTicks, 0);
        if (i + 1 < n) end = std::max(pin, std::min(end, states[i + 1].tick - 1));
        if (start == pin && end == pin) continue;
        W[i] = { &tr, start, end };
        ++stats.transitions;
    }
    auto easeOf = [](const SnapshotTransitionEasingCurve& c, Interp& in, BezierHandles& bz) {
        in = c.isLinear() ? Interp::Linear : Interp::Bezier;
        bz = c.isLinear() ? BezierHandles{} : BezierHandles{ c.x1, c.y1, c.x2, c.y2 };
    };

    struct Place {
        bool  placed = false, slot = false, boxed = false, front = false;
        Rect  rect{ 0.0f, 0.0f, 1.0f, 1.0f };
        float unitW = 1.0f, unitH = 1.0f, opacity = 1.0f;
    };
    auto placeIn = [&](const GridSnapshot& s, int trackId, float gapOverride) {
        Place p;
        const PlacedRect pr = placedRectIn(s, trackId, gapOverride);
        if (pr.as == PlacedRect::As::None || !(pr.rect.w > 0.0f) || !(pr.rect.h > 0.0f)) return p;
        p.placed = true;
        p.rect = pr.rect;  p.unitW = pr.unitW;  p.unitH = pr.unitH;
        if (pr.as == PlacedRect::As::Slot) {
            p.slot = p.boxed = true;
            p.opacity = pr.slot->opacity;
        } else {
            for (const FullscreenLayer& fl : s.fullscreenLayers) {
                if (fl.trackId != trackId) continue;
                p.boxed   = fl.hasBox;
                p.front   = fl.placement == FullscreenLayerPlacement::InFrontOfGrid;
                p.opacity = fl.opacity;
                break;
            }
        }
        p.opacity = std::clamp(p.opacity, 0.0f, 1.0f);
        return p;
    };

    // One draw order for the whole timeline, back to front: each snapshot's own
    // order (the collector's: behind layers, cells, front layers, stable by
    // zOrder), merged first snapshot first. A track that first appears in a
    // later snapshot goes just above the neighbour it was drawn over there.
    auto drawOrder = [](const GridSnapshot& s) {
        std::vector<std::pair<int, int>> v;   // zOrder, trackId
        for (const FullscreenLayer& fl : s.fullscreenLayers)
            if (fl.placement == FullscreenLayerPlacement::BehindGrid) v.push_back({ fl.zOrder, fl.trackId });
        for (const GridSlot& sl : s.slots) v.push_back({ sl.zOrder, sl.trackId });
        for (const FullscreenLayer& fl : s.fullscreenLayers)
            if (fl.placement == FullscreenLayerPlacement::InFrontOfGrid) v.push_back({ fl.zOrder, fl.trackId });
        std::stable_sort(v.begin(), v.end(),
                         [](const auto& a, const auto& b) { return a.first < b.first; });
        return v;
    };
    std::vector<int> order;
    for (const State& st : states) {
        size_t at = 0;
        for (const auto& zt : drawOrder(*st.snap)) {
            const int id = zt.second;
            auto it = std::find(order.begin(), order.end(), id);
            if (it != order.end()) { at = static_cast<size_t>(it - order.begin()) + 1; continue; }
            if (id < 0 || m_tracks.find(id) == m_tracks.end()) continue;
            order.insert(order.begin() + static_cast<std::ptrdiff_t>(at), id);
            ++at;
        }
    }

    auto valueOf = [](const RoamParams& p, RoamChannel c) -> double {
        switch (c) {
            case RoamChannel::OffsetX: return p.offsetX;
            case RoamChannel::OffsetY: return p.offsetY;
            case RoamChannel::Scale:   return p.scale;
            case RoamChannel::ScaleY:  return p.scaleY;
            default:                   return p.opacity;
        }
    };
    auto setBase = [](RoamParams& p, RoamChannel c, double v) {
        const float f = static_cast<float>(v);
        switch (c) {
            case RoamChannel::OffsetX: p.offsetX = f; break;
            case RoamChannel::OffsetY: p.offsetY = f; break;
            case RoamChannel::Scale:   p.scale   = f; break;
            case RoamChannel::ScaleY:  p.scaleY  = f; break;
            default:                   p.opacity = std::clamp(f, 0.0f, 1.0f); break;
        }
    };

    struct X {   // new value = old value * mul + add
        double mul = 1.0, add = 0.0;
        bool operator==(const X& o) const {
            return std::abs(mul - o.mul) < 1e-6 && std::abs(add - o.add) < 1e-6;
        }
    };
    struct Land { bool on = false; int64_t start = 0; Rect from; float fromOpacity = 1.0f; BezierHandles bez; };

    std::vector<FullscreenLayer> layers;
    std::unordered_map<int, std::pair<float, float>> homeUnit;   // trackId -> Roam unit it had
    for (const int trackId : order) {
        TrackInfo& trk = m_tracks.at(trackId);
        std::vector<Place> P(static_cast<size_t>(n));
        int home = -1;
        for (int i = 0; i < n; ++i) {
            P[i] = placeIn(*states[i].snap, trackId, trk.gapScaleOverride);
            if (home < 0 && P[i].placed) home = i;
        }
        if (home < 0) continue;
        const Place H = P[home];
        // A snapshot that does not place the track only hides it (opacity 0):
        // it keeps the geometry it had, so nothing else is keyed there.
        for (int i = 0; i < n; ++i) {
            if (P[i].placed) continue;
            const Place& src = i > home ? P[i - 1] : H;
            P[i].rect = src.rect;  P[i].unitW = src.unitW;  P[i].unitH = src.unitH;
            P[i].opacity = 0.0f;
        }

        // Landings, resolved as Timeline::landingsAt resolved them.
        std::vector<Land> L(static_cast<size_t>(n));
        for (int i = 1; i < n; ++i) {
            if (!states[i].cue || !P[i].slot) continue;              // lands into a cell only
            for (TrackLanding l : states[i].cue->landings) {
                if (l.trackId != trackId) continue;
                l.normalize();
                const int64_t start = std::max(states[i].tick - l.leadInTicks, states[i - 1].tick);
                if (start >= states[i].tick) break;
                Land& d = L[i];
                d.on = true;
                d.start = start;
                if (l.from == TrackLanding::From::Custom)
                    d.from = Rect{ l.customX, l.customY, l.customW, l.customH };
                else if (l.from == TrackLanding::From::WhereItWas && P[i - 1].placed)
                    d.from = P[i - 1].rect;
                else if (l.from == TrackLanding::From::Edge)
                    d.from = xleth::landing::edgeFromRect(P[i].rect, l.edgeAngleDeg);
                else
                    d.from = xleth::landing::growFromRect(P[i].rect);
                d.fromOpacity = l.fromOpacity;
                d.bez = BezierHandles{ l.easing.x1, l.easing.y1, l.easing.x2, l.easing.y2 };
                ++stats.landings;
                break;
            }
        }

        const double hcx = H.rect.x + H.rect.w * 0.5, hcy = H.rect.y + H.rect.h * 0.5;
        auto geo = [&](RoamChannel c, const Rect& r, float unitW, float unitH) -> X {
            switch (c) {
                case RoamChannel::OffsetX: return { unitW, (r.x + r.w * 0.5) - hcx };
                case RoamChannel::OffsetY: return { unitH, (r.y + r.h * 0.5) - hcy };
                case RoamChannel::Scale:   return { std::max(1e-3, static_cast<double>(r.w) / H.rect.w), 0.0 };
                default:                   return { std::max(1e-3, static_cast<double>(r.h) / H.rect.h), 0.0 };
            }
        };
        auto stateX = [&](RoamChannel c, int i) -> X {
            if (c == RoamChannel::Opacity) return { P[i].opacity, 0.0 };
            return geo(c, P[i].rect, P[i].unitW, P[i].unitH);
        };
        auto landX = [&](RoamChannel c, int i) -> X {
            if (c == RoamChannel::Opacity) return { L[i].fromOpacity * P[i].opacity, 0.0 };
            return geo(c, L[i].from, P[i].unitW, P[i].unitH);
        };

        const RoamTrack before = trk.roam;      // the curves as they were keyed
        std::vector<RoamKey> rebuilt;
        bool touched[kLensRoamChannels] = {};

        // Rebuild channel `dst` from the values of channel `src` (Scale feeds
        // Scale Y when a linked cell has to unlink).
        auto rebuild = [&](RoamChannel dst, RoamChannel src) {
            touched[static_cast<int>(dst)] = true;
            std::vector<X> T(static_cast<size_t>(n));
            bool varies = false;
            for (int i = 0; i < n; ++i) {
                T[i] = stateX(dst, i);
                if (!(T[i] == T[0]) || L[i].on) varies = true;
            }
            std::vector<RoamKey> user;
            for (RoamKey k : before.keys) {
                if (k.channel != src) continue;
                k.channel = dst;
                user.push_back(k);
            }
            const double b = valueOf(before.base, src);
            if (!varies) {
                setBase(trk.roam.base, dst, b * T[0].mul + T[0].add);
                for (RoamKey& k : user) k.value = k.value * T[0].mul + T[0].add;
                rebuilt.insert(rebuilt.end(), user.begin(), user.end());
                return;
            }

            const bool keyed = !user.empty();
            auto evalUser = [&](int64_t tick) {
                return valueOf(lensroam::roamAtTick(before, static_cast<double>(tick)), src);
            };
            auto stateAt = [&](double pos) {
                int s = 0;
                for (int i = 0; i < n; ++i) if (static_cast<double>(states[i].tick) <= pos) s = i;
                return s;
            };
            // The shape the user's curve has at `tick`: its own key's, or Hold
            // where the curve is flat (before the first key, after the last).
            auto shapeAt = [&](int64_t tick, Interp& in, BezierHandles& bz) {
                const RoamKey* own = nullptr;
                bool later = false;
                for (const RoamKey& k : user) {
                    if (k.pos <= static_cast<double>(tick)) { if (!own || k.pos >= own->pos) own = &k; }
                    else later = true;
                }
                in = (own && later) ? own->interp : Interp::Hold;
                bz = (own && later) ? own->bez : BezierHandles{};
            };
            std::vector<RoamKey> ks;
            auto put = [&](int64_t tick, double v, Interp in, const BezierHandles& bz = {}) {
                RoamKey k;
                k.channel = dst;  k.pos = static_cast<double>(tick);  k.value = v;
                k.interp = in;    k.bez = bz;
                ks.push_back(k);
            };
            for (RoamKey k : user) {
                bool inLanding = false;   // a Landing owns its lead-in
                for (int i = 1; i < n; ++i)
                    if (L[i].on && k.pos >= static_cast<double>(L[i].start)
                        && k.pos < static_cast<double>(states[i].tick)) inLanding = true;
                if (inLanding) continue;
                const X& t = T[stateAt(k.pos)];
                k.value = k.value * t.mul + t.add;
                ks.push_back(k);
            }
            if (!keyed) put(0, b * T[0].mul + T[0].add, Interp::Hold);
            for (int i = 1; i < n; ++i) {
                const int64_t t = states[i].tick;
                Interp in;  BezierHandles bz;
                shapeAt(t, in, bz);
                if (L[i].on) {
                    const X f = landX(dst, i);
                    if (f == T[i] && T[i - 1] == T[i]) continue;
                    const int64_t s = L[i].start;
                    if (keyed && s - 1 > states[i - 1].tick)
                        put(s - 1, evalUser(s - 1) * T[i - 1].mul + T[i - 1].add, Interp::Hold);
                    put(s, evalUser(s) * f.mul + f.add, Interp::Bezier, L[i].bez);
                    put(t, evalUser(t) * T[i].mul + T[i].add, in, bz);
                } else if (!(T[i] == T[i - 1])) {
                    if (keyed) put(t - 1, evalUser(t - 1) * T[i - 1].mul + T[i - 1].add, Interp::Hold);
                    put(t, evalUser(t) * T[i].mul + T[i].add, in, bz);
                }
            }
            if (!keyed) {
                // Only steps and Landing eases: a Hold key repeating the held value says nothing.
                std::vector<RoamKey> slim;
                for (const RoamKey& k : ks) {
                    if (!slim.empty() && slim.back().interp == Interp::Hold && k.interp == Interp::Hold
                        && std::abs(slim.back().value - k.value) < 1e-9) continue;
                    slim.push_back(k);
                }
                ks.swap(slim);
                if (ks.size() == 1) {            // it never changes after all
                    setBase(trk.roam.base, dst, ks[0].value);
                    return;
                }
            }
            setBase(trk.roam.base, dst, b * T[home].mul + T[home].add);
            rebuilt.insert(rebuilt.end(), ks.begin(), ks.end());
        };

        rebuild(RoamChannel::OffsetX, RoamChannel::OffsetX);
        rebuild(RoamChannel::OffsetY, RoamChannel::OffsetY);
        // A linked cell stays linked while every size it takes keeps the home
        // box's aspect; otherwise width and height are keyed apart.
        const bool wasLinked = before.base.scaleLinked;
        bool unlink = false;
        if (wasLinked) {
            for (int i = 0; i < n; ++i) {
                if (!(stateX(RoamChannel::Scale, i).mul == stateX(RoamChannel::ScaleY, i).mul)
                    && std::abs(stateX(RoamChannel::Scale, i).mul - stateX(RoamChannel::ScaleY, i).mul) > 1e-5)
                    unlink = true;
                if (L[i].on && std::abs(landX(RoamChannel::Scale, i).mul - landX(RoamChannel::ScaleY, i).mul) > 1e-5)
                    unlink = true;
            }
        }
        rebuild(RoamChannel::Scale, RoamChannel::Scale);
        if (!wasLinked || unlink)
            rebuild(RoamChannel::ScaleY, wasLinked ? RoamChannel::Scale : RoamChannel::ScaleY);
        if (unlink) trk.roam.base.scaleLinked = false;
        rebuild(RoamChannel::Opacity, RoamChannel::Opacity);

        // A transition that blended two pictures (crossfade, sweep, push, ...)
        // has no whole-picture equivalent: the layers its cue changed fade
        // instead. One that appears or leaves crossfades exactly as it did; one
        // that moves fades out where it was and back in where it lands.
        for (int i = 1; i < n; ++i) {
            if (!W[i].tr || masterFxTypeAllowed(W[i].tr->type) || L[i].on) continue;
            const Place& a = P[i - 1];
            const Place& b = P[i];
            const bool sameRect = a.rect.x == b.rect.x && a.rect.y == b.rect.y
                               && a.rect.w == b.rect.w && a.rect.h == b.rect.h;
            if (sameRect && a.opacity == b.opacity) continue;
            const bool moved = !sameRect && a.opacity > 0.0f && b.opacity > 0.0f;
            const int64_t pin = states[i].tick, s = W[i].start, e = W[i].end;
            const auto isOpacity = [](const RoamKey& k) { return k.channel == RoamChannel::Opacity; };

            RoamTrack cur;
            cur.base = trk.roam.base;
            cur.keys = rebuilt;
            auto at = [&](int64_t t) {
                return static_cast<double>(lensroam::roamAtTick(cur, static_cast<double>(t)).opacity);
            };
            const double vs = at(s), va = at(pin - 1), vb = at(pin), ve = at(e);
            // What the curve does after the window stays as it was.
            Interp tailIn = Interp::Hold;
            BezierHandles tailBz{};
            {
                const RoamKey* own = nullptr;
                bool later = false;
                for (const RoamKey& k : rebuilt) {
                    if (!isOpacity(k)) continue;
                    if (k.pos <= static_cast<double>(e)) { if (!own || k.pos >= own->pos) own = &k; }
                    else later = true;
                }
                if (own && later) { tailIn = own->interp; tailBz = own->bez; }
            }
            rebuilt.erase(std::remove_if(rebuilt.begin(), rebuilt.end(), [&](const RoamKey& k) {
                return isOpacity(k) && k.pos >= static_cast<double>(s) && k.pos <= static_cast<double>(e);
            }), rebuilt.end());
            auto put = [&](int64_t tick, double v, Interp in, const BezierHandles& bz = {}) {
                RoamKey k;
                k.channel = RoamChannel::Opacity;  k.pos = static_cast<double>(tick);
                k.value = std::clamp(v, 0.0, 1.0);  k.interp = in;  k.bez = bz;
                rebuilt.push_back(k);
            };
            Interp inA, inB;
            BezierHandles bzA, bzB;
            easeOf(W[i].tr->startToPinEasing, inA, bzA);
            easeOf(W[i].tr->pinToEndEasing,   inB, bzB);
            if (moved) {
                if (s < pin - 1) put(s, vs, inA, bzA);
                put(pin - 1, 0.0, Interp::Hold);
            } else if (s < pin) {
                put(s, vs, inA, bzA);
            }
            if (e > pin) {
                put(pin, moved ? 0.0 : (va + vb) * 0.5, inB, bzB);
                put(e, ve, tailIn, tailBz);
            } else {
                put(pin, vb, tailIn, tailBz);
            }
        }

        for (const RoamKey& k : before.keys)
            if (!touched[static_cast<int>(k.channel)]) rebuilt.push_back(k);
        trk.roam.keys = std::move(rebuilt);

        // Bounds Clip clips to the home box, which is right only for a layer
        // that never leaves it. One that a cue or Landing moves must float.
        bool moves = false;
        for (int i = 0; i < n; ++i) {
            const Rect& r = P[i].rect;
            if (L[i].on || r.x != H.rect.x || r.y != H.rect.y || r.w != H.rect.w || r.h != H.rect.h)
                moves = true;
        }
        // A layer that never moved under Clip floats too: nothing was being
        // clipped, and a free layer dragged later must not be cut at its old cell.
        const RoamParams& rb = trk.roam.base;
        const bool still = before.keys.empty() && before.base.offsetX == 0.0f && before.base.offsetY == 0.0f
            && before.base.scaleXEff() == 1.0f && before.base.scaleYEff() == 1.0f
            && before.base.rotationDeg == 0.0f;
        if ((moves || still) && rb.bounds == RoamBounds::Clip) {
            trk.roam.base.bounds = RoamBounds::Float;
            // Clip ignored the layer setting unless the track is parented; keep the order.
            if (trk.parentTrackId < 0) trk.roam.base.layer = RoamLayer::GridOrder;
        }

        FullscreenLayer fl;
        fl.trackId   = trackId;
        // A cell held its last frame through a gap like a Behind layer does.
        fl.placement = (!H.slot && H.front) ? FullscreenLayerPlacement::InFrontOfGrid
                                            : FullscreenLayerPlacement::BehindGrid;
        fl.opacity   = 1.0f;                                // now the Roam opacity
        fl.zOrder    = static_cast<int>(layers.size());
        if (H.boxed) {
            fl.hasBox = true;
            fl.boxX = H.rect.x;  fl.boxY = H.rect.y;  fl.boxW = H.rect.w;  fl.boxH = H.rect.h;
        }
        layers.push_back(std::move(fl));
        homeUnit[trackId] = { H.unitW, H.unitH };
    }

    // A Trail clone's added offset was in its source's cell unit.
    for (auto& [id, trk] : m_tracks) {
        if (!trk.isTrailClone()) continue;
        auto it = homeUnit.find(trk.cloneOf);
        if (it == homeUnit.end()) continue;
        trk.roam.base.offsetX *= it->second.first;
        trk.roam.base.offsetY *= it->second.second;
        for (RoamKey& k : trk.roam.keys) {
            if (k.channel == RoamChannel::OffsetX) k.value *= it->second.first;
            if (k.channel == RoamChannel::OffsetY) k.value *= it->second.second;
        }
    }

    // A transition that worked on the picture as a whole (pixelate, glitch,
    // blur, ...) becomes that effect on the master video channel: its Intensity
    // rises into the cue and falls after it, with the eases it had. Cues that
    // used the same effect with the same settings share one.
    std::vector<MasterFx> master = m_masterFx;
    for (int i = 1; i < n; ++i) {
        if (!W[i].tr || !masterFxTypeAllowed(W[i].tr->type)) continue;
        const SnapshotTransition& tr = *W[i].tr;
        MasterFx* fx = nullptr;
        for (MasterFx& m : master) {
            bool same = m.params.type == tr.type;
            for (const auto& f : masterfx_detail::kFloats) same = same && m.params.*(f.field) == tr.*(f.field);
            for (const auto& f : masterfx_detail::kInts)   same = same && m.params.*(f.field) == tr.*(f.field);
            if (same) { fx = &m; break; }
        }
        if (!fx) {
            master.emplace_back();
            fx = &master.back();
            fx->params.type = tr.type;
            for (const auto& f : masterfx_detail::kFloats) fx->params.*(f.field) = tr.*(f.field);
            for (const auto& f : masterfx_detail::kInts)   fx->params.*(f.field) = tr.*(f.field);
        }
        auto put = [&](int64_t tick, double v, Interp in, const BezierHandles& bz = {}) {
            FxKey k;
            for (FxKey& old : fx->keys) if (old.pos == static_cast<double>(tick)) { old.value = v; old.interp = in; old.bez = bz; return; }
            k.pos = static_cast<double>(tick);  k.value = v;  k.interp = in;  k.bez = bz;
            fx->keys.push_back(k);
        };
        const int64_t pin = states[i].tick, s = W[i].start, e = W[i].end;
        Interp inA, inB;
        BezierHandles bzA, bzB;
        easeOf(tr.startToPinEasing, inA, bzA);
        easeOf(tr.pinToEndEasing,   inB, bzB);
        if (s < pin) put(s, 0.0, inA, bzA);
        else         put(pin - 1, 0.0, Interp::Hold);
        if (e > pin) {
            put(pin, 1.0, inB, bzB);
            put(e, 0.0, Interp::Hold);
        } else {
            // No way out: it peaks on the tick before the cue and is gone at it.
            if (s < pin - 1) put(pin - 1, 1.0, Interp::Hold);
            put(pin, 0.0, Interp::Hold);
        }
    }
    setMasterFx(std::move(master));

    stats.layers    = static_cast<int>(layers.size());
    stats.cues      = static_cast<int>(m_gridCues.size());
    stats.snapshots = static_cast<int>(m_gridSnapshots.size());

    GridSnapshot only = *states[0].snap;        // keeps columns / rows / gap for Auto-arrange
    only.slots.clear();
    only.fullscreenLayers = std::move(layers);
    m_gridCues.clear();
    m_gridSnapshots.assign(1, only);
    m_activeSnapshotId   = only.id;
    m_defaultSnapshotId  = only.id;
    materializeActive();
    return stats;
}

void Timeline::setGridLayout(const GridLayout& layout) {
    m_gridLayout = layout;
    syncActiveToVector();
    std::cout << "[Timeline] Set GridLayout " << layout.columns << "x" << layout.rows
              << " slots=" << layout.slots.size()
              << " fsLayers=" << layout.fullscreenLayers.size()
              << " fps=" << layout.previewFps << "\n";
}

void Timeline::assignTrackToGrid(int trackId, int gridX, int gridY, int spanX, int spanY) {
    // Remove any existing slot for this track first (move semantics).
    m_gridLayout.slots.erase(
        std::remove_if(m_gridLayout.slots.begin(), m_gridLayout.slots.end(),
                       [trackId](const GridSlot& s) { return s.trackId == trackId; }),
        m_gridLayout.slots.end());

    GridSlot s;
    s.trackId = trackId;
    s.gridX   = gridX;
    s.gridY   = gridY;
    s.spanX   = spanX;
    s.spanY   = spanY;
    s.opacity = 1.0f;
    s.zOrder  = 0;
    m_gridLayout.slots.push_back(s);
    syncActiveToVector();
    std::cout << "[Timeline] Grid assign track " << trackId
              << " @ (" << gridX << "," << gridY << ") span "
              << spanX << "x" << spanY << "\n";
}

void Timeline::assignTrackToGridWithZOrder(int trackId, int gridX, int gridY,
                                            int spanX, int spanY, int zOrder) {
    // Same move semantics as assignTrackToGrid — drop any prior slot for the
    // same track, then insert the new one. The only difference is that
    // zOrder is supplied by the caller instead of hardcoded to 0.
    m_gridLayout.slots.erase(
        std::remove_if(m_gridLayout.slots.begin(), m_gridLayout.slots.end(),
                       [trackId](const GridSlot& s) { return s.trackId == trackId; }),
        m_gridLayout.slots.end());

    GridSlot s;
    s.trackId = trackId;
    s.gridX   = gridX;
    s.gridY   = gridY;
    s.spanX   = spanX;
    s.spanY   = spanY;
    s.opacity = 1.0f;
    s.zOrder  = zOrder;
    m_gridLayout.slots.push_back(s);
    syncActiveToVector();
    std::cout << "[Timeline] Grid assign track " << trackId
              << " @ (" << gridX << "," << gridY << ") span "
              << spanX << "x" << spanY << " zOrder " << zOrder << "\n";
}

void Timeline::removeTrackFromGrid(int trackId) {
    auto before = m_gridLayout.slots.size();
    m_gridLayout.slots.erase(
        std::remove_if(m_gridLayout.slots.begin(), m_gridLayout.slots.end(),
                       [trackId](const GridSlot& s) { return s.trackId == trackId; }),
        m_gridLayout.slots.end());
    syncActiveToVector();
    std::cout << "[Timeline] Grid remove track " << trackId
              << " (removed " << (before - m_gridLayout.slots.size()) << " slot(s))\n";
}

Timeline::PlacementKind Timeline::setPlacementZOrder(int trackId, int zOrder) {
    // Grid placement wins (a track is grid-slotted OR fullscreen, never both).
    for (auto& s : m_gridLayout.slots) {
        if (s.trackId == trackId) {
            s.zOrder = zOrder;
            syncActiveToVector();
            std::cout << "[Timeline] Set placement zOrder track " << trackId
                      << " (grid) = " << zOrder << "\n";
            return PlacementKind::Grid;
        }
    }
    bool touched = false;
    for (auto& fl : m_gridLayout.fullscreenLayers) {
        if (fl.trackId == trackId) { fl.zOrder = zOrder; touched = true; }
    }
    if (touched) {
        syncActiveToVector();
        std::cout << "[Timeline] Set placement zOrder track " << trackId
                  << " (fullscreen) = " << zOrder << "\n";
        return PlacementKind::Fullscreen;
    }
    return PlacementKind::None;
}

void Timeline::setFullscreenLayers(std::vector<FullscreenLayer> layers) {
    m_gridLayout.fullscreenLayers = std::move(layers);
    syncActiveToVector();
    std::cout << "[Timeline] Set fullscreen layers count="
              << m_gridLayout.fullscreenLayers.size() << "\n";
}

void Timeline::setMasterFx(std::vector<MasterFx> list) {
    std::set<int> taken;
    int next = 1;
    for (const MasterFx& fx : list) next = std::max(next, fx.id + 1);
    for (MasterFx& fx : list) {
        if (fx.id <= 0 || !taken.insert(fx.id).second) { fx.id = next++; taken.insert(fx.id); }
        compileMasterFx(fx);
    }
    m_masterFx = std::move(list);
}

void Timeline::removeFullscreenLayersForTrack(int trackId) {
    auto& v = m_gridLayout.fullscreenLayers;
    auto before = v.size();
    v.erase(std::remove_if(v.begin(), v.end(),
                [trackId](const FullscreenLayer& fl) { return fl.trackId == trackId; }),
            v.end());
    syncActiveToVector();
    std::cout << "[Timeline] Removed " << (before - v.size())
              << " fullscreen layer(s) for track " << trackId << "\n";
}

void Timeline::restoreFullscreenLayer(size_t index, const FullscreenLayer& layer) {
    auto& v = m_gridLayout.fullscreenLayers;
    if (index > v.size()) index = v.size();
    v.insert(v.begin() + static_cast<std::ptrdiff_t>(index), layer);
    syncActiveToVector();
}

void Timeline::setPreviewFps(int fps) {
    if (fps < 1)   fps = 1;
    if (fps > 120) fps = 120;
    m_gridLayout.previewFps = fps;
    std::cout << "[Timeline] Set preview FPS=" << fps << "\n";
}

void Timeline::setGlobalStretchMethod(int method) {
    m_globalStretchMethod = sanitizeProjectGlobalStretchMethod(method);
}

void Timeline::setMotionBlur(const MotionBlurSettings& m) {
    m_motionBlur.enabled         = m.enabled;
    m_motionBlur.shutterAngleDeg = MotionBlurSettings::sanitizeShutter(m.shutterAngleDeg);
}

// ─── Color Grade ──────────────────────────────────────────────────────────────

const ColorGrade* Timeline::getColorGrade(xleth::grade::Level level, int id) const {
    using xleth::grade::Level;
    switch (level) {
        case Level::Source: {
            const auto it = m_sources.find(id);
            return it != m_sources.end() ? &it->second.colorGrade : nullptr;
        }
        case Level::Clip: {
            const Clip* c = getClip(id);
            return c ? &c->colorGrade : nullptr;
        }
        case Level::Region: {
            const auto it = m_regions.find(id);
            return it != m_regions.end() ? &it->second.colorGrade : nullptr;
        }
        case Level::Layer: {
            const auto it = m_tracks.find(id);
            return it != m_tracks.end() ? &it->second.colorGrade : nullptr;
        }
        case Level::Master:
            return &m_masterColorGrade;
    }
    return nullptr;
}

bool Timeline::setColorGrade(xleth::grade::Level level, int id, const ColorGrade& gradeIn) {
    using xleth::grade::Level;
    ColorGrade grade = gradeIn;
    xleth::grade::sanitizeColorGrade(grade);
    switch (level) {
        case Level::Source: {
            const auto it = m_sources.find(id);
            if (it == m_sources.end()) return false;
            it->second.colorGrade = grade;
            return true;
        }
        case Level::Clip: {
            Clip* c = getClipMutable(id);
            if (!c) return false;
            c->colorGrade = grade;
            return true;
        }
        case Level::Region: {
            const auto it = m_regions.find(id);
            if (it == m_regions.end()) return false;
            it->second.colorGrade = grade;
            return true;
        }
        case Level::Layer: {
            const auto it = m_tracks.find(id);
            if (it == m_tracks.end()) return false;
            it->second.colorGrade = grade;
            return true;
        }
        case Level::Master:
            m_masterColorGrade = grade;
            return true;
    }
    return false;
}

// ─── Restore (undo/redo) ──────────────────────────────────────────────────────

bool Timeline::restoreClip(const Clip& clip) {
    Clip normalized = clip;
    normalizeClipFadePercents(normalized);
    m_clips[normalized.id] = normalized;
    m_clipTopologyGeneration.fetch_add(1, std::memory_order_relaxed);
    if (normalized.id >= m_nextId) m_nextId = normalized.id + 1;
    if (!inBulkEdit()) {
        std::cout << "[Timeline] Restored clip id=" << clip.id
                  << " trackId=" << clip.trackId
                  << " regionId=" << clip.regionId
                  << " position=" << clip.position.ticks << "\n";
    }
    // Same contract as addClip: undo/redo must re-queue the render cache, or
    // a redone paste leaves the clip present but with stale/absent cache slot.
    if (m_clipCacheInvalidator) {
        m_clipCacheInvalidator(clip.id, "restoreClip");
    }
#ifdef XLETH_DEBUG
    if (!inBulkEdit()) {
        fprintf(stderr,
            "[CacheQueue] restoreClip clip=%d enqueued "
            "(stretch=%.3f reversed=%d pitch=%d cents=%d)\n",
            clip.id, clip.stretchRatio, clip.reversed ? 1 : 0,
            clip.pitchOffset, clip.pitchOffsetCents);
        fflush(stderr);
    }
#endif
    return true;
}

bool Timeline::restoreTrack(const TrackInfo& track) {
    m_tracks[track.id] = track;
    bool represented = false;
    for (const auto& item : m_trackRootOrder) {
        if (item.kind == TrackLayoutItem::Kind::Track && item.id == track.id) {
            represented = true;
            break;
        }
    }
    if (!represented) {
        for (const auto& [folderId, folder] : m_trackFolders) {
            if (std::find(folder.trackIds.begin(), folder.trackIds.end(), track.id)
                != folder.trackIds.end()) {
                represented = true;
                break;
            }
        }
    }
    if (!represented)
        m_trackRootOrder.push_back({TrackLayoutItem::Kind::Track, track.id});
    syncTrackOrdersFromLayout();
    if (track.id >= m_nextId) m_nextId = track.id + 1;
    std::cout << "[Timeline] Restored track id=" << track.id
              << " name=\"" << track.name << "\"\n";
    return true;
}

bool Timeline::restoreRegion(const SampleRegion& region) {
    m_regions[region.id] = region;
    if (region.id >= m_nextId) m_nextId = region.id + 1;
    std::cout << "[Timeline] Restored region id=" << region.id
              << " name=\"" << region.name << "\"\n";
    return true;
}

bool Timeline::restorePattern(const Pattern& pattern) {
    m_patterns[pattern.id] = pattern;
    if (pattern.id >= m_nextId) m_nextId = pattern.id + 1;
    std::cout << "[Timeline] Restored pattern id=" << pattern.id
              << " name=\"" << pattern.name << "\""
              << " notes=" << pattern.notes.size() << "\n";
    return true;
}

bool Timeline::restorePatternBlock(const PatternBlock& block) {
    // Projects saved before addPatternBlock enforced this invariant can carry
    // stacked duplicates on disk, so the load path has to heal them too --
    // otherwise the guard above only stops NEW duplicates while an already
    // affected project keeps double-triggering on every open. Dropping the
    // later id is safe: the blocks are identical in {track, pattern, position},
    // and duration/offset/loop are re-read from the survivor.
    if (const int dupId = findDuplicatePatternBlockId(m_patternBlocks, block);
        dupId >= 0) {
        std::cout << "[Timeline] restorePatternBlock: dropped duplicate id="
                  << block.id << " (already present as id=" << dupId
                  << ", trackId=" << block.trackId
                  << " patternId=" << block.patternId
                  << " position=" << block.position.ticks << ")\n";
        if (block.id >= m_nextId) m_nextId = block.id + 1;
        return true;
    }

    m_patternBlocks[block.id] = block;
    if (block.id >= m_nextId) m_nextId = block.id + 1;
    std::cout << "[Timeline] Restored patternBlock id=" << block.id
              << " trackId=" << block.trackId
              << " patternId=" << block.patternId << "\n";
    return true;
}

bool Timeline::restoreNoteInPattern(int patternId, const PatternNote& note) {
    auto it = m_patterns.find(patternId);
    if (it == m_patterns.end()) {
        std::cout << "[Timeline] ERROR restoreNoteInPattern: patternId="
                  << patternId << " not found\n";
        return false;
    }
    // Keep nextNoteId ahead of any restored note's id.
    if (note.id >= it->second.nextNoteId) it->second.nextNoteId = note.id + 1;
    it->second.notes.push_back(note);
    std::cout << "[Timeline] Restored note id=" << note.id
              << " in pattern=" << patternId << "\n";
    recalcPatternLength(patternId);
    return true;
}

// ─── Automation clips (Phase A) ───────────────────────────────────────────────
//
// The model layer. Validation and invariant enforcement live HERE, not in the
// commands, so a future command type cannot bypass them:
//   • same-lane overlap is rejected by addAutomationClip / moveAutomationClip /
//     resizeAutomationClip*;
//   • point lists stay sorted ascending by tick through the xleth::automation
//     helpers (model/AutomationEnvelope.h);
//   • removing a lane cascades to its clips but never to a shared envelope.

int Timeline::addAutomationLane(AutomationLane lane) {
    if (lane.ownerTrackId != -1 && m_tracks.find(lane.ownerTrackId) == m_tracks.end()) {
        std::cout << "[Timeline] ERROR addAutomationLane: ownerTrackId="
                  << lane.ownerTrackId << " not found\n";
        return -1;
    }
    if (lane.index < 0) {
        // Append: one past the owner's current last lane.
        int maxIndex = -1;
        for (const auto& [id, l] : m_automationLanes)
            if (l.ownerTrackId == lane.ownerTrackId) maxIndex = std::max(maxIndex, l.index);
        lane.index = maxIndex + 1;
    }
    lane.id = getNextId();
    m_automationLanes[lane.id] = lane;
    if (!inBulkEdit())
        std::cout << "[Timeline] Added automationLane id=" << lane.id
                  << " owner=" << lane.ownerTrackId << " index=" << lane.index << "\n";
    return lane.id;
}

const AutomationLane* Timeline::getAutomationLane(int id) const {
    auto it = m_automationLanes.find(id);
    return it == m_automationLanes.end() ? nullptr : &it->second;
}

std::vector<const AutomationLane*> Timeline::getAllAutomationLanes() const {
    std::vector<const AutomationLane*> out;
    out.reserve(m_automationLanes.size());
    for (const auto& [id, l] : m_automationLanes) out.push_back(&l);
    return out;
}

std::vector<const AutomationLane*> Timeline::getAutomationLanesForOwner(int ownerTrackId) const {
    std::vector<const AutomationLane*> out;
    for (const auto& [id, l] : m_automationLanes)
        if (l.ownerTrackId == ownerTrackId) out.push_back(&l);
    std::sort(out.begin(), out.end(), [](const AutomationLane* a, const AutomationLane* b) {
        return a->index != b->index ? a->index < b->index : a->id < b->id;
    });
    return out;
}

bool Timeline::removeAutomationLane(int id) {
    auto it = m_automationLanes.find(id);
    if (it == m_automationLanes.end()) return false;

    // Cascade to the lane's clips. Envelopes are deliberately NOT touched: a
    // sibling clip on another lane may still share one, and an orphaned
    // envelope costs a few bytes while a wrongly-deleted one loses user data.
    for (auto cit = m_automationClips.begin(); cit != m_automationClips.end();) {
        if (cit->second.laneId == id) cit = m_automationClips.erase(cit);
        else                          ++cit;
    }
    m_automationLanes.erase(it);
    if (!inBulkEdit())
        std::cout << "[Timeline] Removed automationLane id=" << id << " (clips cascaded)\n";
    return true;
}

bool Timeline::restoreAutomationLane(const AutomationLane& lane) {
    if (m_automationLanes.count(lane.id)) return false;
    m_automationLanes[lane.id] = lane;
    if (lane.id >= m_nextId) m_nextId = lane.id + 1;
    return true;
}

bool Timeline::setAutomationLaneIndex(int id, int index) {
    auto it = m_automationLanes.find(id);
    if (it == m_automationLanes.end()) return false;
    it->second.index = std::max(0, index);
    return true;
}

// ── Envelopes ────────────────────────────────────────────────────────────────

int Timeline::addAutomationEnvelope(AutomationEnvelope envelope) {
    if (!envelope.binding.valid()) {
        std::cout << "[Timeline] ERROR addAutomationEnvelope: invalid binding\n";
        return -1;
    }
    xleth::automation::normalizePoints(envelope.points);
    const int id = getNextId();
    envelope.id = id;
    m_automationEnvelopes[id] = std::move(envelope);
    if (!inBulkEdit())
        std::cout << "[Timeline] Added automationEnvelope id=" << id << "\n";
    return id;
}

const AutomationEnvelope* Timeline::getAutomationEnvelope(int id) const {
    auto it = m_automationEnvelopes.find(id);
    return it == m_automationEnvelopes.end() ? nullptr : &it->second;
}

AutomationEnvelope* Timeline::getAutomationEnvelopeMutable(int id) {
    auto it = m_automationEnvelopes.find(id);
    return it == m_automationEnvelopes.end() ? nullptr : &it->second;
}

std::vector<const AutomationEnvelope*> Timeline::getAllAutomationEnvelopes() const {
    std::vector<const AutomationEnvelope*> out;
    out.reserve(m_automationEnvelopes.size());
    for (const auto& [id, e] : m_automationEnvelopes) out.push_back(&e);
    return out;
}

bool Timeline::removeAutomationEnvelope(int id) {
    return m_automationEnvelopes.erase(id) > 0;
}

bool Timeline::restoreAutomationEnvelope(const AutomationEnvelope& envelope) {
    if (m_automationEnvelopes.count(envelope.id)) return false;
    m_automationEnvelopes[envelope.id] = envelope;
    xleth::automation::normalizePoints(m_automationEnvelopes[envelope.id].points);
    if (envelope.id >= m_nextId) m_nextId = envelope.id + 1;
    return true;
}

bool Timeline::setAutomationEnvelopePoints(int envelopeId, std::vector<AutomationPoint> points) {
    auto it = m_automationEnvelopes.find(envelopeId);
    if (it == m_automationEnvelopes.end()) return false;
    xleth::automation::normalizePoints(points);
    it->second.points = std::move(points);
    return true;
}

// ── Clips ────────────────────────────────────────────────────────────────────

bool Timeline::automationClipOverlaps(int laneId, TickTime position, TickTime duration,
                                      int ignoreClipId) const {
    const int64_t s = position.ticks;
    const int64_t e = position.ticks + duration.ticks;
    if (e <= s) return false;   // zero/negative length occupies nothing
    for (const auto& [id, c] : m_automationClips) {
        if (id == ignoreClipId)   continue;
        if (c.laneId != laneId)   continue;
        const int64_t cs = c.position.ticks;
        const int64_t ce = c.position.ticks + c.duration.ticks;
        if (ce <= cs) continue;
        if (s < ce && cs < e) return true;   // half-open intervals intersect
    }
    return false;
}

int Timeline::addAutomationClip(AutomationClip clip) {
    if (m_automationLanes.find(clip.laneId) == m_automationLanes.end()) {
        std::cout << "[Timeline] ERROR addAutomationClip: laneId="
                  << clip.laneId << " not found\n";
        return -1;
    }
    if (m_automationEnvelopes.find(clip.envelopeId) == m_automationEnvelopes.end()) {
        std::cout << "[Timeline] ERROR addAutomationClip: envelopeId="
                  << clip.envelopeId << " not found\n";
        return -1;
    }
    if (clip.duration.ticks <= 0) {
        std::cout << "[Timeline] ERROR addAutomationClip: non-positive duration="
                  << clip.duration.ticks << "\n";
        return -1;
    }
    if (automationClipOverlaps(clip.laneId, clip.position, clip.duration)) {
        std::cout << "[Timeline] addAutomationClip: rejected same-lane overlap on laneId="
                  << clip.laneId << " at position=" << clip.position.ticks << "\n";
        return -1;
    }

    clip.id = getNextId();
    m_automationClips[clip.id] = clip;
    if (!inBulkEdit())
        std::cout << "[Timeline] Added automationClip id=" << clip.id
                  << " laneId=" << clip.laneId << " envelopeId=" << clip.envelopeId
                  << " pos=" << clip.position.ticks << " dur=" << clip.duration.ticks << "\n";
    return clip.id;
}

const AutomationClip* Timeline::getAutomationClip(int id) const {
    auto it = m_automationClips.find(id);
    return it == m_automationClips.end() ? nullptr : &it->second;
}

std::vector<const AutomationClip*> Timeline::getAllAutomationClips() const {
    std::vector<const AutomationClip*> out;
    out.reserve(m_automationClips.size());
    for (const auto& [id, c] : m_automationClips) out.push_back(&c);
    return out;
}

std::vector<const AutomationClip*> Timeline::getAutomationClipsOnLane(int laneId) const {
    std::vector<const AutomationClip*> out;
    for (const auto& [id, c] : m_automationClips)
        if (c.laneId == laneId) out.push_back(&c);
    std::sort(out.begin(), out.end(), [](const AutomationClip* a, const AutomationClip* b) {
        return a->position.ticks < b->position.ticks;
    });
    return out;
}

bool Timeline::removeAutomationClip(int id) {
    return m_automationClips.erase(id) > 0;
}

bool Timeline::restoreAutomationClip(const AutomationClip& clip) {
    if (m_automationClips.count(clip.id)) return false;
    m_automationClips[clip.id] = clip;
    if (clip.id >= m_nextId) m_nextId = clip.id + 1;
    return true;
}

bool Timeline::moveAutomationClip(int id, int newLaneId, TickTime newPosition) {
    auto it = m_automationClips.find(id);
    if (it == m_automationClips.end()) return false;
    if (m_automationLanes.find(newLaneId) == m_automationLanes.end()) {
        std::cout << "[Timeline] ERROR moveAutomationClip: laneId=" << newLaneId << " not found\n";
        return false;
    }
    if (newPosition.ticks < 0) newPosition.ticks = 0;
    if (automationClipOverlaps(newLaneId, newPosition, it->second.duration, id)) {
        std::cout << "[Timeline] moveAutomationClip: rejected same-lane overlap (clip id="
                  << id << " -> laneId=" << newLaneId << " pos=" << newPosition.ticks << ")\n";
        return false;
    }
    it->second.laneId   = newLaneId;
    it->second.position = newPosition;
    return true;
}

bool Timeline::resizeAutomationClip(int id, TickTime newDuration) {
    auto it = m_automationClips.find(id);
    if (it == m_automationClips.end()) return false;
    if (newDuration.ticks <= 0) return false;
    if (automationClipOverlaps(it->second.laneId, it->second.position, newDuration, id)) {
        std::cout << "[Timeline] resizeAutomationClip: rejected same-lane overlap (clip id="
                  << id << " dur=" << newDuration.ticks << ")\n";
        return false;
    }
    it->second.duration = newDuration;
    return true;
}

bool Timeline::resizeAutomationClipLeft(int id, TickTime newPosition,
                                        TickTime newDuration, TickTime newOffset) {
    auto it = m_automationClips.find(id);
    if (it == m_automationClips.end()) return false;
    if (newDuration.ticks <= 0) return false;
    if (newPosition.ticks < 0)  return false;
    if (automationClipOverlaps(it->second.laneId, newPosition, newDuration, id)) {
        std::cout << "[Timeline] resizeAutomationClipLeft: rejected same-lane overlap (clip id="
                  << id << ")\n";
        return false;
    }
    it->second.position = newPosition;
    it->second.duration = newDuration;
    it->second.offset   = newOffset;
    return true;
}

int Timeline::makeAutomationClipUnique(int id) {
    auto it = m_automationClips.find(id);
    if (it == m_automationClips.end()) return -1;
    auto eit = m_automationEnvelopes.find(it->second.envelopeId);
    if (eit == m_automationEnvelopes.end()) return -1;

    AutomationEnvelope copy = eit->second;
    copy.id = getNextId();
    m_automationEnvelopes[copy.id] = copy;
    it->second.envelopeId = copy.id;
    if (!inBulkEdit())
        std::cout << "[Timeline] makeAutomationClipUnique clip=" << id
                  << " envelope " << eit->first << " -> " << copy.id << "\n";
    return copy.id;
}

// ── Points ───────────────────────────────────────────────────────────────────

bool Timeline::addAutomationPoint(int envelopeId, AutomationPoint point) {
    auto it = m_automationEnvelopes.find(envelopeId);
    if (it == m_automationEnvelopes.end()) return false;
    xleth::automation::insertPoint(it->second.points, point);
    return true;
}

bool Timeline::removeAutomationPoint(int envelopeId, int pointIndex) {
    auto it = m_automationEnvelopes.find(envelopeId);
    if (it == m_automationEnvelopes.end() || pointIndex < 0) return false;
    return xleth::automation::removePoint(it->second.points,
                                          static_cast<std::size_t>(pointIndex));
}

bool Timeline::moveAutomationPoint(int envelopeId, int pointIndex,
                                   TickTime newTick, double newValue) {
    auto it = m_automationEnvelopes.find(envelopeId);
    if (it == m_automationEnvelopes.end() || pointIndex < 0) return false;
    const std::size_t landed = xleth::automation::movePoint(
        it->second.points, static_cast<std::size_t>(pointIndex), newTick.ticks, newValue);
    return landed != static_cast<std::size_t>(-1);
}

bool Timeline::setAutomationPointCurve(int envelopeId, int pointIndex,
                                       AutomationCurveType curveType, double tension) {
    auto it = m_automationEnvelopes.find(envelopeId);
    if (it == m_automationEnvelopes.end() || pointIndex < 0) return false;
    return xleth::automation::setPointCurve(it->second.points,
                                            static_cast<std::size_t>(pointIndex),
                                            curveType, tension);
}

// ── Deletion-contract queries ────────────────────────────────────────────────

std::vector<const AutomationClip*> Timeline::getAutomationClipsForEffectInstance(
    int ownerTrackId, const std::string& effectInstanceId) const {
    std::vector<const AutomationClip*> out;
    if (effectInstanceId.empty()) return out;
    for (const auto& [id, c] : m_automationClips) {
        auto eit = m_automationEnvelopes.find(c.envelopeId);
        if (eit == m_automationEnvelopes.end()) continue;
        const auto& b = eit->second.binding;
        if (b.ownerTrackId == ownerTrackId && b.effectInstanceId == effectInstanceId)
            out.push_back(&c);
    }
    std::sort(out.begin(), out.end(), [](const AutomationClip* a, const AutomationClip* b) {
        return a->id < b->id;
    });
    return out;
}

std::vector<int> Timeline::getAutomationEnvelopeIdsForEffectInstance(
    int ownerTrackId, const std::string& effectInstanceId) const {
    std::vector<int> out;
    if (effectInstanceId.empty()) return out;
    for (const auto& [id, e] : m_automationEnvelopes)
        if (e.binding.ownerTrackId == ownerTrackId && e.binding.effectInstanceId == effectInstanceId)
            out.push_back(id);
    return out;   // std::map iteration is already ascending and deduplicated by id
}

// ── Base values ──────────────────────────────────────────────────────────────

double Timeline::getAutomationBaseValue(const AutomationBinding& binding, bool* found) const {
    auto it = m_automationBaseValues.find(binding);
    if (it == m_automationBaseValues.end()) {
        if (found) *found = false;
        return 0.0;
    }
    if (found) *found = true;
    return it->second;
}

void Timeline::setAutomationBaseValue(const AutomationBinding& binding, double value) {
    if (!binding.valid()) return;
    if (!std::isfinite(value)) value = 0.0;
    m_automationBaseValues[binding] = std::clamp(value, 0.0, 1.0);
}

bool Timeline::clearAutomationBaseValue(const AutomationBinding& binding) {
    return m_automationBaseValues.erase(binding) > 0;
}

// ─── Serialization ────────────────────────────────────────────────────────────

nlohmann::json Timeline::toJSON() const {
    nlohmann::json j;
    j["projectFileVersion"] = kProjectFileVersion;
    j["bpm"]           = m_bpm;
    j["sampleRate"]    = m_sampleRate;
    j["timeSigNum"]    = m_timeSigNum;
    j["timeSigDen"]    = m_timeSigDen;
    j["declickMs"]     = m_declickMs;
    j["globalStretchMethod"] = m_globalStretchMethod;
    j["motionBlur"]    = motionBlurToJson(m_motionBlur);
    // Master Color Grade. Written only when it is not the default.
    if (!m_masterColorGrade.isDefault())
        j["masterColorGrade"] = xleth::grade::colorGradeToJson(m_masterColorGrade);
    // Master video channel. Written only when it has effects.
    if (!m_masterFx.empty()) j["masterFx"] = masterFxToJson(m_masterFx);
    j["tempoLocked"]   = m_tempoLocked;
    j["nextId"]        = m_nextId;

    j["sources"] = nlohmann::json::array();
    for (const auto& [id, src] : m_sources) {
        nlohmann::json s;
        sourceToJson(s, src);
        j["sources"].push_back(s);
    }

    j["regions"] = nlohmann::json::array();
    for (const auto& [id, r] : m_regions) {
        nlohmann::json rj = r;  // ADL calls to_json(j, const SampleRegion&)
        j["regions"].push_back(rj);
    }

    j["tracks"] = nlohmann::json::array();
    for (const auto& [id, t] : m_tracks) {
        nlohmann::json tj = t;  // ADL calls to_json(j, const TrackInfo&)
        j["tracks"].push_back(tj);
    }

    const TrackLayout trackLayout = getTrackLayout();
    nlohmann::json layoutJson;
    layoutJson["rootOrder"] = nlohmann::json::array();
    for (const auto& item : trackLayout.rootOrder) {
        layoutJson["rootOrder"].push_back({
            {"kind", item.kind == TrackLayoutItem::Kind::Folder ? "folder" : "track"},
            {"id", item.id},
        });
    }
    layoutJson["folders"] = nlohmann::json::array();
    for (const auto& folder : trackLayout.folders) {
        layoutJson["folders"].push_back({
            {"id", folder.id},
            {"name", folder.name},
            {"collapsed", folder.collapsed},
            {"trackIds", folder.trackIds},
        });
    }
    j["trackLayout"] = std::move(layoutJson);

    j["clips"] = nlohmann::json::array();
    for (const auto& [id, c] : m_clips) {
        nlohmann::json cj = c;  // ADL calls to_json(j, const Clip&)
        j["clips"].push_back(cj);
    }

    j["patterns"] = nlohmann::json::array();
    for (const auto& [id, p] : m_patterns) {
        nlohmann::json pj = p;  // ADL calls to_json(j, const Pattern&)
        j["patterns"].push_back(pj);
    }

    j["patternBlocks"] = nlohmann::json::array();
    for (const auto& [id, b] : m_patternBlocks) {
        nlohmann::json bj = b;  // ADL calls to_json(j, const PatternBlock&)
        j["patternBlocks"].push_back(bj);
    }

    // ── Automation clips ─────────────────────────────────────────────────────
    // Three flat arrays, always written (empty arrays cost 2 bytes each and keep
    // the reader from having to distinguish "absent" from "none"). Envelopes use
    // the paramtrack-style compact shape: `points` omitted when empty, `c`/`n`
    // omitted at their defaults. Base values are keyed by binding, not by
    // envelope, so two lanes on one parameter persist one manual value.
    j["automationLanes"] = nlohmann::json::array();
    for (const auto& [id, l] : m_automationLanes)
        j["automationLanes"].push_back(automationLaneToJson(l));

    j["automationClips"] = nlohmann::json::array();
    for (const auto& [id, c] : m_automationClips)
        j["automationClips"].push_back(automationClipToJson(c));

    j["automationEnvelopes"] = nlohmann::json::array();
    for (const auto& [id, e] : m_automationEnvelopes)
        j["automationEnvelopes"].push_back(automationEnvelopeToJson(e));

    j["automationBaseValues"] = nlohmann::json::array();
    for (const auto& [binding, value] : m_automationBaseValues)
        j["automationBaseValues"].push_back(automationBaseValueToJson(binding, value));

    // ── Grid layout — snapshot container ──────────────────────────────────────
    // The persisted `gridLayout` is a snapshot container, not the flat GridLayout:
    //   • GLOBAL fields (canvas*, previewFps) stay at the container top level;
    //   • the arrangement (columns/rows/gapScale/slots/fullscreenLayers) is nested
    //     inside snapshots[] for every live snapshot,
    //     from the live authoritative vector (N entries supported);
    //   • activeSnapshotId names the active entry; cues[] is reserved (empty now).
    // The flat GridLayout is recovered on load by applyGridSnapshot() (see
    // fromJSON), so this shape change is invisible to every runtime consumer.
    // Legacy loaders that expect the old flat shape are gone (the engine owns
    // project.json); readers of THIS build detect the container via `snapshots`.
    nlohmann::json gl;
    // gridLayoutVersion: 3 == fine-grid coords + unified fullscreenLayers. The
    // snapshot container is detected structurally (presence of `snapshots`), so
    // no version bump is required; v<2 slot-coordinate migration still keys off
    // this value on the legacy flat path in fromJSON.
    gl["gridLayoutVersion"] = kGridLayoutVersionFineUnits;
    // GLOBAL project video canvas + preview/frame rate — one per project, never
    // per-snapshot. Absent fields default on load for old projects.
    gl["canvasWidth"]        = m_gridLayout.canvasWidth;
    gl["canvasHeight"]       = m_gridLayout.canvasHeight;
    gl["canvasAspectRatio"]  = m_gridLayout.canvasAspectRatio;
    gl["previewFps"]         = m_gridLayout.previewFps;
    gl["activeSnapshotId"]   = m_activeSnapshotId;
    // Default ("Base") snapshot id — the render-path fallback before the first
    // cue. Persisted explicitly so it is stable across edits (not index 0).
    gl["defaultSnapshotId"]  = m_defaultSnapshotId;

    // Serialize every live snapshot; the flat active layout is only a cache.
    gl["snapshots"] = nlohmann::json::array();
    for (const auto& active : m_gridSnapshots) {

    nlohmann::json snapJson;
    snapJson["id"]       = active.id;
    snapJson["name"]     = active.name;
    snapJson["columns"]  = active.columns;
    snapJson["rows"]     = active.rows;
    snapJson["gapScale"] = active.gapScale;
    snapJson["fullscreenLayers"] = nlohmann::json::array();
    for (const auto& fl : active.fullscreenLayers) {
        nlohmann::json flj;
        flj["trackId"]   = fl.trackId;
        flj["placement"] = (fl.placement == FullscreenLayerPlacement::BehindGrid)
                              ? "behind" : "front";
        flj["opacity"]   = fl.opacity;
        // zOrder: the global compositing key. New readers use it verbatim so a
        // project that interleaves a fullscreen layer between grid cells round-
        // trips exactly. Its absence is what triggers load-time canonicalization.
        flj["zOrder"]    = fl.zOrder;
        // Free layer box; absent = the whole canvas (every older project).
        if (fl.hasBox) flj["box"] = { fl.boxX, fl.boxY, fl.boxW, fl.boxH };
        // Reserved keyframe seam — empty today; round-tripped for forward compat.
        flj["eventActions"] = fl.eventActions;
        snapJson["fullscreenLayers"].push_back(flj);
    }
    snapJson["slots"] = nlohmann::json::array();
    for (const auto& s : active.slots) {
        nlohmann::json sj;
        sj["trackId"] = s.trackId;
        sj["gridX"]   = s.gridX;
        sj["gridY"]   = s.gridY;
        sj["spanX"]   = s.spanX;
        sj["spanY"]   = s.spanY;
        sj["opacity"] = s.opacity;
        sj["zOrder"]  = s.zOrder;
        // Reserved keyframe seam — empty today; round-tripped for forward compat.
        sj["eventActions"] = s.eventActions;
        snapJson["slots"].push_back(sj);
    }

        gl["snapshots"].push_back(std::move(snapJson));
    }
    // Typed snapshot cue list (time-based render automation). Serialized as an
    // array of { tick, snapshotId }; empty when the project has no cues. A cue's
    // boundary animation is written ADDITIVELY as a `transition` object and ONLY
    // when enabled — a hard cut omits the key entirely, so pre-transition
    // projects round-trip byte-for-byte and forward-load unchanged.
    gl["cues"] = nlohmann::json::array();
    for (const auto& cue : m_gridCues) {
        nlohmann::json cj;
        cj["tick"]       = cue.tick.ticks;
        cj["snapshotId"] = cue.snapshotId;
        if (cue.transition.enabled) {
            nlohmann::json tj;
            tj["enabled"]          = cue.transition.enabled;
            tj["startOffsetTicks"] = cue.transition.startOffsetTicks;
            tj["endOffsetTicks"]   = cue.transition.endOffsetTicks;
            tj["type"]             = snapshotTransitionTypeToString(cue.transition.type);
            tj["geomAngleDeg"]     = cue.transition.geomAngleDeg;
            if (cue.transition.edgeSoftness != SnapshotTransition::kDefaultEdgeSoftness)
                tj["edgeSoftness"] = cue.transition.edgeSoftness;
            if (cue.transition.zoomAmount != SnapshotTransition::kDefaultZoomAmount)
                tj["zoomAmount"] = cue.transition.zoomAmount;
            if (cue.transition.dissolveGrainPx != SnapshotTransition::kDefaultDissolveGrainPx)
                tj["dissolveGrainPx"] = cue.transition.dissolveGrainPx;
            if (cue.transition.radialOriginX != SnapshotTransition::kDefaultRadialOriginX)
                tj["radialOriginX"] = cue.transition.radialOriginX;
            if (cue.transition.radialOriginY != SnapshotTransition::kDefaultRadialOriginY)
                tj["radialOriginY"] = cue.transition.radialOriginY;
            if (cue.transition.pixelateMaxBlockPx != SnapshotTransition::kDefaultPixelateMaxBlockPx)
                tj["pixelateMaxBlockPx"] = cue.transition.pixelateMaxBlockPx;
            if (cue.transition.glitchIntensity != SnapshotTransition::kDefaultGlitchIntensity)
                tj["glitchIntensity"] = cue.transition.glitchIntensity;
            if (cue.transition.glitchBlockPx != SnapshotTransition::kDefaultGlitchBlockPx)
                tj["glitchBlockPx"] = cue.transition.glitchBlockPx;
            if (cue.transition.blurRadiusPx != SnapshotTransition::kDefaultBlurRadiusPx)
                tj["blurRadiusPx"] = cue.transition.blurRadiusPx;
            if (cue.transition.displacementAmount != SnapshotTransition::kDefaultDisplacementAmount)
                tj["displacementAmount"] = cue.transition.displacementAmount;
            if (cue.transition.displacementScale != SnapshotTransition::kDefaultDisplacementScale)
                tj["displacementScale"] = cue.transition.displacementScale;
            if (cue.transition.effectSeed != SnapshotTransition::kDefaultEffectSeed)
                tj["effectSeed"] = cue.transition.effectSeed;
            if (!cue.transition.startToPinEasing.isLinear()
                || !cue.transition.pinToEndEasing.isLinear()) {
                const auto curveJson = [](const SnapshotTransitionEasingCurve& curve) {
                    return nlohmann::json{
                        {"x1", curve.x1}, {"y1", curve.y1},
                        {"x2", curve.x2}, {"y2", curve.y2},
                    };
                };
                tj["easing"] = {
                    {"startToPin", curveJson(cue.transition.startToPinEasing)},
                    {"pinToEnd", curveJson(cue.transition.pinToEndEasing)},
                };
            }
            cj["transition"] = std::move(tj);
        }
        // Landings: written ADDITIVELY and ONLY when the cue has some, so a
        // project without landings serializes byte-identically to before.
        if (!cue.landings.empty()) {
            nlohmann::json lj = nlohmann::json::array();
            for (const TrackLanding& l : cue.landings) {
                lj.push_back({
                    {"trackId",      l.trackId},
                    {"leadInTicks",  l.leadInTicks},
                    {"from",         trackLandingFromToString(l.from)},
                    {"edgeAngleDeg", l.edgeAngleDeg},
                    {"custom", {
                        {"x", l.customX}, {"y", l.customY},
                        {"w", l.customW}, {"h", l.customH},
                    }},
                    {"fromOpacity",  l.fromOpacity},
                    {"easing", {
                        {"x1", l.easing.x1}, {"y1", l.easing.y1},
                        {"x2", l.easing.x2}, {"y2", l.easing.y2},
                    }},
                });
            }
            cj["landings"] = std::move(lj);
        }
        gl["cues"].push_back(std::move(cj));
    }
    j["gridLayout"] = gl;

    // Loop / render region (single global). renderScoped is derived, never
    // serialized. tail* / renderOrigin are inert Phase-1 fields persisted for
    // forward compatibility.
    nlohmann::json lr;
    lr["startTick"]       = m_loopRegion.startTick;
    lr["endTick"]         = m_loopRegion.endTick;
    lr["loopEnabled"]     = m_loopRegion.loopEnabled;
    lr["renderOrigin"]    = loopRenderOriginToString(m_loopRegion.renderOrigin);
    lr["tailMode"]        = loopTailModeToString(m_loopRegion.tailMode);
    lr["tailThresholdDb"] = m_loopRegion.tailThresholdDb;
    lr["tailMaxSeconds"]  = m_loopRegion.tailMaxSeconds;
    j["loopRegion"] = lr;

    std::cout << "[Timeline] Serialized: "
              << m_sources.size()       << " sources, "
              << m_regions.size()       << " regions, "
              << m_tracks.size()        << " tracks, "
              << m_clips.size()         << " clips, "
              << m_patterns.size()      << " patterns, "
              << m_patternBlocks.size() << " patternBlocks\n";
    return j;
}

bool Timeline::fromJSON(const nlohmann::json& j) {
    try {
        const int fileVersion = j.value("projectFileVersion", 1);
        if (fileVersion < kProjectFileVersion) {
            std::cout << "[Timeline] Loading project file v" << fileVersion
                      << " (current=" << kProjectFileVersion
                      << "); legacy fields will be migrated on save.\n";
        }
        j.at("bpm").get_to(m_bpm);
        j.at("sampleRate").get_to(m_sampleRate);
        j.at("timeSigNum").get_to(m_timeSigNum);
        j.at("timeSigDen").get_to(m_timeSigDen);
        j.at("nextId").get_to(m_nextId);
        if (j.contains("declickMs"))
            j.at("declickMs").get_to(m_declickMs);
        else
            m_declickMs = 0.0; // old project: default disabled (backward-compat)
        if (j.contains("tempoLocked"))
            j.at("tempoLocked").get_to(m_tempoLocked);
        else
            m_tempoLocked = true; // old project: default on (preserves prior behavior)
        setGlobalStretchMethod(j.value("globalStretchMethod",
            static_cast<int>(StretchMethod::PSOLA)));
        // Missing (every project before motion blur) = off.
        m_motionBlur = j.contains("motionBlur")
            ? motionBlurFromJson(j.at("motionBlur")) : MotionBlurSettings{};
        // Missing (every project before Color Grade) = neutral.
        m_masterColorGrade = j.contains("masterColorGrade")
            ? xleth::grade::colorGradeFromJson(j.at("masterColorGrade")) : ColorGrade{};
        // Missing (every project before the master video channel) = none.
        setMasterFx(j.contains("masterFx") ? masterFxFromJson(j.at("masterFx")) : std::vector<MasterFx>{});

        m_sources.clear();
        for (const auto& s : j.at("sources")) {
            SourceMedia src;
            sourceFromJson(s, src);
            m_sources[src.id] = src;
        }

        m_regions.clear();
        for (const auto& r : j.at("regions")) {
            SampleRegion region = r.get<SampleRegion>();  // ADL from_json
            m_regions[region.id] = region;
        }

        m_tracks.clear();
        m_trackFolders.clear();
        m_trackRootOrder.clear();
        // Remember which tracks had an explicit videoHoldLastFrame key in the
        // saved file (true OR false) so the BehindGrid migration default below
        // never clobbers a value the user actually saved.
        std::unordered_map<int, bool> explicitHoldByTrackId;
        for (const auto& t : j.at("tracks")) {
            TrackInfo track = t.get<TrackInfo>();  // ADL from_json
            if (t.contains("videoHoldLastFrame"))
                explicitHoldByTrackId[track.id] = track.videoHoldLastFrame;
            m_tracks[track.id] = track;
        }

        bool loadedTrackLayout = false;
        if (j.contains("trackLayout") && j.at("trackLayout").is_object()) {
            try {
                const auto& lj = j.at("trackLayout");
                TrackLayout layout;
                if (!lj.contains("rootOrder") || !lj.at("rootOrder").is_array()
                    || !lj.contains("folders") || !lj.at("folders").is_array())
                    throw std::runtime_error("trackLayout arrays missing");
                for (const auto& itemJson : lj.at("rootOrder")) {
                    const std::string kind = itemJson.at("kind").get<std::string>();
                    if (kind != "track" && kind != "folder")
                        throw std::runtime_error("unknown trackLayout item kind");
                    layout.rootOrder.push_back({
                        kind == "folder" ? TrackLayoutItem::Kind::Folder
                                         : TrackLayoutItem::Kind::Track,
                        itemJson.at("id").get<int>(),
                    });
                }
                for (const auto& folderJson : lj.at("folders")) {
                    TrackFolder folder;
                    folder.id = folderJson.at("id").get<int>();
                    folder.name = folderJson.at("name").get<std::string>();
                    folder.collapsed = folderJson.value("collapsed", false);
                    folder.trackIds = folderJson.at("trackIds").get<std::vector<int>>();
                    layout.folders.push_back(std::move(folder));
                }
                loadedTrackLayout = validateTrackLayout(layout, false);
                if (loadedTrackLayout) {
                    m_trackFolders.clear();
                    for (const auto& folder : layout.folders) {
                        m_trackFolders.emplace(folder.id, folder);
                        m_nextId = std::max(m_nextId, folder.id + 1);
                    }
                    m_trackRootOrder = layout.rootOrder;
                    syncTrackOrdersFromLayout();
                }
                if (!loadedTrackLayout)
                    std::cerr << "[Timeline] WARNING invalid trackLayout; using flat track order\n";
            } catch (const std::exception& e) {
                std::cerr << "[Timeline] WARNING malformed trackLayout (" << e.what()
                          << "); using flat track order\n";
            }
        }
        if (!loadedTrackLayout)
            rebuildFlatTrackLayout();

        m_clips.clear();
        // Project-load bulk insert: intentionally bypasses addClip/restoreClip
        // (and therefore m_clipCacheInvalidator). Cache enqueue for loaded
        // clips is handled in bulk by refreshAllClipCaches() which the bridge
        // calls after deserialization completes. Going through the per-clip
        // callback here would fire thousands of redundant invalidations before
        // MixEngine's Timeline pointer and region audio are even in place.
        for (const auto& c : j.at("clips")) {
            Clip clip = c.get<Clip>();  // ADL from_json
            m_clips[clip.id] = clip;
        }
        m_clipTopologyGeneration.fetch_add(1, std::memory_order_relaxed);

        m_patterns.clear();
        // Track which regions we've already migrated to so a second pattern
        // referencing the same region doesn't clobber values with possibly
        // divergent legacy settings (first pattern wins; log if divergent).
        std::set<int> migratedRegions;
        if (j.contains("patterns")) {
            for (const auto& pj : j.at("patterns")) {
                Pattern p = pj.get<Pattern>();  // ADL from_json
                m_patterns[p.id] = p;

                // ── Legacy migration: sampler fields moved Pattern → SampleRegion.
                // If this pattern JSON carries any of the old per-pattern sampler
                // fields, copy them onto the matching region (first writer wins).
                const bool legacy = pj.contains("rootNote") || pj.contains("attackMs")
                                 || pj.contains("decayMs")  || pj.contains("sustain")
                                 || pj.contains("releaseMs") || pj.contains("loopEnabled")
                                 || pj.contains("loopStart") || pj.contains("loopEnd")
                                 || pj.contains("crossfadeEnabled");
                if (!legacy) continue;
                auto rit = m_regions.find(p.regionId);
                if (rit == m_regions.end()) continue;
                SampleRegion& r = rit->second;
                if (migratedRegions.count(p.regionId)) {
                    std::cout << "[Timeline] WARN legacy sampler migration: pattern "
                              << p.id << " has sampler fields but region " << p.regionId
                              << " already migrated from another pattern; ignoring\n";
                    continue;
                }
                migratedRegions.insert(p.regionId);
                // Per-sample fields land on slot 0 — the same destination the
                // region-level legacy migration uses (SampleRegion.cpp from_json).
                SampleSlot& s0 = r.slot(0);
                if (pj.contains("rootNote"))         pj.at("rootNote").get_to(s0.rootNote);
                if (pj.contains("loopEnabled"))      pj.at("loopEnabled").get_to(s0.loopEnabled);
                if (pj.contains("loopStart"))        pj.at("loopStart").get_to(s0.loopStart);
                if (pj.contains("loopEnd"))          pj.at("loopEnd").get_to(s0.loopEnd);
                // The amp envelope lives in the modulation config (ENV 1) now, so
                // migrate the pattern's legacy amp keys straight into it.
                if (pj.contains("attackMs"))
                    xleth::samplegacy::migrateLegacyAmpEnvelope(pj, r.modulation);
                if (pj.contains("crossfadeEnabled")) pj.at("crossfadeEnabled").get_to(r.crossfadeEnabled);
            }
        }

        m_patternBlocks.clear();
        if (j.contains("patternBlocks")) {
            for (const auto& bj : j.at("patternBlocks")) {
                PatternBlock b = bj.get<PatternBlock>();  // ADL from_json
                m_patternBlocks[b.id] = b;
            }
        }

        // ── Automation clips ─────────────────────────────────────────────────
        // Load order is envelopes -> lanes -> clips so a clip can be checked
        // against both of its references. A clip whose lane or envelope is
        // missing is DROPPED (it can never be drawn or evaluated); a clip whose
        // envelope binding names an effect instance that no longer exists is
        // KEPT — that is the spec's dead clip, and the engine only discovers it
        // is dead when the plan is built against live chains, which is long
        // after this function has run.
        m_automationEnvelopes.clear();
        m_automationLanes.clear();
        m_automationClips.clear();
        m_automationBaseValues.clear();

        if (j.contains("automationEnvelopes") && j.at("automationEnvelopes").is_array()) {
            for (const auto& ej : j.at("automationEnvelopes")) {
                AutomationEnvelope e = automationEnvelopeFromJson(ej);
                if (e.id <= 0 || !e.binding.valid()) continue;
                xleth::automation::normalizePoints(e.points);
                m_automationEnvelopes[e.id] = std::move(e);
            }
        }
        if (j.contains("automationLanes") && j.at("automationLanes").is_array()) {
            for (const auto& lj : j.at("automationLanes")) {
                AutomationLane l = automationLaneFromJson(lj);
                if (l.id <= 0) continue;
                m_automationLanes[l.id] = l;
            }
        }
        if (j.contains("automationClips") && j.at("automationClips").is_array()) {
            for (const auto& cj : j.at("automationClips")) {
                AutomationClip c = automationClipFromJson(cj);
                if (c.id <= 0) continue;
                if (!m_automationLanes.count(c.laneId)) {
                    std::cout << "[Timeline] WARN automationClip " << c.id
                              << " dropped: unknown laneId=" << c.laneId << "\n";
                    continue;
                }
                if (!m_automationEnvelopes.count(c.envelopeId)) {
                    std::cout << "[Timeline] WARN automationClip " << c.id
                              << " dropped: unknown envelopeId=" << c.envelopeId << "\n";
                    continue;
                }
                // A file hand-edited into same-lane overlap is healed here rather
                // than allowed through: the runtime plan resolves overlap only
                // ACROSS lanes, so an overlapping pair on one lane has no defined
                // winner. Later id loses.
                if (automationClipOverlaps(c.laneId, c.position, c.duration)) {
                    std::cout << "[Timeline] WARN automationClip " << c.id
                              << " dropped: same-lane overlap on laneId=" << c.laneId << "\n";
                    continue;
                }
                m_automationClips[c.id] = c;
            }
        }
        if (j.contains("automationBaseValues") && j.at("automationBaseValues").is_array()) {
            for (const auto& bj : j.at("automationBaseValues")) {
                if (!bj.is_object()) continue;
                const AutomationBinding b = automationBindingFromJson(bj);
                if (!b.valid()) continue;
                double v = 0.0;
                if (bj.contains("value") && bj["value"].is_number()) v = bj["value"].get<double>();
                setAutomationBaseValue(b, v);
            }
        }

        // ── Grid layout — snapshot container (+ legacy flat migration) ────────
        // The persisted `gridLayout` is a snapshot container (see toJSON). This
        // build loads every snapshot and materializes the ACTIVE entry into the
        // unchanged flat m_gridLayout cache. Pre-snapshot
        // project files carry the arrangement fields (columns/rows/slots/
        // fullscreenLayers or the even older chorus/crash flats) directly on the
        // gridLayout object with no `snapshots` array — those are wrapped as the
        // single "Base" snapshot, so old projects load and render identically.
        m_gridLayout         = GridLayout{};          // reset to defaults
        m_activeSnapshotId   = generateSnapshotId();  // fresh Base identity unless a
        m_activeSnapshotName = "Base";                // snapshot supplies its own
        m_defaultSnapshotId  = m_activeSnapshotId;    // overridden by gl below / validated
        m_gridSnapshots.clear();
        m_gridCues.clear();
        if (j.contains("gridLayout")) {
            const auto& gl = j.at("gridLayout");

            // GLOBAL fields live at the container top level in BOTH the snapshot
            // format and the pre-snapshot flat format, so read them the same way.
            // Old projects (pre-canvas) omit the canvas fields; the GridLayout
            // defaults (1920×1080 / "16:9") then stand. Dimensions normalize to
            // the supported even-pixel range so a corrupt value can't reach the
            // encoder.
            if (gl.contains("previewFps"))    gl.at("previewFps").get_to(m_gridLayout.previewFps);
            if (gl.contains("canvasWidth"))
                m_gridLayout.canvasWidth = normalizeCanvasDim(
                    gl.value("canvasWidth", m_gridLayout.canvasWidth),
                    kCanvasMinWidth, kCanvasMaxWidth);
            if (gl.contains("canvasHeight"))
                m_gridLayout.canvasHeight = normalizeCanvasDim(
                    gl.value("canvasHeight", m_gridLayout.canvasHeight),
                    kCanvasMinHeight, kCanvasMaxHeight);
            if (gl.contains("canvasAspectRatio") && gl.at("canvasAspectRatio").is_string())
                gl.at("canvasAspectRatio").get_to(m_gridLayout.canvasAspectRatio);

            // Persisted default ("Base") snapshot id; validated against the loaded
            // snapshot set after they are parsed (falls back to the first snapshot).
            if (gl.contains("defaultSnapshotId") && gl.at("defaultSnapshotId").is_string())
                gl.at("defaultSnapshotId").get_to(m_defaultSnapshotId);

            // Typed snapshot cue list. Parse { tick, snapshotId } entries; tolerate
            // an empty/legacy array (the pre-typed stub always wrote []). Entries
            // without a usable snapshotId are dropped; dangling snapshot refs are
            // kept (the resolver skips them and deleteGridSnapshot prunes them).
            if (gl.contains("cues") && gl.at("cues").is_array()) {
                for (const auto& c : gl.at("cues")) {
                    if (!c.is_object()) continue;
                    GridCue cue;
                    if (c.contains("tick") && c.at("tick").is_number())
                        cue.tick.ticks = c.at("tick").get<int64_t>();
                    cue.snapshotId = c.value("snapshotId", std::string());
                    if (cue.snapshotId.empty()) continue;   // unusable / legacy stub
                    // Additive transition object; absent => hard cut (default).
                    if (c.contains("transition") && c.at("transition").is_object()) {
                        const auto& tj = c.at("transition");
                        SnapshotTransition tr;
                        tr.enabled          = tj.value("enabled", false);
                        tr.startOffsetTicks = tj.value("startOffsetTicks", int64_t{0});
                        tr.endOffsetTicks   = tj.value("endOffsetTicks",   int64_t{0});
                        tr.type             = stringToSnapshotTransitionType(
                                                  tj.value("type", std::string("crossfade")));
                        tr.geomAngleDeg     = tj.value("geomAngleDeg", 0.0f);
                        tr.edgeSoftness     = tj.value("edgeSoftness", SnapshotTransition::kDefaultEdgeSoftness);
                        tr.zoomAmount       = tj.value("zoomAmount", SnapshotTransition::kDefaultZoomAmount);
                        tr.dissolveGrainPx  = tj.value("dissolveGrainPx", SnapshotTransition::kDefaultDissolveGrainPx);
                        tr.radialOriginX    = tj.value("radialOriginX", SnapshotTransition::kDefaultRadialOriginX);
                        tr.radialOriginY    = tj.value("radialOriginY", SnapshotTransition::kDefaultRadialOriginY);
                        tr.pixelateMaxBlockPx = tj.value("pixelateMaxBlockPx", SnapshotTransition::kDefaultPixelateMaxBlockPx);
                        tr.glitchIntensity  = tj.value("glitchIntensity", SnapshotTransition::kDefaultGlitchIntensity);
                        tr.glitchBlockPx    = tj.value("glitchBlockPx", SnapshotTransition::kDefaultGlitchBlockPx);
                        tr.blurRadiusPx     = tj.value("blurRadiusPx", SnapshotTransition::kDefaultBlurRadiusPx);
                        tr.displacementAmount = tj.value("displacementAmount", SnapshotTransition::kDefaultDisplacementAmount);
                        tr.displacementScale  = tj.value("displacementScale", SnapshotTransition::kDefaultDisplacementScale);
                        tr.effectSeed       = tj.value("effectSeed", SnapshotTransition::kDefaultEffectSeed);
                        if (tj.contains("easing") && tj.at("easing").is_object()) {
                            const auto& easing = tj.at("easing");
                            const auto readCurve = [](const nlohmann::json& parent,
                                                      const char* key,
                                                      SnapshotTransitionEasingCurve& out) {
                                if (!parent.contains(key) || !parent.at(key).is_object()) return;
                                const auto& src = parent.at(key);
                                if (!src.contains("x1") || !src.at("x1").is_number()
                                    || !src.contains("y1") || !src.at("y1").is_number()
                                    || !src.contains("x2") || !src.at("x2").is_number()
                                    || !src.contains("y2") || !src.at("y2").is_number()) return;
                                SnapshotTransitionEasingCurve parsed;
                                parsed.x1 = src.at("x1").get<float>();
                                parsed.y1 = src.at("y1").get<float>();
                                parsed.x2 = src.at("x2").get<float>();
                                parsed.y2 = src.at("y2").get<float>();
                                parsed.normalize();
                                out = parsed;
                            };
                            readCurve(easing, "startToPin", tr.startToPinEasing);
                            readCurve(easing, "pinToEnd", tr.pinToEndEasing);
                        }
                        tr.normalize();
                        cue.transition = tr;
                    }
                    // Additive landing list; absent => none. Every field is
                    // optional and falls back to the TrackLanding default; a
                    // wrong-typed field is treated as absent rather than
                    // failing the load.
                    if (c.contains("landings") && c.at("landings").is_array()) {
                        const auto num = [](const nlohmann::json& obj, const char* key,
                                            float fallback) {
                            return (obj.contains(key) && obj.at(key).is_number())
                                ? obj.at(key).get<float>() : fallback;
                        };
                        for (const auto& lj : c.at("landings")) {
                            if (!lj.is_object()) continue;
                            TrackLanding l;
                            if (lj.contains("trackId") && lj.at("trackId").is_number_integer())
                                l.trackId = lj.at("trackId").get<int>();
                            if (lj.contains("leadInTicks") && lj.at("leadInTicks").is_number())
                                l.leadInTicks = static_cast<int64_t>(std::clamp(
                                    lj.at("leadInTicks").get<double>(), -1.0e15, 1.0e15));
                            if (lj.contains("from") && lj.at("from").is_string())
                                l.from = stringToTrackLandingFrom(lj.at("from").get<std::string>());
                            l.edgeAngleDeg = num(lj, "edgeAngleDeg", l.edgeAngleDeg);
                            if (lj.contains("custom") && lj.at("custom").is_object()) {
                                const auto& cu = lj.at("custom");
                                l.customX = num(cu, "x", l.customX);
                                l.customY = num(cu, "y", l.customY);
                                l.customW = num(cu, "w", l.customW);
                                l.customH = num(cu, "h", l.customH);
                            }
                            l.fromOpacity = num(lj, "fromOpacity", l.fromOpacity);
                            if (lj.contains("easing") && lj.at("easing").is_object()) {
                                const auto& ej = lj.at("easing");
                                l.easing.x1 = num(ej, "x1", l.easing.x1);
                                l.easing.y1 = num(ej, "y1", l.easing.y1);
                                l.easing.x2 = num(ej, "x2", l.easing.x2);
                                l.easing.y2 = num(ej, "y2", l.easing.y2);
                            }
                            cue.landings.push_back(l);
                        }
                        // normalize + de-duplicate + cap, as setCueLandings does.
                        sanitizeTrackLandings(cue.landings);
                    }
                    m_gridCues.push_back(std::move(cue));
                }
                // Enforce the sorted-by-tick invariant regardless of file order.
                std::stable_sort(m_gridCues.begin(), m_gridCues.end(),
                    [](const GridCue& a, const GridCue& b) { return a.tick < b.tick; });
            }

            // Tracks whether ANY fullscreen layer arrived without a per-layer
            // zOrder. Old files (pre-unified-zOrder) and the legacy chorus/crash
            // synthesis path have none, so their draw order must be reconstructed
            // from placement + array order via assignCanonicalFullscreenZOrders
            // once the grid slots are known (done after the slots block below).
            bool anyLayerMissingZOrder = false;

            // Parse one fullscreen-layer JSON object into the active layout,
            // dropping dangling track refs. Shared by both formats (the legacy
            // format simply lacks the eventActions key, which is guarded).
            auto parseFullscreenLayer = [&](const nlohmann::json& flj) {
                FullscreenLayer fl;
                if (flj.contains("trackId") && flj.at("trackId").is_number())
                    flj.at("trackId").get_to(fl.trackId);
                if (flj.contains("placement") && flj.at("placement").is_string()) {
                    // Unknown placement strings default to BehindGrid for forward
                    // compatibility with future placement values.
                    const std::string p = flj.at("placement").get<std::string>();
                    fl.placement = (p == "front")
                        ? FullscreenLayerPlacement::InFrontOfGrid
                        : FullscreenLayerPlacement::BehindGrid;
                }
                if (flj.contains("opacity") && flj.at("opacity").is_number())
                    fl.opacity = std::clamp(flj.at("opacity").get<float>(), 0.0f, 1.0f);
                if (flj.contains("zOrder") && flj.at("zOrder").is_number())
                    flj.at("zOrder").get_to(fl.zOrder);
                else
                    anyLayerMissingZOrder = true;   // old-format layer
                // Free layer box [x, y, w, h]; malformed or empty = whole canvas.
                if (flj.contains("box") && flj.at("box").is_array() && flj.at("box").size() == 4) {
                    float b[4];
                    bool ok = true;
                    for (int i = 0; i < 4; ++i) {
                        const auto& v = flj.at("box")[static_cast<size_t>(i)];
                        ok = ok && v.is_number();
                        if (ok) { b[i] = v.get<float>(); ok = std::isfinite(b[i]); }
                    }
                    if (ok && b[2] > 0.0f && b[3] > 0.0f) {
                        fl.hasBox = true;
                        fl.boxX = b[0]; fl.boxY = b[1]; fl.boxW = b[2]; fl.boxH = b[3];
                    }
                }
                if (flj.contains("eventActions") && flj.at("eventActions").is_array())
                    for (const auto& a : flj.at("eventActions")) fl.eventActions.push_back(a);
                // Drop dangling track refs silently — the source track may have
                // been deleted before this project was saved.
                if (fl.trackId < 0 || m_tracks.find(fl.trackId) == m_tracks.end())
                    return;
                m_gridLayout.fullscreenLayers.push_back(std::move(fl));
            };

            // Parse one slot JSON object into the active layout. coordScale is 1
            // for the fine-grid snapshot format; the legacy pre-v2 flat path
            // passes kGridLegacyToFineScale to upscale half-grid coordinates.
            auto parseSlot = [&](const nlohmann::json& sj, int coordScale) {
                GridSlot s;
                if (sj.contains("trackId")) sj.at("trackId").get_to(s.trackId);
                if (sj.contains("gridX"))   sj.at("gridX").get_to(s.gridX);
                if (sj.contains("gridY"))   sj.at("gridY").get_to(s.gridY);
                if (sj.contains("spanX"))   sj.at("spanX").get_to(s.spanX);
                if (sj.contains("spanY"))   sj.at("spanY").get_to(s.spanY);
                if (sj.contains("opacity")) sj.at("opacity").get_to(s.opacity);
                if (sj.contains("zOrder"))  sj.at("zOrder").get_to(s.zOrder);
                if (sj.contains("eventActions") && sj.at("eventActions").is_array())
                    for (const auto& a : sj.at("eventActions")) s.eventActions.push_back(a);
                s.gridX *= coordScale;
                s.gridY *= coordScale;
                s.spanX *= coordScale;
                s.spanY *= coordScale;
                m_gridLayout.slots.push_back(std::move(s));
            };

            const bool hasSnapshots = gl.contains("snapshots")
                                   && gl.at("snapshots").is_array()
                                   && !gl.at("snapshots").empty();
            if (hasSnapshots) {
                // ── Snapshot-container format ─────────────────────────────────
                // Choose the snapshot named by activeSnapshotId; fall back to the
                // first entry. Only the active snapshot is projected into the
                // runtime layout this phase (inactive snapshots do not exist yet).
                const std::string wantId = gl.value("activeSnapshotId", std::string());
                std::set<std::string> seenSnapshotIds;
                for (const auto& snap : gl.at("snapshots")) {
                    if (!snap.is_object()) continue;
                    m_gridLayout.columns = 3;
                    m_gridLayout.rows = 3;
                    m_gridLayout.gapScale = 0.0f;
                    m_gridLayout.slots.clear();
                    m_gridLayout.fullscreenLayers.clear();
                    anyLayerMissingZOrder = false;

                    std::string id = snap.value("id", std::string());
                    while (id.empty() || seenSnapshotIds.count(id) != 0)
                        id = generateSnapshotId();
                    seenSnapshotIds.insert(id);
                    const std::string name = snap.value("name", std::string("Base"));
                    if (snap.contains("columns")) snap.at("columns").get_to(m_gridLayout.columns);
                    if (snap.contains("rows"))    snap.at("rows").get_to(m_gridLayout.rows);
                    if (snap.contains("gapScale") && snap.at("gapScale").is_number())
                        m_gridLayout.gapScale =
                            std::clamp(snap.at("gapScale").get<float>(), 0.0f, 0.5f);
                    if (snap.contains("fullscreenLayers") && snap.at("fullscreenLayers").is_array())
                        for (const auto& flj : snap.at("fullscreenLayers"))
                            parseFullscreenLayer(flj);
                    if (snap.contains("slots") && snap.at("slots").is_array())
                        for (const auto& sj : snap.at("slots"))
                            parseSlot(sj, /*coordScale=*/1);
                    if (anyLayerMissingZOrder && !m_gridLayout.fullscreenLayers.empty())
                        assignCanonicalFullscreenZOrders(m_gridLayout.fullscreenLayers,
                                                         m_gridLayout.slots);
                    m_gridSnapshots.push_back(
                        makeGridSnapshot(m_gridLayout, std::move(id), name));
                }
                m_activeSnapshotId = wantId;
                materializeActive(); // clamps missing active id to the first entry
                anyLayerMissingZOrder = false; // each snapshot was migrated above
            } else {
                // ── Legacy pre-snapshot flat format ───────────────────────────
                // The arrangement fields sit directly on the gridLayout object.
                // Coordinate migration: pre-v2 projects stored slot coordinates in
                // half-grid units (2 per column); v2+ uses fine-grid units. Layer
                // migration: pre-v3 projects stored a single chorus backdrop
                // (chorusTrackId) + optional crash overlay (crashEnabled/
                // crashTrackId/crashOpacity); v3+ unifies them into fullscreenLayers.
                if (gl.contains("columns")) gl.at("columns").get_to(m_gridLayout.columns);
                if (gl.contains("rows"))    gl.at("rows").get_to(m_gridLayout.rows);
                // gapScale was never written by pre-snapshot builds (so it
                // defaults to 0.0, exactly as before), but honor it if a hand-
                // authored legacy file supplies one. Clamped to [0.0, 0.5].
                if (gl.contains("gapScale") && gl.at("gapScale").is_number())
                    m_gridLayout.gapScale =
                        std::clamp(gl.at("gapScale").get<float>(), 0.0f, 0.5f);

                const int gridLayoutVersion = gl.value("gridLayoutVersion", 1);
                const int coordScale = (gridLayoutVersion < 2)
                                     ? kGridLegacyToFineScale : 1;
                if (coordScale != 1) {
                    std::cout << "[Timeline] Migrating gridLayout slots from v"
                              << gridLayoutVersion << " (half-grid) to fine-grid (x"
                              << coordScale << ")\n";
                }

                if (gl.contains("fullscreenLayers") && gl.at("fullscreenLayers").is_array()) {
                    for (const auto& flj : gl.at("fullscreenLayers"))
                        parseFullscreenLayer(flj);
                } else {
                    // Legacy v≤2 path: synthesize layers from the old flat fields.
                    if (gl.contains("chorusTrackId")) {
                        int cid = -1;
                        gl.at("chorusTrackId").get_to(cid);
                        if (cid >= 0 && m_tracks.find(cid) != m_tracks.end()) {
                            FullscreenLayer fl;
                            fl.trackId   = cid;
                            fl.placement = FullscreenLayerPlacement::BehindGrid;
                            fl.opacity   = 1.0f;
                            m_gridLayout.fullscreenLayers.push_back(fl);
                        }
                    }
                    bool  legacyCrashEnabled = false;
                    int   legacyCrashTrack   = -1;
                    float legacyCrashOp      = 0.7f;
                    if (gl.contains("crashEnabled")) gl.at("crashEnabled").get_to(legacyCrashEnabled);
                    if (gl.contains("crashTrackId")) gl.at("crashTrackId").get_to(legacyCrashTrack);
                    if (gl.contains("crashOpacity")) gl.at("crashOpacity").get_to(legacyCrashOp);
                    if (legacyCrashEnabled && legacyCrashTrack >= 0
                        && m_tracks.find(legacyCrashTrack) != m_tracks.end()) {
                        FullscreenLayer fl;
                        fl.trackId   = legacyCrashTrack;
                        fl.placement = FullscreenLayerPlacement::InFrontOfGrid;
                        fl.opacity   = std::clamp(legacyCrashOp, 0.0f, 1.0f);
                        m_gridLayout.fullscreenLayers.push_back(fl);
                    }
                    if (!m_gridLayout.fullscreenLayers.empty()) {
                        // Synthesized legacy layers carry no zOrder → canonicalize below.
                        anyLayerMissingZOrder = true;
                        std::cout << "[Timeline] Migrated " << m_gridLayout.fullscreenLayers.size()
                                  << " legacy chorus/crash entries into fullscreenLayers\n";
                    }
                }

                if (gl.contains("slots"))
                    for (const auto& sj : gl.at("slots"))
                        parseSlot(sj, coordScale);

                m_gridSnapshots.push_back(makeGridSnapshot(
                    m_gridLayout, m_activeSnapshotId, m_activeSnapshotName));
            }

            // ── Post-processing shared by both formats ────────────────────────
            // Each BehindGrid track keeps its saved videoHoldLastFrame value.
            // Files that predate this field (no explicit key) still get the
            // BehindGrid migration default of on, matching how they rendered.
            for (const auto& fl : m_gridLayout.fullscreenLayers) {
                if (fl.placement != FullscreenLayerPlacement::BehindGrid) continue;
                if (fl.trackId < 0) continue;
                auto it = m_tracks.find(fl.trackId);
                if (it == m_tracks.end()) continue;
                auto explicitIt = explicitHoldByTrackId.find(fl.trackId);
                it->second.videoHoldLastFrame = (explicitIt != explicitHoldByTrackId.end())
                    ? explicitIt->second
                    : true;
            }

            // ── zOrder migration (lossless) ──────────────────────────────────
            // Old projects (and legacy chorus/crash synthesis) have no per-layer
            // zOrder. Reconstruct the exact legacy "behind < grid < front" draw
            // order from placement + array position now that the grid slots (and
            // therefore their min/max zOrder) are known. Files that already carry
            // per-layer zOrder are used verbatim so interleaved orderings survive.
            if (anyLayerMissingZOrder && !m_gridLayout.fullscreenLayers.empty()) {
                assignCanonicalFullscreenZOrders(m_gridLayout.fullscreenLayers,
                                                 m_gridLayout.slots);
                std::cout << "[ZOrderMigration] Assigned canonical fullscreen zOrders for "
                          << m_gridLayout.fullscreenLayers.size() << " layer(s)\n";
            }
        }

        // Loop / render region. Absent in pre-loop projects → keep defaults.
        // renderScoped is never read from JSON (it is derived from loopEnabled).
        if (m_gridSnapshots.empty()) {
            m_activeSnapshotId = generateSnapshotId();
            m_activeSnapshotName = "Base";
            m_gridSnapshots.push_back(makeGridSnapshot(
                m_gridLayout, m_activeSnapshotId, m_activeSnapshotName));
        } else {
            syncActiveToVector();
        }
        materializeActive();

        // Resolve the default ("Base") snapshot id now that m_gridSnapshots is
        // finalized. When the persisted id is absent or dangling (legacy files,
        // regenerated-on-collision ids), fall back to the first live snapshot so
        // gridLayoutAt always has an explicit Base.
        if (findSnapshot(m_defaultSnapshotId) == nullptr)
            m_defaultSnapshotId = m_gridSnapshots.empty()
                ? std::string() : m_gridSnapshots.front().id;

        m_loopRegion = LoopRegion{};
        if (j.contains("loopRegion")) {
            const auto& lr = j.at("loopRegion");
            LoopRegion region;
            region.startTick   = lr.value("startTick", region.startTick);
            region.endTick     = lr.value("endTick", region.endTick);
            region.loopEnabled = lr.value("loopEnabled", false);
            region.renderOrigin = stringToLoopRenderOrigin(lr.value("renderOrigin", std::string("absolute")));
            region.tailMode     = stringToLoopTailMode(lr.value("tailMode", std::string("tailClamp")));
            region.tailThresholdDb = lr.value("tailThresholdDb", region.tailThresholdDb);
            region.tailMaxSeconds  = lr.value("tailMaxSeconds", region.tailMaxSeconds);
            // Re-assert the hard length invariant on load (1-tick floor).
            m_loopRegion = normalizeLoopRegion(region, 1);
        }

        std::cout << "[Timeline] Deserialized: "
                  << m_sources.size()       << " sources, "
                  << m_regions.size()       << " regions, "
                  << m_tracks.size()        << " tracks, "
                  << m_clips.size()         << " clips, "
                  << m_patterns.size()      << " patterns, "
                  << m_patternBlocks.size() << " patternBlocks\n";
        return true;
    } catch (const std::exception& e) {
        std::cout << "[Timeline] ERROR fromJSON: " << e.what() << "\n";
        return false;
    }
}

// ─── Reset ────────────────────────────────────────────────────────────────────

void Timeline::clear() {
    const auto nSrc  = m_sources.size();
    const auto nReg  = m_regions.size();
    const auto nTrk  = m_tracks.size();
    const auto nClp  = m_clips.size();
    const auto nPat  = m_patterns.size();
    const auto nBlk  = m_patternBlocks.size();

    m_sources.clear();
    m_regions.clear();
    m_tracks.clear();
    m_trackFolders.clear();
    m_trackRootOrder.clear();
    m_clips.clear();
    m_patterns.clear();
    m_patternBlocks.clear();
    m_automationLanes.clear();
    m_automationClips.clear();
    m_automationEnvelopes.clear();
    m_automationBaseValues.clear();

    m_gridLayout         = GridLayout{};
    m_activeSnapshotId   = generateSnapshotId();  // fresh "Base" snapshot identity
    m_activeSnapshotName = "Base";
    m_defaultSnapshotId  = m_activeSnapshotId;    // the remitted Base is the default
    m_gridSnapshots.clear();
    m_gridSnapshots.push_back(
        makeGridSnapshot(m_gridLayout, m_activeSnapshotId, m_activeSnapshotName));
    m_gridCues.clear();
    m_loopRegion = LoopRegion{};

    m_bpm        = 140.0;
    m_sampleRate = 44100.0;
    m_timeSigNum = 4;
    m_timeSigDen = 4;
    m_declickMs  = 0.5;
    m_globalStretchMethod = static_cast<int>(StretchMethod::PSOLA);
    m_motionBlur = MotionBlurSettings{};
    m_masterColorGrade = ColorGrade{};
    m_masterFx.clear();
    m_nextId     = 1;
    m_trackTopologyGeneration.fetch_add(1, std::memory_order_relaxed);
    m_clipTopologyGeneration.fetch_add(1, std::memory_order_relaxed);

    std::cout << "[Timeline] Cleared ("
              << nSrc << " sources, " << nReg << " regions, "
              << nTrk << " tracks, "  << nClp << " clips, "
              << nPat << " patterns, " << nBlk << " patternBlocks)\n";
}

// ─── Mixer output routing (Prompt 2A) ────────────────────────────────────────

xleth::RoutingValidationResult Timeline::setTrackOutputRoute(int sourceTrackId,
                                                              int targetTrackId)
{
    auto result = xleth::validateTrackOutputRoute(*this, sourceTrackId, targetTrackId);
    if (!result.ok())
        return result;
    TrackInfo* t = getTrackMutable(sourceTrackId);
    if (!t)
        return { xleth::RoutingValidationReason::unknown_track };
    t->outputRoute.targetTrackId = targetTrackId;
    return result;
}

TrackOutputRoute Timeline::getTrackOutputRoute(int sourceTrackId) const
{
    const TrackInfo* t = getTrack(sourceTrackId);
    return t ? t->outputRoute : TrackOutputRoute{};
}

xleth::RoutingValidationResult Timeline::setTrackRoutes(int sourceTrackId,
                                                         int targetTrackId,
                                                         const std::vector<TrackSend>& sends)
{
    auto result = xleth::validateTrackRoutes(*this, sourceTrackId, targetTrackId, sends);
    if (!result.ok())
        return result;
    TrackInfo* t = getTrackMutable(sourceTrackId);
    if (!t)
        return { xleth::RoutingValidationReason::unknown_track };
    t->outputRoute.targetTrackId = targetTrackId;
    t->sends = sends;
    for (auto& send : t->sends)
        send.gain = xleth::clampSidechainGain(send.gain);
    return result;
}

xleth::RoutingValidationResult Timeline::setTrackSendGain(int sourceTrackId,
                                                           int targetTrackId,
                                                           float gain)
{
    if (!std::isfinite(gain))
        return { xleth::RoutingValidationReason::invalid_gain };
    TrackInfo* t = getTrackMutable(sourceTrackId);
    if (!t)
        return { xleth::RoutingValidationReason::unknown_track };
    for (auto& send : t->sends) {
        if (send.targetTrackId != targetTrackId) continue;
        send.gain = xleth::clampSidechainGain(gain);
        return { xleth::RoutingValidationReason::ok };
    }
    return { xleth::RoutingValidationReason::unknown_route };
}

// ─── Sidechain routes (Prompt 4B) ────────────────────────────────────────────

xleth::RoutingValidationResult Timeline::addSidechainRoute(
    int sourceTrackId, const SidechainRoute& route,
    const xleth::SidechainEffectResolver& resolver,
    const xleth::SidechainCapabilityResolver& capabilityResolver)
{
    auto result = xleth::validateSidechainRoute(*this, sourceTrackId, route, resolver,
                                                capabilityResolver);
    if (!result.ok())
        return result;
    TrackInfo* t = getTrackMutable(sourceTrackId);
    if (!t)
        return { xleth::RoutingValidationReason::unknown_source_track };
    SidechainRoute stored = route;
    stored.gain = xleth::clampSidechainGain(route.gain);
    t->sidechainRoutes.push_back(stored);
    return result;
}

xleth::RoutingValidationResult Timeline::removeSidechainRoute(
    int sourceTrackId, const std::string& routeId)
{
    TrackInfo* t = getTrackMutable(sourceTrackId);
    if (!t)
        return { xleth::RoutingValidationReason::unknown_source_track };
    auto& routes = t->sidechainRoutes;
    auto it = std::find_if(routes.begin(), routes.end(),
                           [&](const SidechainRoute& r) { return r.routeId == routeId; });
    if (it == routes.end())
        return { xleth::RoutingValidationReason::unknown_route };
    routes.erase(it);
    return { xleth::RoutingValidationReason::ok };
}

xleth::RoutingValidationResult Timeline::setSidechainRouteParams(
    int sourceTrackId, const std::string& routeId,
    const xleth::SidechainRouteParams& params)
{
    if (!std::isfinite(params.gain))
        return { xleth::RoutingValidationReason::invalid_gain };
    TrackInfo* t = getTrackMutable(sourceTrackId);
    if (!t)
        return { xleth::RoutingValidationReason::unknown_source_track };
    for (auto& r : t->sidechainRoutes) {
        if (r.routeId != routeId) continue;
        r.gain     = xleth::clampSidechainGain(params.gain);
        r.preFader = params.preFader;
        r.enabled  = params.enabled;
        return { xleth::RoutingValidationReason::ok };
    }
    return { xleth::RoutingValidationReason::unknown_route };
}

std::vector<SidechainRoute> Timeline::getSidechainRoutes(int sourceTrackId) const
{
    const TrackInfo* t = getTrack(sourceTrackId);
    return t ? t->sidechainRoutes : std::vector<SidechainRoute>{};
}
