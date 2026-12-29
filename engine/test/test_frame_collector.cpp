// test_frame_collector.cpp — Verifies FrameCollector collection + deduplication
// Uses mock Timeline/GridLayout/VideoEvent data — no GPU or decoder needed.

#include "cell_layers.h"
#include "render/FrameCollector.h"
#include "render/FrameCache.h"
#include "render/RenderClock.h"
#include "render/AnimationManager.h"
#include "render/VideoEventBuilder.h"
#include "render/VideoFlipApplier.h"
#include "model/Timeline.h"
#include "SyncManager.h"
#include "audio/ClipFade.h"
#include "model/NoteFade.h"
#include "model/SmartHold.h"

#include <algorithm>
// Force assert even in Release builds (NDEBUG is defined). build.bat only ever
// configures --config Release, whose default CMAKE_CXX_FLAGS_RELEASE defines
// NDEBUG — without this, every assert() below expands to ((void)0), the
// condition is never evaluated, and the suite prints "ALL TESTS PASSED"
// whether or not anything is correct. Same guard test_compositor.cpp uses.
#undef NDEBUG
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>

// ---------------------------------------------------------------------------
// Helper: build a VideoEvent
// ---------------------------------------------------------------------------
static VideoEvent makeEvent(int trackId, int sourceId, double startBeat,
                            double durationBeats, double sourceStartTime,
                            float opacity, int globalNoteIndex)
{
    VideoEvent ev{};
    ev.trackId         = trackId;
    ev.sourceId        = sourceId;
    ev.startBeat       = startBeat;
    ev.durationBeats   = durationBeats;
    ev.sourceStartTime = sourceStartTime;
    ev.layerIndex      = 0;
    ev.x = 0; ev.y = 0; ev.width = 1; ev.height = 1;
    ev.opacity         = opacity;
    ev.globalNoteIndex = globalNoteIndex;
    return ev;
}

static VideoFlipConfig makeEveryNoteSixStateConfig()
{
    VideoFlipConfig cfg;
    cfg.enabled = true;
    cfg.modifier.type = VideoFlipModifier::Type::EveryNote;
    cfg.startStateIndex = 0;
    cfg.states = {
        {"s0", Orientation::None,        ""},
        {"s1", Orientation::Horizontal,  ""},
        {"s2", Orientation::Vertical,    ""},
        {"s3", Orientation::Rotate180,   ""},
        {"s4", Orientation::Rotate90CW,  ""},
        {"s5", Orientation::Rotate90CCW, ""},
    };
    return cfg;
}

static const CellFrameRequest* findGridRequestForTrack(
    const std::vector<CellFrameRequest>& requests, int trackId)
{
    for (const auto& r : requests) {
        if (r.hasBox && r.trackId == trackId)
            return &r;
    }
    return nullptr;
}

static void requireFadeTest(bool condition, const char* message)
{
    if (condition) return;
    std::fprintf(stderr, "[TEST:FrameCollector] Fade assertion failed: %s\n", message);
    std::abort();
}

// Release-safe check (this suite builds with NDEBUG, so bare assert() vanishes —
// anything that must actually hold has to abort explicitly like this).
static void requireSwapTest(bool condition, const char* message)
{
    if (condition) return;
    std::fprintf(stderr, "[TEST:FrameCollector] Swap assertion failed: %s\n", message);
    std::abort();
}

int main()
{
    std::fprintf(stderr, "\n[TEST:FrameCollector] Starting collector tests...\n");

    // ── Setup: Timeline with a 4×4 grid ──────────────────────────────────────
    Timeline timeline(140.0, 48000.0);

    // Add two video sources
    SourceMedia srcA;
    srcA.filePath   = "video_A.mp4";
    srcA.hasVideo   = true;
    srcA.fps        = 30.0;
    srcA.duration   = 120.0;
    srcA.totalFrames = 3600;
    srcA.width = 1920; srcA.height = 1080;
    int srcAId = timeline.addSource(srcA);

    SourceMedia srcB;
    srcB.filePath   = "video_B.mp4";
    srcB.hasVideo   = true;
    srcB.fps        = 30.0;
    srcB.duration   = 60.0;
    srcB.totalFrames = 1800;
    srcB.width = 1280; srcB.height = 720;
    int srcBId = timeline.addSource(srcB);

    // Add regions pointing to each source
    SampleRegion regA;
    regA.sourceId  = srcAId;
    regA.startTime = 0.0;
    regA.endTime   = 120.0;
    regA.startFrame = 0;
    regA.endFrame   = 3599;
    timeline.addRegion(regA);

    SampleRegion regB;
    regB.sourceId  = srcBId;
    regB.startTime = 0.0;
    regB.endTime   = 60.0;
    regB.startFrame = 0;
    regB.endFrame   = 1799;
    timeline.addRegion(regB);

    // Add tracks: 4 pattern tracks + 1 chorus + 1 crash
    // Tracks for grid cells
    int trackIds[4];
    for (int i = 0; i < 4; ++i) {
        TrackInfo t;
        t.name = "Track " + std::to_string(i);
        t.type = TrackInfo::Type::Pattern;
        trackIds[i] = timeline.addTrack(t);
    }

    // Chorus track
    TrackInfo chorusTrack;
    chorusTrack.name = "Chorus";
    chorusTrack.type = TrackInfo::Type::Pattern;
    int chorusTrackId = timeline.addTrack(chorusTrack);

    // Crash track
    TrackInfo crashTrack;
    crashTrack.name = "Crash";
    crashTrack.type = TrackInfo::Type::Pattern;
    int crashTrackId = timeline.addTrack(crashTrack);

    // Setup grid layout: 2×2 grid, 4 cells
    GridLayout layout;
    layout.columns = 2;
    layout.rows    = 2;
    layout.fullscreenLayers.push_back({chorusTrackId,
        FullscreenLayerPlacement::BehindGrid, 1.0f});
    layout.fullscreenLayers.push_back({crashTrackId,
        FullscreenLayerPlacement::InFrontOfGrid, 0.7f});

    // Coordinates use fine-grid units (kGridSubUnitsPerColumn per column,
    // kGridSubUnitsPerRow per row). A full main cell has span = column.
    const int FCOL = kGridSubUnitsPerColumn;
    const int FROW = kGridSubUnitsPerRow;
    // Cell (0,0): trackIds[0]
    layout.fullscreenLayers.push_back(cellLayer(layout, trackIds[0],  0,    0,    FCOL, FROW, 1.0f, 0));
    // Cell (1,0): trackIds[1]
    layout.fullscreenLayers.push_back(cellLayer(layout, trackIds[1],  FCOL, 0,    FCOL, FROW, 0.8f, 1));
    // Cell (0,1): trackIds[2] — NOT assigned (gap: trackId = -1)
    layout.fullscreenLayers.push_back(cellLayer(layout, -1,           0,    FROW, FCOL, FROW, 1.0f, 2));
    // Cell (1,1): trackIds[3]
    layout.fullscreenLayers.push_back(cellLayer(layout, trackIds[3],  FCOL, FROW, FCOL, FROW, 0.5f, 3));

    timeline.setGridLayout(layout);

    // ── Build VideoEvents ────────────────────────────────────────────────────
    // At BPM=140, beat 0 = time 0, beat 1 = 60/140 = 0.4286s
    // Output frame 0 at 30fps = sample 0 = beat 0
    // Output frame 30 at 30fps = sample 48000 = time 1.0s = beat 2.333...

    // All 3 grid tracks (0, 1, 3) + chorus + crash have events active at beat 0.
    // Track 0 and Track 1 point to source A at SAME source time (0.0s) → dedup!
    // Track 3 points to source B at 1.0s
    // Chorus points to source A at 2.0s
    // Crash points to source B at 0.5s

    std::vector<VideoEvent> events;
    // Track 0: source A, frame at sourceStartTime=0.0
    events.push_back(makeEvent(trackIds[0], srcAId, 0.0, 4.0, 0.0, 1.0f, 0));
    // Track 1: source A, frame at sourceStartTime=0.0 (SAME as track 0 → dedup)
    events.push_back(makeEvent(trackIds[1], srcAId, 0.0, 4.0, 0.0, 0.9f, 1));
    // Track 2 has no slot assigned (trackId=-1), so no event needed
    // Track 3: source B, frame at sourceStartTime=1.0
    events.push_back(makeEvent(trackIds[3], srcBId, 0.0, 4.0, 1.0, 0.7f, 0));
    // Chorus: source A, frame at sourceStartTime=2.0
    events.push_back(makeEvent(chorusTrackId, srcAId, 0.0, 4.0, 2.0, 1.0f, 0));
    // Crash: source B, frame at sourceStartTime=0.5
    events.push_back(makeEvent(crashTrackId, srcBId, 0.0, 4.0, 0.5, 1.0f, 0));

    // ── Test 1: collectRequests ──────────────────────────────────────────────
    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 1: collectRequests ---\n");

        FrameCollector collector;
        AVRational fps = {30, 1};
        auto requests = collector.collectRequests(0, timeline, 48000, fps, events);

        // Expected: 3 grid cells (slot with trackId=-1 skipped) + 1 chorus + 1 crash = 5
        std::fprintf(stderr, "[TEST:FrameCollector] requests.size() = %d (expected 5)\n",
                     (int)requests.size());
        assert(requests.size() == 5);

        // Check fullscreen layer kinds
        int behindCount = 0, frontCount = 0;
        for (const auto& r : requests) {
            if (r.layerKind == CellLayerKind::FullscreenBehind && !r.hasBox) ++behindCount;
            if (r.layerKind == CellLayerKind::FullscreenInFront) ++frontCount;
        }
        assert(behindCount == 1);
        assert(frontCount == 1);
        std::fprintf(stderr, "[TEST:FrameCollector] behind=%d front=%d: PASSED\n",
                     behindCount, frontCount);

        // Check FS-front opacity: layer.opacity(0.7) * event.opacity(1.0) = 0.7
        for (const auto& r : requests) {
            if (r.layerKind == CellLayerKind::FullscreenInFront) {
                std::fprintf(stderr, "[TEST:FrameCollector] FS-front opacity=%.2f (expected 0.70)\n",
                             r.opacity);
                assert(std::abs(r.opacity - 0.7f) < 0.01f);
            }
        }

        // Check that slot opacity * event opacity is applied to grid cells
        for (const auto& r : requests) {
            if (r.hasBox && r.trackId == trackIds[1]) {
                // slot.opacity=0.8, event.opacity=0.9 → 0.72
                std::fprintf(stderr, "[TEST:FrameCollector] track1 opacity=%.2f (expected 0.72)\n",
                             r.opacity);
                assert(std::abs(r.opacity - 0.72f) < 0.01f);
            }
        }

        std::fprintf(stderr, "[TEST:FrameCollector] Test 1: PASSED\n");
    }

    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 1f: clip fade opacity ---\n");

        const AVRational fps = {30, 1};
        auto fadeEvents = events;
        VideoEvent& faded = fadeEvents[1]; // slot opacity 0.8, event opacity 0.9
        faded.fadeInPercent = 50.0f;

        FrameCollector startCollector;
        auto atStart = startCollector.collectRequests(0, timeline, 48000, fps, fadeEvents);
        const CellFrameRequest* startReq = findGridRequestForTrack(atStart, trackIds[1]);
        // Issue 8: a request resolving to (effectively) zero opacity is
        // culled before it ever reaches `requests` — never decoded, never
        // drawn — so "starts transparent" now means the request is ABSENT,
        // not present with opacity ~0.
        requireFadeTest(startReq == nullptr,
                        "fade-in starts transparent (opacity-culled, Issue 8)");

        // Frame 15 = 0.5s = 1.1666 beats at 140 BPM. The 4-beat event's 50%
        // fade spans 2 beats, so linear fade gain is 1.1666 / 2.
        constexpr int midFadeFrame = 15;
        const double midBeat = (midFadeFrame / 30.0) * (140.0 / 60.0);
        const float linearGain = static_cast<float>(midBeat / 2.0);
        FrameCollector midCollector;
        auto atMid = midCollector.collectRequests(
            midFadeFrame, timeline, 48000, fps, fadeEvents);
        const CellFrameRequest* midReq = findGridRequestForTrack(atMid, trackIds[1]);
        requireFadeTest(midReq != nullptr, "mid-fade request exists");
        requireFadeTest(std::abs(midReq->opacity - (0.8f * 0.9f * linearGain)) < 1.0e-4f,
                        "linear fade multiplies placement and event opacity");

        FrameCollector postCollector;
        auto afterFade = postCollector.collectRequests(30, timeline, 48000, fps, fadeEvents);
        const CellFrameRequest* postReq = findGridRequestForTrack(afterFade, trackIds[1]);
        requireFadeTest(postReq && std::abs(postReq->opacity - 0.72f) < 1.0e-4f,
                        "completed fade preserves base opacity");

        // A custom curve uses the same Bezier evaluator as the audio LUT.
        faded.fadeInX1 = 0.25f;
        faded.fadeInY1 = 0.10f;
        faded.fadeInX2 = 0.25f;
        faded.fadeInY2 = 1.00f;
        const float curvedGain = evaluateClipFadeBezier(
            linearGain,
            faded.fadeInX1, faded.fadeInY1, faded.fadeInX2, faded.fadeInY2);
        FrameCollector curveCollector;
        auto onCurve = curveCollector.collectRequests(
            midFadeFrame, timeline, 48000, fps, fadeEvents);
        const CellFrameRequest* curveReq = findGridRequestForTrack(onCurve, trackIds[1]);
        requireFadeTest(curveReq != nullptr, "custom-curve request exists");
        requireFadeTest(std::abs(curveReq->opacity - (0.8f * 0.9f * curvedGain)) < 1.0e-4f,
                        "video follows audio Bezier evaluator");

        // Frame 45 is beat 3.5, leaving 0.5 beat in a 2-beat fade-out.
        faded.fadeInPercent = 0.0f;
        faded.fadeOutPercent = 50.0f;
        faded.fadeOutX1 = 0.0f;
        faded.fadeOutY1 = 0.0f;
        faded.fadeOutX2 = 1.0f;
        faded.fadeOutY2 = 1.0f;
        FrameCollector outCollector;
        auto fadingOut = outCollector.collectRequests(45, timeline, 48000, fps, fadeEvents);
        const CellFrameRequest* outReq = findGridRequestForTrack(fadingOut, trackIds[1]);
        requireFadeTest(outReq && std::abs(outReq->opacity - (0.72f * 0.25f)) < 1.0e-4f,
                        "fade-out follows remaining clip time");
        requireFadeTest(evaluateClipFadeGain(
            1.0f, 0.0f, 50.0f,
            0.0f, 0.0f, 1.0f, 1.0f,
            0.0f, 0.0f, 1.0f, 1.0f) == 0.0f,
            "fade-out reaches zero at clip end");

        // Pattern/note-style events retain zero-fade defaults.
        requireFadeTest(events[0].fadeInPercent == 0.0f && events[0].fadeOutPercent == 0.0f,
                        "pattern events retain zero-fade defaults");
        std::fprintf(stderr, "[TEST:FrameCollector] Test 1f: PASSED\n");
    }

    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 1g: fade-out vs hold ---\n");
        TrackInfo* chorus = timeline.getTrackMutable(chorusTrackId);
        requireFadeTest(chorus != nullptr, "fullscreen hold track exists");
        chorus->videoHoldLastFrame = true;

        VideoEvent fadingBackdrop = makeEvent(
            chorusTrackId, srcAId, 0.0, 1.0, 2.0, 1.0f, 0);
        fadingBackdrop.fadeOutPercent = 50.0f;
        std::vector<VideoEvent> backdropEvents{fadingBackdrop};

        FrameCollector collector;
        const AVRational fps = {30, 1};
        auto beforeEnd = collector.collectRequests(
            12, timeline, 48000, fps, backdropEvents);
        bool sawActiveBackdrop = false;
        for (const auto& r : beforeEnd)
            if (r.trackId == chorusTrackId) sawActiveBackdrop = true;
        requireFadeTest(sawActiveBackdrop, "fading backdrop is active before event end");

        // Frame 13 is beyond beat 1.0. Hold must not resurrect the faded clip.
        auto afterEnd = collector.collectRequests(
            13, timeline, 48000, fps, backdropEvents);
        for (const auto& r : afterEnd)
            requireFadeTest(r.trackId != chorusTrackId,
                            "fade-out suppresses fullscreen hold after event end");

        chorus->videoHoldLastFrame = false;
        std::fprintf(stderr, "[TEST:FrameCollector] Test 1g: PASSED\n");
    }

    // ── Test 1j: Pattern-track automatic note fade (TrackInfo::noteFade) ─────
    // Every case below runs through collectRequests, the ONE path preview,
    // offline export and the snapshot-transition renderer all share, so a green
    // result here covers all three.
    //
    // trackIds[1] carries slot opacity 0.8 * event opacity 0.9 = 0.72 base, on a
    // 4-beat event starting at beat 0. Project tempo is 140 BPM and the output
    // is 30 fps, so output frame f sits at beat f/30 * 140/60.
    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 1j: note fade ---\n");

        const AVRational fps = {30, 1};
        const double bpm = 140.0;
        const double noteBeats = 4.0;
        const float  baseOpacity = 0.72f;
        auto beatAtFrame = [&](int f) { return (f / 30.0) * (bpm / 60.0); };

        TrackInfo* patTrack = timeline.getTrackMutable(trackIds[1]);
        requireFadeTest(patTrack != nullptr, "note-fade track exists");
        requireFadeTest(patTrack->type == TrackInfo::Type::Pattern,
                        "note-fade track is a Pattern track");
        requireFadeTest(!patTrack->noteFade.enabled,
                        "note fade is off by default (old projects render unchanged)");

        auto opacityAt = [&](int frame) -> float {
            FrameCollector c;
            auto reqs = c.collectRequests(frame, timeline, 48000, fps, events);
            const CellFrameRequest* r = findGridRequestForTrack(reqs, trackIds[1]);
            return r ? r->opacity : 0.0f;
        };

        // Disabled: bit-identical to no feature at all.
        requireFadeTest(std::abs(opacityAt(15) - baseOpacity) < 1.0e-4f,
                        "disabled note fade leaves opacity untouched");

        // ── FollowNoteLength ─────────────────────────────────────────────────
        // 50% of a 4-beat note = a 2-beat fade-in, the same envelope Test 1f
        // drives through the clip-fade fields - proving the two produce the same
        // curve from opposite ends of the pipeline.
        patTrack->noteFade = NoteFadeSettings{};
        patTrack->noteFade.enabled = true;
        patTrack->noteFade.fadeIn.mode = NoteFadeSettings::LengthMode::FollowNoteLength;
        patTrack->noteFade.fadeIn.percent = 50.0f;
        patTrack->noteFade.fadeOut.percent = 0.0f;
        {
            const float expected = baseOpacity * static_cast<float>(beatAtFrame(15) / 2.0);
            requireFadeTest(std::abs(opacityAt(15) - expected) < 1.0e-4f,
                            "FollowNoteLength fade-in scales with the note's own length");
            requireFadeTest(std::abs(opacityAt(30) - baseOpacity) < 1.0e-4f,
                            "note fade-in completes at the configured fraction");
        }

        // ── Division ─────────────────────────────────────────────────────────
        // D=4 is exactly one beat (4/D beats), the cap the feature offers. On a
        // 4-beat note that is a quarter of the note.
        patTrack->noteFade.fadeIn.mode = NoteFadeSettings::LengthMode::Division;
        patTrack->noteFade.fadeIn.divisionDenominator = 4;
        {
            const double fadeBeats = 1.0;
            const float expected = baseOpacity * static_cast<float>(beatAtFrame(9) / fadeBeats);
            requireFadeTest(std::abs(opacityAt(9) - expected) < 1.0e-4f,
                            "Division 1/4 fades over exactly one beat");
        }
        // D=16 is a sixteenth note, a quarter beat - a SHORTER fade, confirming
        // the 4/D orientation (a bigger denominator must not mean a longer fade).
        patTrack->noteFade.fadeIn.divisionDenominator = 16;
        {
            const double fadeBeats = 0.25;
            requireFadeTest(beatAtFrame(9) > fadeBeats,
                            "frame 9 is past a 1/16 fade");
            requireFadeTest(std::abs(opacityAt(9) - baseOpacity) < 1.0e-4f,
                            "Division 1/16 is shorter than 1/4, not longer");
        }

        // ── Milliseconds ─────────────────────────────────────────────────────
        // Tempo-independent: 200 ms at 140 BPM is 0.4666... beats.
        patTrack->noteFade.fadeIn.mode = NoteFadeSettings::LengthMode::Milliseconds;
        patTrack->noteFade.fadeIn.ms = 200.0f;
        {
            const double fadeBeats = 0.2 * (bpm / 60.0);
            const float expected = baseOpacity * static_cast<float>(beatAtFrame(3) / fadeBeats);
            requireFadeTest(std::abs(opacityAt(3) - expected) < 1.0e-4f,
                            "Milliseconds fade length is wall-clock, converted via BPM");
        }

        // ── Fade-out ─────────────────────────────────────────────────────────
        // Frame 45 is beat 3.5, leaving 0.5 beat of a 1-beat (25%) fade-out.
        patTrack->noteFade = NoteFadeSettings{};
        patTrack->noteFade.enabled = true;
        patTrack->noteFade.fadeIn.percent = 0.0f;
        patTrack->noteFade.fadeOut.mode = NoteFadeSettings::LengthMode::FollowNoteLength;
        patTrack->noteFade.fadeOut.percent = 25.0f;
        requireFadeTest(std::abs(opacityAt(45) - baseOpacity * 0.5f) < 1.0e-4f,
                        "fade-out follows the remaining note time");

        // ── Curve ────────────────────────────────────────────────────────────
        // A non-Linear curve must actually bend the ramp, and must agree with
        // the shared ClipFade bezier evaluator rather than a second one.
        patTrack->noteFade = NoteFadeSettings{};
        patTrack->noteFade.enabled = true;
        patTrack->noteFade.fadeIn.percent = 50.0f;
        patTrack->noteFade.fadeIn.curve = NoteFadeSettings::Curve::Smooth;
        patTrack->noteFade.fadeOut.percent = 0.0f;
        {
            const float linearProgress = static_cast<float>(beatAtFrame(15) / 2.0);
            const auto  cp = xleth::notefade::curvePoints(NoteFadeSettings::Curve::Smooth);
            const float expected = baseOpacity * evaluateClipFadeBezier(
                linearProgress, cp.x1, cp.y1, cp.x2, cp.y2);
            requireFadeTest(std::abs(opacityAt(15) - expected) < 1.0e-4f,
                            "note fade curve runs through the shared bezier evaluator");
            requireFadeTest(std::abs(expected - baseOpacity * linearProgress) > 1.0e-3f,
                            "Smooth curve actually differs from Linear");
        }

        // ── Saturation ───────────────────────────────────────────────────────
        // Two fixed-length fades that each outrun the note normalize to 50/50
        // and meet at the note's midpoint, where neither is still applying.
        patTrack->noteFade = NoteFadeSettings{};
        patTrack->noteFade.enabled = true;
        patTrack->noteFade.fadeIn.mode  = NoteFadeSettings::LengthMode::Milliseconds;
        patTrack->noteFade.fadeIn.ms    = 100000.0f;
        patTrack->noteFade.fadeOut.mode = NoteFadeSettings::LengthMode::Milliseconds;
        patTrack->noteFade.fadeOut.ms   = 100000.0f;
        {
            // Frame 30 is beat 2.333...; the exact midpoint (beat 2.0) is frame
            // 25.714..., so compare against the evaluator rather than a constant.
            const float progress = static_cast<float>(beatAtFrame(30) / noteBeats);
            const float expected = baseOpacity * evaluateClipFadeGain(
                progress, 100.0f, 100.0f,
                0.0f, 0.0f, 1.0f, 1.0f,
                0.0f, 0.0f, 1.0f, 1.0f);
            requireFadeTest(std::abs(opacityAt(30) - expected) < 1.0e-4f,
                            "over-long fades saturate at the note length, never past it");
        }

        // ── Pattern-track exclusivity ────────────────────────────────────────
        // The same config on a Clip track must render as if it were not there.
        patTrack->noteFade = NoteFadeSettings{};
        patTrack->noteFade.enabled = true;
        patTrack->noteFade.fadeIn.percent = 50.0f;
        patTrack->type = TrackInfo::Type::Clip;
        requireFadeTest(std::abs(opacityAt(15) - baseOpacity) < 1.0e-4f,
                        "note fade is ignored on a Clip track");
        patTrack->type = TrackInfo::Type::Pattern;

        // ── Fullscreen hold suppression ──────────────────────────────────────
        // Same rule Test 1g proves for the clip fade: a backdrop that faded out
        // must not snap back to full opacity via hold-last-frame.
        {
            TrackInfo* chorus = timeline.getTrackMutable(chorusTrackId);
            requireFadeTest(chorus != nullptr, "note-fade hold track exists");
            chorus->videoHoldLastFrame = true;
            chorus->noteFade = NoteFadeSettings{};
            chorus->noteFade.enabled = true;
            chorus->noteFade.fadeIn.percent = 0.0f;
            chorus->noteFade.fadeOut.percent = 50.0f;

            std::vector<VideoEvent> backdropEvents{
                makeEvent(chorusTrackId, srcAId, 0.0, 1.0, 2.0, 1.0f, 0)};

            FrameCollector c;
            auto beforeEnd = c.collectRequests(12, timeline, 48000, fps, backdropEvents);
            bool sawActive = false;
            for (const auto& r : beforeEnd)
                if (r.trackId == chorusTrackId) sawActive = true;
            requireFadeTest(sawActive, "note-faded backdrop is active before note end");

            auto afterEnd = c.collectRequests(13, timeline, 48000, fps, backdropEvents);
            for (const auto& r : afterEnd)
                requireFadeTest(r.trackId != chorusTrackId,
                                "note fade-out suppresses fullscreen hold after note end");

            chorus->videoHoldLastFrame = false;
            chorus->noteFade = NoteFadeSettings{};
        }

        // Leave the shared timeline exactly as the later tests expect it.
        patTrack->noteFade = NoteFadeSettings{};
        requireFadeTest(std::abs(opacityAt(15) - baseOpacity) < 1.0e-4f,
                        "note fade reset restores the base opacity");
        std::fprintf(stderr, "[TEST:FrameCollector] Test 1j: PASSED\n");
    }

    // ── Test 1h: per-track hold-last-frame THRESHOLD (beats) ──────────────────
    // A hold-enabled track may re-serve its held frame for at most
    // videoHoldLastFrameThresholdBeats after the producing clip ends; past that
    // the cell must behave exactly like a gap. Unlimited (< 0) must be
    // bit-identical to the pre-threshold behavior.
    //
    // Exercised through collectRequests — the ONE path preview, offline export
    // and snapshot transitions all share — so passing here means all three cut
    // at the same musical position.
    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 1h: hold threshold ---\n");
        TrackInfo* chorus = timeline.getTrackMutable(chorusTrackId);
        requireFadeTest(chorus != nullptr, "hold-threshold track exists");
        chorus->videoHoldLastFrame = true;

        // Clip spans beats [0, 1). No fade, so nothing suppresses the hold.
        // This timeline is 140bpm and the test renders at 30fps, so one beat is
        // 90/7 frames: beat(frame) = frame * 7/90. The frame numbers below are
        // chosen off that mapping (no integer frame lands exactly on beat 1.0).
        //   frame  7 -> beat 0.544 (in clip)   frame 25 -> beat 1.944 (+0.944)
        //   frame 13 -> beat 1.011 (+0.011)    frame 26 -> beat 2.022 (+1.022)
        //   frame 24 -> beat 1.867 (+0.867)    frame 45 -> beat 3.500 (+2.500)
        std::vector<VideoEvent> ev{
            makeEvent(chorusTrackId, srcAId, 0.0, 1.0, 2.0, 1.0f, 0)};
        const AVRational fps = {30, 1};

        auto servesHold = [&](FrameCollector& c, int64_t frame) {
            auto reqs = c.collectRequests(frame, timeline, 48000, fps, ev);
            for (const auto& r : reqs) if (r.trackId == chorusTrackId) return true;
            return false;
        };

        // Each sub-case gets a fresh collector, then primes the hold state by
        // collecting an in-clip frame first — the held frame only exists once
        // the clip has actually been served.

        // (a) Unlimited: holds arbitrarily far past the clip end.
        {
            FrameCollector c;
            chorus->videoHoldLastFrameThresholdBeats =
                TrackInfo::kHoldLastFrameThresholdUnlimited;
            requireFadeTest(servesHold(c, 7),  "unlimited: clip active mid-clip");
            requireFadeTest(servesHold(c, 13), "unlimited: holds just past clip end");
            requireFadeTest(servesHold(c, 45), "unlimited: still holds at +2.5 beats");
        }

        // (b) Finite 1-beat threshold: holds up to +1 beat, cuts after.
        {
            FrameCollector c;
            chorus->videoHoldLastFrameThresholdBeats = 1.0;
            requireFadeTest(servesHold(c, 7),  "threshold=1: clip active mid-clip");
            requireFadeTest(servesHold(c, 13), "threshold=1: holds at +0.011 beats");
            requireFadeTest(servesHold(c, 24), "threshold=1: holds at +0.867 beats");
            requireFadeTest(servesHold(c, 25), "threshold=1: holds at +0.944 beats");
            requireFadeTest(!servesHold(c, 26), "threshold=1: CUT at +1.022 beats");
            requireFadeTest(!servesHold(c, 45), "threshold=1: still cut at +2.5 beats");
        }

        // (c) Zero threshold: any elapsed time past the clip end is a gap.
        {
            FrameCollector c;
            chorus->videoHoldLastFrameThresholdBeats = 0.0;
            requireFadeTest(servesHold(c, 7),   "threshold=0: clip active mid-clip");
            requireFadeTest(!servesHold(c, 13), "threshold=0: cuts immediately past clip end");
        }

        // (d) A next clip arriving before the threshold expires fills the gap
        // exactly as before — the threshold must not cut inside a covered span.
        {
            FrameCollector c;
            chorus->videoHoldLastFrameThresholdBeats = 1.0;
            std::vector<VideoEvent> two{
                makeEvent(chorusTrackId, srcAId, 0.0, 1.0, 2.0, 1.0f, 0),
                makeEvent(chorusTrackId, srcAId, 1.5, 2.0, 2.0, 1.0f, 1)};
            auto serves2 = [&](int64_t frame) {
                auto reqs = c.collectRequests(frame, timeline, 48000, fps, two);
                for (const auto& r : reqs) if (r.trackId == chorusTrackId) return true;
                return false;
            };
            requireFadeTest(serves2(7),  "gap-filled: clip A active");
            requireFadeTest(serves2(15), "gap-filled: hold covers the 0.5-beat gap");
            requireFadeTest(serves2(30), "gap-filled: clip B active");
        }

        // (e) Threshold must be inert while hold is OFF — the untouched path.
        {
            FrameCollector c;
            chorus->videoHoldLastFrame = false;
            chorus->videoHoldLastFrameThresholdBeats = 8.0;
            requireFadeTest(servesHold(c, 7),   "hold off: clip active mid-clip");
            requireFadeTest(!servesHold(c, 13), "hold off: gap at clip end regardless of threshold");
        }

        chorus->videoHoldLastFrame = false;
        chorus->videoHoldLastFrameThresholdBeats =
            TrackInfo::kHoldLastFrameThresholdUnlimited;
        std::fprintf(stderr, "[TEST:FrameCollector] Test 1h: PASSED\n");
    }

    // ── Test 1m: Smart hold + Keep playing ────────────────────────────────────
    // Smart hold holds the short rests inside a phrase and leaves the long rest
    // between phrases (and the space after the last clip) blank. Keep playing
    // fills a held gap with the source running on, not a frozen frame, and
    // needs no primed state (a seek straight into the gap works).
    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 1m: smart hold / keep playing ---\n");
        namespace sh = xleth::smarthold;

        // Classifier.
        requireFadeTest(std::isinf(sh::thresholdBeats({})), "no gaps -> hold all");
        requireFadeTest(std::isinf(sh::thresholdBeats({0.25, 0.5, 0.25})),
                        "all gaps under a beat -> hold all");
        const double t1 = sh::thresholdBeats({0.5, 0.5, 6.5});
        requireFadeTest(t1 > 0.5 && t1 < 6.5, "phrase rests vs phrase break split between them");
        const double t2 = sh::thresholdBeats({0.125, 0.25, 0.75, 0.5, 5.0, 6.0, 0.25});
        requireFadeTest(t2 > 0.75 && t2 < 5.0, "screenshot-like clusters split at the big jump");
        requireFadeTest(sh::thresholdBeats({8.0, 8.0}) == sh::kFallbackThresholdBeats,
                        "uniform long gaps fall back to one bar (blank)");
        const auto g = sh::gapsBetween({{0, 1}, {0.5, 2}, {3, 4}, {4, 5}});
        requireFadeTest(g.size() == 1 && std::abs(g[0] - 1.0) < 1e-12,
                        "overlaps and butted clips merge; one 1-beat gap");

        TrackInfo* chorus = timeline.getTrackMutable(chorusTrackId);
        chorus->videoHoldLastFrame = true;
        chorus->videoHoldLastFrameThresholdBeats = TrackInfo::kHoldLastFrameThresholdUnlimited;

        // 140 bpm @ 30 fps: beat(frame) = frame * 7/90.
        // Phrase 1: [0,.5) [1,1.5)   rest 6.5   Phrase 2: [8,8.5) [9,9.5)
        std::vector<VideoEvent> ev{
            makeEvent(chorusTrackId, srcAId, 0.0, 0.5, 2.0, 1.0f, 0),
            makeEvent(chorusTrackId, srcAId, 1.0, 0.5, 2.0, 1.0f, 1),
            makeEvent(chorusTrackId, srcAId, 8.0, 0.5, 2.0, 1.0f, 2),
            makeEvent(chorusTrackId, srcAId, 9.0, 0.5, 2.0, 1.0f, 3)};
        const AVRational fps = {30, 1};
        auto served = [&](FrameCollector& c, int64_t frame) -> const CellFrameRequest* {
            auto& reqs = c.collectRequests(frame, timeline, 48000, fps, ev);
            for (const auto& r : reqs) if (r.trackId == chorusTrackId) return &r;
            return nullptr;
        };

        // (a) Smart + freeze.
        {
            chorus->videoHoldSmart = true;
            chorus->videoHoldKeepPlaying = false;
            FrameCollector c;
            requireFadeTest(served(c, 3)   != nullptr, "smart: clip active");
            requireFadeTest(served(c, 10)  != nullptr, "smart: holds the 0.5-beat phrase rest");
            requireFadeTest(served(c, 15)  != nullptr, "smart: next clip active");
            requireFadeTest(served(c, 39)  == nullptr, "smart: phrase break is blank");
            requireFadeTest(served(c, 105) != nullptr, "smart: phrase 2 active");
            requireFadeTest(served(c, 113) != nullptr, "smart: holds phrase 2 rest");
            requireFadeTest(served(c, 118) != nullptr, "smart: last clip active");
            requireFadeTest(served(c, 155) == nullptr, "smart: blank after the last clip");
        }
        // (b) Keep playing (no smart): the source runs on through the gap.
        {
            chorus->videoHoldSmart = false;
            chorus->videoHoldKeepPlaying = true;
            FrameCollector c;
            const CellFrameRequest* r = served(c, 10);   // seek straight into the gap
            requireFadeTest(r != nullptr, "keep playing: fills a gap with no primed state");
            const int64_t f10 = r->sourceFrameIndex;
            // beat 0.7778 of an event starting at source 2.0 s: 2.333 s -> frame ~70
            requireFadeTest(f10 >= 69 && f10 <= 71, "keep playing: source time continues from the clip");
            r = served(c, 12);
            requireFadeTest(r != nullptr && r->sourceFrameIndex > f10, "keep playing: advances frame to frame");
            requireFadeTest(served(c, 39) != nullptr, "keep playing w/o smart: long rest still filled");

            // Freeze for comparison: the same gap frame shows the clip's last frame.
            chorus->videoHoldKeepPlaying = false;
            FrameCollector cf;
            requireFadeTest(served(cf, 10) == nullptr, "freeze: needs a primed hold (unchanged)");
            const CellFrameRequest* live = served(cf, 6);
            requireFadeTest(live != nullptr, "freeze: primed");
            const int64_t lastLive = live->sourceFrameIndex;
            r = served(cf, 10);
            requireFadeTest(r != nullptr && r->sourceFrameIndex == lastLive, "freeze: frozen frame");
            requireFadeTest(lastLive < f10, "keep playing is ahead of the frozen frame");
        }
        // (c) Smart + keep playing: blank break, playing rests.
        {
            chorus->videoHoldSmart = true;
            chorus->videoHoldKeepPlaying = true;
            FrameCollector c;
            requireFadeTest(served(c, 10) != nullptr, "smart+play: rest filled");
            requireFadeTest(served(c, 39) == nullptr, "smart+play: break blank");
            requireFadeTest(served(c, 155) == nullptr, "smart+play: tail blank");
        }

        chorus->videoHoldSmart = false;
        chorus->videoHoldKeepPlaying = false;
        chorus->videoHoldLastFrame = false;
        std::fprintf(stderr, "[TEST:FrameCollector] Test 1m: PASSED\n");
    }

    // ── Test 1i: opacity cull must not masquerade as a timeline gap (Issue 8) ──
    // A BehindGrid layer whose event resolves to opacity ~0 while still ACTIVE
    // (e.g. a slot muted to zero) must render nothing for that frame — not the
    // OLD held frame from an earlier, opaque clip on the same track. Only a
    // genuine absence of an active event may engage hold-through-gap; culling
    // an invisible-but-active frame must not be conflated with a real gap.
    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 1i: opacity cull vs hold-through-gap ---\n");
        TrackInfo* chorus = timeline.getTrackMutable(chorusTrackId);
        requireFadeTest(chorus != nullptr, "opacity-cull test track exists");
        chorus->videoHoldLastFrame = true;
        chorus->videoHoldLastFrameThresholdBeats =
            TrackInfo::kHoldLastFrameThresholdUnlimited;

        // Clip A: fully opaque, beats [0, 1) — primes the hold state.
        // Clip B: fully transparent (opacity 0), beats [1, 2) — immediately
        // follows, so there is no timeline gap between them; only the
        // resolved opacity differs.
        std::vector<VideoEvent> ev{
            makeEvent(chorusTrackId, srcAId, 0.0, 1.0, 2.0, 1.0f, 0),
            makeEvent(chorusTrackId, srcAId, 1.0, 1.0, 2.0, 0.0f, 1)};
        const AVRational fps = {30, 1};
        FrameCollector c;

        // Prime: mid clip A (beat ~0.544), opaque, must be present.
        auto duringA = c.collectRequests(7, timeline, 48000, fps, ev);
        bool sawA = false;
        for (const auto& r : duringA) if (r.trackId == chorusTrackId) sawA = true;
        requireFadeTest(sawA, "opaque clip A is active and present");

        // Mid clip B (beat ~1.478): the event IS active, but opacity is 0 —
        // must be culled, and must NOT fall back to clip A's held frame.
        auto duringB = c.collectRequests(19, timeline, 48000, fps, ev);
        for (const auto& r : duringB)
            requireFadeTest(r.trackId != chorusTrackId,
                            "zero-opacity active clip is culled, not gap-filled with the old held frame");

        chorus->videoHoldLastFrame = false;
        std::fprintf(stderr, "[TEST:FrameCollector] Test 1i: PASSED\n");
    }

    // ── Test 1k: Hold Last Frame on GRID CELLS ────────────────────────────────
    // Hold Last Frame used to be honored only for fullscreen BehindGrid layers;
    // a grid cell whose clip ended just went empty even with the toggle on.
    // A grid cell must now behave exactly like a BehindGrid layer: same held
    // frame, same threshold, same untouched path when the toggle is off — and
    // a muted track must still blank its cell.
    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 1k: hold last frame on grid cells ---\n");
        const int gridTrackId = trackIds[0];   // slot 0: (0,0), full cell, opacity 1.0
        TrackInfo* gt = timeline.getTrackMutable(gridTrackId);
        requireFadeTest(gt != nullptr, "grid hold track exists");
        gt->videoHoldLastFrameThresholdBeats =
            TrackInfo::kHoldLastFrameThresholdUnlimited;

        // Clip spans beats [0, 1) — same frame->beat mapping as Test 1h
        // (140bpm @ 30fps: frame 7 in clip, 13 = +0.011 beats, 26 = +1.022).
        std::vector<VideoEvent> ev{
            makeEvent(gridTrackId, srcAId, 0.0, 1.0, 2.0, 1.0f, 0)};
        const AVRational fps = {30, 1};

        auto gridReq = [&](FrameCollector& c, int64_t frame) -> const CellFrameRequest* {
            auto& reqs = c.collectRequests(frame, timeline, 48000, fps, ev);
            return findGridRequestForTrack(reqs, gridTrackId);
        };

        // (a) Hold ON: the cell keeps showing the LAST frame the clip served,
        // in the same cell, through the gap.
        {
            gt->videoHoldLastFrame = true;
            FrameCollector c;
            const CellFrameRequest* live = gridReq(c, 7);
            requireFadeTest(live != nullptr, "grid hold: clip active mid-clip");
            const int64_t liveFrame = live->sourceFrameIndex;
            const InternedPath livePath = live->sourcePath;

            const CellFrameRequest* held = gridReq(c, 13);
            requireFadeTest(held != nullptr, "grid hold: cell is held past clip end");
            requireFadeTest(held->hasBox,
                            "grid hold: held request stays a boxed layer");
            requireFadeTest(held->sourceFrameIndex == liveFrame,
                            "grid hold: held frame == last served frame");
            requireFadeTest(held->sourcePath == livePath,
                            "grid hold: held path == last served path");
            requireFadeTest(held->box[0] == 0.0f && held->box[1] == 0.0f
                            && held->box[2] == 0.5f
                            && held->box[3] == 0.5f,
                            "grid hold: held request keeps the cell's own geometry");
            requireFadeTest(gridReq(c, 45) != nullptr,
                            "grid hold: unlimited threshold holds at +2.5 beats");
        }

        // (b) Hold OFF: the gap is a real gap — the pre-fix behavior for every
        // project that never enabled the toggle.
        {
            gt->videoHoldLastFrame = false;
            FrameCollector c;
            requireFadeTest(gridReq(c, 7) != nullptr,  "grid hold off: clip active");
            requireFadeTest(gridReq(c, 13) == nullptr, "grid hold off: gap stays empty");
        }

        // (c) The beat threshold applies to grid cells like any other layer.
        {
            gt->videoHoldLastFrame = true;
            gt->videoHoldLastFrameThresholdBeats = 1.0;
            FrameCollector c;
            requireFadeTest(gridReq(c, 7) != nullptr,  "grid threshold: clip active");
            requireFadeTest(gridReq(c, 25) != nullptr, "grid threshold: holds at +0.944 beats");
            requireFadeTest(gridReq(c, 26) == nullptr, "grid threshold: CUT at +1.022 beats");
            gt->videoHoldLastFrameThresholdBeats =
                TrackInfo::kHoldLastFrameThresholdUnlimited;
        }

        // (d) Muting the track must blank the cell, not freeze it: a muted
        // track has no active event, which looks like a gap to the hold path.
        {
            gt->videoHoldLastFrame = true;
            FrameCollector c;
            requireFadeTest(gridReq(c, 7) != nullptr, "grid mute: clip active before mute");
            gt->muted = true;
            requireFadeTest(gridReq(c, 13) == nullptr,
                            "grid mute: a muted track does not hold its last frame");
            gt->muted = false;
            // A hidden picture (the eye off, audio on) blanks the cell the same way.
            gt->videoHidden = true;
            requireFadeTest(gridReq(c, 13) == nullptr,
                            "grid hidden picture: does not hold its last frame");
            gt->videoHidden = false;
        }

        // (e) Hold on a grid track must not leak into other cells.
        {
            gt->videoHoldLastFrame = true;
            FrameCollector c;
            requireFadeTest(gridReq(c, 7) != nullptr, "grid isolation: clip active");
            auto& reqs = c.collectRequests(13, timeline, 48000, fps, ev);
            for (const auto& r : reqs)
                requireFadeTest(r.trackId == gridTrackId,
                                "grid isolation: only the holding track fills its gap");
        }

        gt->videoHoldLastFrame = false;
        gt->videoHoldLastFrameThresholdBeats =
            TrackInfo::kHoldLastFrameThresholdUnlimited;
        std::fprintf(stderr, "[TEST:FrameCollector] Test 1k: PASSED\n");
    }

    // ── Test 1z-i: unified zOrder — fullscreen layer interleaved between cells ──
    // A fullscreen layer whose zOrder sits between two grid cells' zOrders must
    // come out of collectRequests globally sorted BETWEEN them — the whole point
    // of this phase. Proves grid + fullscreen share one comparable ordering.
    // (Placed here, before the flip-state-machine tests below, so it runs in this
    // tree regardless of unrelated flip-subsystem state.)
    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 1z-i: interleaved fullscreen zOrder ---\n");

        Timeline tl(140.0, 48000.0);
        SourceMedia s; s.filePath = "iv.mp4"; s.hasVideo = true; s.fps = 30.0;
        s.duration = 60.0; s.totalFrames = 1800; s.width = 1920; s.height = 1080;
        int sid = tl.addSource(s);

        TrackInfo a; a.type = TrackInfo::Type::Pattern; int tA = tl.addTrack(a);
        TrackInfo b; b.type = TrackInfo::Type::Pattern; int tB = tl.addTrack(b);
        TrackInfo f; f.type = TrackInfo::Type::Pattern; int tF = tl.addTrack(f);

        const int FCOL = kGridSubUnitsPerColumn;
        const int FROW = kGridSubUnitsPerRow;
        GridLayout gl; gl.columns = 2; gl.rows = 1;
        gl.fullscreenLayers.push_back(cellLayer(gl, tA, 0,    0, FCOL, FROW, 1.0f, 0));    // grid z=0
        gl.fullscreenLayers.push_back(cellLayer(gl, tB, FCOL, 0, FCOL, FROW, 1.0f, 10));   // grid z=10
        // A BehindGrid layer, but with an interleaved zOrder of 5 (set as the new
        // command / migration would). Placement is NO LONGER the ordering signal.
        gl.fullscreenLayers.push_back({tF, FullscreenLayerPlacement::BehindGrid, 1.0f, 5});
        tl.setGridLayout(gl);

        std::vector<VideoEvent> evs = {
            makeEvent(tA, sid, 0.0, 4.0, 0.0, 1.0f, 0),
            makeEvent(tB, sid, 0.0, 4.0, 1.0, 1.0f, 0),
            makeEvent(tF, sid, 0.0, 4.0, 2.0, 1.0f, 0),
        };
        FrameCollector collector;
        AVRational fps = {30, 1};
        auto reqs = collector.collectRequests(0, tl, 48000, fps, evs);

        assert(reqs.size() == 3);
        // Globally sorted ascending: grid(0), fullscreen(5), grid(10).
        assert(reqs[0].zOrder == 0  && reqs[0].hasBox && reqs[0].trackId == tA);
        assert(reqs[1].zOrder == 5  && reqs[1].layerKind == CellLayerKind::FullscreenBehind && !reqs[1].hasBox && reqs[1].trackId == tF);
        assert(reqs[2].zOrder == 10 && reqs[2].hasBox && reqs[2].trackId == tB);
        std::fprintf(stderr, "[TEST:FrameCollector] order: z0(grid) < z5(FS) < z10(grid): PASSED\n");
        std::fprintf(stderr, "[TEST:FrameCollector] Test 1z-i: PASSED\n");
    }

    // ── Test 1z-ii: pure-behind / pure-front canonical banding (legacy case) ──
    // assignCanonicalFullscreenZOrders reproduces the old fixed banding: all
    // behind layers below every grid cell, all front layers above, array order
    // preserved. This is the "renders identically to today" special case.
    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 1z-ii: canonical behind/front banding ---\n");

        Timeline tl(140.0, 48000.0);
        SourceMedia s; s.filePath = "cv.mp4"; s.hasVideo = true; s.fps = 30.0;
        s.duration = 60.0; s.totalFrames = 1800; s.width = 1920; s.height = 1080;
        int sid = tl.addSource(s);

        TrackInfo a;  a.type  = TrackInfo::Type::Pattern; int tA  = tl.addTrack(a);
        TrackInfo b;  b.type  = TrackInfo::Type::Pattern; int tB  = tl.addTrack(b);
        TrackInfo l0; l0.type = TrackInfo::Type::Pattern; int tL0 = tl.addTrack(l0);
        TrackInfo l1; l1.type = TrackInfo::Type::Pattern; int tL1 = tl.addTrack(l1);
        TrackInfo f0; f0.type = TrackInfo::Type::Pattern; int tF0 = tl.addTrack(f0);

        const int FCOL = kGridSubUnitsPerColumn;
        const int FROW = kGridSubUnitsPerRow;
        GridLayout gl; gl.columns = 2; gl.rows = 1;
        // Two behind (array order L0,L1) + one front. zOrder unset (=0).
        gl.fullscreenLayers.push_back({tL0, FullscreenLayerPlacement::BehindGrid,   1.0f, 0});
        gl.fullscreenLayers.push_back({tL1, FullscreenLayerPlacement::BehindGrid,   1.0f, 0});
        gl.fullscreenLayers.push_back({tF0, FullscreenLayerPlacement::InFrontOfGrid, 1.0f, 0});
        // Derive canonical zOrders the way project-load / bulk-setter does.
        assignCanonicalFullscreenZOrders(gl.fullscreenLayers, /*gridMin=*/0, /*gridMax=*/5);
        gl.fullscreenLayers.push_back(cellLayer(gl, tA, 0,    0, FCOL, FROW, 1.0f, 0));   // grid z=0
        gl.fullscreenLayers.push_back(cellLayer(gl, tB, FCOL, 0, FCOL, FROW, 1.0f, 5));   // grid z=5
        tl.setGridLayout(gl);

        // gridMin=0,gridMax=5,behindCount=2 → L0=-2, L1=-1, F0=6.
        assert(gl.fullscreenLayers[0].zOrder == -2);
        assert(gl.fullscreenLayers[1].zOrder == -1);
        assert(gl.fullscreenLayers[2].zOrder ==  6);

        std::vector<VideoEvent> evs = {
            makeEvent(tA,  sid, 0.0, 4.0, 0.0, 1.0f, 0),
            makeEvent(tB,  sid, 0.0, 4.0, 1.0, 1.0f, 0),
            makeEvent(tL0, sid, 0.0, 4.0, 2.0, 1.0f, 0),
            makeEvent(tL1, sid, 0.0, 4.0, 3.0, 1.0f, 0),
            makeEvent(tF0, sid, 0.0, 4.0, 4.0, 1.0f, 0),
        };
        FrameCollector collector;
        AVRational fps = {30, 1};
        auto reqs = collector.collectRequests(0, tl, 48000, fps, evs);
        assert(reqs.size() == 5);
        // Ascending zOrder: L0(-2), L1(-1), A(0), B(5), F0(6) — behind then grid
        // then front, exactly the legacy three-pass order.
        assert(reqs[0].trackId == tL0 && reqs[0].layerKind == CellLayerKind::FullscreenBehind);
        assert(reqs[1].trackId == tL1 && reqs[1].layerKind == CellLayerKind::FullscreenBehind);
        assert(reqs[2].trackId == tA  && reqs[2].hasBox);
        assert(reqs[3].trackId == tB  && reqs[3].hasBox);
        assert(reqs[4].trackId == tF0 && reqs[4].layerKind == CellLayerKind::FullscreenInFront);
        // Global invariant: sorted non-decreasing.
        for (size_t i = 1; i < reqs.size(); ++i) assert(reqs[i - 1].zOrder <= reqs[i].zOrder);
        std::fprintf(stderr, "[TEST:FrameCollector] Test 1z-ii: PASSED\n");
    }

    // ── Test 2: deduplicateRequests ──────────────────────────────────────────
    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 1a: same-start tiebreak ---\n");

        // Lowest pitch wins, then lowest emission order. The winner is listed
        // last each time, so taking the first or the highest event fails.
        auto tieEvent = [&](double sourceStart, int pitch, int emissionOrder, Orientation o) {
            VideoEvent ev = makeEvent(trackIds[0], srcAId, 0.0, 2.0,
                                      sourceStart, 1.0f, emissionOrder);
            ev.pitch = pitch;
            ev.originalEmissionOrder = emissionOrder;
            ev.orientation = o;
            return ev;
        };
        auto requireWinner = [&](const std::vector<VideoEvent>& evs, int64_t frame, Orientation o) {
            FrameCollector tieCollector;
            AVRational tieFps = {30, 1};
            auto tieRequests = tieCollector.collectRequests(0, timeline, 48000, tieFps, evs);
            const CellFrameRequest* track0Req = findGridRequestForTrack(tieRequests, trackIds[0]);
            assert(track0Req != nullptr);
            assert(track0Req->sourceFrameIndex == frame);
            assert(track0Req->orientation == static_cast<int>(o));
        };

        requireWinner({ tieEvent(1.0, 64, 0, Orientation::Horizontal),
                        tieEvent(3.0, 60, 1, Orientation::Rotate180) },
                      90, Orientation::Rotate180);
        requireWinner({ tieEvent(1.0, 60, 3, Orientation::Horizontal),
                        tieEvent(3.0, 60, 1, Orientation::Rotate180) },
                      90, Orientation::Rotate180);

        std::fprintf(stderr, "[TEST:FrameCollector] Test 1a: PASSED\n");
    }

    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 1b: EveryNote chord consumed orientation ---\n");

        TrackInfo* t0 = timeline.getTrackMutable(trackIds[0]);
        assert(t0);
        t0->videoFlipConfig = makeEveryNoteSixStateConfig();

        auto noteEvent = [&](double beat, double dur, int pitch,
                             int sourceOrder, int emissionOrder) {
            VideoEvent ev = makeEvent(trackIds[0], srcAId, beat, dur,
                                      0.0, 1.0f, emissionOrder);
            ev.pitch = pitch;
            ev.hasSourceTriggerOrder = true;
            ev.sourceTriggerOrder = sourceOrder;
            ev.originalEmissionOrder = emissionOrder;
            return ev;
        };

        std::vector<VideoEvent> flipEvents = {
            noteEvent(0.0, 0.5, 60, 1, 0),
            noteEvent(1.0, 0.5, 62, 2, 1),
            // Same-tick chord: collapses to ONE flip trigger (VideoFlipApplier
            // groups same-tick note stacks), so all three members share a single
            // resolved state/orientation regardless of source order or pitch.
            noteEvent(2.0, 2.0, 72, 10, 2),
            noteEvent(2.0, 2.0, 60, 11, 3),
            noteEvent(2.0, 2.0, 67, 12, 4),
            // Starts while the chord is still held; latest note-on must win.
            noteEvent(3.0, 0.5, 69, 13, 5),
            noteEvent(4.0, 0.5, 71, 14, 6),
            noteEvent(5.0, 1.5, 76, 20, 7),
            noteEvent(5.0, 1.5, 64, 21, 8),
            noteEvent(5.0, 1.5, 79, 22, 9),
            // Four-note stack: collapses to ONE flip trigger, same as the
            // three-note chord above — all four members share one state.
            noteEvent(6.0, 1.0, 84, 30, 10),
            noteEvent(6.0, 1.0, 60, 31, 11),
            noteEvent(6.0, 1.0, 67, 32, 12),
            noteEvent(6.0, 1.0, 72, 33, 13),
        };
        std::vector<VideoEvent*> ptrs;
        for (auto& ev : flipEvents) ptrs.push_back(&ev);
        videoFlipApplier::applyTrack(ptrs, t0->videoFlipConfig,
                                     static_cast<int>(TickTime::fromBeats(1).ticks));

        auto collectAtBeat = [&](double beat) {
            FrameCollector collector;
            AVRational fps = {30, 1};
            const int sampleRate = 48000;
            const int64_t projectSample = static_cast<int64_t>(
                std::llround(beat * 60.0 / timeline.getBPM()
                             * static_cast<double>(sampleRate)));
            return collector.collectRequests(0, timeline, sampleRate, fps,
                                             flipEvents,
                                             /*allowProxy=*/ true,
                                             /*projectStartSample=*/ projectSample);
        };

        auto assertOrientationAtBeat = [&](double beat, Orientation expected) {
            auto reqs = collectAtBeat(beat);
            const CellFrameRequest* req = findGridRequestForTrack(reqs, trackIds[0]);
            if (!req) {
                std::fprintf(stderr, "[TEST:FrameCollector] Missing grid request at beat %.2f\n", beat);
                std::abort();
            }
            const int actual = req->orientation;
            const int want = static_cast<int>(expected);
            if (actual != want) {
                std::fprintf(stderr,
                             "[TEST:FrameCollector] Orientation mismatch at beat %.2f: got %d expected %d\n",
                             beat, actual, want);
                std::abort();
            }
        };

        assertOrientationAtBeat(0.0, Orientation::None);
        assertOrientationAtBeat(1.0, Orientation::Horizontal);
        assertOrientationAtBeat(2.0, Orientation::Vertical);
        assertOrientationAtBeat(2.75, Orientation::Vertical);
        assertOrientationAtBeat(3.0, Orientation::Rotate180);
        assertOrientationAtBeat(4.0, Orientation::Rotate90CW);
        assertOrientationAtBeat(5.0, Orientation::Rotate90CCW);
        assertOrientationAtBeat(6.0, Orientation::None);
        assertOrientationAtBeat(6.25, Orientation::None);

        std::fprintf(stderr, "[TEST:FrameCollector] Test 1b: PASSED\n");
    }

    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 2: deduplicateRequests ---\n");

        FrameCollector collector;
        AVRational fps = {30, 1};
        auto requests = collector.collectRequests(0, timeline, 48000, fps, events);

        // Track 0 and Track 1 both show source A frame 0 → should dedup to 1 key
        auto deduped = FrameCollector::deduplicateRequests(requests);

        std::fprintf(stderr, "[TEST:FrameCollector] %d requests -> %d unique keys\n",
                     (int)requests.size(), (int)deduped.size());

        // We have 5 requests:
        //   chorus: srcA @ sourceTime=2.0s → frame = floor(2.0 * 30) = 60
        //   track0: srcA @ sourceTime=0.0s → frame = 0
        //   track1: srcA @ sourceTime=0.0s → frame = 0  (DUPLICATE of track0)
        //   track3: srcB @ sourceTime=1.0s → frame = 30
        //   crash:  srcB @ sourceTime=0.5s → frame = 15
        // Unique keys: (srcA,0), (srcA,60), (srcB,30), (srcB,15) = 4
        assert(deduped.size() == 4);
        assert(deduped.size() < requests.size()); // dedup reduced count

        // Find the key for srcA frame 0 — should map to 2 cells
        FrameCacheKey keyA0;
        keyA0.sourcePath = "video_A.mp4";
        keyA0.frameIndex = 0;
        auto it = deduped.find(keyA0);
        assert(it != deduped.end());
        std::fprintf(stderr, "[TEST:FrameCollector] srcA frame 0 mapped to %d cells (expected 2)\n",
                     (int)it->second.size());
        assert(it->second.size() == 2);

        std::fprintf(stderr, "[TEST:FrameCollector] Test 2: PASSED\n");
    }

    // ── Test 3: gap exclusion with muted track ──────────────────────────────
    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 3: muted track exclusion ---\n");

        // Mute track 0
        TrackInfo* t0 = timeline.getTrackMutable(trackIds[0]);
        assert(t0);
        t0->muted = true;

        FrameCollector collector;
        AVRational fps = {30, 1};
        auto requests = collector.collectRequests(0, timeline, 48000, fps, events);

        // Now 4 instead of 5 (track0 muted)
        std::fprintf(stderr, "[TEST:FrameCollector] requests with mute: %d (expected 4)\n",
                     (int)requests.size());
        assert(requests.size() == 4);

        // Verify track0 is not in the list
        for (const auto& r : requests) {
            assert(r.trackId != trackIds[0] && "Muted track should be excluded");
        }

        // Unmute
        t0->muted = false;

        // Its picture hidden (audio still on): excluded from the video the same way.
        t0->videoHidden = true;
        auto hiddenReqs = collector.collectRequests(0, timeline, 48000, fps, events);
        assert(hiddenReqs.size() == 4);
        for (const auto& r : hiddenReqs)
            assert(r.trackId != trackIds[0] && "Track with its picture hidden should be excluded");
        t0->videoHidden = false;

        std::fprintf(stderr, "[TEST:FrameCollector] Test 3: PASSED\n");
    }

    // ── Test 4: frame index computation at non-zero output frame ────────────
    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 4: frame index at output frame 30 ---\n");

        // Output frame 30 at 30fps, 48kHz = sample 48000 = 1.0 second
        // At BPM=140: beatPos = 1.0 * 140/60 = 2.333...
        // Track 0 event: sourceStartTime=0.0, startBeat=0.0
        //   beatsSince = 2.333, secsSince = 2.333 * 60/140 = 1.0s
        //   sourceTime = 0.0 + 1.0 = 1.0s → frame = floor(1.0 * 30) = 30

        FrameCollector collector;
        AVRational fps = {30, 1};
        auto requests = collector.collectRequests(30, timeline, 48000, fps, events);

        // Find track0's request
        const CellFrameRequest* track0Req = nullptr;
        for (const auto& r : requests) {
            if (r.trackId == trackIds[0] && r.hasBox) {
                track0Req = &r;
                break;
            }
        }
        assert(track0Req != nullptr);
        std::fprintf(stderr, "[TEST:FrameCollector] track0 at frame 30: srcFrame=%lld (expected 30)\n",
                     (long long)track0Req->sourceFrameIndex);
        assert(track0Req->sourceFrameIndex == 30);

        std::fprintf(stderr, "[TEST:FrameCollector] Test 4: PASSED\n");
    }

    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 4a: subrange origin mapping ---\n");

        constexpr int sampleRate = 48000;
        AVRational fps = {30, 1};
        const int64_t projectStartSample = sampleRate; // 1.0 second into the project

        FrameCollector collector;
        auto requests = collector.collectRequests(0, timeline, sampleRate, fps, events,
                                                  /*allowProxy=*/ true,
                                                  /*projectStartSample=*/ projectStartSample);

        const CellFrameRequest* track0Req = nullptr;
        for (const auto& r : requests) {
            if (r.trackId == trackIds[0] && r.hasBox) {
                track0Req = &r;
                break;
            }
        }
        assert(track0Req != nullptr);
        std::fprintf(stderr,
                     "[TEST:FrameCollector] track0 at export frame 0 with 1s origin: srcFrame=%lld (expected 30)\n",
                     (long long)track0Req->sourceFrameIndex);
        assert(track0Req->sourceFrameIndex == 30);

        const double projectStartBeat = static_cast<double>(
            RenderClock::sampleToPPQ(projectStartSample, sampleRate, timeline.getBPM()))
            / static_cast<double>(TickTime::fromBeats(1).ticks);
        VideoEvent boundaryEvent = makeEvent(trackIds[0], srcAId, projectStartBeat, 2.0,
                                             0.0, 1.0f, 99);

        auto boundaryRequests = collector.collectRequests(
            0, timeline, sampleRate, fps, std::vector<VideoEvent>{boundaryEvent},
            /*allowProxy=*/ true,
            /*projectStartSample=*/ projectStartSample);

        const CellFrameRequest* boundaryReq = nullptr;
        for (const auto& r : boundaryRequests) {
            if (r.trackId == trackIds[0] && r.hasBox) {
                boundaryReq = &r;
                break;
            }
        }
        assert(boundaryReq != nullptr);
        std::fprintf(stderr,
                     "[TEST:FrameCollector] boundary event at export origin: srcFrame=%lld (expected 0)\n",
                     (long long)boundaryReq->sourceFrameIndex);
        assert(boundaryReq->sourceFrameIndex == 0);

        std::fprintf(stderr, "[TEST:FrameCollector] Test 4a: PASSED\n");
    }

    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 4b: scratch timing warp ---\n");

        VideoEvent ev = makeEvent(trackIds[0], srcAId, 0.0, 4.0, 0.0, 1.0f, 0);
        ev.sourceEndTime = 120.0;
        ev.sourceClampStartTime = 0.0;
        ev.clipId = 42;
        ev.hasClipModulation = true;
        ev.modulation.enabled = true;
        ev.modulation.scratch.enabled = true;
        ev.modulation.scratch.timeMode = ClipModulation::Scratch::CurveTimeMode::ClipSeconds;
        ev.modulation.scratch.curve.push_back({0.0f, 2.0f, 0.0f});

        std::vector<VideoEvent> modEvents { ev };

        FrameCollector collector;
        AVRational fps = {30, 1};
        auto requests = collector.collectRequests(30, timeline, 48000, fps, modEvents);

        const CellFrameRequest* track0Req = nullptr;
        for (const auto& r : requests) {
            if (r.trackId == trackIds[0] && r.hasBox) {
                track0Req = &r;
                break;
            }
        }
        assert(track0Req != nullptr);
        std::fprintf(stderr, "[TEST:FrameCollector] scratch rate 2 at output frame 30: srcFrame=%lld (expected 60)\n",
                     (long long)track0Req->sourceFrameIndex);
        assert(track0Req->sourceFrameIndex == 60);

        std::fprintf(stderr, "[TEST:FrameCollector] Test 4b: PASSED\n");
    }

    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 4c: companion FX snapshots ---\n");

        VideoEvent vib = makeEvent(trackIds[0], srcAId, 0.0, 4.0, 0.0, 1.0f, 0);
        vib.sourceEndTime = 120.0;
        vib.sourceClampStartTime = 0.0;
        vib.clipId = 43;
        vib.hasClipModulation = true;
        vib.modulation.enabled = true;
        vib.modulation.vibrato.enabled = true;
        vib.modulation.vibrato.depthCents = 50.0f;
        vib.modulation.vibrato.rateHz = 2.0f;
        vib.modulation.video.vibratoSwirlEnabled = true;
        vib.modulation.video.swirlAmount = 0.35f;
        vib.modulation.video.swirlRadius = 0.55f;

        FrameCollector collector;
        AVRational fps = {30, 1};

        auto previewDefaultRequests = collector.collectRequests(15, timeline, 48000, fps,
                                                                std::vector<VideoEvent>{vib});
        const CellFrameRequest* previewDefaultReq = nullptr;
        for (const auto& r : previewDefaultRequests) {
            if (r.trackId == trackIds[0] && r.hasBox) {
                previewDefaultReq = &r;
                break;
            }
        }
        assert(previewDefaultReq != nullptr);
        assert(!previewDefaultReq->companionFx.vibratoSwirlEnabled);
        assert(!previewDefaultReq->companionFx.scratchWaveEnabled);

        collector.setCompanionFxEnabled(true);
        auto vibRequests = collector.collectRequests(15, timeline, 48000, fps,
                                                     std::vector<VideoEvent>{vib});

        const CellFrameRequest* vibReq = nullptr;
        for (const auto& r : vibRequests) {
            if (r.trackId == trackIds[0] && r.hasBox) {
                vibReq = &r;
                break;
            }
        }
        assert(vibReq != nullptr);
        assert(vibReq->companionFx.vibratoSwirlEnabled);
        assert(!vibReq->companionFx.scratchWaveEnabled);
        assert(std::abs(vibReq->companionFx.swirlAmount - 0.35f) < 0.0001f);
        assert(std::abs(vibReq->companionFx.swirlRadius - 0.55f) < 0.0001f);

        VideoEvent scratch = makeEvent(trackIds[0], srcAId, 0.0, 4.0, 0.0, 1.0f, 0);
        scratch.sourceEndTime = 120.0;
        scratch.sourceClampStartTime = 0.0;
        scratch.clipId = 44;
        scratch.hasClipModulation = true;
        scratch.modulation.enabled = true;
        scratch.modulation.scratch.enabled = true;
        scratch.modulation.scratch.timeMode = ClipModulation::Scratch::CurveTimeMode::ClipSeconds;
        scratch.modulation.scratch.curve.push_back({0.0f, -1.0f, 0.0f});
        scratch.modulation.video.scratchWaveEnabled = true;
        scratch.modulation.video.waveAmount = 0.11f;
        scratch.modulation.video.waveFrequency = 6.0f;
        scratch.modulation.video.smearAmount = 0.25f;
        scratch.modulation.video.reverseWaveWithScratch = true;

        auto scratchRequests = collector.collectRequests(15, timeline, 48000, fps,
                                                         std::vector<VideoEvent>{scratch});

        const CellFrameRequest* scratchReq = nullptr;
        for (const auto& r : scratchRequests) {
            if (r.trackId == trackIds[0] && r.hasBox) {
                scratchReq = &r;
                break;
            }
        }
        assert(scratchReq != nullptr);
        assert(!scratchReq->companionFx.vibratoSwirlEnabled);
        assert(scratchReq->companionFx.scratchWaveEnabled);
        assert(std::abs(scratchReq->companionFx.waveAmount - 0.11f) < 0.0001f);
        assert(std::abs(scratchReq->companionFx.waveFrequency - 6.0f) < 0.0001f);
        assert(std::abs(scratchReq->companionFx.smearAmount - 0.25f) < 0.0001f);
        assert(scratchReq->companionFx.reverseWaveWithScratch);

        scratch.clipReversed = true;
        auto bypassRequests = collector.collectRequests(15, timeline, 48000, fps,
                                                        std::vector<VideoEvent>{scratch});
        const CellFrameRequest* bypassReq = nullptr;
        for (const auto& r : bypassRequests) {
            if (r.trackId == trackIds[0] && r.hasBox) {
                bypassReq = &r;
                break;
            }
        }
        assert(bypassReq != nullptr);
        assert(!bypassReq->companionFx.vibratoSwirlEnabled);
        assert(!bypassReq->companionFx.scratchWaveEnabled);

        std::fprintf(stderr, "[TEST:FrameCollector] Test 4c: PASSED\n");
    }

    // ── Phase F.0: companion FX populated for static-pitch-shifted clips ────
    // Static pitch (pitchOffset semis or pitchOffsetCents) is NOT in the bypass
    // list — vibrato + scratch + companion FX must still apply, and the
    // sourceFrameIndex must reflect the static pitch ratio composed with the
    // scratch source-time integral.
    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 4d (F.0): static-pitch clip with companion FX ---\n");

        VideoEvent ev = makeEvent(trackIds[0], srcAId, 0.0, 4.0, 0.0, 1.0f, 0);
        ev.sourceEndTime = 120.0;
        ev.sourceClampStartTime = 0.0;
        ev.clipId = 51;
        ev.clipReversed = false;
        ev.clipStretchRatio = 1.0;
        ev.clipFormantPreserve = false;
        ev.clipPitchOffsetSemis = 12;          // +1 octave static pitch
        ev.clipPitchOffsetCents = 0;
        ev.hasClipModulation = true;
        ev.modulation.enabled = true;
        ev.modulation.scratch.enabled = true;
        ev.modulation.scratch.timeMode = ClipModulation::Scratch::CurveTimeMode::ClipSeconds;
        ev.modulation.scratch.curve.push_back({0.0f, 2.0f, 0.0f});
        ev.modulation.vibrato.enabled = true;
        ev.modulation.vibrato.depthCents = 25.0f;
        ev.modulation.vibrato.rateHz = 4.0f;
        ev.modulation.video.vibratoSwirlEnabled = true;
        ev.modulation.video.swirlAmount = 0.4f;
        ev.modulation.video.swirlRadius = 0.6f;
        ev.modulation.video.scratchWaveEnabled = true;
        ev.modulation.video.waveAmount = 0.2f;
        ev.modulation.video.waveFrequency = 5.0f;

        FrameCollector collector;
        collector.setCompanionFxEnabled(true);
        AVRational fps = {30, 1};
        auto requests = collector.collectRequests(30, timeline, 48000, fps,
                                                  std::vector<VideoEvent>{ev});

        const CellFrameRequest* req = nullptr;
        for (const auto& r : requests) {
            if (r.trackId == trackIds[0] && r.hasBox) {
                req = &r;
                break;
            }
        }
        assert(req != nullptr);

        // Companion FX must be populated for a static-pitch-shifted clip.
        assert(req->companionFx.vibratoSwirlEnabled);
        assert(req->companionFx.scratchWaveEnabled);

        // sourceFrameIndex math at output frame 30 (= 1s @ 30fps):
        //   scratchBase    = ∫₀^1 2 dt = 2.0 s
        //   vibratoResidual ≈ clipLocalSeconds * (staticRatio - 1) ≈ 1 * (2 - 1) = 1.0 s
        //   sourceTime     ≈ 3.0 s    (vibrato 25c at 4Hz adds <<1 frame jitter)
        //   srcFrame       ≈ 90       (3.0 × 30 fps)
        std::fprintf(stderr, "[TEST:FrameCollector] static pitch + scratch 2 + vibrato 25c: srcFrame=%lld (expected ~90)\n",
                     (long long)req->sourceFrameIndex);
        assert(req->sourceFrameIndex >= 88 && req->sourceFrameIndex <= 92);

        std::fprintf(stderr, "[TEST:FrameCollector] Test 4d: PASSED\n");
    }

    // Phase F.1: stretched clips use post-cache modulation, while reversed
    // and formant-preserve variants remain bypassed.
    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 4e (F.1): stretched clip post-cache modulation ---\n");

        VideoEvent ev = makeEvent(trackIds[0], srcAId, 0.0, 4.0, 0.0, 1.0f, 0);
        ev.sourceEndTime = 120.0;
        ev.sourceClampStartTime = 0.0;
        ev.clipId = 52;
        ev.clipReversed = false;
        ev.clipStretchRatio = 1.5;
        ev.clipFormantPreserve = false;
        ev.hasClipModulation = true;
        ev.modulation.enabled = true;
        ev.modulation.scratch.enabled = true;
        ev.modulation.scratch.timeMode = ClipModulation::Scratch::CurveTimeMode::ClipSeconds;
        ev.modulation.scratch.curve.push_back({0.0f, 2.0f, 0.0f});
        ev.modulation.vibrato.enabled = true;
        ev.modulation.vibrato.depthCents = 25.0f;
        ev.modulation.video.vibratoSwirlEnabled = true;
        ev.modulation.video.swirlAmount = 0.4f;
        ev.modulation.video.scratchWaveEnabled = true;
        ev.modulation.video.waveAmount = 0.2f;

        FrameCollector collector;
        collector.setCompanionFxEnabled(true);
        AVRational fps = {30, 1};
        auto requests = collector.collectRequests(30, timeline, 48000, fps,
                                                  std::vector<VideoEvent>{ev});

        const CellFrameRequest* req = nullptr;
        for (const auto& r : requests) {
            if (r.trackId == trackIds[0] && r.hasBox) {
                req = &r;
                break;
            }
        }
        assert(req != nullptr);

        // Stretched-compatible clips populate companion FX and timing warp.
        assert(req->companionFx.vibratoSwirlEnabled);
        assert(req->companionFx.scratchWaveEnabled);

        // sourceFrameIndex follows the AUDIO readhead, which for a stretched
        // clip moves inside the cache buffer (post-stretch):
        //   cache position  = integral of constant rate 2 over 1s = 2.0s
        //   source position = 2.0s / stretchRatio 1.5 = 1.333s
        //   srcFrame        = 40
        // (This used to expect 60: cache time was taken for source time, i.e.
        // the picture ignored the stretch and ran 1.5x ahead of the sound.)
        std::fprintf(stderr, "[TEST:FrameCollector] stretched active: srcFrame=%lld (expected ~40)\n",
                     (long long)req->sourceFrameIndex);
        assert(req->sourceFrameIndex >= 39 && req->sourceFrameIndex <= 41);

        ev.clipReversed = true;
        auto reversedRequests = collector.collectRequests(30, timeline, 48000, fps,
                                                          std::vector<VideoEvent>{ev});
        const CellFrameRequest* reversedReq = nullptr;
        for (const auto& r : reversedRequests) {
            if (r.trackId == trackIds[0] && r.hasBox) {
                reversedReq = &r;
                break;
            }
        }
        assert(reversedReq != nullptr);
        assert(!reversedReq->companionFx.vibratoSwirlEnabled);
        assert(!reversedReq->companionFx.scratchWaveEnabled);
        // Reversed (modulation bypassed) and still stretched 1.5. The clip is
        // 4 beats at 140 BPM = 1.7143s, so the audio reverses the source
        // segment [0, 1.7143 / 1.5 = 1.1429s) and plays it back at 1/1.5 speed.
        // One second in, 0.6667s of it is consumed, counted from the END:
        //   1.1429 - 0.6667 = 0.4762s  ->  frame 14
        // (This used to expect 30: forward, at 1x.)
        std::fprintf(stderr, "[TEST:FrameCollector] reversed+stretched: srcFrame=%lld (expected 14)\n",
                     (long long)reversedReq->sourceFrameIndex);
        assert(reversedReq->sourceFrameIndex == 14);

        ev.clipReversed = false;
        ev.clipFormantPreserve = true;
        auto formantRequests = collector.collectRequests(30, timeline, 48000, fps,
                                                         std::vector<VideoEvent>{ev});
        const CellFrameRequest* formantReq = nullptr;
        for (const auto& r : formantRequests) {
            if (r.trackId == trackIds[0] && r.hasBox) {
                formantReq = &r;
                break;
            }
        }
        assert(formantReq != nullptr);
        // Formant-preserve composes with modulation (F.1), so the companion FX
        // stay on and this is the same stretched, scratch-rate-2 readhead as
        // the first case: frame ~40.
        assert(formantReq->companionFx.vibratoSwirlEnabled);
        assert(formantReq->companionFx.scratchWaveEnabled);
        assert(formantReq->sourceFrameIndex >= 39 && formantReq->sourceFrameIndex <= 41);

        std::fprintf(stderr, "[TEST:FrameCollector] Test 4e: PASSED\n");
    }

    // ── Test 5: massive dedup scenario — 12 cells showing same frame ────────
    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 5: massive deduplication ---\n");

        // Create a 4×4 grid where all 16 slots point to different tracks,
        // but all tracks have events pointing to the SAME source at the SAME time
        Timeline bigTimeline(140.0, 48000.0);

        SourceMedia src;
        src.filePath = "big.mp4";
        src.hasVideo = true;
        src.fps = 30.0;
        src.duration = 60.0;
        src.totalFrames = 1800;
        src.width = 1920; src.height = 1080;
        int bigSrcId = bigTimeline.addSource(src);

        GridLayout bigLayout;
        bigLayout.columns = 4;
        bigLayout.rows = 4;

        std::vector<VideoEvent> bigEvents;
        int bigTrackIds[16];
        for (int i = 0; i < 16; ++i) {
            TrackInfo t;
            t.name = "T" + std::to_string(i);
            t.type = TrackInfo::Type::Pattern;
            bigTrackIds[i] = bigTimeline.addTrack(t);

            int col = (i % 4) * kGridSubUnitsPerColumn;
            int row = (i / 4) * kGridSubUnitsPerRow;
            bigLayout.fullscreenLayers.push_back(cellLayer(bigLayout, bigTrackIds[i], col, row,
                                       kGridSubUnitsPerColumn, kGridSubUnitsPerRow,
                                       1.0f, i));

            // ALL point to same source at same time → all should dedup to 1 frame
            bigEvents.push_back(makeEvent(bigTrackIds[i], bigSrcId, 0.0, 4.0, 5.0, 1.0f, i));
        }

        bigTimeline.setGridLayout(bigLayout);

        FrameCollector collector;
        AVRational fps = {30, 1};
        auto requests = collector.collectRequests(0, bigTimeline, 48000, fps, bigEvents);

        assert(requests.size() == 16);

        auto deduped = FrameCollector::deduplicateRequests(requests);
        std::fprintf(stderr, "[TEST:FrameCollector] 16 cells → %d unique frame(s)\n",
                     (int)deduped.size());
        assert(deduped.size() == 1);  // ALL dedup to 1

        // That 1 key should map to all 16 cells
        assert(deduped.begin()->second.size() == 16);

        std::fprintf(stderr, "[TEST:FrameCollector] Test 5: PASSED\n");
    }

    // ── Test 6: no active events → empty requests ───────────────────────────
    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 6: no events ---\n");

        std::vector<VideoEvent> emptyEvents;
        FrameCollector collector;
        AVRational fps = {30, 1};
        auto requests = collector.collectRequests(0, timeline, 48000, fps, emptyEvents);

        std::fprintf(stderr, "[TEST:FrameCollector] requests with no events: %d (expected 0)\n",
                     (int)requests.size());
        assert(requests.size() == 0);

        std::fprintf(stderr, "[TEST:FrameCollector] Test 6: PASSED\n");
    }

    // ── Test 7: applyPreviewEffectMute cannot leak into an export-shaped call ──
    // Export (OfflineRenderer) never passes
    // applyPreviewEffectMute=true — only the live preview tick does. Prove the
    // converse holds even with an active Timeline::setVisualEffectChainPreviewMuted
    // flag: an export-shaped collectRequests() call (applyPreviewEffectMute=false,
    // the default) must see the chain regardless, while a preview-shaped call
    // (=true) must not.
    {
        std::fprintf(stderr,
            "\n[TEST:FrameCollector] --- Test 7: preview-mute export-immunity ---\n");

        timeline.addVisualEffect(trackIds[0], VisualEffect::Type::Desaturation);

        FrameCollector collector;
        AVRational fps = {30, 1};

        // Not muted yet: chain present under both call shapes (sanity baseline).
        auto before = collector.collectRequests(0, timeline, 48000, fps, events);
        const CellFrameRequest* r0 = findGridRequestForTrack(before, trackIds[0]);
        assert(r0 && !r0->visualChain.empty());

        timeline.setVisualEffectChainPreviewMuted(trackIds[0], true);

        // Export-shaped call (applyPreviewEffectMute defaults to false): the mute
        // must NOT be visible here, exactly as OfflineRenderer's calls behave.
        auto exportShaped = collector.collectRequests(
            0, timeline, 48000, fps, events, /*allowProxy=*/true,
            /*projectStartSample=*/0, /*posterMode=*/false,
            /*renderProxyBySource=*/nullptr,
            /*applyPreviewEffectMute=*/false);
        const CellFrameRequest* rExport = findGridRequestForTrack(exportShaped, trackIds[0]);
        assert(rExport && !rExport->visualChain.empty());
        std::fprintf(stderr,
            "[TEST:FrameCollector] export-shaped call ignores an active preview mute: PASSED\n");

        // Preview-shaped call (applyPreviewEffectMute=true): the mute IS visible.
        auto previewShaped = collector.collectRequests(
            0, timeline, 48000, fps, events, /*allowProxy=*/true,
            /*projectStartSample=*/0, /*posterMode=*/false,
            /*renderProxyBySource=*/nullptr,
            /*applyPreviewEffectMute=*/true);
        const CellFrameRequest* rPreview = findGridRequestForTrack(previewShaped, trackIds[0]);
        assert(rPreview && rPreview->visualChain.empty());
        std::fprintf(stderr,
            "[TEST:FrameCollector] preview-shaped call honours the mute: PASSED\n");

        // Clearing the mute restores the chain for preview-shaped calls too.
        timeline.setVisualEffectChainPreviewMuted(trackIds[0], false);
        auto afterUnmute = collector.collectRequests(
            0, timeline, 48000, fps, events, /*allowProxy=*/true,
            /*projectStartSample=*/0, /*posterMode=*/false,
            /*renderProxyBySource=*/nullptr,
            /*applyPreviewEffectMute=*/true);
        const CellFrameRequest* rUnmuted = findGridRequestForTrack(afterUnmute, trackIds[0]);
        assert(rUnmuted && !rUnmuted->visualChain.empty());

        std::fprintf(stderr, "[TEST:FrameCollector] Test 7: PASSED\n");
    }

    // ── Test 8: a swapped-video region renders the REPLACEMENT ───────────────
    // Regression guard for the Swap Video no-op: swapping a sample's video
    // changed the data model but the preview kept showing the ORIGINAL, because
    // the whole-source preview proxy (a proxy OF src->filePath) unconditionally
    // superseded the per-region proxy — the only thing carrying the replacement's
    // pixels. The failure was completely silent: the swap "succeeded" at every
    // layer and only the rendered picture was wrong. Assert on the decoded path
    // FrameCollector actually picks, which is the value the compositor keys its
    // frame cache on.
    {
        std::fprintf(stderr,
            "\n[TEST:FrameCollector] --- Test 8: swapped-video region ---\n");

        Timeline tl(140.0, 48000.0);

        // A source in the normal steady state: its whole-source preview proxy
        // has been built and engaged. This is what made the bug reproduce.
        SourceMedia src;
        src.filePath          = "original.mp4";
        src.hasVideo          = true;
        src.fps               = 30.0;
        src.duration          = 10.0;
        src.totalFrames       = 300;
        src.width = 640; src.height = 360;
        src.previewProxyReady  = true;
        src.previewProxyPath   = "proxies/original.preview.360p.mov";
        src.previewProxyHeight = 360;
        const int srcId = tl.addSource(src);

        // Region 1: video swapped to a replacement, with its region proxy ready.
        SampleRegion swapped;
        swapped.sourceId          = srcId;
        swapped.startTime         = 0.0;
        swapped.endTime           = 10.0;
        swapped.hasSwappedVideo   = true;
        swapped.swappedVideoPath  = "swapped/video_1_replacement.mp4";
        swapped.swappedVideoWidth = 640;
        swapped.swappedVideoHeight = 360;
        swapped.swappedVideoDurationSec = 10.0;
        swapped.proxyReady        = true;
        swapped.proxyPath         = "proxies/1.mxf";
        swapped.proxyStartTime    = 0.0;
        swapped.proxyEndTime      = 10.0;
        const int swappedRegionId = tl.addRegion(swapped);

        // Region 2: identical but NOT swapped — the control. It must still get
        // the whole-source preview proxy, so a "fix" that simply disables that
        // substitution everywhere fails this test.
        SampleRegion plain;
        plain.sourceId       = srcId;
        plain.startTime      = 0.0;
        plain.endTime        = 10.0;
        plain.proxyReady     = true;
        plain.proxyPath      = "proxies/2.mxf";
        plain.proxyStartTime = 0.0;
        plain.proxyEndTime   = 10.0;
        const int plainRegionId = tl.addRegion(plain);

        TrackInfo tSwapped; tSwapped.name = "Swapped";
        tSwapped.type = TrackInfo::Type::Pattern;
        const int swappedTrackId = tl.addTrack(tSwapped);

        TrackInfo tPlain; tPlain.name = "Plain";
        tPlain.type = TrackInfo::Type::Pattern;
        const int plainTrackId = tl.addTrack(tPlain);

        GridLayout gl;
        gl.columns = 2;
        gl.rows    = 1;
        gl.fullscreenLayers.push_back(cellLayer(gl, swappedTrackId, 0, 0,
                            kGridSubUnitsPerColumn, kGridSubUnitsPerRow, 1.0f, 0));
        gl.fullscreenLayers.push_back(cellLayer(gl, plainTrackId, kGridSubUnitsPerColumn, 0,
                            kGridSubUnitsPerColumn, kGridSubUnitsPerRow, 1.0f, 1));
        tl.setGridLayout(gl);

        std::vector<VideoEvent> evs;
        VideoEvent evSwapped = makeEvent(swappedTrackId, srcId, 0.0, 4.0, 1.0, 1.0f, 0);
        evSwapped.regionId        = swappedRegionId;
        evSwapped.sourceEndTime   = 10.0;
        evs.push_back(evSwapped);

        VideoEvent evPlain = makeEvent(plainTrackId, srcId, 0.0, 4.0, 1.0, 1.0f, 0);
        evPlain.regionId        = plainRegionId;
        evPlain.sourceEndTime   = 10.0;
        evs.push_back(evPlain);

        FrameCollector collector;
        AVRational fps = {30, 1};
        auto requests = collector.collectRequests(
            0, tl, 48000, fps, evs, /*allowProxy=*/true,
            /*projectStartSample=*/0, /*posterMode=*/false,
            /*renderProxyBySource=*/nullptr,
            /*applyPreviewEffectMute=*/false);

        const CellFrameRequest* rSwapped =
            findGridRequestForTrack(requests, swappedTrackId);
        requireSwapTest(rSwapped != nullptr,
                        "swapped region produced no grid request");

        // The core guard: never the original, never a proxy OF the original.
        requireSwapTest(rSwapped->sourcePath != src.filePath,
                        "swapped region decoded the ORIGINAL source file");
        requireSwapTest(rSwapped->sourcePath != src.previewProxyPath,
                        "swapped region decoded the whole-source preview proxy "
                        "(a proxy of the PRE-SWAP video)");
        requireSwapTest(rSwapped->sourcePath == swapped.proxyPath,
                        "swapped region should decode its own region proxy");
        std::fprintf(stderr,
            "[TEST:FrameCollector] swapped region -> '%s': PASSED\n",
            rSwapped->sourcePath.c_str());

        // Control: an ordinary region still uses the whole-source preview proxy.
        const CellFrameRequest* rPlain =
            findGridRequestForTrack(requests, plainTrackId);
        requireSwapTest(rPlain != nullptr, "plain region produced no grid request");
        requireSwapTest(rPlain->sourcePath == src.previewProxyPath,
                        "non-swapped region must still use the whole-source "
                        "preview proxy (perf path must not regress)");
        std::fprintf(stderr,
            "[TEST:FrameCollector] non-swapped control -> '%s': PASSED\n",
            rPlain->sourcePath.c_str());

        // With no region proxy yet (mid-transcode, or transcode failed) the
        // swapped region must fall back to the REPLACEMENT file, never to the
        // original — otherwise the swap silently disappears again in that window.
        SampleRegion* mutSwapped = tl.getRegionMutable(swappedRegionId);
        requireSwapTest(mutSwapped != nullptr, "swapped region vanished");
        mutSwapped->proxyReady = false;
        mutSwapped->proxyPath.clear();

        auto noProxy = collector.collectRequests(
            0, tl, 48000, fps, evs, /*allowProxy=*/true,
            /*projectStartSample=*/0, /*posterMode=*/false,
            /*renderProxyBySource=*/nullptr,
            /*applyPreviewEffectMute=*/false);
        const CellFrameRequest* rNoProxy =
            findGridRequestForTrack(noProxy, swappedTrackId);
        requireSwapTest(rNoProxy != nullptr,
                        "swapped region produced no grid request without a proxy");
        requireSwapTest(rNoProxy->sourcePath == swapped.swappedVideoPath,
                        "without a region proxy the swapped region must decode "
                        "the replacement file, not the original");
        std::fprintf(stderr,
            "[TEST:FrameCollector] swapped region without proxy -> '%s': PASSED\n",
            rNoProxy->sourcePath.c_str());

        std::fprintf(stderr, "[TEST:FrameCollector] Test 8: PASSED\n");
    }

    // ── Test 9: backdrop + grid — fullscreen picks the region proxy ──────────
    // VIDEO_PREVIEW_AUDIT.txt Issue 6: the per-region all-intra proxy ladder
    // step was gated on !isFullscreen, so a fullscreen/backdrop layer could
    // only ever fall through to the (later-arriving) whole-source preview
    // proxy — the single most expensive decode in the frame was the one
    // denied the cheap substitution. Assert the fullscreen backdrop resolves
    // straight to its ready region proxy, same as a grid cell would, while a
    // sibling grid cell in the same arrangement is unaffected.
    {
        std::fprintf(stderr,
            "\n[TEST:FrameCollector] --- Test 9: backdrop+grid region proxy ---\n");

        Timeline tl(140.0, 48000.0);

        SourceMedia src;
        src.filePath          = "backdrop_original.mp4";
        src.hasVideo          = true;
        src.fps               = 30.0;
        src.duration          = 10.0;
        src.totalFrames       = 300;
        src.width = 1920; src.height = 1080;
        // No whole-source preview proxy yet — this is the "first play" window
        // Issue 6 is about: the region proxy must not wait on it.
        src.previewProxyReady = false;
        const int srcId = tl.addSource(src);

        SampleRegion backdrop;
        backdrop.sourceId       = srcId;
        backdrop.startTime      = 0.0;
        backdrop.endTime        = 10.0;
        backdrop.proxyReady     = true;
        backdrop.proxyPath      = "proxies/backdrop.mxf";
        backdrop.proxyStartTime = 0.0;
        backdrop.proxyEndTime   = 10.0;
        const int backdropRegionId = tl.addRegion(backdrop);

        SampleRegion cell;
        cell.sourceId       = srcId;
        cell.startTime      = 0.0;
        cell.endTime        = 10.0;
        cell.proxyReady     = true;
        cell.proxyPath      = "proxies/cell.mxf";
        cell.proxyStartTime = 0.0;
        cell.proxyEndTime   = 10.0;
        const int cellRegionId = tl.addRegion(cell);

        TrackInfo tBackdropInfo; tBackdropInfo.name = "Backdrop";
        tBackdropInfo.type = TrackInfo::Type::Pattern;
        const int backdropTrackId = tl.addTrack(tBackdropInfo);

        TrackInfo tCellInfo; tCellInfo.name = "Cell";
        tCellInfo.type = TrackInfo::Type::Pattern;
        const int cellTrackId = tl.addTrack(tCellInfo);

        GridLayout gl;
        gl.columns = 2;
        gl.rows    = 1;
        gl.fullscreenLayers.push_back(cellLayer(gl, cellTrackId, 0, 0,
                            kGridSubUnitsPerColumn, kGridSubUnitsPerRow, 1.0f, 0));
        gl.fullscreenLayers.push_back(
            {backdropTrackId, FullscreenLayerPlacement::BehindGrid, 1.0f, -1});
        tl.setGridLayout(gl);

        std::vector<VideoEvent> evs;
        VideoEvent evBackdrop = makeEvent(backdropTrackId, srcId, 0.0, 4.0, 1.0, 1.0f, 0);
        evBackdrop.regionId      = backdropRegionId;
        evBackdrop.sourceEndTime = 10.0;
        evs.push_back(evBackdrop);

        VideoEvent evCell = makeEvent(cellTrackId, srcId, 0.0, 4.0, 1.0, 1.0f, 0);
        evCell.regionId      = cellRegionId;
        evCell.sourceEndTime = 10.0;
        evs.push_back(evCell);

        FrameCollector collector;
        AVRational fps = {30, 1};
        auto requests = collector.collectRequests(
            0, tl, 48000, fps, evs, /*allowProxy=*/true,
            /*projectStartSample=*/0, /*posterMode=*/false,
            /*renderProxyBySource=*/nullptr,
            /*applyPreviewEffectMute=*/false);

        const CellFrameRequest* rBackdrop = nullptr;
        for (const auto& r : requests) {
            if (r.trackId == backdropTrackId) { rBackdrop = &r; break; }
        }
        requireSwapTest(rBackdrop != nullptr,
                        "backdrop produced no fullscreen request");
        requireSwapTest(rBackdrop->sourcePath == backdrop.proxyPath,
                        "fullscreen backdrop must pick its own region proxy, "
                        "same as a grid cell");
        std::fprintf(stderr,
            "[TEST:FrameCollector] backdrop -> '%s': PASSED\n",
            rBackdrop->sourcePath.c_str());

        const CellFrameRequest* rCell =
            findGridRequestForTrack(requests, cellTrackId);
        requireSwapTest(rCell != nullptr, "grid cell produced no request");
        requireSwapTest(rCell->sourcePath == cell.proxyPath,
                        "sibling grid cell must still pick its own region "
                        "proxy — unaffected by the backdrop fix");
        std::fprintf(stderr,
            "[TEST:FrameCollector] grid cell -> '%s': PASSED\n",
            rCell->sourcePath.c_str());

        std::fprintf(stderr, "[TEST:FrameCollector] Test 9: PASSED\n");
    }

    // ── Test 10: automatic crossfade between overlapping clips ───────────────
    {
        std::fprintf(stderr, "\n[TEST:FrameCollector] --- Test 10: clip crossfade dissolve ---\n");
        const AVRational fps = {30, 1};
        const auto closeTo = [](float a, float b) { return std::abs(a - b) < 1.0e-3f; };

        // 120 BPM: a beat is 15 frames. A plays beats 0..3 and B beats 1..4, so
        // frames 15..45 dissolve and frame 30 is t = 0.5.
        struct Rig {
            Timeline timeline{120.0, 48000.0};
            int trackId = -1, aId = -1, bId = -1;
            std::vector<VideoEvent> events;
            void rebuild() { events = xleth::videoevents::build(timeline, 120.0, 48000.0).events; }
        };
        const auto makeRig = [&](Rig& rig, FullscreenLayerPlacement placement, float layerOpacity) {
            SourceMedia src;
            src.filePath = "xfade.mp4"; src.hasVideo = true; src.fps = 30.0;
            src.duration = 60.0; src.totalFrames = 1800; src.width = 1920; src.height = 1080;
            SampleRegion region;
            region.sourceId = rig.timeline.addSource(src);
            region.endTime = 60.0; region.endFrame = 1799;
            const int regionId = rig.timeline.addRegion(region);
            TrackInfo track;
            track.videoHoldLastFrame = true;
            VisualEffect shadow; shadow.type = VisualEffect::Type::DropShadow;
            track.visualEffectChain.push_back(shadow);
            rig.trackId = rig.timeline.addTrack(track);
            Clip clip; clip.trackId = rig.trackId; clip.regionId = regionId;
            clip.position = TickTime{0};   clip.duration = TickTime{2880};
            rig.aId = rig.timeline.addClip(clip);
            clip.position = TickTime{960};
            rig.bId = rig.timeline.addClip(clip);
            GridLayout layout;
            layout.fullscreenLayers.push_back({rig.trackId, placement, layerOpacity});
            rig.timeline.setGridLayout(layout);
            rig.rebuild();
        };
        const auto hasShadow = [](const CellFrameRequest& r) {
            return std::any_of(r.visualChain.begin(), r.visualChain.end(),
                [](const VisualEffect& e) { return e.type == VisualEffect::Type::DropShadow; });
        };

        for (auto placement : {FullscreenLayerPlacement::BehindGrid, FullscreenLayerPlacement::InFrontOfGrid}) {
            Rig rig;
            makeRig(rig, placement, 1.0f);
            FrameCollector collector;
            AnimationManager animations;
            collector.setAnimationManager(&animations);

            auto before = collector.collectRequests(10, rig.timeline, 48000, fps, rig.events);
            requireFadeTest(before.size() == 1 && closeTo(before[0].opacity, 1.0f), "one request before the overlap");

            // Outgoing (source frame 30) below incoming (source frame 15).
            auto mid = collector.collectRequests(30, rig.timeline, 48000, fps, rig.events);
            requireFadeTest(mid.size() == 2, "two requests during the overlap");
            requireFadeTest(mid[0].sourceFrameIndex == 30 && mid[1].sourceFrameIndex == 15, "outgoing first, incoming second");
            requireFadeTest(mid[0].zOrder == mid[1].zOrder, "both share the placement's zOrder");
            requireFadeTest(closeTo(mid[0].opacity, 1.0f) && closeTo(mid[1].opacity, 0.5f), "opaque clips: 1.0 / 0.5 halfway");
            requireFadeTest(mid[0].trackId != mid[1].trackId && mid[1].trackId == rig.trackId,
                            "the track's own id stays with the incoming clip");
            requireFadeTest(hasShadow(mid[0]) && !hasShadow(mid[1]), "one drop shadow, not two");
            const CellAnimation* anim = animations.getAnimation(rig.trackId);
            requireFadeTest(anim != nullptr && anim->activeNoteId == rig.events[1].globalNoteIndex,
                            "only the incoming clip triggers the track's animation");

            auto after = collector.collectRequests(50, rig.timeline, 48000, fps, rig.events);
            requireFadeTest(after.size() == 1 && closeTo(after[0].opacity, 1.0f)
                            && after[0].sourceFrameIndex == 35, "only the incoming clip after the overlap");
        }

        // Exact dissolve for see-through clips, whichever opacity makes them so.
        {
            Rig rig;
            makeRig(rig, FullscreenLayerPlacement::BehindGrid, 0.5f);
            FrameCollector collector;
            auto mid = collector.collectRequests(30, rig.timeline, 48000, fps, rig.events);
            requireFadeTest(mid.size() == 2 && closeTo(mid[0].opacity, 1.0f / 3.0f) && closeTo(mid[1].opacity, 0.25f),
                            "half-transparent clips: 0.333 / 0.25 halfway");
        }
        {
            Rig rig;
            makeRig(rig, FullscreenLayerPlacement::BehindGrid, 1.0f);
            rig.timeline.getTrackMutable(rig.trackId)->roam.base.opacity = 0.5f;
            FrameCollector collector;
            collector.setLensRoamSnapshot(buildLensRoamSnapshot(rig.timeline));
            auto mid = collector.collectRequests(30, rig.timeline, 48000, fps, rig.events);
            requireFadeTest(mid.size() == 2 && closeTo(mid[0].opacity, 1.0f / 3.0f) && closeTo(mid[1].opacity, 0.25f),
                            "Track Motion opacity counts before the dissolve");
        }

        // Only the overlap was watched: the hold after B must still be B, and
        // the crossfade must not have counted as a fade-out.
        {
            Rig rig;
            makeRig(rig, FullscreenLayerPlacement::BehindGrid, 1.0f);
            FrameCollector collector;
            collector.collectRequests(40, rig.timeline, 48000, fps, rig.events);
            auto held = collector.collectRequests(70, rig.timeline, 48000, fps, rig.events);
            requireFadeTest(held.size() == 1 && held[0].trackId == rig.trackId
                            && held[0].sourceFrameIndex == 25, "hold keeps the incoming clip's frame");
        }

        // A user fade longer than the overlap wins on its side; a shorter one gives way.
        {
            Rig rig;
            makeRig(rig, FullscreenLayerPlacement::BehindGrid, 1.0f);
            rig.timeline.getClipMutable(rig.aId)->fadeOutPercent = 10.0f;
            rig.timeline.getClipMutable(rig.bId)->fadeInPercent  = 100.0f;   // over frames 15..60
            rig.rebuild();
            FrameCollector collector;
            auto mid = collector.collectRequests(30, rig.timeline, 48000, fps, rig.events);
            const float in = 1.0f / 3.0f;                                     // 15 of B's 45 frames
            requireFadeTest(mid.size() == 2 && closeTo(mid[1].opacity, in), "the longer user fade-in plays");
            requireFadeTest(closeTo(mid[0].opacity, 0.5f / (1.0f - in)), "the other side still crossfades");
        }

        // Nested clips keep the hard cut.
        {
            Rig rig;
            makeRig(rig, FullscreenLayerPlacement::BehindGrid, 1.0f);
            rig.timeline.getClipMutable(rig.bId)->duration = TickTime{960};
            rig.rebuild();
            FrameCollector collector;
            auto mid = collector.collectRequests(20, rig.timeline, 48000, fps, rig.events);
            requireFadeTest(mid.size() == 1 && closeTo(mid[0].opacity, 1.0f) && mid[0].sourceFrameIndex == 5,
                            "a clip inside another hard-cuts as before");
        }
        std::fprintf(stderr, "[TEST:FrameCollector] Test 10: PASSED\n");
    }

    std::fprintf(stderr, "\n[TEST:FrameCollector] ALL TESTS PASSED\n");
    return 0;
}
