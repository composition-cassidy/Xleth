// test_legacy_grid.cpp — the reader for projects saved before schema v11
// (model/LegacyGrid.h).
//
// CPU only: links XlethEngineModel. Covers
//   [N] TrackLanding::normalize and the list sanitizer
//   [J] a cue's landings: every field, defaults, malformed entries
//   [T] a cue's transition: every field, defaults, malformed easing, ranges
//   [F] where an Edge Landing starts
// What the converter makes of all that: test_free_layer_migration.
//
// Pass: prints "ALL TESTS PASSED" and exits 0.

#include "model/LegacyGrid.h"

#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

static int g_passed = 0;
static int g_failed = 0;

#define CHECK(cond, msg)                                             \
    do {                                                             \
        if (cond) {                                                  \
            ++g_passed;                                              \
        } else {                                                     \
            std::cerr << "  FAIL [" << __LINE__ << "] " << msg << "\n"; \
            ++g_failed;                                              \
        }                                                            \
    } while (0)

#define CHECK_NEAR(a, b, tol, msg) \
    CHECK(std::abs((double)(a) - (double)(b)) < (tol), msg)

namespace {

using namespace xleth::legacy;
using Landing = TrackLanding;

// Bitwise float equality.
bool sameBits(float a, float b) {
    return std::memcmp(&a, &b, sizeof(float)) == 0;
}

// Field-wise, because the struct has padding a memcmp would also compare.
bool sameLanding(const TrackLanding& a, const TrackLanding& b) {
    return a.trackId == b.trackId && a.leadInTicks == b.leadInTicks && a.from == b.from
        && sameBits(a.edgeAngleDeg, b.edgeAngleDeg)
        && sameBits(a.customX, b.customX) && sameBits(a.customY, b.customY)
        && sameBits(a.customW, b.customW) && sameBits(a.customH, b.customH)
        && sameBits(a.fromOpacity, b.fromOpacity)
        && sameBits(a.easing.x1, b.easing.x1) && sameBits(a.easing.y1, b.easing.y1)
        && sameBits(a.easing.x2, b.easing.x2) && sameBits(a.easing.y2, b.easing.y2);
}

Landing make(int trackId, Landing::From from, int64_t leadIn) {
    Landing l;
    l.trackId = trackId;
    l.from = from;
    l.leadInTicks = leadIn;
    return l;
}

// Reads a project whose one cue is `cue` (its tick and snapshot are filled in).
SavedGrid readCue(nlohmann::json cue) {
    cue["tick"] = 3840;
    cue["snapshotId"] = "base";
    const nlohmann::json gl = {
        { "activeSnapshotId", "base" }, { "defaultSnapshotId", "base" },
        { "snapshots", nlohmann::json::array({ { { "id", "base" }, { "name", "Base" } } }) },
        { "cues", nlohmann::json::array({ cue }) },
    };
    return readSavedGrid(gl, [](int) { return true; });
}

// ─── [N] normalize ───────────────────────────────────────────────────────────

void testNormalize() {
    std::cout << "[N] TrackLanding::normalize + sanitizeTrackLandings\n";

    {
        Landing l;
        CHECK(l.trackId == -1, "default trackId is -1");
        CHECK(l.leadInTicks == 960, "default lead-in is one beat");
        CHECK(l.from == Landing::From::Edge, "default From is Edge");
        CHECK(l.edgeAngleDeg == 270.0f, "default edge angle is 270 (bottom)");
        CHECK(l.fromOpacity == 1.0f, "default fromOpacity is 1 (no fade)");
        CHECK(l.easing.x1 == 0.22f && l.easing.y1 == 1.0f
              && l.easing.x2 == 0.36f && l.easing.y2 == 1.0f,
              "default easing is Land (0.22, 1, 0.36, 1)");
        CHECK(Landing::kMaxLeadInTicks == 960 * 16, "max lead-in is 4 bars of 4/4");
        CHECK(Landing::kMaxLandingsPerCue == 16, "at most 16 landings per cue");
        const Landing before = l;
        l.normalize();
        CHECK(sameLanding(before, l),
              "normalize leaves a default landing untouched");
    }
    {
        Landing l;
        l.leadInTicks = -5;
        l.normalize();
        CHECK(l.leadInTicks == 0, "negative lead-in clamps to 0");
        l.leadInTicks = 999999999;
        l.normalize();
        CHECK(l.leadInTicks == Landing::kMaxLeadInTicks, "huge lead-in clamps to the max");
    }
    {
        Landing l;
        l.edgeAngleDeg = -90.0f;  l.normalize();
        CHECK_NEAR(l.edgeAngleDeg, 270.0, 1e-4, "-90 wraps to 270");
        l.edgeAngleDeg = 720.0f;  l.normalize();
        CHECK_NEAR(l.edgeAngleDeg, 0.0, 1e-4, "720 wraps to 0");
        l.edgeAngleDeg = 450.0f;  l.normalize();
        CHECK_NEAR(l.edgeAngleDeg, 90.0, 1e-4, "450 wraps to 90");
        l.edgeAngleDeg = -1e-9f;  l.normalize();
        CHECK(l.edgeAngleDeg >= 0.0f && l.edgeAngleDeg < 360.0f,
              "a tiny negative angle stays inside [0, 360)");
        l.edgeAngleDeg = std::numeric_limits<float>::quiet_NaN();  l.normalize();
        CHECK(l.edgeAngleDeg == 270.0f, "a non-finite angle resets to the default");
    }
    {
        Landing l;
        l.customX = -1.0f; l.customY = 2.0f; l.customW = -0.5f; l.customH = 3.0f;
        l.normalize();
        CHECK(l.customX == 0.0f && l.customY == 1.0f && l.customW == 0.0f && l.customH == 1.0f,
              "custom rect clamps to [0,1] with w,h >= 0");
        l.customX = std::numeric_limits<float>::infinity();
        l.customW = std::numeric_limits<float>::quiet_NaN();
        l.normalize();
        CHECK(l.customX == 0.0f && l.customW == 0.0f, "non-finite custom fields reset to 0");
    }
    {
        Landing l;
        l.fromOpacity = -0.2f;  l.normalize();
        CHECK(l.fromOpacity == 0.0f, "fromOpacity clamps at 0");
        l.fromOpacity = 1.7f;   l.normalize();
        CHECK(l.fromOpacity == 1.0f, "fromOpacity clamps at 1");
        l.fromOpacity = std::numeric_limits<float>::quiet_NaN();  l.normalize();
        CHECK(l.fromOpacity == 1.0f, "non-finite fromOpacity resets to 1");
    }
    {
        Landing l;
        l.easing.x1 = std::numeric_limits<float>::quiet_NaN();
        l.normalize();
        CHECK(l.easing.x1 == 0.22f && l.easing.y1 == 1.0f
              && l.easing.x2 == 0.36f && l.easing.y2 == 1.0f,
              "a non-finite easing resets to Land, not to linear");
        l.easing = SnapshotTransitionEasingCurve{ 1.5f, -0.5f, 0.5f, 2.0f };
        l.normalize();
        CHECK(l.easing.x1 == 1.0f && l.easing.y1 == 0.0f && l.easing.y2 == 1.0f,
              "easing control points clamp to [0,1]");
    }
    {
        Landing l;
        l.from = static_cast<Landing::From>(9);
        l.normalize();
        CHECK(l.from == Landing::From::Edge, "an out-of-range From resets to Edge");
    }
    {
        CHECK(stringToTrackLandingFrom("edge") == Landing::From::Edge, "from: edge");
        CHECK(stringToTrackLandingFrom("grow") == Landing::From::Grow, "from: grow");
        CHECK(stringToTrackLandingFrom("whereItWas") == Landing::From::WhereItWas, "from: whereItWas");
        CHECK(stringToTrackLandingFrom("custom") == Landing::From::Custom, "from: custom");
        CHECK(stringToTrackLandingFrom("magicMove") == Landing::From::Edge,
              "an unknown from string loads as edge");
    }
    {
        // De-duplicate: the later entry wins and keeps the earlier position.
        std::vector<Landing> list;
        list.push_back(make(7, Landing::From::Edge, 100));
        list.push_back(make(8, Landing::From::Grow, 200));
        list.push_back(make(7, Landing::From::Custom, 300));
        list.push_back(make(-1, Landing::From::Grow, 400));
        sanitizeTrackLandings(list);
        CHECK(list.size() == 2, "duplicate trackId and a missing trackId are removed");
        CHECK(list[0].trackId == 7 && list[0].from == Landing::From::Custom
              && list[0].leadInTicks == 300, "the later entry for a track wins");
        CHECK(list[1].trackId == 8, "list order is otherwise kept");
    }
    {
        std::vector<Landing> list;
        for (int i = 0; i < 20; ++i) list.push_back(make(i, Landing::From::Edge, 960));
        list[3].leadInTicks = -99;
        sanitizeTrackLandings(list);
        CHECK(list.size() == 16, "entries past 16 are rejected");
        CHECK(list.back().trackId == 15, "the first 16 are the ones kept");
        CHECK(list[3].leadInTicks == 0, "sanitize normalizes every entry");
    }
}

// ─── [J] a cue's landings ────────────────────────────────────────────────────

void testLandings() {
    std::cout << "[J] a cue's landings: fields, defaults, malformed entries\n";

    // Every field off its default.
    Landing a = make(1, Landing::From::WhereItWas, 960);
    a.fromOpacity = 0.7f;
    Landing b = make(2, Landing::From::Edge, 480);
    b.edgeAngleDeg = 90.0f;
    b.easing = SnapshotTransitionEasingCurve{ 0.65f, 0.0f, 0.35f, 1.0f };
    Landing c = make(3, Landing::From::Custom, 1920);
    c.customX = 0.25f; c.customY = 0.5f; c.customW = 0.125f; c.customH = 0.75f;
    c.fromOpacity = 0.0f;
    const Landing d = make(4, Landing::From::Grow, 0);
    const SavedGrid full = readCue({
        { "transition", { {"enabled", true}, {"type", "push"},
                          {"startOffsetTicks", 480}, {"endOffsetTicks", 480} } },
        { "landings", nlohmann::json::array({
            { {"trackId", 1}, {"from", "whereItWas"}, {"leadInTicks", 960}, {"fromOpacity", 0.7f} },
            { {"trackId", 2}, {"from", "edge"}, {"leadInTicks", 480}, {"edgeAngleDeg", 90.0f},
              {"easing", { {"x1", 0.65f}, {"y1", 0.0f}, {"x2", 0.35f}, {"y2", 1.0f} }} },
            { {"trackId", 3}, {"from", "custom"}, {"leadInTicks", 1920}, {"fromOpacity", 0.0f},
              {"custom", { {"x", 0.25f}, {"y", 0.5f}, {"w", 0.125f}, {"h", 0.75f} }} },
            { {"trackId", 4}, {"from", "grow"}, {"leadInTicks", 0} },
        }) },
    });
    CHECK(full.cues.size() == 1 && full.cues[0].landings.size() == 4, "all four landings load");
    if (full.cues.size() == 1 && full.cues[0].landings.size() == 4) {
        const Landing want[4] = { a, b, c, d };
        bool same = true;
        for (int i = 0; i < 4; ++i)
            same = same && sameLanding(full.cues[0].landings[i], want[i]);
        CHECK(same, "every landing field is read exactly");
        CHECK(full.cues[0].transition.enabled && full.cues[0].transition.endOffsetTicks == 480,
              "the cue's transition is read beside its landings");
    }

    // Defaults: an entry that names only its track, an unknown from string, and
    // wrong-typed fields.
    const SavedGrid sparse = readCue({ { "landings", nlohmann::json::array({
        { {"trackId", 1} },
        { {"trackId", 2}, {"from", "teleport"}, {"leadInTicks", "soon"},
          {"fromOpacity", 5.0}, {"edgeAngleDeg", -90.0} },
        { {"from", "grow"} },                    // no trackId: dropped
        "not an object",
        { {"trackId", 1}, {"from", "grow"} },    // duplicate: later wins
    }) } });
    CHECK(sparse.cues.size() == 1 && sparse.cues[0].landings.size() == 2,
          "entries without a track are dropped and duplicates collapse");
    if (sparse.cues.size() == 1 && sparse.cues[0].landings.size() == 2) {
        const Landing& first = sparse.cues[0].landings[0];
        CHECK(first.trackId == 1 && first.from == Landing::From::Grow,
              "the later duplicate wins on load");
        CHECK(first.leadInTicks == 960 && first.fromOpacity == 1.0f
              && first.edgeAngleDeg == 270.0f && first.easing.x1 == 0.22f,
              "omitted fields load as their defaults");
        const Landing& second = sparse.cues[0].landings[1];
        CHECK(second.from == Landing::From::Edge, "an unknown from string loads as edge");
        CHECK(second.leadInTicks == 960, "a wrong-typed field falls back to its default");
        CHECK(second.fromOpacity == 1.0f, "an out-of-range value is normalized on load");
        CHECK_NEAR(second.edgeAngleDeg, 270.0, 1e-4, "the angle is wrapped on load");
    }

    const SavedGrid none = readCue(nlohmann::json::object());
    CHECK(none.cues.size() == 1 && none.cues[0].landings.empty(),
          "a cue without a landings key loads with no landings");
}

// ─── [T] a cue's transition ──────────────────────────────────────────────────

void testTransition() {
    std::cout << "[T] a cue's transition: fields, defaults, malformed easing, ranges\n";

    CHECK(!readCue(nlohmann::json::object()).cues[0].transition.enabled,
          "cue with no transition key loads as a hard cut");

    const nlohmann::json saved = {
        {"enabled", true}, {"startOffsetTicks", 480}, {"endOffsetTicks", 240},
        {"type", "lineSweep"}, {"geomAngleDeg", 45.0}, {"edgeSoftness", 0.04},
        {"zoomAmount", 0.22}, {"dissolveGrainPx", 6}, {"radialOriginX", 0.25},
        {"radialOriginY", 0.75}, {"pixelateMaxBlockPx", 48}, {"glitchIntensity", 0.8},
        {"glitchBlockPx", 40}, {"blurRadiusPx", 22.0}, {"displacementAmount", 0.11},
        {"displacementScale", 9.0}, {"effectSeed", 77},
        {"freezeOutgoing", true},   // retired; written by older builds, ignored
        {"easing", { {"startToPin", { {"x1", 0.42}, {"y1", 0.0}, {"x2", 1.0}, {"y2", 1.0} }},
                     {"pinToEnd",   { {"x1", 0.0},  {"y1", 0.0}, {"x2", 0.58}, {"y2", 1.0} }} }},
    };
    const SnapshotTransition rt = readCue({ {"transition", saved} }).cues[0].transition;
    CHECK(rt.enabled == true
          && rt.startOffsetTicks == 480
          && rt.endOffsetTicks == 240
          && rt.type == SnapshotTransition::Type::LineSweep
          && std::abs(rt.geomAngleDeg - 45.0f) < 1e-6f
          && std::abs(rt.edgeSoftness - 0.04f) < 1e-6f
          && std::abs(rt.zoomAmount - 0.22f) < 1e-6f
          && rt.dissolveGrainPx == 6
          && std::abs(rt.radialOriginX - 0.25f) < 1e-6f
          && std::abs(rt.radialOriginY - 0.75f) < 1e-6f
          && rt.pixelateMaxBlockPx == 48
          && std::abs(rt.glitchIntensity - 0.8f) < 1e-6f
          && rt.glitchBlockPx == 40
          && std::abs(rt.blurRadiusPx - 22.0f) < 1e-6f
          && std::abs(rt.displacementAmount - 0.11f) < 1e-6f
          && std::abs(rt.displacementScale - 9.0f) < 1e-6f
          && rt.effectSeed == 77
          && std::abs(rt.startToPinEasing.x1 - 0.42f) < 1e-6f
          && std::abs(rt.pinToEndEasing.x2 - 0.58f) < 1e-6f,
          "every transition field is read");

    // Each malformed half repairs independently; valid numeric coordinates clamp.
    nlohmann::json malformed = saved;
    malformed["easing"]["startToPin"] = { {"x1", -2.0}, {"y1", 3.0}, {"x2", 0.25}, {"y2", 0.75} };
    malformed["easing"]["pinToEnd"].erase("y2");
    const SnapshotTransition repairedTr = readCue({ {"transition", malformed} }).cues[0].transition;
    CHECK_NEAR(repairedTr.startToPinEasing.x1, 0.0f, 1e-6,
               "out-of-range easing coordinate clamps low");
    CHECK_NEAR(repairedTr.startToPinEasing.y1, 1.0f, 1e-6,
               "out-of-range easing coordinate clamps high");
    CHECK(repairedTr.pinToEndEasing.isLinear(),
          "incomplete easing half repairs to linear independently");

    // The oldest cue transitions have only a type, a window and an angle.
    const SnapshotTransition olderTr = readCue({ {"transition", {
        {"enabled", true}, {"type", "lineSweep"}, {"startOffsetTicks", 480},
        {"endOffsetTicks", 240}, {"geomAngleDeg", 45.0} }} }).cues[0].transition;
    CHECK_NEAR(olderTr.edgeSoftness, SnapshotTransition::kDefaultEdgeSoftness, 1e-6,
               "missing edge softness receives its default");
    CHECK_NEAR(olderTr.zoomAmount, SnapshotTransition::kDefaultZoomAmount, 1e-6,
               "missing zoom amount receives its default");
    CHECK(olderTr.dissolveGrainPx == SnapshotTransition::kDefaultDissolveGrainPx,
          "missing dissolve grain receives its default");
    CHECK_NEAR(olderTr.radialOriginX, SnapshotTransition::kDefaultRadialOriginX, 1e-6,
               "missing radial origin receives its default");
    CHECK(olderTr.pixelateMaxBlockPx == SnapshotTransition::kDefaultPixelateMaxBlockPx,
          "missing pixelate block size receives its default");
    CHECK_NEAR(olderTr.glitchIntensity, SnapshotTransition::kDefaultGlitchIntensity, 1e-6,
               "missing glitch intensity receives its default");
    CHECK_NEAR(olderTr.blurRadiusPx, SnapshotTransition::kDefaultBlurRadiusPx, 1e-6,
               "missing blur radius receives its default");
    CHECK_NEAR(olderTr.displacementAmount, SnapshotTransition::kDefaultDisplacementAmount, 1e-6,
               "missing displacement strength receives its default");
    CHECK(olderTr.effectSeed == SnapshotTransition::kDefaultEffectSeed,
          "missing procedural seed receives its default");

    SnapshotTransition invalid;
    invalid.startOffsetTicks = -1;
    invalid.endOffsetTicks = -2;
    invalid.geomAngleDeg = -90.0f;
    invalid.edgeSoftness = std::numeric_limits<float>::infinity();
    invalid.zoomAmount = 99.0f;
    invalid.dissolveGrainPx = 99;
    invalid.radialOriginX = -1.0f;
    invalid.radialOriginY = std::numeric_limits<float>::quiet_NaN();
    invalid.pixelateMaxBlockPx = 999;
    invalid.glitchIntensity = -2.0f;
    invalid.glitchBlockPx = 1;
    invalid.blurRadiusPx = 999.0f;
    invalid.displacementAmount = std::numeric_limits<float>::infinity();
    invalid.displacementScale = 0.0f;
    invalid.effectSeed = 999999;
    invalid.normalize();
    const SnapshotTransition& normalized = invalid;
    CHECK(normalized.startOffsetTicks == 0 && normalized.endOffsetTicks == 0,
          "negative transition offsets clamp to zero");
    CHECK_NEAR(normalized.geomAngleDeg, 270.0f, 1e-6,
               "transition direction normalizes into 0..360");
    CHECK_NEAR(normalized.edgeSoftness, SnapshotTransition::kDefaultEdgeSoftness, 1e-6,
               "non-finite edge softness repairs to default");
    CHECK_NEAR(normalized.zoomAmount, SnapshotTransition::kMaxZoomAmount, 1e-6,
               "zoom amount clamps high");
    CHECK(normalized.dissolveGrainPx == SnapshotTransition::kMaxDissolveGrainPx,
          "dissolve grain clamps high");
    CHECK_NEAR(normalized.radialOriginX, 0.0f, 1e-6,
               "radial origin clamps low");
    CHECK_NEAR(normalized.radialOriginY, SnapshotTransition::kDefaultRadialOriginY, 1e-6,
               "non-finite radial origin repairs to default");
    CHECK(normalized.pixelateMaxBlockPx == SnapshotTransition::kMaxPixelateMaxBlockPx,
          "pixelate block size clamps high");
    CHECK_NEAR(normalized.glitchIntensity, 0.0f, 1e-6,
               "glitch intensity clamps low");
    CHECK(normalized.glitchBlockPx == 4, "glitch slice height clamps low");
    CHECK_NEAR(normalized.blurRadiusPx, SnapshotTransition::kMaxBlurRadiusPx, 1e-6,
               "blur radius clamps high");
    CHECK_NEAR(normalized.displacementAmount, SnapshotTransition::kDefaultDisplacementAmount, 1e-6,
               "non-finite displacement strength repairs to default");
    CHECK_NEAR(normalized.displacementScale, 1.0f, 1e-6,
               "displacement scale clamps low");
    CHECK(normalized.effectSeed == SnapshotTransition::kMaxEffectSeed,
          "procedural seed clamps high");

    const SnapshotTransition::Type allTypes[] = {
        SnapshotTransition::Type::Crossfade, SnapshotTransition::Type::LineSweep,
        SnapshotTransition::Type::Push, SnapshotTransition::Type::Slide,
        SnapshotTransition::Type::Zoom, SnapshotTransition::Type::Dissolve,
        SnapshotTransition::Type::OutThenIn,
        SnapshotTransition::Type::RadialReveal, SnapshotTransition::Type::Pixelate,
        SnapshotTransition::Type::Glitch, SnapshotTransition::Type::BlurThrough,
        SnapshotTransition::Type::Displacement,
    };
    for (const auto type : allTypes) {
        CHECK(stringToSnapshotTransitionType(snapshotTransitionTypeToString(type)) == type,
              "every snapshot transition type string round-trips");
    }
    CHECK(stringToSnapshotTransitionType("futureUnknown") == SnapshotTransition::Type::Crossfade,
          "unknown transition type safely falls back to crossfade");
}

// ─── [F] From rects ──────────────────────────────────────────────────────────

void testEdgeRect() {
    std::cout << "[F] where an Edge Landing starts\n";

    // Cardinal angles: exactly off-canvas, touching the edge.
    const Rect lead{ 0.2625f, 0.2625f, 0.475f, 0.475f };
    const Rect left = edgeFromRect(lead, 0.0f);
    CHECK(left.x + left.w == 0.0f, "Edge 0: the right side touches the left edge exactly");
    CHECK(sameBits(left.y, lead.y) && sameBits(left.w, lead.w) && sameBits(left.h, lead.h),
          "Edge 0: a pure horizontal slide");
    const Rect top = edgeFromRect(lead, 90.0f);
    CHECK(top.y + top.h == 0.0f, "Edge 90: the bottom side touches the top edge exactly");
    CHECK(sameBits(top.x, lead.x) && sameBits(top.w, lead.w) && sameBits(top.h, lead.h),
          "Edge 90: a pure vertical slide");
    const Rect right = edgeFromRect(lead, 180.0f);
    CHECK(right.x == 1.0f, "Edge 180: the left side touches the right edge exactly");
    CHECK(sameBits(right.y, lead.y), "Edge 180: a pure horizontal slide");
    const Rect bottom = edgeFromRect(lead, 270.0f);
    CHECK(bottom.y == 1.0f, "Edge 270: the top side touches the bottom edge exactly");
    CHECK(sameBits(bottom.x, lead.x), "Edge 270: a pure vertical slide");

    // An off-centre rect at 45 degrees clears the nearer edge first.
    {
        const Rect to{ 0.1f, 0.6f, 0.2f, 0.2f };      // near the left, low
        const Rect from = edgeFromRect(to, 45.0f);
        CHECK(from.x + from.w == 0.0f, "Edge 45 off-centre: leaves through the nearer (left) edge");
        CHECK(from.y + from.h > 0.0f, "Edge 45 off-centre: still inside vertically, as the spec's min allows");
        CHECK_NEAR(from.x - to.x, from.y - to.y, 1e-6, "Edge 45 off-centre: still a diagonal slide");
    }

    // The other diagonals and a wrap.
    {
        const Rect to{ 0.25f, 0.25f, 0.5f, 0.5f };
        const auto a135 = edgeFromRect(to, 135.0f);   // from the top-right
        CHECK((a135.x == 1.0f || a135.y + a135.h == 0.0f) && a135.x > to.x && a135.y < to.y,
              "Edge 135: enters from the top-right");
        const auto a225 = edgeFromRect(to, 225.0f);   // from the bottom-right
        CHECK((a225.x == 1.0f || a225.y == 1.0f) && a225.x > to.x && a225.y > to.y,
              "Edge 225: enters from the bottom-right");
        const auto a315 = edgeFromRect(to, 315.0f);   // from the bottom-left
        CHECK((a315.x + a315.w == 0.0f || a315.y == 1.0f) && a315.x < to.x && a315.y > to.y,
              "Edge 315: enters from the bottom-left");
        const auto a360 = edgeFromRect(to, 360.0f);
        const auto a0   = edgeFromRect(to, 0.0f);
        CHECK(sameBits(a360.x, a0.x) && sameBits(a360.y, a0.y), "Edge 360 is Edge 0");
    }
}

} // namespace

int main() {
    testNormalize();
    testLandings();
    testTransition();
    testEdgeRect();

    std::cout << "\n" << g_passed << " passed, " << g_failed << " failed\n";
    if (g_failed == 0) {
        std::cout << "ALL TESTS PASSED\n";
        return 0;
    }
    std::cout << "FAILED\n";
    return 1;
}
