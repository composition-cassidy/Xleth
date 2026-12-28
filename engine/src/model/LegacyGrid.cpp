// LegacyGrid.cpp: used ONLY to open projects saved before schema v11. See LegacyGrid.h.

#include "model/LegacyGrid.h"

#include "model/Timeline.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <set>
#include <unordered_map>

namespace xleth::legacy {

// ── Reading the saved object ──────────────────────────────────────────────────

const GridSnapshot* SavedGrid::find(const std::string& id) const {
    if (id.empty()) return nullptr;
    for (const auto& s : snapshots)
        if (s.id == id) return &s;
    return nullptr;
}

const GridSnapshot* SavedGrid::active() const {
    const GridSnapshot* s = find(activeId);
    return s ? s : &snapshots.front();
}

const GridSnapshot* SavedGrid::base() const {
    const GridSnapshot* s = find(defaultId);
    return s ? s : &snapshots.front();
}

// Layers saved without a zOrder: behind every cell, or in front of every cell.
static void canonicalZOrders(GridSnapshot& s) {
    int lo = 0, hi = 0;
    if (!s.slots.empty()) {
        lo = hi = s.slots.front().zOrder;
        for (const GridSlot& c : s.slots) {
            lo = std::min(lo, c.zOrder);
            hi = std::max(hi, c.zOrder);
        }
    }
    assignCanonicalFullscreenZOrders(s.fullscreenLayers, lo, hi);
}

SavedGrid readSavedGrid(const nlohmann::json& gl, const std::function<bool(int)>& hasTrack) {
    SavedGrid out;
    GridSnapshot cur;   // the arrangement being read

    if (gl.contains("defaultSnapshotId") && gl.at("defaultSnapshotId").is_string())
        gl.at("defaultSnapshotId").get_to(out.defaultId);

    // Typed snapshot cue list. Parse { tick, snapshotId } entries; tolerate
    // an empty/legacy array (the pre-typed stub always wrote []). Entries
    // without a usable snapshotId are dropped; dangling snapshot refs are
    // kept (the converter skips them).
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
                sanitizeTrackLandings(cue.landings);
            }
            out.cues.push_back(std::move(cue));
        }
        // Enforce the sorted-by-tick invariant regardless of file order.
        std::stable_sort(out.cues.begin(), out.cues.end(),
            [](const GridCue& a, const GridCue& b) { return a.tick < b.tick; });
    }

    // Tracks whether ANY fullscreen layer arrived without a per-layer
    // zOrder. Old files (pre-unified-zOrder) and the legacy chorus/crash
    // synthesis path have none, so their draw order must be reconstructed
    // from placement + array order via assignCanonicalFullscreenZOrders
    // once the grid slots are known (done after the slots block below).
    bool anyLayerMissingZOrder = false;

    // Parse one fullscreen-layer JSON object into `cur`,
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
        if (fl.trackId < 0 || !hasTrack(fl.trackId))
            return;
        cur.fullscreenLayers.push_back(std::move(fl));
    };

    // Parse one slot JSON object into `cur`. coordScale is 1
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
        cur.slots.push_back(std::move(s));
    };

    const bool hasSnapshots = gl.contains("snapshots")
                           && gl.at("snapshots").is_array()
                           && !gl.at("snapshots").empty();
    if (hasSnapshots) {
        // ── Snapshot-container format ─────────────────────────────────
        out.activeId = gl.value("activeSnapshotId", std::string());
        std::set<std::string> seenSnapshotIds;
        for (const auto& snap : gl.at("snapshots")) {
            if (!snap.is_object()) continue;
            cur = GridSnapshot{};
            anyLayerMissingZOrder = false;

            cur.id = snap.value("id", std::string());
            while (cur.id.empty() || seenSnapshotIds.count(cur.id) != 0)
                cur.id = generateSnapshotId();
            seenSnapshotIds.insert(cur.id);
            cur.name = snap.value("name", std::string("Base"));
            if (snap.contains("columns")) snap.at("columns").get_to(cur.columns);
            if (snap.contains("rows"))    snap.at("rows").get_to(cur.rows);
            if (snap.contains("gapScale") && snap.at("gapScale").is_number())
                cur.gapScale = std::clamp(snap.at("gapScale").get<float>(), 0.0f, 0.5f);
            if (snap.contains("fullscreenLayers") && snap.at("fullscreenLayers").is_array())
                for (const auto& flj : snap.at("fullscreenLayers"))
                    parseFullscreenLayer(flj);
            if (snap.contains("slots") && snap.at("slots").is_array())
                for (const auto& sj : snap.at("slots"))
                    parseSlot(sj, /*coordScale=*/1);
            if (anyLayerMissingZOrder && !cur.fullscreenLayers.empty())
                canonicalZOrders(cur);
            out.snapshots.push_back(cur);
        }
    } else {
        // ── Legacy pre-snapshot flat format ───────────────────────────
        // The arrangement fields sit directly on the gridLayout object.
        // Coordinate migration: pre-v2 projects stored slot coordinates in
        // half-grid units (2 per column); v2+ uses fine-grid units. Layer
        // migration: pre-v3 projects stored a single chorus backdrop
        // (chorusTrackId) + optional crash overlay (crashEnabled/
        // crashTrackId/crashOpacity); v3+ unifies them into fullscreenLayers.
        if (gl.contains("columns")) gl.at("columns").get_to(cur.columns);
        if (gl.contains("rows"))    gl.at("rows").get_to(cur.rows);
        // gapScale was never written by pre-snapshot builds (so it
        // defaults to 0.0, exactly as before), but honor it if a hand-
        // authored legacy file supplies one. Clamped to [0.0, 0.5].
        if (gl.contains("gapScale") && gl.at("gapScale").is_number())
            cur.gapScale = std::clamp(gl.at("gapScale").get<float>(), 0.0f, 0.5f);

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
                if (cid >= 0 && hasTrack(cid)) {
                    FullscreenLayer fl;
                    fl.trackId   = cid;
                    fl.placement = FullscreenLayerPlacement::BehindGrid;
                    fl.opacity   = 1.0f;
                    cur.fullscreenLayers.push_back(fl);
                }
            }
            bool  legacyCrashEnabled = false;
            int   legacyCrashTrack   = -1;
            float legacyCrashOp      = 0.7f;
            if (gl.contains("crashEnabled")) gl.at("crashEnabled").get_to(legacyCrashEnabled);
            if (gl.contains("crashTrackId")) gl.at("crashTrackId").get_to(legacyCrashTrack);
            if (gl.contains("crashOpacity")) gl.at("crashOpacity").get_to(legacyCrashOp);
            if (legacyCrashEnabled && legacyCrashTrack >= 0
                && hasTrack(legacyCrashTrack)) {
                FullscreenLayer fl;
                fl.trackId   = legacyCrashTrack;
                fl.placement = FullscreenLayerPlacement::InFrontOfGrid;
                fl.opacity   = std::clamp(legacyCrashOp, 0.0f, 1.0f);
                cur.fullscreenLayers.push_back(fl);
            }
            if (!cur.fullscreenLayers.empty()) {
                // Synthesized legacy layers carry no zOrder → canonicalize below.
                anyLayerMissingZOrder = true;
                std::cout << "[Timeline] Migrated " << cur.fullscreenLayers.size()
                          << " legacy chorus/crash entries into fullscreenLayers\n";
            }
        }

        if (gl.contains("slots"))
            for (const auto& sj : gl.at("slots"))
                parseSlot(sj, coordScale);

        if (anyLayerMissingZOrder && !cur.fullscreenLayers.empty())
            canonicalZOrders(cur);
        cur.id = generateSnapshotId();
        out.activeId = cur.id;
        out.snapshots.push_back(cur);
    }

    if (out.snapshots.empty()) {
        out.snapshots.emplace_back();
        out.snapshots.back().id = generateSnapshotId();
    }
    return out;
}

// ── Where a track was drawn ───────────────────────────────────────────────────

// Edge: the destination rect, slid off the canvas along the side it enters
// from. angleDeg uses SnapshotTransition::geomAngleDeg's convention: 0 = left,
// 90 = top, 180 = right, 270 = bottom.
//
// The slide direction is e = (-cos θ, -sin θ) in UV with y down. The rect is
// translated by k·e, k being the smallest distance that puts it fully outside
// [0,1]²: per axis with a non-zero component, e.x < 0 → (x + w) / -e.x and
// e.x > 0 → (1 - x) / e.x, the same for y, and the minimum of the two.
//
// The axis that decides k is written as the exact boundary value (-w, 1, -h or
// 1) rather than as x + k·e.x, so the rect TOUCHES the edge with no overlap
// and no gap, whatever the rounding of the trig.
Rect edgeFromRect(const Rect& to, float angleDeg) noexcept
{
    constexpr double kPi = 3.14159265358979323846;
    const double rad = static_cast<double>(angleDeg) * kPi / 180.0;
    double ex = -std::cos(rad);
    double ey = -std::sin(rad);
    // cos/sin of a cardinal angle is not exactly zero; without this a pure
    // "from the top" would also carry a 1e-17 sideways slide.
    if (std::fabs(ex) < 1e-9) ex = 0.0;
    if (std::fabs(ey) < 1e-9) ey = 0.0;

    const double inf = std::numeric_limits<double>::infinity();
    double kx = inf, ky = inf;
    if      (ex < 0.0) kx = (static_cast<double>(to.x) + to.w) / -ex;
    else if (ex > 0.0) kx = (1.0 - static_cast<double>(to.x)) / ex;
    if      (ey < 0.0) ky = (static_cast<double>(to.y) + to.h) / -ey;
    else if (ey > 0.0) ky = (1.0 - static_cast<double>(to.y)) / ey;

    Rect from = to;
    if (kx == inf && ky == inf) return from;   // unreachable: e is a unit vector

    if (kx <= ky) {
        // Already past this edge (a destination outside the canvas): no move.
        if (kx <= 0.0) return from;
        from.x = (ex < 0.0) ? -to.w : 1.0f;
        from.y = static_cast<float>(static_cast<double>(to.y) + kx * ey);
    } else {
        if (ky <= 0.0) return from;
        from.y = (ey < 0.0) ? -to.h : 1.0f;
        from.x = static_cast<float>(static_cast<double>(to.x) + ky * ex);
    }
    return from;
}

namespace {

// Grow: a zero-size rect at the destination's centre.
Rect growFromRect(const Rect& to) noexcept
{
    return Rect{ to.x + to.w * 0.5f, to.y + to.h * 0.5f, 0.0f, 0.0f };
}

// Where a track is placed in a snapshot, as the compositor would draw it.
struct PlacedRect {
    enum class As { None, Slot, Fullscreen };
    As                   as = As::None;
    Rect                 rect;              // the DRAWN rect (placement, then gap)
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
        slotCellRect(s.gridX, s.gridY, s.spanX, s.spanY,
                     snap.columns, snap.rows, ux, uy, out.unitW, out.unitH);
        slotCanvasRect(s.gridX, s.gridY, s.spanX, s.spanY,
                       snap.columns, snap.rows,
                       effectiveSlotGap(snap.gapScale, trackGapOverride),
                       out.rect.x, out.rect.y, out.rect.w, out.rect.h);
        out.as   = PlacedRect::As::Slot;
        out.slot = &s;
        return out;
    }
    for (const FullscreenLayer& fl : snap.fullscreenLayers) {
        if (fl.trackId != trackId) continue;
        out.as    = PlacedRect::As::Fullscreen;
        out.rect  = fl.hasBox ? Rect{ fl.boxX, fl.boxY, fl.boxW, fl.boxH }
                              : Rect{ 0.0f, 0.0f, 1.0f, 1.0f };
        out.unitW = 1.0f;
        out.unitH = 1.0f;
        return out;
    }
    return out;
}

} // namespace
} // namespace xleth::legacy

// ── Free layers (project schema v11) ──────────────────────────────────────────
Timeline::FreeLayerMigration Timeline::migrateToFreeLayers(const nlohmann::json& gridLayout) {
    using xleth::keycurve::BezierHandles;
    using xleth::keycurve::Interp;
    using namespace xleth::legacy;
    FreeLayerMigration stats;

    const SavedGrid saved = readSavedGrid(
        gridLayout, [&](int trackId) { return m_tracks.count(trackId) != 0; });

    // The arrangement over time: the default snapshot from the start, then
    // every cue that still resolves (a dangling cue is absent, as it always was).
    struct State { int64_t tick; const GridSnapshot* snap; const GridCue* cue; };
    std::vector<State> states{ { 0, saved.base(), nullptr } };
    for (const GridCue& cue : saved.cues) {
        const GridSnapshot* s = saved.find(cue.snapshotId);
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

        // Landings: the lead-in is cut where it would run into the cue before.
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
                    d.from = edgeFromRect(P[i].rect, l.edgeAngleDeg);
                else
                    d.from = growFromRect(P[i].rect);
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
    stats.cues      = static_cast<int>(saved.cues.size());
    stats.snapshots = static_cast<int>(saved.snapshots.size());

    const GridSnapshot& only = *states[0].snap;
    m_snapshotId                  = only.id;
    m_snapshotName                = only.name;
    m_gridLayout.columns          = only.columns;     // columns / rows / gap: for Auto-arrange
    m_gridLayout.rows             = only.rows;
    m_gridLayout.gapScale         = only.gapScale;
    m_gridLayout.fullscreenLayers = std::move(layers);
    return stats;
}
