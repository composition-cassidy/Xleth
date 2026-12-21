#include "Track.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <unordered_set>

// ── VideoFlipConfig JSON helpers ─────────────────────────────────────────────

nlohmann::json videoFlipConfigToJson(const VideoFlipConfig& cfg) {
    nlohmann::json j;
    j["enabled"]         = cfg.enabled;
    j["startStateIndex"] = cfg.startStateIndex;

    nlohmann::json states = nlohmann::json::array();
    for (const auto& s : cfg.states) {
        nlohmann::json sj;
        sj["id"]          = s.id;
        sj["orientation"] = orientationToString(s.orientation);
        // Omit label when empty to keep the JSON compact.
        if (!s.label.empty()) sj["label"] = s.label;
        states.push_back(sj);
    }
    j["states"] = states;

    nlohmann::json mod;
    mod["type"] = videoFlipModifierTypeToString(cfg.modifier.type);
    nlohmann::json config = nlohmann::json::object();
    switch (cfg.modifier.type) {
        case VideoFlipModifier::Type::SpecificPitches:
            config["pitches"] = cfg.modifier.pitches;
            break;
        case VideoFlipModifier::Type::EveryNBeats:
            config["n"]           = cfg.modifier.n;
            config["subdivision"] = videoFlipSubdivisionToString(cfg.modifier.subdivision);
            break;
        default:
            break;
    }
    mod["config"] = config;
    j["modifier"] = mod;
    return j;
}

VideoFlipConfig videoFlipConfigFromJson(const nlohmann::json& j) {
    VideoFlipConfig cfg;
    cfg.enabled         = j.value("enabled",         false);
    cfg.startStateIndex = j.value("startStateIndex", 0);

    if (j.contains("states") && j.at("states").is_array()) {
        cfg.states.clear();
        for (const auto& sj : j.at("states")) {
            VideoFlipState s;
            s.id          = sj.value("id",          std::string(""));
            s.orientation = stringToOrientation(sj.value("orientation", std::string("none")));
            s.label       = sj.value("label",       std::string(""));
            cfg.states.push_back(s);
        }
    }
    if (cfg.states.empty())
        cfg.states = { {"s0", Orientation::None, ""} };

    if (j.contains("modifier") && j.at("modifier").is_object()) {
        const auto& mod     = j.at("modifier");
        cfg.modifier.type   = stringToVideoFlipModifierType(
            mod.value("type", std::string("every-note")));
        if (mod.contains("config") && mod.at("config").is_object()) {
            const auto& c = mod.at("config");
            switch (cfg.modifier.type) {
                case VideoFlipModifier::Type::SpecificPitches:
                    if (c.contains("pitches") && c.at("pitches").is_array()) {
                        cfg.modifier.pitches.clear();
                        for (const auto& p : c.at("pitches"))
                            cfg.modifier.pitches.push_back(p.get<int>());
                    }
                    break;
                case VideoFlipModifier::Type::EveryNBeats:
                    cfg.modifier.n = c.value("n", 1);
                    cfg.modifier.subdivision = stringToVideoFlipSubdivision(
                        c.value("subdivision", std::string("beat")));
                    break;
                default:
                    break;
            }
        }
    }

    // Clamp to valid range after deserialization.
    if (!cfg.states.empty()) {
        if (cfg.startStateIndex < 0)
            cfg.startStateIndex = 0;
        if (cfg.startStateIndex >= static_cast<int>(cfg.states.size()))
            cfg.startStateIndex = static_cast<int>(cfg.states.size()) - 1;
    }
    return cfg;
}

// ── VisualEffect named-key helpers (Prompt 11) ───────────────────────────────

std::string visualEffectTypeToString(VisualEffect::Type t) {
    switch (t) {
        case VisualEffect::Type::Desaturation:       return "Desaturation";
        case VisualEffect::Type::Tint:               return "Tint";
        case VisualEffect::Type::BrightnessContrast: return "BrightnessContrast";
        case VisualEffect::Type::TVSimulator:        return "TVSimulator";
        case VisualEffect::Type::ZoomPanRotation:    return "ZoomPanRotation";
        case VisualEffect::Type::ChromaKey:          return "ChromaKey";
        case VisualEffect::Type::Outline:            return "Outline";
        case VisualEffect::Type::DropShadow:         return "DropShadow";
        case VisualEffect::Type::VisualEcho:         return "VisualEcho";
    }
    return "Desaturation";
}

VisualEffect::Type stringToVisualEffectType(const std::string& s) {
    if (s == "Tint")               return VisualEffect::Type::Tint;
    if (s == "BrightnessContrast") return VisualEffect::Type::BrightnessContrast;
    if (s == "TVSimulator")        return VisualEffect::Type::TVSimulator;
    if (s == "ZoomPanRotation")    return VisualEffect::Type::ZoomPanRotation;
    if (s == "ChromaKey")          return VisualEffect::Type::ChromaKey;
    if (s == "Outline")            return VisualEffect::Type::Outline;
    if (s == "DropShadow")         return VisualEffect::Type::DropShadow;
    if (s == "VisualEcho")         return VisualEffect::Type::VisualEcho;
    return VisualEffect::Type::Desaturation;
}

// ── ZprTracks persistence ────────────────────────────────────────────────────
//
// v2 of the Zoom/Pan/Rot schema. The four canonical ParamTracks are written
// alongside the legacy scalars, never instead of them — the scalars remain the
// edit surface this phase, and keeping both means a v2 project still opens on a
// pre-v2 build (it just ignores the tracks block).
nlohmann::json zprTracksToJson(const ZprTracks& tr) {
    return nlohmann::json{
        {"panX",        paramtrack::toJson(tr.panX)},
        {"panY",        paramtrack::toJson(tr.panY)},
        {"zoomLog2",    paramtrack::toJson(tr.zoomLog2)},
        {"rotationDeg", paramtrack::toJson(tr.rotationDeg)},
    };
}

// The ONE decision point between the v1 and v2 payload shapes.
//
// Presence-gated rather than version-gated on purpose: it is strictly more
// robust than reading the project-root schema_version, because it also does the
// right thing for a hand-edited or partially-written file. The root
// schema_version (see ProjectManager.h) still records which shape the engine
// wrote, and is what the load-time migration banner reports.
//
// v1 (no "tracks" key): derive the tracks from the legacy scalars, mapping each
// named easing to its exact cubic bezier. See buildLegacyTrack.
// v2: load the authored tracks verbatim.
void loadOrMigrateZprTracks(const nlohmann::json& jz, ZoomPanRotSettings& z) {
    if (jz.contains("tracks") && jz.at("tracks").is_object()) {
        const auto& jt = jz.at("tracks");
        z.tracks.panX        = paramtrack::fromJson(jt.value("panX",        nlohmann::json::object()));
        z.tracks.panY        = paramtrack::fromJson(jt.value("panY",        nlohmann::json::object()));
        z.tracks.zoomLog2    = paramtrack::fromJson(jt.value("zoomLog2",    nlohmann::json::object()));
        z.tracks.rotationDeg = paramtrack::fromJson(jt.value("rotationDeg", nlohmann::json::object()));
        // A block that carries no usable curve is treated as absent rather than
        // as "no animation", so a truncated write cannot silently flatten a
        // project's animation to a constant.
        if (z.tracks.zoomLog2.keys.empty() && z.tracks.panX.keys.empty()
            && z.tracks.panY.keys.empty() && z.tracks.rotationDeg.keys.empty()) {
            std::fprintf(stderr, "[ParamTrack] zoomPanRot.tracks present but empty; "
                                 "falling back to the legacy scalars.\n");
            buildZprTracks(z.tracks, z);
            return;
        }

        // Latch "authored" only when the loaded curves are NOT what the scalars
        // would produce. A project written by this build always writes derived
        // tracks, so a normal round trip lands here with authored == false and
        // scalar editing keeps working. A hand-authored file latches true, and
        // setTrackZoomPanRotSettings then refuses to flatten it.
        ZprTracks derived;
        buildZprTracks(derived, z);
        z.tracks.authored = !zprTracksEquivalent(z.tracks, derived);
        if (z.tracks.authored) {
            std::fprintf(stderr, "[ParamTrack] zoomPanRot.tracks carry authored keyframes "
                                 "that the legacy scalars cannot reproduce; scalar writes "
                                 "will not overwrite them.\n");
        }
        return;
    }
    buildZprTracks(z.tracks, z);
}

ZprTracks zprTracksFromJson(const nlohmann::json& jt) {
    ZprTracks tr;
    tr.panX        = paramtrack::fromJson(jt.value("panX",        nlohmann::json::object()));
    tr.panY        = paramtrack::fromJson(jt.value("panY",        nlohmann::json::object()));
    tr.zoomLog2    = paramtrack::fromJson(jt.value("zoomLog2",    nlohmann::json::object()));
    tr.rotationDeg = paramtrack::fromJson(jt.value("rotationDeg", nlohmann::json::object()));
    tr.authored    = true;
    return tr;
}

nlohmann::json visualEffectParamsToNamedJson(VisualEffect::Type type,
                                             const float (&p)[16]) {
    nlohmann::json j = nlohmann::json::object();
    switch (type) {
        case VisualEffect::Type::Desaturation:
            j["amount"] = p[0];
            break;
        case VisualEffect::Type::Tint:
            j["r"]               = p[0];
            j["g"]               = p[1];
            j["b"]               = p[2];
            j["strength"]        = p[3];
            j["lightnessFloor"]  = p[4];
            j["lightnessCeiling"]= p[5];
            break;
        case VisualEffect::Type::BrightnessContrast:
            j["brightness"] = p[0];
            j["contrast"]   = p[1];
            break;
        case VisualEffect::Type::TVSimulator:
            j["intensity"]     = p[0];
            j["rollSpeed"]     = p[1];
            j["scanlineAlpha"] = p[2];
            j["chromaOffset"]  = p[3];
            j["staticNoise"]   = p[4];
            j["jitterFreq"]    = p[5];
            j["colorBleed"]    = p[6];
            break;
        case VisualEffect::Type::ZoomPanRotation:
            j["startZoom"]      = p[0];
            j["targetZoom"]     = p[1];
            j["startPanX"]      = p[2];
            j["startPanY"]      = p[3];
            j["targetPanX"]     = p[4];
            j["targetPanY"]     = p[5];
            j["startRotation"]  = p[6];
            j["targetRotation"] = p[7];
            j["durationMs"]     = p[8];
            j["zoomEasing"]     = p[9];
            j["panEasing"]      = p[10];
            j["rotEasing"]      = p[11];
            j["overshoot"]      = p[12];
            break;
        case VisualEffect::Type::ChromaKey:
            j["keyR"]       = p[0];
            j["keyG"]       = p[1];
            j["keyB"]       = p[2];
            j["tolerance"]  = p[3];
            j["softness"]   = p[4];
            j["spill"]      = p[5];
            j["choke"]      = p[6];
            j["edgeBlur"]   = p[7];
            break;
        case VisualEffect::Type::Outline:
            j["colorR"]         = p[0];
            j["colorG"]         = p[1];
            j["colorB"]         = p[2];
            j["thickness"]      = p[3];
            j["softness"]       = p[4];
            j["opacity"]        = p[5];
            j["alphaThreshold"] = p[6];
            break;
        case VisualEffect::Type::DropShadow:
            j["colorR"]         = p[0];
            j["colorG"]         = p[1];
            j["colorB"]         = p[2];
            j["distance"]       = p[3];
            j["angle"]          = p[4];
            j["size"]           = p[5];
            j["softness"]       = p[6];
            j["opacity"]        = p[7];
            j["blendMode"]      = p[8];
            j["alphaThreshold"] = p[9];
            break;
        case VisualEffect::Type::VisualEcho:
            j["taps"]           = p[0];
            j["decay"]          = p[1];
            // The bound Delay's APG node uid. Node uids are assigned per SESSION,
            // not persisted with the audio chain, so this survives save/load only
            // as far as the chain rebuild reproduces the same uids. When it does
            // not, the binding resolves to nothing and the echo goes inert rather
            // than latching onto whatever effect happens to hold that uid now —
            // resolveDelaySnapshot type-checks the node before using it.
            j["delayNodeId"]    = p[2];
            j["scaleTrail"]     = p[3];
            j["flipMode"]       = p[4];
            j["drift"]          = p[5];
            j["blendMode"]      = p[6];
            j["followFeedback"] = p[7];
            break;
    }
    return j;
}

void visualEffectParamsFromNamedJson(VisualEffect::Type type,
                                     const nlohmann::json& j,
                                     float (&p)[16]) {
    // Zero all slots first so any unused params read as 0.
    for (int i = 0; i < 16; ++i) p[i] = 0.0f;

    if (!j.is_object()) return;

    switch (type) {
        case VisualEffect::Type::Desaturation:
            p[0] = j.value("amount", 0.0f);
            break;
        case VisualEffect::Type::Tint:
            p[0] = j.value("r",                1.0f);
            p[1] = j.value("g",                1.0f);
            p[2] = j.value("b",                1.0f);
            p[3] = j.value("strength",         0.0f);
            p[4] = j.value("lightnessFloor",   0.0f);
            p[5] = j.value("lightnessCeiling", 1.0f);
            break;
        case VisualEffect::Type::BrightnessContrast:
            p[0] = j.value("brightness", 0.0f);
            p[1] = j.value("contrast",   1.0f);
            break;
        case VisualEffect::Type::TVSimulator:
            p[0] = j.value("intensity",     0.0f);
            p[1] = j.value("rollSpeed",     0.0f);
            p[2] = j.value("scanlineAlpha", 0.0f);
            p[3] = j.value("chromaOffset",  0.0f);
            p[4] = j.value("staticNoise",   0.0f);
            p[5] = j.value("jitterFreq",    0.0f);
            p[6] = j.value("colorBleed",    0.0f);
            break;
        case VisualEffect::Type::ZoomPanRotation:
            p[0]  = j.value("startZoom",      1.0f);
            p[1]  = j.value("targetZoom",     1.0f);
            p[2]  = j.value("startPanX",      0.0f);
            p[3]  = j.value("startPanY",      0.0f);
            p[4]  = j.value("targetPanX",     0.0f);
            p[5]  = j.value("targetPanY",     0.0f);
            p[6]  = j.value("startRotation",  0.0f);
            p[7]  = j.value("targetRotation", 0.0f);
            p[8]  = j.value("durationMs",     300.0f);
            p[9]  = j.value("zoomEasing",     1.0f);
            p[10] = j.value("panEasing",      1.0f);
            p[11] = j.value("rotEasing",      1.0f);
            p[12] = j.value("overshoot",      1.70158f);
            break;
        case VisualEffect::Type::ChromaKey:
            // Defaults mirror Timeline::addVisualEffect so a project written by
            // an older build (no ChromaKey block) still loads as a safe key
            // rather than an all-zero one, which would treat black as the key
            // colour and punch holes through every desaturated pixel.
            p[0] = j.value("keyR",      0.0f);
            p[1] = j.value("keyG",      0.694f);
            p[2] = j.value("keyB",      0.251f);
            p[3] = j.value("tolerance", 0.10f);
            p[4] = j.value("softness",  0.22f);
            p[5] = j.value("spill",     0.50f);
            p[6] = j.value("choke",     0.0f);
            p[7] = j.value("edgeBlur",  0.0f);
            break;
        case VisualEffect::Type::Outline:
            // Defaults mirror Timeline::addVisualEffect. A project written by a
            // build that predates this effect cannot contain one, but a truncated
            // or hand-edited params object can, and an all-zero fallback would
            // load as thickness 0 — a stroke that silently does nothing.
            p[0] = j.value("colorR",         1.0f);
            p[1] = j.value("colorG",         1.0f);
            p[2] = j.value("colorB",         1.0f);
            p[3] = j.value("thickness",      3.0f);
            p[4] = j.value("softness",       0.0f);
            p[5] = j.value("opacity",        1.0f);
            p[6] = j.value("alphaThreshold", 0.95f);
            break;
        case VisualEffect::Type::DropShadow:
            // Same reasoning as Outline. alphaThreshold in particular must not
            // fall back to 0: at 0 every pixel counts as foreground, so the
            // shadow would be cast by the whole cell rectangle rather than by
            // the keyed subject.
            p[0] = j.value("colorR",         0.0f);
            p[1] = j.value("colorG",         0.0f);
            p[2] = j.value("colorB",         0.0f);
            p[3] = j.value("distance",       8.0f);
            p[4] = j.value("angle",          45.0f);
            p[5] = j.value("size",           0.0f);
            p[6] = j.value("softness",       0.35f);
            p[7] = j.value("opacity",        0.60f);
            p[8] = j.value("blendMode",      1.0f);
            p[9] = j.value("alphaThreshold", 0.95f);
            break;
        case VisualEffect::Type::VisualEcho:
            // Same reasoning as the two above. `taps` in particular must not
            // fall back to 0 — an echo with zero taps loads as an effect that
            // is present in the chain and does nothing at all. delayNodeId is
            // the one field whose all-zero fallback would be actively WRONG
            // (node uid 0 is a legal uid), so it defaults to -1 = unbound.
            p[0] = j.value("taps",           4.0f);
            p[1] = j.value("decay",          0.65f);
            p[2] = j.value("delayNodeId",   -1.0f);
            p[3] = j.value("scaleTrail",     0.20f);
            p[4] = j.value("flipMode",       0.0f);
            p[5] = j.value("drift",          0.0f);
            p[6] = j.value("blendMode",      0.0f);
            p[7] = j.value("followFeedback", 1.0f);
            break;
    }
}

// ── TrackInfo JSON ADL ───────────────────────────────────────────────────────

void to_json(nlohmann::json& j, const TrackInfo& t) {
    j = nlohmann::json{
        {"id",                t.id},
        {"name",              t.name},
        {"volume",            t.volume},
        {"pan",               t.pan},
        {"stereoSpread",      t.stereoSpread},
        {"muted",             t.muted},
        {"solo",              t.solo},
        {"visualOnly",        t.visualOnly},
        {"order",             t.order},
        {"videoX",            t.videoX},
        {"videoY",            t.videoY},
        {"videoW",            t.videoW},
        {"videoH",            t.videoH},
        {"videoOpacity",      t.videoOpacity},
        {"videoZOrder",       t.videoZOrder},
        {"type",              trackTypeToString(t.type)},
        {"fxMode",            trackFxModeToString(t.fxMode)},
        {"videoHoldLastFrame", t.videoHoldLastFrame},
        {"videoHoldLastFrameThresholdBeats", t.videoHoldLastFrameThresholdBeats},
        {"videoHoldSmart",       t.videoHoldSmart},
        {"videoHoldKeepPlaying", t.videoHoldKeepPlaying}
    };
    // videoFlipConfig is a nested object — append after the flat initializer.
    j["videoFlipConfig"] = videoFlipConfigToJson(t.videoFlipConfig);
    if (t.videoHidden) j["videoHidden"] = true;
    if (t.hasGraphState)
        j["graphState"] = t.graphState;

    // ── Visual compositor effect settings (Prompt 11 persistence) ────────
    j["gapScaleOverride"] = t.gapScaleOverride;
    j["cornerRadius"]     = t.cornerRadius;

    j["subdivisionFactor"] = t.subdivisionFactor;

    // ── Lens + Roam (schema v8) ─────────────────────────────────────────
    // Always written; a missing key can only mean a pre-v8 file.
    j["roam"]      = lensroam::roamTrackToJson(t.roam);
    j["trackLens"] = lensroam::trackLensToJson(t.trackLens);
    // Sweep (P11): written only when keyed, so a project with no Sweep saves
    // exactly as it did before the lane existed.
    if (!t.sweep.keys.empty()) j["sweep"] = lensroam::sweepTrackToJson(t.sweep);
    // Parent (Motion view, schema v9): written only when set, so a project
    // with no parents saves exactly as before.
    if (t.parentTrackId >= 0) j["parentTrackId"] = t.parentTrackId;
    // Clone (schema v10): cloneOf / cloneKind / lensMode or the Trail fields,
    // written only on a Clone, so every other track saves exactly as before.
    clones::cloneFieldsToJson(j, t);

    // ── Track color (Pass 6D + 6F) ──────────────────────────────────────
    // Always emit mode; emit slot only for PaletteSlot mode and trackColorCustom
    // only for Custom mode to keep auto-only projects compact.
    j["trackColorMode"] = trackColorModeToString(t.trackColorMode);
    if (t.trackColorMode == TrackColorMode::PaletteSlot
        && t.trackColorSlot >= 1 && t.trackColorSlot <= 16) {
        j["trackColorSlot"] = t.trackColorSlot;
    }
    if (t.trackColorMode == TrackColorMode::Custom
        && isValidTrackCustomColor(t.trackColorCustom)) {
        j["trackColorCustom"] = t.trackColorCustom;
    }

    j["bounce"] = {
        {"enabled",      t.bounce.enabled},
        {"directionDeg", t.bounce.directionDeg},
        {"distance",     t.bounce.distance},
        {"durationMs",   t.bounce.durationMs},
        {"squashAmount", t.bounce.squashAmount},
        {"overshoot",    t.bounce.overshoot},
        {"repeatCount",  t.bounce.repeatCount},
        {"easingType",   t.bounce.easingType},
    };

    j["pingPong"] = {
        {"enabled",         t.pingPong.enabled},
        {"regionStartPct",  t.pingPong.regionStartPct},
        {"regionEndPct",    t.pingPong.regionEndPct},
        {"crossfadeFrames", t.pingPong.crossfadeFrames},
        {"reverseSpeed",    t.pingPong.reverseSpeed},
        {"maxLoops",        t.pingPong.maxLoops},
    };

    j["zoomPanRot"] = {
        {"enabled",        t.zoomPanRot.enabled},
        {"startZoom",      t.zoomPanRot.startZoom},
        {"targetZoom",     t.zoomPanRot.targetZoom},
        {"startPanX",      t.zoomPanRot.startPanX},
        {"startPanY",      t.zoomPanRot.startPanY},
        {"targetPanX",     t.zoomPanRot.targetPanX},
        {"targetPanY",     t.zoomPanRot.targetPanY},
        {"startRotation",  t.zoomPanRot.startRotation},
        {"targetRotation", t.zoomPanRot.targetRotation},
        {"durationMs",     t.zoomPanRot.durationMs},
        {"zoomEasing",     t.zoomPanRot.zoomEasing},
        {"panEasing",      t.zoomPanRot.panEasing},
        {"rotEasing",      t.zoomPanRot.rotEasing},
        {"overshoot",      t.zoomPanRot.overshoot},
        {"lengthMode",           static_cast<int>(t.zoomPanRot.lengthMode)},
        {"musicalDivision",      t.zoomPanRot.musicalDivision},
        {"notePercentage",       t.zoomPanRot.notePercentage},
        {"onEndMode",            static_cast<int>(t.zoomPanRot.onEndMode)},
        {"retriggerMode",        static_cast<int>(t.zoomPanRot.retriggerMode)},
        {"retriggerCrossfadeMs", t.zoomPanRot.retriggerCrossfadeMs},
        {"presetName",           t.zoomPanRot.presetName},
    };
    j["zoomPanRot"]["tracks"] = zprTracksToJson(t.zoomPanRot.tracks);
    j["zoomPanRot"]["motionBlur"] = motionBlurToJson(t.zoomPanRot.motionBlur);

    {
        const auto& sb = t.slideNoteEffect.bounce;
        const auto& sz = t.slideNoteEffect.zoomPanRot;
        const auto& stv = t.slideNoteEffect.tv;
        j["slideNoteEffect"] = {
            {"type",             static_cast<int>(t.slideNoteEffect.type)},
            {"durationMode",     static_cast<int>(t.slideNoteEffect.durationMode)},
            {"fixedDurationMs",  t.slideNoteEffect.fixedDurationMs},
            {"returnStyle",      static_cast<int>(t.slideNoteEffect.returnStyle)},
            {"returnTrigger",    static_cast<int>(t.slideNoteEffect.returnTrigger)},
            {"returnDurationMs", t.slideNoteEffect.returnDurationMs},
            {"bounce", {
                {"directionDeg", sb.directionDeg},
                {"distance",     sb.distance},
                {"squashAmount", sb.squashAmount},
                {"overshoot",    sb.overshoot},
                {"repeatCount",  sb.repeatCount},
                {"easingType",   sb.easingType},
            }},
            {"zoomPanRot", {
                {"startZoom",      sz.startZoom},
                {"targetZoom",     sz.targetZoom},
                {"startPanX",      sz.startPanX},
                {"startPanY",      sz.startPanY},
                {"targetPanX",     sz.targetPanX},
                {"targetPanY",     sz.targetPanY},
                {"startRotation",  sz.startRotation},
                {"targetRotation", sz.targetRotation},
                {"zoomEasing",     sz.zoomEasing},
                {"panEasing",      sz.panEasing},
                {"rotEasing",      sz.rotEasing},
                {"overshoot",      sz.overshoot},
                {"tracks",         zprTracksToJson(sz.tracks)},
            }},
            {"tv", {
                {"intensity",  stv.intensity},
                {"rollSpeed",  stv.rollSpeed},
                {"scanlines",  stv.scanlines},
                {"chroma",     stv.chroma},
                {"noise",      stv.noise},
                {"jitter",     stv.jitter},
                {"colorBleed", stv.colorBleed},
            }},
        };
    }

    {
        // Pattern-track note fade. Written for every track regardless of type so
        // a track later switched to Pattern keeps whatever was configured; the
        // renderer, not the file format, is what makes it Pattern-exclusive.
        const auto& nf = t.noteFade;
        auto sideJson = [](const NoteFadeSettings::Side& s) {
            return nlohmann::json{
                {"mode",                static_cast<int>(s.mode)},
                {"percent",             s.percent},
                {"divisionDenominator", s.divisionDenominator},
                {"ms",                  s.ms},
                {"curve",               static_cast<int>(s.curve)},
            };
        };
        j["noteFade"] = {
            {"enabled", nf.enabled},
            {"fadeIn",  sideJson(nf.fadeIn)},
            {"fadeOut", sideJson(nf.fadeOut)},
        };
    }

    // Layer Color Grade. Written only when it is not the default.
    if (!t.colorGrade.isDefault())
        j["colorGrade"] = xleth::grade::colorGradeToJson(t.colorGrade);

    // Video effect param keys: only those whose effect is still in the chain, and the
    // uid of exactly those effects (an unkeyed effect's uid is not saved: it is handed
    // out again at load). A project with no fx keys writes neither, as before.
    std::vector<FxKey> liveFxKeys;
    for (const FxKey& k : t.fxKeys)
        for (const auto& fx : t.visualEffectChain)
            if (fx.uid == k.uid) { liveFxKeys.push_back(k); break; }
    auto fxKeyed = [&](int uid) {
        for (const FxKey& k : liveFxKeys) if (k.uid == uid) return true;
        return false;
    };

    nlohmann::json chain = nlohmann::json::array();
    for (const auto& fx : t.visualEffectChain) {
        nlohmann::json f;
        f["type"]     = visualEffectTypeToString(fx.type);
        f["bypassed"] = fx.bypassed;
        f["params"]   = visualEffectParamsToNamedJson(fx.type, fx.params);
        if (fx.uid > 0 && fxKeyed(fx.uid)) f["uid"] = fx.uid;
        chain.push_back(f);
    }
    j["visualEffectChain"] = chain;
    if (!liveFxKeys.empty()) j["fxKeys"] = lensroam::fxKeysToJson(liveFxKeys);

    // ── Mixer output routing (Prompt 2A) ──────────────────────────────────
    // Omit outputRoute entirely when default (Master) for project compactness.
    if (t.outputRoute.targetTrackId != -1)
        j["outputRoute"] = { {"targetTrackId", t.outputRoute.targetTrackId} };

    // ── Sends (FL multi-wiring) ───────────────────────────────────────────
    // Extra audible destinations; omitted when empty.
    if (!t.sends.empty()) {
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& send : t.sends)
            arr.push_back({ {"targetTrackId", send.targetTrackId}, {"gain", send.gain} });
        j["sends"] = arr;
    }

    // ── Sidechain routes (Prompt 4B) ──────────────────────────────────────
    // Silent detector/key routes owned by this (source) track, addressed by a
    // stable effectInstanceId (never an APG node id). Omitted when empty.
    if (!t.sidechainRoutes.empty()) {
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& sc : t.sidechainRoutes) {
            arr.push_back({
                {"routeId",                sc.routeId},
                {"targetTrackId",          sc.targetTrackId},
                {"targetEffectInstanceId", sc.targetEffectInstanceId},
                {"gain",                   sc.gain},
                {"preFader",               sc.preFader},
                {"enabled",                sc.enabled},
            });
        }
        j["sidechainRoutes"] = arr;
    }
}

void from_json(const nlohmann::json& j, TrackInfo& t) {
    j.at("id").get_to(t.id);
    j.at("name").get_to(t.name);
    j.at("volume").get_to(t.volume);
    j.at("pan").get_to(t.pan);
    t.stereoSpread = j.value("stereoSpread", 1.0f);  // default 1.0 for old projects
    j.at("muted").get_to(t.muted);
    j.at("solo").get_to(t.solo);
    t.visualOnly = j.value("visualOnly", false);
    t.videoHidden = j.value("videoHidden", false);
    j.at("order").get_to(t.order);
    j.at("videoX").get_to(t.videoX);
    j.at("videoY").get_to(t.videoY);
    j.at("videoW").get_to(t.videoW);
    j.at("videoH").get_to(t.videoH);
    j.at("videoOpacity").get_to(t.videoOpacity);
    j.at("videoZOrder").get_to(t.videoZOrder);

    // Backward-compat fields for the pattern/sampler extension.
    t.type              = stringToTrackType(j.value("type", std::string("Clip")));
    t.fxMode            = (j.contains("fxMode") && j.at("fxMode").is_string())
        ? stringToTrackFxMode(j.at("fxMode").get<std::string>())
        : TrackFxMode::Chain;
    if (j.contains("graphState")) {
        t.hasGraphState = true;
        t.graphState = j.at("graphState");
    } else {
        t.hasGraphState = false;
        t.graphState = nlohmann::json();
    }
    // Legacy fields (assignedRegionId, assignedPatternId) read and discarded
    // for backward compatibility — pattern tracks no longer bind to a region.
    (void)j.value("assignedRegionId",  -1);
    (void)j.value("assignedPatternId", -1);
    t.videoHoldLastFrame = j.value("videoHoldLastFrame", false);
    // Absent in every pre-threshold project file: default to unlimited so old
    // saves keep the exact hold-until-next-clip behavior they were authored with.
    t.videoHoldLastFrameThresholdBeats = j.value(
        "videoHoldLastFrameThresholdBeats",
        TrackInfo::kHoldLastFrameThresholdUnlimited);
    t.videoHoldSmart       = j.value("videoHoldSmart", false);
    t.videoHoldKeepPlaying = j.value("videoHoldKeepPlaying", false);

    // ── VideoFlipConfig migration (spec §3.5) ─────────────────────────────
    // v2+ projects carry "videoFlipConfig"; v1 projects carry "videoFlipMode".
    // Read the new field first; fall back to migrating the legacy string.
    if (j.contains("videoFlipConfig") && j.at("videoFlipConfig").is_object()) {
        t.videoFlipConfig = videoFlipConfigFromJson(j.at("videoFlipConfig"));
    } else {
        const std::string legacyMode = j.value("videoFlipMode", std::string("None"));
        t.videoFlipConfig = migrateVideoFlipMode(stringToVideoFlipMode(legacyMode));
    }

    // ── Visual compositor effect settings (Prompt 11 persistence) ────────
    // All fields use j.value(...) with struct defaults so pre-Prompt-11
    // project.json files load cleanly with every visual effect at default.
    t.gapScaleOverride = j.value("gapScaleOverride", -1.0f);
    t.cornerRadius     = j.value("cornerRadius",      0.0f);

    {
        int f = j.value("subdivisionFactor", 1);
        // Sanitize: only the four canonical factors are valid.
        if (f != 1 && f != 2 && f != 4 && f != 8) f = 1;
        t.subdivisionFactor = f;
    }

    // ── Lens + Roam (schema v8) ─────────────────────────────────────────
    // Missing (pre-v8) → identity Roam and NO source entries; the v7→v8
    // migration (lensroam::migratePreLensProject, run by ProjectManager)
    // then materializes Stretch entries for the sources a pattern track
    // already plays. Assigned unconditionally so a reused TrackInfo never
    // keeps stale values.
    t.roam      = j.contains("roam") ? lensroam::roamTrackFromJson(j.at("roam"))
                                     : RoamTrack{};
    t.trackLens = j.contains("trackLens") ? lensroam::trackLensFromJson(j.at("trackLens"))
                                          : std::map<int, LensTrack>{};
    t.sweep     = j.contains("sweep") ? lensroam::sweepTrackFromJson(j.at("sweep"))
                                      : SweepTrack{};
    // Parent (Motion view, schema v9). Tolerant: missing, non-integer, < -1 or
    // the track's own id -> -1 (no parent). A dangling id loads as is and
    // resolves as "no parent" wherever it is read.
    t.parentTrackId = -1;
    if (j.contains("parentTrackId") && j.at("parentTrackId").is_number()) {
        const double p = j.at("parentTrackId").get<double>();
        if (std::isfinite(p) && p >= 0.0 && p <= 2147483647.0 && p == std::floor(p)
            && static_cast<int>(p) != t.id)
            t.parentTrackId = static_cast<int>(p);
    }
    // Clone (schema v10). Tolerant: missing / malformed = an ordinary track.
    clones::cloneFieldsFromJson(j, t);

    // ── Track color (Pass 6D + 6F) ──────────────────────────────────────
    // Old projects (no fields) → Auto. Invalid mode / slot / custom-hex
    // combinations sanitize to Auto. Loader is tolerant: never throws.
    {
        const std::string modeStr = j.value("trackColorMode", std::string("auto"));
        const TrackColorMode mode = stringToTrackColorMode(modeStr);
        const int slot = j.value("trackColorSlot", 0);
        const std::string customRaw = j.value("trackColorCustom", std::string(""));
        const std::string customNorm = normalizeTrackCustomColor(customRaw);

        if (mode == TrackColorMode::PaletteSlot && slot >= 1 && slot <= 16) {
            t.trackColorMode   = TrackColorMode::PaletteSlot;
            t.trackColorSlot   = slot;
            t.trackColorCustom.clear();
        } else if (mode == TrackColorMode::Custom && !customNorm.empty()) {
            t.trackColorMode   = TrackColorMode::Custom;
            t.trackColorSlot   = 0;
            t.trackColorCustom = customNorm;
        } else {
            t.trackColorMode   = TrackColorMode::Auto;
            t.trackColorSlot   = 0;
            t.trackColorCustom.clear();
        }
    }

    if (j.contains("bounce") && j.at("bounce").is_object()) {
        const auto& jb = j.at("bounce");
        t.bounce.enabled      = jb.value("enabled",      false);
        t.bounce.directionDeg = jb.value("directionDeg", 270.0f);
        t.bounce.distance     = jb.value("distance",     0.15f);
        t.bounce.durationMs   = jb.value("durationMs",   200.0f);
        t.bounce.squashAmount = jb.value("squashAmount", 0.0f);
        t.bounce.overshoot    = jb.value("overshoot",    1.70158f);
        t.bounce.repeatCount  = jb.value("repeatCount",  1);
        t.bounce.easingType   = jb.value("easingType",   0);
    }

    if (j.contains("pingPong") && j.at("pingPong").is_object()) {
        const auto& jp = j.at("pingPong");
        t.pingPong.enabled         = jp.value("enabled",         false);
        t.pingPong.regionStartPct  = jp.value("regionStartPct",  0.8f);
        t.pingPong.regionEndPct    = jp.value("regionEndPct",    1.0f);
        t.pingPong.crossfadeFrames = jp.value("crossfadeFrames", 3);
        t.pingPong.reverseSpeed    = jp.value("reverseSpeed",    1.0f);
        t.pingPong.maxLoops        = jp.value("maxLoops",        0);
    }

    if (j.contains("zoomPanRot") && j.at("zoomPanRot").is_object()) {
        const auto& jz = j.at("zoomPanRot");
        t.zoomPanRot.enabled        = jz.value("enabled",        false);
        t.zoomPanRot.startZoom      = jz.value("startZoom",      1.0f);
        t.zoomPanRot.targetZoom     = jz.value("targetZoom",     1.0f);
        t.zoomPanRot.startPanX      = jz.value("startPanX",      0.0f);
        t.zoomPanRot.startPanY      = jz.value("startPanY",      0.0f);
        t.zoomPanRot.targetPanX     = jz.value("targetPanX",     0.0f);
        t.zoomPanRot.targetPanY     = jz.value("targetPanY",     0.0f);
        t.zoomPanRot.startRotation  = jz.value("startRotation",  0.0f);
        t.zoomPanRot.targetRotation = jz.value("targetRotation", 0.0f);
        t.zoomPanRot.durationMs     = jz.value("durationMs",     300.0f);
        t.zoomPanRot.zoomEasing     = jz.value("zoomEasing",     1);
        t.zoomPanRot.panEasing      = jz.value("panEasing",      1);
        t.zoomPanRot.rotEasing      = jz.value("rotEasing",      1);
        t.zoomPanRot.overshoot      = jz.value("overshoot",      1.70158f);
        // Missing key = a project saved before lengthMode existed, when
        // durationMs was the ONLY concept of window length. Now that Musical/
        // Note actually resolve to a live duration in the engine (rather than
        // being ignored in favour of durationMs), defaulting a legacy file to
        // Musical would silently change its animation timing on load. Fixed
        // preserves exactly what such a file always meant.
        t.zoomPanRot.lengthMode      = static_cast<ZoomPanRotSettings::LengthMode>(
            jz.value("lengthMode", static_cast<int>(ZoomPanRotSettings::LengthMode::Fixed)));
        t.zoomPanRot.musicalDivision = jz.value("musicalDivision", 2);
        t.zoomPanRot.notePercentage  = jz.value("notePercentage", 100.0f);
        t.zoomPanRot.onEndMode       = static_cast<ZoomPanRotSettings::OnEndMode>(
            jz.value("onEndMode", static_cast<int>(ZoomPanRotSettings::OnEndMode::Hold)));
        t.zoomPanRot.retriggerMode   = static_cast<ZoomPanRotSettings::RetriggerMode>(
            jz.value("retriggerMode", static_cast<int>(ZoomPanRotSettings::RetriggerMode::Restart)));
        t.zoomPanRot.retriggerCrossfadeMs = jz.value("retriggerCrossfadeMs", 50.0f);
        t.zoomPanRot.presetName      = jz.value("presetName", std::string());
        // Missing (every project before motion blur) = off.
        t.zoomPanRot.motionBlur      = jz.contains("motionBlur")
            ? motionBlurFromJson(jz.at("motionBlur")) : MotionBlurSettings{};
        loadOrMigrateZprTracks(jz, t.zoomPanRot);
    } else {
        // No zoomPanRot block at all — struct defaults, but the tracks still
        // have to exist or playback would read an empty animation.
        buildZprTracks(t.zoomPanRot.tracks, t.zoomPanRot);
    }

    if (j.contains("slideNoteEffect") && j.at("slideNoteEffect").is_object()) {
        const auto& js = j.at("slideNoteEffect");
        auto& s = t.slideNoteEffect;
        s.type = static_cast<SlideNoteEffectSettings::EffectType>(js.value("type", 0));
        s.durationMode = static_cast<SlideNoteEffectSettings::DurationMode>(
            js.value("durationMode", 0));
        s.fixedDurationMs = js.value("fixedDurationMs", 300.0f);

        // Visual return policy (added with the configurable-return system).
        // Defaults: SmoothReverse + NextNormalNote + 200ms — closest to the
        // pre-feature feel and prevents stuck ZPR cells in old projects.
        s.returnStyle = static_cast<SlideNoteEffectSettings::ReturnStyle>(
            js.value("returnStyle", 1));     // 1 = SmoothReverse
        s.returnTrigger = static_cast<SlideNoteEffectSettings::ReturnTrigger>(
            js.value("returnTrigger", 0));   // 0 = NextNormalNote
        s.returnDurationMs = js.value("returnDurationMs", 200.0f);

        // New nested shape (bounce / zoomPanRot / tv objects)
        if (js.contains("bounce") && js.at("bounce").is_object()) {
            const auto& jb = js.at("bounce");
            s.bounce.directionDeg = jb.value("directionDeg", 270.0f);
            s.bounce.distance     = jb.value("distance",     0.15f);
            s.bounce.squashAmount = jb.value("squashAmount", 0.0f);
            s.bounce.overshoot    = jb.value("overshoot",    1.70158f);
            s.bounce.repeatCount  = jb.value("repeatCount",  1);
            s.bounce.easingType   = jb.value("easingType",   0);
        } else {
            // Legacy migration: flat slideBounce* fields
            s.bounce.distance     = js.value("slideBounceDistance", 0.15f);
            s.bounce.directionDeg = js.value("slideBounceDirDeg",   270.0f);
            // Other Bounce fields fall to struct defaults.
        }

        if (js.contains("zoomPanRot") && js.at("zoomPanRot").is_object()) {
            const auto& jz = js.at("zoomPanRot");
            s.zoomPanRot.startZoom      = jz.value("startZoom",      1.0f);
            s.zoomPanRot.targetZoom     = jz.value("targetZoom",     1.0f);
            s.zoomPanRot.startPanX      = jz.value("startPanX",      0.0f);
            s.zoomPanRot.startPanY      = jz.value("startPanY",      0.0f);
            s.zoomPanRot.targetPanX     = jz.value("targetPanX",     0.0f);
            s.zoomPanRot.targetPanY     = jz.value("targetPanY",     0.0f);
            s.zoomPanRot.startRotation  = jz.value("startRotation",  0.0f);
            s.zoomPanRot.targetRotation = jz.value("targetRotation", 0.0f);
            s.zoomPanRot.zoomEasing     = jz.value("zoomEasing",     1);
            s.zoomPanRot.panEasing      = jz.value("panEasing",      1);
            s.zoomPanRot.rotEasing      = jz.value("rotEasing",      1);
            s.zoomPanRot.overshoot      = jz.value("overshoot",      1.70158f);
            loadOrMigrateZprTracks(jz, s.zoomPanRot);
        } else {
            // Legacy migration: literal value preserved, semantics shift from
            // delta to absolute. For default values (1.0 / 0 / 0 / 0) behavior
            // is identical; non-default values reinterpret as absolute targets.
            s.zoomPanRot.startZoom      = 1.0f;
            s.zoomPanRot.targetZoom     = js.value("slideZoomDelta",     1.0f);
            s.zoomPanRot.startPanX      = 0.0f;
            s.zoomPanRot.startPanY      = 0.0f;
            s.zoomPanRot.targetPanX     = js.value("slidePanXDelta",     0.0f);
            s.zoomPanRot.targetPanY     = js.value("slidePanYDelta",     0.0f);
            s.zoomPanRot.startRotation  = 0.0f;
            s.zoomPanRot.targetRotation = js.value("slideRotationDelta", 0.0f);
            buildZprTracks(s.zoomPanRot.tracks, s.zoomPanRot);
        }

        if (js.contains("tv") && js.at("tv").is_object()) {
            const auto& jt = js.at("tv");
            s.tv.intensity   = jt.value("intensity",  0.5f);
            s.tv.rollSpeed   = jt.value("rollSpeed",  1.0f);
            s.tv.scanlines   = jt.value("scanlines",  0.3f);
            s.tv.chroma      = jt.value("chroma",     0.003f);
            s.tv.noise       = jt.value("noise",      0.0f);
            s.tv.jitter      = jt.value("jitter",     2.0f);
            s.tv.colorBleed  = jt.value("colorBleed", 0.0f);
        } else {
            // Legacy migration: only intensity carried over; others use
            // SlideTVSettings defaults (which match VisualEffect TV defaults).
            s.tv.intensity = js.value("slideTVIntensity", 0.5f);
        }
    }

    // Pattern-track note fade. Absent in every project saved before the
    // feature, which loads as the struct defaults (enabled = false) and so
    // renders exactly as it always did.
    if (j.contains("noteFade") && j.at("noteFade").is_object()) {
        const auto& jn = j.at("noteFade");
        auto& nf = t.noteFade;
        nf.enabled = jn.value("enabled", false);
        auto readSide = [](const nlohmann::json& js, NoteFadeSettings::Side& side) {
            if (!js.is_object()) return;
            side.mode = static_cast<NoteFadeSettings::LengthMode>(
                std::clamp(js.value("mode", 0), 0, 2));
            side.percent             = js.value("percent",             side.percent);
            side.divisionDenominator = js.value("divisionDenominator", side.divisionDenominator);
            side.ms                  = js.value("ms",                  side.ms);
            side.curve = static_cast<NoteFadeSettings::Curve>(
                std::clamp(js.value("curve", 0), 0, 3));
        };
        if (jn.contains("fadeIn"))  readSide(jn.at("fadeIn"),  nf.fadeIn);
        if (jn.contains("fadeOut")) readSide(jn.at("fadeOut"), nf.fadeOut);
    }

    // Layer Color Grade. Missing = neutral.
    t.colorGrade = j.contains("colorGrade")
        ? xleth::grade::colorGradeFromJson(j.at("colorGrade")) : ColorGrade{};

    t.visualEffectChain.clear();
    if (j.contains("visualEffectChain") && j.at("visualEffectChain").is_array()) {
        for (const auto& fj : j.at("visualEffectChain")) {
            VisualEffect fx;
            fx.type     = stringToVisualEffectType(fj.value("type", std::string("Desaturation")));
            fx.bypassed = fj.value("bypassed", false);
            if (fj.contains("params")) {
                visualEffectParamsFromNamedJson(fx.type, fj.at("params"), fx.params);
            } else {
                for (int i = 0; i < 16; ++i) fx.params[i] = 0.0f;
            }
            const int savedUid = fj.value("uid", 0);
            fx.uid = savedUid > 0 ? savedUid : 0;
            t.visualEffectChain.push_back(fx);
        }
    }
    // Hand every effect a uid: the saved ones are kept (a duplicate loses its uid),
    // the rest get fresh ones above the highest. Keys for an effect that is gone drop.
    {
        int maxUid = 0;
        for (auto& fx : t.visualEffectChain) maxUid = std::max(maxUid, fx.uid);
        for (std::size_t a = 0; a < t.visualEffectChain.size(); ++a) {
            if (t.visualEffectChain[a].uid <= 0) { t.visualEffectChain[a].uid = ++maxUid; continue; }
            for (std::size_t b = 0; b < a; ++b)
                if (t.visualEffectChain[b].uid == t.visualEffectChain[a].uid) { t.visualEffectChain[a].uid = ++maxUid; break; }
        }
        t.nextFxUid = maxUid + 1;
        t.fxKeys.clear();
        if (j.contains("fxKeys")) {
            for (FxKey& k : lensroam::fxKeysFromJson(j.at("fxKeys"))) {
                for (const auto& fx : t.visualEffectChain)
                    if (fx.uid == k.uid) { t.fxKeys.push_back(k); break; }
            }
        }
    }

    // ── Mixer output routing (Prompt 2A) ──────────────────────────────────
    // Old projects (no outputRoute key) default to Master. Malformed values
    // (non-object, missing targetTrackId, negative ids other than -1) also
    // default to Master — deserialization is deliberately tolerant.
    t.outputRoute.targetTrackId = -1;
    if (j.contains("outputRoute") && j.at("outputRoute").is_object()) {
        int tid = j.at("outputRoute").value("targetTrackId", -1);
        if (tid >= -1)
            t.outputRoute.targetTrackId = tid;
    }

    // ── Sends (FL multi-wiring) ───────────────────────────────────────────
    // Tolerant: drop non-objects, Master/negative targets, self, the primary
    // target, duplicates and anything past kMaxTrackSends; clamp gain [0,2].
    t.sends.clear();
    if (j.contains("sends") && j.at("sends").is_array()) {
        for (const auto& e : j.at("sends")) {
            if (static_cast<int>(t.sends.size()) >= kMaxTrackSends) break;
            if (!e.is_object()) continue;
            TrackSend send;
            send.targetTrackId = e.value("targetTrackId", -1);
            if (send.targetTrackId < 0 || send.targetTrackId == t.id) continue;
            if (send.targetTrackId == t.outputRoute.targetTrackId) continue;
            bool dup = false;
            for (const auto& existing : t.sends)
                if (existing.targetTrackId == send.targetTrackId) { dup = true; break; }
            if (dup) continue;
            float g = e.value("gain", 1.0f);
            if (!std::isfinite(g)) g = 1.0f;
            send.gain = std::clamp(g, 0.0f, 2.0f);
            t.sends.push_back(send);
        }
    }

    // ── Sidechain routes (Prompt 4B) ──────────────────────────────────────
    // Old projects (no key) load as empty. Malformed entries are sanitized
    // conservatively by DROPPING them (never mutate sibling data): an entry is
    // kept only when it is structurally complete — non-empty unique routeId and
    // a real (non-master) targetTrackId. An empty targetEffectInstanceId is a
    // track-level route (FL "Sidechain to this track"). gain is clamped to the
    // safe [0,2] range (non-finite → 1.0); preFader defaults false, enabled
    // defaults true. A structurally-valid route whose target effect is missing
    // at load is NOT dropped here — staleness is reported at read time so user
    // project data survives a temporarily-missing plugin.
    t.sidechainRoutes.clear();
    if (j.contains("sidechainRoutes") && j.at("sidechainRoutes").is_array()) {
        std::unordered_set<std::string> seenIds;
        for (const auto& e : j.at("sidechainRoutes")) {
            if (!e.is_object()) continue;
            SidechainRoute sc;
            sc.routeId = e.value("routeId", std::string{});
            if (sc.routeId.empty()) continue;          // no stable id → drop
            if (seenIds.count(sc.routeId)) continue;    // duplicate id → drop
            sc.targetTrackId = e.value("targetTrackId", -1);
            if (sc.targetTrackId < 0) continue;         // missing/master target → drop
            sc.targetEffectInstanceId = e.value("targetEffectInstanceId", std::string{});
            float g = e.value("gain", 1.0f);
            if (!std::isfinite(g)) g = 1.0f;
            sc.gain     = std::clamp(g, 0.0f, 2.0f);
            sc.preFader = e.value("preFader", false);
            sc.enabled  = e.value("enabled", true);
            seenIds.insert(sc.routeId);
            t.sidechainRoutes.push_back(sc);
        }
    }
}
