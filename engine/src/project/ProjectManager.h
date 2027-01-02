#pragma once
#include <functional>
#include <optional>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>
#include "model/Timeline.h"

// ─── ProjectManager ───────────────────────────────────────────────────────────
// Manages Xleth project persistence: create, save, load, and validate.
//
// A project is a directory with the layout:
//   MyRemix/
//   ├── project.json      (Timeline serialized to JSON)
//   ├── project.json.bak  (project.json as it was before the last save)
//   ├── proxies/          (preview proxies — H.264 or all-intra — and posters)
//   ├── exports/          (Exported sample audio files)
//   └── swapped/          (Swapped/processed audio files)
//
// Source media files are referenced by absolute path and are NOT copied.
// If a source file moves, validateMedia() reports it as missing.

// ─── Project schema version ───────────────────────────────────────────────────
// Written as project.json["schema_version"]. Absent ⇒ 1.
//   1 — single sample per sampler; per-sample state lived as top-level scalars
//       on each region (rootNote/smpStart/loop*/fade*/declickMs/destructive flags).
//   2 — 8-slot layered sampler. Per-sample state moved onto SampleRegion::slots;
//       v1 regions migrate losslessly into slot 0 (see SampleRegion.cpp from_json).
//   3 — Sampler modulation system: SampleRegion::modulation carries 6 envelopes,
//       6 LFOs, the VELO/NOTE response curves and the route list. A v2 region
//       has no "modulation" key at all, which reads back as an empty route list
//       — an exact bypass — so the migration is lossless and silent. The legacy
//       ADSR / pitch envelope / three drawable LFOs are UNTOUCHED by this
//       version: they still load, save and sound exactly as in v2.
// Loading an older schema migrates in memory and re-saves at the current version.
// 4 — sampler modulation unified. The hardcoded pitch envelope and the three
//     drawable VOL/PAN/PITCH LFOs migrate into the general ENV/LFO source bank
//     and route list on load, and the amplitude DAHDSR is mirrored into ENV 1
//     (it stays the VCA and the voice-lifecycle gate, so it is NOT a route).
//     See model/SamplerLegacyMigration.h for the mapping and the one place it
//     is deliberately not bit-exact.
//     NOTE: the legacy fields themselves are still present and still drive the
//     engine — removing them is a follow-up. Until then a v4+ project carries
//     BOTH, and the migration's numRoutes == 0 gate is what stops it re-running
//     over routes the user has since edited.
// v5: per-slot MANGLE chain. A single MANGLE (schema ≤4 mangleMode/Amount/Mix)
//     migrates to a one-instance chain with identical sound on load.
// v6: Zoom/Pan/Rot keyframe tracks (ParamTrack). The legacy scalars
//     (startZoom/targetZoom/pan/rotation/durationMs/easing) are still written
//     and are still the edit surface; a `zoomPanRot.tracks` block carrying the
//     four canonical ParamTracks is written alongside them. A v≤5 project has
//     no tracks block and is migrated on load by loadOrMigrateZprTracks, which
//     maps each named easing to its EXACT cubic bezier.
//     NOT bit-exact: zoom is now interpolated in log2 space rather than
//     linearly. Endpoints and the post-animation hold are unchanged; the
//     interior of a zoom sweep differs by that reparameterization. A 1x→8x
//     sweep now reads 2.83x at its midpoint instead of 4.5x.
// v7: Sample Sandbox workspace. project.json carries a "sandboxWorkspace"
//     object — SandboxCore::toJson(), i.e. sandboxStackVersion + every layer's
//     op-stack, mix params and DURABLE source reference (path + time range,
//     NOT the SampleBank id, which is minted fresh on every load). Written only
//     when the workspace has layers, so a project that never opened the Sandbox
//     is byte-identical to a v6 one apart from schema_version. A v≤6 project
//     has no key at all and loads with an empty workspace — an exact no-op.
// v8: Lens + Roam (docs/XLETH_LENS_ROAM_SPEC.md, model/LensRoam.h). Every
//     clip carries "lens" {base, keys}; every track "roam" {base, keys} and
//     "trackLens" [{regionId, base, hitCurve}] (one entry per Pattern Track
//     source, i.e. the {trackId, regionId} key). A v≤7 project loads with
//     identity everywhere, which is fit = Stretch, today's output: clips with
//     no "lens" key load as Stretch, and lensroam::migratePreLensProject gives
//     every source a pattern track already plays an explicit Stretch entry (a
//     source with no entry is NEW and gets fit = Cover). Bit-exact: no
//     rendering reads Lens/Roam in this version.
//     No existing data migrates (Ruling 2's "anything that is an effect stays
//     an effect"): the per-track Zoom/pan/rot, Bounce and slide-note ZPR are
//     per-note animated devices in the video device chain, and the chain's
//     ZoomPanRotation entry is a chain effect. TrackInfo::videoX/Y/W/H are
//     written but never rendered; they are left as they are.
//     P5 (no bump, additive): a pattern note MAY carry "lensOverride"
//     {mode: Nudge|Own, keys}. Written only when present; absent = Follow,
//     so every older project loads with none and saves unchanged.
//     P7 (no bump): keys are evaluated (model/KeyCurve.h). A key carries
//     "interp" (Hold|Linear|EaseOut) in place of P1's never-evaluated bezier
//     handles p1x..p2y; a key without it loads as Linear (what those default
//     handles described) and the handles are ignored. Each trackLens entry
//     carries "zones" {headTicks, tailTicks, shortNote: Squash|Cut}; missing
//     = the spec default (120, 240, Squash). Nothing wrote keys before P7.
//     Bezier keys (no bump, additive): "interp": "Bezier" plus "bez"
//     [x1, y1, x2, y2] (CSS cubic-bezier handles; missing/malformed = the
//     ease-in-out default). Written only on Bezier keys, so a project with
//     none saves byte-identical. An OLDER build reads "Bezier" as an unknown
//     interp and falls back to Linear.
//     Elastic keys (no bump, additive): "interp": "Elastic" plus "elastic"
//     [amplitude, period] (missing/malformed = 1, 0.3). Written only on
//     Elastic keys; an older build reads them as Linear, like Bezier.
// v9: Motion view (docs/XLETH_MOTION_VIEW_DESIGN.md R16, 2.1-2.3). All
//     additive and written only when set, so a project that uses none of it
//     re-saves byte-identical apart from schema_version:
//       - a track MAY carry "parentTrackId" (int, written only when >= 0;
//         missing / malformed / < -1 / its own id -> -1 = no parent; a
//         dangling id resolves as no parent);
//       - "roam" MAY carry "masks" [{id, name, kind, base{shape{closed,
//         vertices}, feather, expansion, opacity, mode, invert}, keys,
//         shapeKeys}] (written only when non-empty; tolerant read, see
//         lensroam::masksFromJson);
//       - top-level "motionView": opaque Motion view UI state owned by the
//         renderer (<= 256 KB), written only when a non-empty object, not
//         undoable, not dirtying (like masterVolume).
//     Missing fields load as identity: no masks, no parent, no UI state. No
//     migration step. The bump makes an older build warn that unknown fields
//     will be dropped on save.
// v10: Clones (docs/XLETH_CLONE_SPEC.md, model/Clone.h). Additive, written only
//     when used, so a project with no Clones re-saves byte-identical apart from
//     schema_version and renders bit-identically:
//       - a Clone track carries "cloneOf" (source track id), "cloneKind"
//         (Voice|Trail) and, for a Voice clone, "lensMode" (Linked|Own); a Trail
//         clone "delayTicks", "tint" ("#RRGGBB"), "opacity" and, when keyed,
//         "opacityKeys" [{pos, value, interp, bez?, elastic?}]. Its added Roam is the
//         track's ordinary "roam". Missing / malformed "cloneOf" = an ordinary
//         track; an unknown "cloneKind" (newer build) also loads as one;
//       - a pattern note MAY carry "voicePin" (int >= 0; absent = Auto).
//     No migration step.
// v11: Free layers. Video is placed by Track Motion (Roam) alone: no grid cells,
//     no snapshots, no cues, no Landings.
//       - gridLayout.snapshots holds ONE snapshot with no slots; every placed
//         track is a fullscreenLayers entry, which MAY carry "box" [x, y, w, h]
//         (canvas-normalized rest rect; absent = the whole canvas);
//       - Roam offsets are canvas fractions (were cell units), and Roam gains
//         "opacity" (base, written when != 1) and the keyable "opacity" channel.
//     MIGRATION (Timeline::migrateToFreeLayers, run once for a pre-v11 file):
//     a cell becomes a boxed layer at its drawn rect, each cue becomes Hold keys
//     on offset / scale / opacity at its tick, each Landing an eased pair of
//     keys over its lead-in, slot and layer opacity move into Roam opacity, and
//     draw order is renumbered 0..n-1. A static project renders as before.
//     Loop region and Tempo lock (no bump, additive): top-level "loopRegion" and
//     "tempoLocked", as Timeline::toJSON writes them. Missing = the defaults.
//     Picture opacity by hand (no bump, additive): a Lens base MAY carry "opacity"
//     (absent = follows velocity and fades) and Lens keys the "opacity" channel; a Roam base MAY carry
//     "followVelocity" / "followFades" (written only when false).
inline constexpr int XLETH_PROJECT_SCHEMA_VERSION = 11;

class ProjectManager {
public:
    ProjectManager();
    ~ProjectManager();   // deletes the folders of unsaved projects (the app is exiting)
    ProjectManager(const ProjectManager&)            = delete;
    ProjectManager& operator=(const ProjectManager&) = delete;

    // Schema version of the most recently loaded project (1 when the file
    // predates the key). Lets callers report/telemeter a migration.
    int loadedSchemaVersion() const { return loadedSchemaVersion_; }

    // Create a new project at projectDir with the given name.
    // Creates the directory structure and writes an initial empty project.json.
    // videoWidth/videoHeight/videoFps/aspectRatio are the canvas settings chosen
    // in the Welcome screen's New Project dialog; they default to XLETH's
    // standing default (1920x1080, 30fps, 16:9) so existing 2-arg call sites
    // are unaffected.
    bool createProject(const std::string& projectDir, const std::string& projectName,
                       int videoWidth = 1920, int videoHeight = 1080,
                       double videoFps = 30.0, const std::string& aspectRatio = "16:9",
                       int globalStretchMethod = static_cast<int>(StretchMethod::PSOLA));

    // Serialize the given timeline to project.json in the active project dir.
    // A save that fails leaves the old project.json as it was.
    // Pass non-empty effectChains / masterEffectChain JSON to persist effect chains
    // inside project.json (under "effectChains" and "masterEffectChain" keys).
    // masterVolume is a MixEngine-only value (no Timeline field backs it), so it
    // has to be passed in explicitly to be persisted.
    // sandboxWorkspace is SandboxCore::toJson(). Like masterVolume it has no
    // Timeline field behind it — the Sample Sandbox workspace is not timeline
    // content — so it has to be passed in explicitly to be persisted. Written
    // only when it actually holds layers.
    // motionViewState is the Motion view UI state (schema v9, top-level key
    // "motionView"): opaque renderer-owned JSON with no Timeline field behind
    // it, passed in explicitly like sandboxWorkspace and written only when it
    // is a non-empty object.
    bool saveProject(const Timeline& timeline,
                     const nlohmann::json& effectChains     = nlohmann::json::object(),
                     const nlohmann::json& masterEffectChain = nlohmann::json(),
                     float masterVolume = 1.0f,
                     const nlohmann::json& sandboxWorkspace = nlohmann::json(),
                     const nlohmann::json& motionViewState = nlohmann::json());

    // Save the timeline to a NEW project directory with a NEW name.
    // Creates the directory structure (same as createProject) and writes
    // project.json there. Updates projectDir_ / projectName_ so subsequent
    // save() calls write to the new location. Existing proxies/exports
    // in the OLD directory are NOT copied — they remain where they were.
    // Exception: the first save of an unsaved project copies its temp folder
    // over; the caller then runs relocateUnsavedPaths on its timeline. A save
    // that fails leaves the project where it was.
    bool saveProjectAs(const std::string& newProjectDir,
                       const std::string& newProjectName,
                       const Timeline& timeline,
                       const nlohmann::json& effectChains      = nlohmann::json::object(),
                       const nlohmann::json& masterEffectChain = nlohmann::json(),
                       float masterVolume = 1.0f,
                       const nlohmann::json& sandboxWorkspace = nlohmann::json(),
                       const nlohmann::json& motionViewState = nlohmann::json());

    // Whether a project directory has been set (via create/load/saveAs).
    bool hasProjectDir() const;

    // Why the last saveProject() that returned false did.
    const std::string& lastSaveError() const { return lastSaveError_; }

    // Load project.json from projectDir into a new Timeline.
    // Returns nullopt on failure (missing file, parse error, etc.).
    // After a successful load, effect chain JSON read from the file is
    // accessible via getLoadedEffectChains() / getLoadedMasterEffectChain().
    std::optional<Timeline> loadProject(const std::string& projectDir);

    // Returns the per-track effect chain JSON object read during the last
    // successful loadProject() call (keyed by trackId string).
    // Returns an empty object if the project had no "effectChains" key.
    const nlohmann::json& getLoadedEffectChains() const;

    // Returns the master effect chain JSON read during the last successful
    // loadProject() call. Returns an empty/null JSON if not present.
    const nlohmann::json& getLoadedMasterEffectChain() const;

    // Master fader gain read during the last successful loadProject().
    // Defaults to 1.0 (0 dB) for projects saved before it was persisted.
    float getLoadedMasterVolume() const;

    // Sample Sandbox workspace JSON read during the last successful
    // loadProject(), in SandboxCore::fromJson's shape. An empty object for a
    // project saved before v7 or one that never opened the Sandbox — both of
    // which fromJson accepts as "no layers", not as an error.
    const nlohmann::json& getLoadedSandboxWorkspace() const;

    // Motion view UI state ("motionView", schema v9) read during the last
    // successful loadProject(): the stored object, or null when the project
    // has none. Reset to null at the start of every load and by resetToBlank,
    // so a project never inherits the previous one's state.
    const nlohmann::json& getLoadedMotionViewState() const;

    // Per-media validation result. Covers both Media Pool sources and the
    // per-region swapped/extracted audio that lives inside the project folder.
    struct MediaStatus {
        int         sourceId = -1;          // set when kind == "source"
        int         regionId = -1;          // set when kind == "swappedAudio"/"audio"
        std::string kind;                   // "source" | "swappedAudio" | "audio"
        std::string filePath;               // the (still) stored path
        std::string displayName;            // basename, for the relink UI
        bool        found = false;
        std::string error;
    };

    // Check that every media reference resolves on disk: each source's original
    // file plus each region's swapped/extracted audio. Items that resolveMediaPaths
    // already healed report found=true; only genuine externals stay found=false.
    // If proxyReady is true but the proxy file is missing, notes the error and
    // (when built with XLETH_HAS_DECODER) re-transcodes the proxy in the background.
    std::vector<MediaStatus> validateMedia(const Timeline& timeline);

    // Point a Media Pool source at a user-chosen replacement file. Updates
    // filePath/fileName, clears the (now-stale) proxy so it regenerates, and
    // (when built with XLETH_HAS_DECODER) re-probes width/height/fps/duration.
    // Returns false if the source id is unknown or newPath does not exist.
    bool relinkSource(Timeline& timeline, int sourceId, const std::string& newPath);

    // Point a region's swapped audio at a user-chosen replacement file.
    // Returns false if the region id is unknown or newPath does not exist.
    bool relinkRegionAudio(Timeline& timeline, int regionId, const std::string& newPath);

    // Import a media file into the timeline:
    //   1. Validate the file path
    //   2. Open with VideoDecoder to read metadata
    //   3. Add SourceMedia to timeline and return the new source ID
    // Proxy generation is deferred to on-demand (not triggered at import).
    // Returns -1 on failure.
    // NOTE: Full implementation requires XLETH_HAS_DECODER. Returns -1 otherwise.
    int importSource(Timeline& timeline,
                     const std::string& filePath,
                     std::function<void(float)> progressCallback = nullptr);

    // Point `timeline` at the files the first save copied into the project
    // folder. A path whose copy is missing keeps the temp file, which stays
    // until the project is closed.
    void relocateUnsavedPaths(Timeline& timeline) const;

    // Delete the temp folders of unsaved projects that have been closed. Call
    // once their decoders and jobs are gone; a folder still in use is retried
    // on the next call.
    void deleteClosedUnsavedDirs();

    // Delete the temp folders that crashed sessions left behind: not written to
    // for 7 days, and owned by no running XLETH. Failures are only logged.
    static void deleteAbandonedUnsavedDirs() noexcept;

    // getProjectDir() is empty for an unsaved project. The folders below are
    // then inside a temp folder of its own, so two never share files.
    std::string getProjectDir()  const;
    std::string getProjectName() const;
    std::string getProxiesDir()  const;
    std::string getExportsDir()  const;
    std::string getSwappedDir()  const;
    std::string getMediaDir()    const;   // <projectDir>/media (consolidated sources)
    std::string getSlotsDir()    const;   // <projectDir>/slots (per-slot layer audio)

    // Canvas settings chosen at project creation (or read back from
    // project.json for a project created before this existed, which defaults
    // to 1920x1080/30fps/16:9 — XLETH's standing default).
    int         getVideoWidth()  const { return videoWidth_; }
    int         getVideoHeight() const { return videoHeight_; }
    double      getVideoFps()    const { return videoFps_; }
    std::string getAspectRatio() const { return aspectRatio_; }

    // <projectDir>/cache/audio — derived audio the project can always rebuild:
    // today, the sampler's per-slot PREP bakes. Safe to delete at any time;
    // anything missing is simply re-rendered on next use. Empty when no
    // project directory is set.
    std::string getAudioCacheDir() const;

    // Clear the active project directory / name so subsequent save() calls
    // act as "untitled" until createProject / saveProjectAs / loadProject
    // re-establishes a directory. The new unsaved project gets a new temp
    // folder name. Does NOT touch disk.
    void resetToBlank();

private:
    std::string projectDir_;
    std::string lastSaveError_;
    // Temp folder of the unsaved project. Kept after the first save (its files
    // may still be open, and undo can bring its paths back) until the project
    // is closed.
    std::string              unsavedDir_;
    std::vector<std::string> closedUnsavedDirs_;
    std::string projectName_;
    std::string createdAt_;
    int         loadedSchemaVersion_ = XLETH_PROJECT_SCHEMA_VERSION;

    // Populated by loadProject(); consumed by the caller (bridge) to apply
    // effect chains to MixEngine after track routing is set up.
    nlohmann::json loadedEffectChains_      = nlohmann::json::object();
    nlohmann::json loadedMasterEffectChain_ = nlohmann::json();
    float          loadedMasterVolume_      = 1.0f;
    nlohmann::json loadedSandboxWorkspace_  = nlohmann::json::object();
    nlohmann::json loadedMotionViewState_   = nlohmann::json();   // null = none

    int         videoWidth_  = 1920;
    int         videoHeight_ = 1080;
    double      videoFps_    = 30.0;
    std::string aspectRatio_ = "16:9";

    const std::string& filesDir() const { return projectDir_.empty() ? unsavedDir_ : projectDir_; }
    void        closeUnsavedDir();
    bool        copyUnsavedFiles() const;
    void        removeForeignRegionProxies() const;
    std::string savedPathFor(const std::string& path) const;
    void        ensureDirectories();
    std::string projectFilePath() const;
    static std::string currentTimestamp();

    // Resolve a single stored media path against the *current* project dir when
    // the stored (often absolute, from another machine) path is missing.
    // Tries, in order: the stored path as-is, the stored path as project-relative,
    // an in-project subfolder tail (media/swapped/exports/proxies), and a basename
    // match inside media/swapped/exports. Returns the path to use, or nullopt if
    // nothing resolves (caller leaves it for the manual relink prompt).
    std::optional<std::string> resolveMediaPath(const std::string& stored) const;

    // Walk every source/region path and rewrite any that resolveMediaPath heals.
    // Called at the end of loadProject so moved in-project assets self-heal.
    void resolveMediaPaths(Timeline& timeline);
};
