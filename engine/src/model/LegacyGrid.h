#pragma once

// ---------------------------------------------------------------------------
// LegacyGrid: used ONLY to open projects saved before schema v11.
//
// Those projects placed video with grid cells (GridSlot) and fullscreen layers,
// could hold several such arrangements (GridSnapshot), switched between them at
// ticks (GridCue, with an optional SnapshotTransition), and could fly a track
// into its cell ahead of a cue (TrackLanding). Free layers replaced all of it.
//
// Nothing here is kept in the Timeline. readSavedGrid() reads the project
// file's `gridLayout` object, and Timeline::migrateToFreeLayers() (defined in
// LegacyGrid.cpp) turns what it finds into layers and Track Motion keys. A v11
// project goes through the same reader: it holds one snapshot and no cues.
//
// The results are pinned by test_free_layer_migration.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "model/TimelineTypes.h"

namespace xleth::legacy {

// ─── GridSlot ─────────────────────────────────────────────────────────────────
// One track's cell. Coordinates run on a fine sub-unit grid: each column is
// kGridSubUnitsPerColumn equal pieces, each row kGridSubUnitsPerRow, so a full
// column spans kGridSubUnitsPerColumn. Projects before gridLayoutVersion 2 used
// HALF units (2 per axis); readSavedGrid scales them by kGridLegacyToFineScale.
constexpr int kGridSubUnitsPerColumn = 8;
constexpr int kGridSubUnitsPerRow    = 8;
constexpr int kGridLegacyToFineScale = 4;

struct GridSlot {
    int   trackId = -1;
    int   gridX   = 0;     // 0 .. columns*kGridSubUnitsPerColumn - 1
    int   gridY   = 0;     // 0 .. rows   *kGridSubUnitsPerRow    - 1
    int   spanX   = kGridSubUnitsPerColumn;
    int   spanY   = kGridSubUnitsPerRow;
    float opacity = 1.0f;
    int   zOrder  = 0;     // shared with FullscreenLayer::zOrder
    std::vector<nlohmann::json> eventActions;   // always empty
};

// ─── Slot -> canvas rect ──────────────────────────────────────────────────────
// The compositor's original expressions, kept operation for operation so a
// converted project draws where it always did (test_grid_rect_math checks this
// against a frozen copy). Rects are canvas-normalized (0..1, y down).

// The slot's rect BEFORE the gap: its placement on the fine grid. This is also
// the unit a Roam offset is measured in.
inline void slotCellRect(int cellCol, int cellRow, int spanX, int spanY,
                         int gridCols, int gridRows,
                         float& x, float& y, float& w, float& h) noexcept
{
    const float subCellW = 1.0f / (gridCols * static_cast<float>(kGridSubUnitsPerColumn));
    const float subCellH = 1.0f / (gridRows * static_cast<float>(kGridSubUnitsPerRow));

    x = cellCol * subCellW;
    y = cellRow * subCellH;
    w = spanX  * subCellW;
    h = spanY  * subCellH;
}

// Shrink a rect symmetrically by the gap. gapScale <= 0 leaves it untouched.
inline void insetSlotGap(float gapScale, float& x, float& y, float& w, float& h) noexcept
{
    if (gapScale > 0.0f) {
        const float sx = w * gapScale * 0.5f;
        const float sy = h * gapScale * 0.5f;
        x += sx;  y += sy;
        w -= sx * 2.0f;  h -= sy * 2.0f;
    }
}

// The gap a track is drawn with: its own override when it has one (>= 0),
// otherwise the layout's.
inline float effectiveSlotGap(float layoutGapScale, float trackGapScaleOverride) noexcept
{
    return (trackGapScaleOverride >= 0.0f) ? trackGapScaleOverride : layoutGapScale;
}

// The slot's DRAWN rect: placement, then gap. `gapScale` is the effective gap
// (see effectiveSlotGap).
inline void slotCanvasRect(int cellCol, int cellRow, int spanX, int spanY,
                           int gridCols, int gridRows, float gapScale,
                           float& x, float& y, float& w, float& h) noexcept
{
    slotCellRect(cellCol, cellRow, spanX, spanY, gridCols, gridRows, x, y, w, h);
    insetSlotGap(gapScale, x, y, w, h);
}

// ─── GridSnapshot ─────────────────────────────────────────────────────────────
// One arrangement: the grid's geometry and where it places every track.
struct GridSnapshot {
    std::string id;
    std::string name = "Base";
    int   columns  = 3;
    int   rows     = 3;
    float gapScale = 0.0f;
    std::vector<GridSlot>        slots;
    std::vector<FullscreenLayer> fullscreenLayers;
};

// ─── TrackLanding ─────────────────────────────────────────────────────────────
// One track's move into its slot in the cue's incoming snapshot (B), ending
// exactly on the cue pin (docs/XLETH_LANDING_SPEC.md). The move runs during the
// LEAD-IN before the pin: the track flies from a start rect to the rect its
// slot occupies in B, so the cut is seamless for that track.
//
// Owned by the GridCue for the same reason SnapshotTransition is: a snapshot is
// reused across many cues, and only the cue is an unambiguous boundary.
//
// Nothing here is baked: the destination is B's own slot, and a landing whose
// track, slot or snapshot is gone is skipped.
struct TrackLanding {
    static constexpr int64_t kDefaultLeadInTicks = 960;        // 1 beat @ 960 PPQ
    static constexpr int64_t kMaxLeadInTicks     = 960 * 16;   // 4 bars of 4/4
    static constexpr int     kMaxLandingsPerCue  = 16;
    static constexpr float   kDefaultEdgeAngleDeg = 270.0f;

    // Where the move starts.
    //   Edge       — off-canvas along edgeAngleDeg
    //   Grow       — a zero-size rect at the destination centre
    //   WhereItWas — the track's rect in the outgoing snapshot (A)
    //   Custom     — the stored canvas-normalized rect
    enum class From : uint8_t { Edge = 0, Grow = 1, WhereItWas = 2, Custom = 3 };

    int      trackId      = -1;
    int64_t  leadInTicks  = kDefaultLeadInTicks;
    From     from         = From::Edge;
    float    edgeAngleDeg = kDefaultEdgeAngleDeg;  // side it enters from: 0=left, 90=top,
                                                   // 180=right, 270=bottom (the convention
                                                   // of SnapshotTransition::geomAngleDeg)
    float    customX = 0.0f, customY = 0.0f, customW = 0.0f, customH = 0.0f;  // canvas-normalized
    float    fromOpacity  = 1.0f;       // 0..1, eases to 1.0 at the pin; 1.0 = no fade
    SnapshotTransitionEasingCurve easing{0.22f, 1.0f, 0.36f, 1.0f};  // "Land" (strong ease-out)

    void normalize() noexcept {
        leadInTicks = std::clamp<int64_t>(leadInTicks, 0, kMaxLeadInTicks);

        switch (from) {
            case From::Edge: case From::Grow: case From::WhereItWas: case From::Custom: break;
            default: from = From::Edge; break;
        }

        if (!std::isfinite(edgeAngleDeg)) {
            edgeAngleDeg = kDefaultEdgeAngleDeg;
        } else {
            edgeAngleDeg = std::fmod(edgeAngleDeg, 360.0f);
            if (edgeAngleDeg < 0.0f) edgeAngleDeg += 360.0f;
            if (edgeAngleDeg >= 360.0f) edgeAngleDeg = 0.0f;   // -1e-9 + 360 rounds up to 360
        }

        if (!std::isfinite(customX)) customX = 0.0f;
        if (!std::isfinite(customY)) customY = 0.0f;
        if (!std::isfinite(customW)) customW = 0.0f;
        if (!std::isfinite(customH)) customH = 0.0f;
        customX = std::clamp(customX, 0.0f, 1.0f);
        customY = std::clamp(customY, 0.0f, 1.0f);
        customW = std::clamp(customW, 0.0f, 1.0f);
        customH = std::clamp(customH, 0.0f, 1.0f);

        if (!std::isfinite(fromOpacity)) fromOpacity = 1.0f;
        fromOpacity = std::clamp(fromOpacity, 0.0f, 1.0f);

        // A non-finite curve resets to THIS struct's default ("Land"), not to
        // the linear default SnapshotTransitionEasingCurve::normalize falls to.
        if (!std::isfinite(easing.x1) || !std::isfinite(easing.y1)
            || !std::isfinite(easing.x2) || !std::isfinite(easing.y2))
            easing = SnapshotTransitionEasingCurve{0.22f, 1.0f, 0.36f, 1.0f};
        easing.normalize();
    }
};

// An unknown string loads as Edge.
inline TrackLanding::From stringToTrackLandingFrom(const std::string& s) {
    if (s == "grow")       return TrackLanding::From::Grow;
    if (s == "whereItWas") return TrackLanding::From::WhereItWas;
    if (s == "custom")     return TrackLanding::From::Custom;
    return TrackLanding::From::Edge;
}

// The one place a landing list is made valid. Every landing is normalized; an
// entry without a track is dropped; when a trackId appears more than once the
// LATER entry wins (it takes the earlier one's position); entries past
// kMaxLandingsPerCue are rejected.
inline void sanitizeTrackLandings(std::vector<TrackLanding>& landings) {
    std::vector<TrackLanding> out;
    out.reserve(std::min<size_t>(landings.size(),
                                 static_cast<size_t>(TrackLanding::kMaxLandingsPerCue)));
    for (TrackLanding& landing : landings) {
        if (landing.trackId < 0) continue;
        landing.normalize();
        auto same = std::find_if(out.begin(), out.end(),
            [&](const TrackLanding& l) { return l.trackId == landing.trackId; });
        if (same != out.end()) {
            *same = landing;
        } else if (out.size() < static_cast<size_t>(TrackLanding::kMaxLandingsPerCue)) {
            out.push_back(landing);
        }
    }
    landings = std::move(out);
}

// ─── GridCue ──────────────────────────────────────────────────────────────────
// From `tick` on, the snapshot `snapshotId` is in effect. Before the first cue
// it is the project's default snapshot. A cue whose snapshot is gone is skipped.
struct GridCue {
    TickTime           tick;
    std::string        snapshotId;   // -> GridSnapshot::id
    SnapshotTransition transition{}; // boundary animation; disabled default = hard cut
    std::vector<TrackLanding> landings;  // per-track moves ending on the pin; empty = none
};

// ─── The saved `gridLayout` object ────────────────────────────────────────────
//
//   { canvasWidth, canvasHeight, canvasAspectRatio, previewFps,   // GLOBAL
//     activeSnapshotId,                                           // -> snapshots[].id
//     defaultSnapshotId,                                          // -> Base snapshot
//     snapshots: [ GridSnapshot, ... ],                           // >=1 ("Base")
//     cues: [ GridCue, ... ] }                                    // time automation
//
// Each cue is { tick, snapshotId } and MAY carry an additive `transition` object
// { enabled, startOffsetTicks, endOffsetTicks, type, geomAngleDeg,
//   edgeSoftness, zoomAmount, dissolveGrainPx, radialOriginX, radialOriginY,
//   pixelateMaxBlockPx, glitchIntensity, glitchBlockPx, blurRadiusPx,
//   displacementAmount, displacementScale, effectSeed,
//   easing: { startToPin: {x1,y1,x2,y2}, pinToEnd: {x1,y1,x2,y2} } }
// describing the boundary animation at that cue. The transition object is written
// ONLY when enabled (omitted entirely for a hard cut) and defaults to a hard cut
// when absent, so projects saved before transitions existed load unchanged.
//
// A cue MAY also carry an additive `landings` array of
// { trackId, leadInTicks, from, edgeAngleDeg, custom: {x,y,w,h}, fromOpacity,
//   easing: {x1,y1,x2,y2} }
// (`from` is "edge" | "grow" | "whereItWas" | "custom"; unknown loads as edge).
// It is written ONLY when non-empty, and every field is optional on load, so a
// project without landings serializes byte-identically to before they existed.
//
// Projects older still have the arrangement (columns, rows, slots and
// fullscreenLayers, or a chorus / crash track) directly on the object.
struct SavedGrid {
    std::vector<GridSnapshot> snapshots;      // never empty after readSavedGrid
    std::vector<GridCue>      cues;           // sorted by tick
    std::string               activeId;       // the one being edited when it was saved
    std::string               defaultId;      // the one in effect before the first cue

    const GridSnapshot* find(const std::string& id) const;
    const GridSnapshot* active() const;       // the first one when its id is gone
    const GridSnapshot* base() const;         // the default, else the first
};

// `hasTrack` tells which track ids exist: a layer of any other track is dropped.
// Throws nlohmann::json's own exceptions on a wrong-typed field.
SavedGrid readSavedGrid(const nlohmann::json& gridLayout,
                        const std::function<bool(int)>& hasTrack);

// Canvas-normalized (0..1, y down).
struct Rect {
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
};

// Where an Edge Landing starts: `to`, slid off the canvas.
Rect edgeFromRect(const Rect& to, float angleDeg) noexcept;

} // namespace xleth::legacy
