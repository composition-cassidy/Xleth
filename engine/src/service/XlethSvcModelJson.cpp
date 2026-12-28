// XlethSvcModelJson.cpp — Converters between the model types and the JSON the RPCs carry.

#include "audio/MangleDsp.h"
#include "model/Clone.h"
#include "model/ColorGrade.h"
#include "model/LensRoam.h"
#include "model/Timeline.h"
#include "model/TimelineTypes.h"
#include "model/Track.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcModelJson.h"

using namespace xleth::svc;

// JS↔C++ conversion helpers (model types)

static JsonApi::Object clipModulationToJs(JsonApi::Env env, const ClipModulation& m) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("enabled", JsonApi::Boolean::New(env, m.enabled));

    JsonApi::Object vib = JsonApi::Object::New(env);
    vib.Set("enabled",               JsonApi::Boolean::New(env, m.vibrato.enabled));
    vib.Set("depthCents",            JsonApi::Number::New (env, m.vibrato.depthCents));
    vib.Set("rateMode",              JsonApi::String::New (env, vibratoRateModeToString(m.vibrato.rateMode)));
    vib.Set("rateHz",                JsonApi::Number::New (env, m.vibrato.rateHz));
    vib.Set("syncDivision",          JsonApi::String::New (env, vibratoSyncDivisionToString(m.vibrato.syncDivision)));
    vib.Set("shape",                 JsonApi::String::New (env, vibratoShapeToString(m.vibrato.shape)));
    vib.Set("phaseResetOnClipStart", JsonApi::Boolean::New(env, m.vibrato.phaseResetOnClipStart));
    vib.Set("phaseOffset",           JsonApi::Number::New (env, m.vibrato.phaseOffset));
    {
        JsonApi::Array arr = JsonApi::Array::New(env, m.vibrato.customShape.size());
        for (uint32_t i = 0; i < m.vibrato.customShape.size(); ++i) {
            JsonApi::Object bp = JsonApi::Object::New(env);
            bp.Set("time",  JsonApi::Number::New(env, m.vibrato.customShape[i].time));
            bp.Set("value", JsonApi::Number::New(env, m.vibrato.customShape[i].value));
            arr.Set(i, std::move(bp));
        }
        vib.Set("customShape", std::move(arr));
    }
    o.Set("vibrato", std::move(vib));

    JsonApi::Object scr = JsonApi::Object::New(env);
    scr.Set("enabled",            JsonApi::Boolean::New(env, m.scratch.enabled));
    scr.Set("timeMode",           JsonApi::String::New (env, scratchTimeModeToString(m.scratch.timeMode)));
    scr.Set("smoothingMs",        JsonApi::Number::New (env, m.scratch.smoothingMs));
    scr.Set("gainCompensationDb", JsonApi::Number::New (env, m.scratch.gainCompensationDb));
    scr.Set("edgeMode",           JsonApi::String::New (env, scratchEdgeModeToString(m.scratch.edgeMode)));
    {
        JsonApi::Array arr = JsonApi::Array::New(env, m.scratch.curve.size());
        for (uint32_t i = 0; i < m.scratch.curve.size(); ++i) {
            JsonApi::Object pt = JsonApi::Object::New(env);
            pt.Set("time",           JsonApi::Number::New(env, m.scratch.curve[i].time));
            pt.Set("rateMultiplier", JsonApi::Number::New(env, m.scratch.curve[i].rateMultiplier));
            pt.Set("curve",          JsonApi::Number::New(env, m.scratch.curve[i].curve));
            arr.Set(i, std::move(pt));
        }
        scr.Set("curve", std::move(arr));
    }
    o.Set("scratch", std::move(scr));

    JsonApi::Object vid = JsonApi::Object::New(env);
    vid.Set("vibratoSwirlEnabled",    JsonApi::Boolean::New(env, m.video.vibratoSwirlEnabled));
    vid.Set("scratchWaveEnabled",     JsonApi::Boolean::New(env, m.video.scratchWaveEnabled));
    vid.Set("swirlAmount",            JsonApi::Number::New (env, m.video.swirlAmount));
    vid.Set("swirlRadius",            JsonApi::Number::New (env, m.video.swirlRadius));
    vid.Set("swirlCenterX",           JsonApi::Number::New (env, m.video.swirlCenterX));
    vid.Set("swirlCenterY",           JsonApi::Number::New (env, m.video.swirlCenterY));
    vid.Set("waveAmount",             JsonApi::Number::New (env, m.video.waveAmount));
    vid.Set("waveFrequency",          JsonApi::Number::New (env, m.video.waveFrequency));
    vid.Set("smearAmount",            JsonApi::Number::New (env, m.video.smearAmount));
    vid.Set("reverseWaveWithScratch", JsonApi::Boolean::New(env, m.video.reverseWaveWithScratch));
    o.Set("video", std::move(vid));

    return o;
}

// Partial-update merge: start from `base` (current clip state) and override
// fields present and well-typed on the JS object. Unknown fields are ignored;
// missing nested objects preserve existing values; invalid enum strings fall
// back to the existing value (consistent with Timeline_SetClipParams style).
ClipModulation jsToClipModulation(const JsonApi::Object& o,
                                         const ClipModulation& base) {
    ClipModulation m = base;

    if (o.Has("enabled") && o.Get("enabled").IsBoolean())
        m.enabled = o.Get("enabled").As<JsonApi::Boolean>().Value();

    if (o.Has("vibrato") && o.Get("vibrato").IsObject()) {
        JsonApi::Object v = o.Get("vibrato").As<JsonApi::Object>();
        if (v.Has("enabled") && v.Get("enabled").IsBoolean())
            m.vibrato.enabled = v.Get("enabled").As<JsonApi::Boolean>().Value();
        if (v.Has("depthCents") && v.Get("depthCents").IsNumber())
            m.vibrato.depthCents = v.Get("depthCents").As<JsonApi::Number>().FloatValue();
        if (v.Has("rateMode") && v.Get("rateMode").IsString())
            m.vibrato.rateMode = stringToVibratoRateMode(
                v.Get("rateMode").As<JsonApi::String>().Utf8Value());
        if (v.Has("rateHz") && v.Get("rateHz").IsNumber())
            m.vibrato.rateHz = v.Get("rateHz").As<JsonApi::Number>().FloatValue();
        if (v.Has("syncDivision") && v.Get("syncDivision").IsString())
            m.vibrato.syncDivision = stringToVibratoSyncDivision(
                v.Get("syncDivision").As<JsonApi::String>().Utf8Value());
        if (v.Has("shape") && v.Get("shape").IsString())
            m.vibrato.shape = stringToVibratoShape(
                v.Get("shape").As<JsonApi::String>().Utf8Value());
        if (v.Has("phaseResetOnClipStart") && v.Get("phaseResetOnClipStart").IsBoolean())
            m.vibrato.phaseResetOnClipStart =
                v.Get("phaseResetOnClipStart").As<JsonApi::Boolean>().Value();
        if (v.Has("phaseOffset") && v.Get("phaseOffset").IsNumber())
            m.vibrato.phaseOffset = v.Get("phaseOffset").As<JsonApi::Number>().FloatValue();
        if (v.Has("customShape") && v.Get("customShape").IsArray()) {
            JsonApi::Array arr = v.Get("customShape").As<JsonApi::Array>();
            std::vector<SampleRegion::LfoBreakpoint> bps;
            bps.reserve(arr.Length());
            for (uint32_t i = 0; i < arr.Length(); ++i) {
                if (!arr.Get(i).IsObject()) continue;
                JsonApi::Object bp = arr.Get(i).As<JsonApi::Object>();
                SampleRegion::LfoBreakpoint b;
                if (bp.Has("time")  && bp.Get("time").IsNumber())
                    b.time  = bp.Get("time").As<JsonApi::Number>().FloatValue();
                if (bp.Has("value") && bp.Get("value").IsNumber())
                    b.value = bp.Get("value").As<JsonApi::Number>().FloatValue();
                bps.push_back(b);
            }
            m.vibrato.customShape = std::move(bps);
        }
    }

    if (o.Has("scratch") && o.Get("scratch").IsObject()) {
        JsonApi::Object s = o.Get("scratch").As<JsonApi::Object>();
        if (s.Has("enabled") && s.Get("enabled").IsBoolean())
            m.scratch.enabled = s.Get("enabled").As<JsonApi::Boolean>().Value();
        if (s.Has("timeMode") && s.Get("timeMode").IsString())
            m.scratch.timeMode = stringToScratchTimeMode(
                s.Get("timeMode").As<JsonApi::String>().Utf8Value());
        if (s.Has("smoothingMs") && s.Get("smoothingMs").IsNumber())
            m.scratch.smoothingMs = std::max(0.0f,
                s.Get("smoothingMs").As<JsonApi::Number>().FloatValue());
        if (s.Has("gainCompensationDb") && s.Get("gainCompensationDb").IsNumber())
            m.scratch.gainCompensationDb =
                s.Get("gainCompensationDb").As<JsonApi::Number>().FloatValue();
        if (s.Has("edgeMode") && s.Get("edgeMode").IsString())
            m.scratch.edgeMode = stringToScratchEdgeMode(
                s.Get("edgeMode").As<JsonApi::String>().Utf8Value());
        if (s.Has("curve") && s.Get("curve").IsArray()) {
            JsonApi::Array arr = s.Get("curve").As<JsonApi::Array>();
            std::vector<ClipModulation::ScratchPoint> pts;
            pts.reserve(arr.Length());
            for (uint32_t i = 0; i < arr.Length(); ++i) {
                if (!arr.Get(i).IsObject()) continue;
                JsonApi::Object pj = arr.Get(i).As<JsonApi::Object>();
                ClipModulation::ScratchPoint p;
                if (pj.Has("time") && pj.Get("time").IsNumber())
                    p.time = pj.Get("time").As<JsonApi::Number>().FloatValue();
                if (pj.Has("rateMultiplier") && pj.Get("rateMultiplier").IsNumber())
                    p.rateMultiplier = pj.Get("rateMultiplier").As<JsonApi::Number>().FloatValue();
                if (pj.Has("curve") && pj.Get("curve").IsNumber())
                    p.curve = pj.Get("curve").As<JsonApi::Number>().FloatValue();
                // Phase D.1 hardening: sanitize NaN/Inf so the audio
                // evaluator never sees a non-finite curve value.
                if (!std::isfinite(p.time))           p.time = 0.0f;
                if (!std::isfinite(p.rateMultiplier)) p.rateMultiplier = 1.0f;
                if (!std::isfinite(p.curve))          p.curve = 0.0f;
                pts.push_back(p);
            }
            // The evaluator assumes points are time-sorted. Use stable_sort to
            // preserve author order for ties (e.g. an instantaneous step from
            // one rate to another at the same time).
            std::stable_sort(pts.begin(), pts.end(),
                [](const ClipModulation::ScratchPoint& a,
                   const ClipModulation::ScratchPoint& b) {
                    return a.time < b.time;
                });
            m.scratch.curve = std::move(pts);
        }
    }

    if (o.Has("video") && o.Get("video").IsObject()) {
        JsonApi::Object v = o.Get("video").As<JsonApi::Object>();
        if (v.Has("vibratoSwirlEnabled") && v.Get("vibratoSwirlEnabled").IsBoolean())
            m.video.vibratoSwirlEnabled = v.Get("vibratoSwirlEnabled").As<JsonApi::Boolean>().Value();
        if (v.Has("scratchWaveEnabled") && v.Get("scratchWaveEnabled").IsBoolean())
            m.video.scratchWaveEnabled = v.Get("scratchWaveEnabled").As<JsonApi::Boolean>().Value();
        if (v.Has("swirlAmount") && v.Get("swirlAmount").IsNumber())
            m.video.swirlAmount = v.Get("swirlAmount").As<JsonApi::Number>().FloatValue();
        if (v.Has("swirlRadius") && v.Get("swirlRadius").IsNumber())
            m.video.swirlRadius = v.Get("swirlRadius").As<JsonApi::Number>().FloatValue();
        if (v.Has("swirlCenterX") && v.Get("swirlCenterX").IsNumber())
            m.video.swirlCenterX = v.Get("swirlCenterX").As<JsonApi::Number>().FloatValue();
        if (v.Has("swirlCenterY") && v.Get("swirlCenterY").IsNumber())
            m.video.swirlCenterY = v.Get("swirlCenterY").As<JsonApi::Number>().FloatValue();
        if (v.Has("waveAmount") && v.Get("waveAmount").IsNumber())
            m.video.waveAmount = v.Get("waveAmount").As<JsonApi::Number>().FloatValue();
        if (v.Has("waveFrequency") && v.Get("waveFrequency").IsNumber())
            m.video.waveFrequency = v.Get("waveFrequency").As<JsonApi::Number>().FloatValue();
        if (v.Has("smearAmount") && v.Get("smearAmount").IsNumber())
            m.video.smearAmount = v.Get("smearAmount").As<JsonApi::Number>().FloatValue();
        if (v.Has("reverseWaveWithScratch") && v.Get("reverseWaveWithScratch").IsBoolean())
            m.video.reverseWaveWithScratch =
                v.Get("reverseWaveWithScratch").As<JsonApi::Boolean>().Value();
    }

    return m;
}

JsonApi::Object clipToJs(JsonApi::Env env, const Clip& c) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("id",                JsonApi::Number::New(env, c.id));
    o.Set("trackId",           JsonApi::Number::New(env, c.trackId));
    o.Set("regionId",          JsonApi::Number::New(env, c.regionId));
    o.Set("positionTicks",     JsonApi::Number::New(env, static_cast<double>(c.position.ticks)));
    o.Set("durationTicks",     JsonApi::Number::New(env, static_cast<double>(c.duration.ticks)));
    o.Set("regionOffsetTicks", JsonApi::Number::New(env, static_cast<double>(c.regionOffset.ticks)));
    o.Set("syllableIndex",     JsonApi::Number::New(env, c.syllableIndex));
    o.Set("velocity",          JsonApi::Number::New(env, c.velocity));
    o.Set("pitchOffset",       JsonApi::Number::New(env, c.pitchOffset));
    o.Set("pitchOffsetCents",  JsonApi::Number::New(env, c.pitchOffsetCents));
    o.Set("reversed",          JsonApi::Boolean::New(env, c.reversed));
    o.Set("stretchRatio",      JsonApi::Number::New(env, c.stretchRatio));
    o.Set("stretchMethod",     JsonApi::Number::New(env, static_cast<int>(c.stretchMethod)));
    o.Set("formantPreserve",   JsonApi::Boolean::New(env, c.formantPreserve));
    float fadeInPercent = c.fadeInPercent;
    float fadeOutPercent = c.fadeOutPercent;
    normalizeClipFadePercents(fadeInPercent, fadeOutPercent);
    o.Set("fadeInPercent",     JsonApi::Number::New(env, fadeInPercent));
    o.Set("fadeOutPercent",    JsonApi::Number::New(env, fadeOutPercent));
    o.Set("fadeInX1",          JsonApi::Number::New(env, c.fadeInX1));
    o.Set("fadeInY1",          JsonApi::Number::New(env, c.fadeInY1));
    o.Set("fadeInX2",          JsonApi::Number::New(env, c.fadeInX2));
    o.Set("fadeInY2",          JsonApi::Number::New(env, c.fadeInY2));
    o.Set("fadeOutX1",         JsonApi::Number::New(env, c.fadeOutX1));
    o.Set("fadeOutY1",         JsonApi::Number::New(env, c.fadeOutY1));
    o.Set("fadeOutX2",         JsonApi::Number::New(env, c.fadeOutX2));
    o.Set("fadeOutY2",         JsonApi::Number::New(env, c.fadeOutY2));
    o.Set("modulation",        clipModulationToJs(env, c.modulation));
    // Lens {base, keys}, so every JS rebuild of a clip (paste, split,
    // duplicate: all go through jsToClip) keeps it. Without it a rebuilt clip
    // is Clip{}, i.e. fit = Cover, and an old Stretch clip would change.
    o.Set("lens",              opaqueJsonToValue(env, lensroam::lensTrackToJson(c.lens)));
    // Clip Color Grade, for the same reason as the lens: every JS rebuild of a
    // clip (paste, duplicate, Shift+drag) goes through jsToClip and must carry
    // it. Only when it is not the default, so an ungraded clip costs nothing
    // on the wire and `clip.colorGrade` doubles as the "has a grade" flag.
    if (!c.colorGrade.isDefault())
        o.Set("colorGrade",    opaqueJsonToValue(env, xleth::grade::colorGradeToJson(c.colorGrade)));
    return o;
}

// Post-state of a bounded id set, read straight back out of the timeline.
// Every batch mutation answers with this instead of leaving the renderer to
// refetch the entire project (see timeline_moveClipsBatch). Ids the timeline no
// longer resolves are skipped rather than emitted as holes — a caller that
// needs to know what vanished reads the command's own removed-id list.
JsonApi::Array clipsByIdToJs(JsonApi::Env env, const std::vector<int>& ids)
{
    JsonApi::Array arr = JsonApi::Array::New(env);
    uint32_t n = 0;
    for (int id : ids) {
        const Clip* c = g_timeline ? g_timeline->getClip(id) : nullptr;
        if (!c) continue;
        arr.Set(n++, clipToJs(env, *c));
    }
    return arr;
}

JsonApi::Array intVectorToJs(JsonApi::Env env, const std::vector<int>& values)
{
    JsonApi::Array arr = JsonApi::Array::New(env, values.size());
    for (size_t i = 0; i < values.size(); ++i)
        arr.Set(static_cast<uint32_t>(i), JsonApi::Number::New(env, values[i]));
    return arr;
}

JsonApi::Value opaqueJsonToValue(JsonApi::Env env, const nlohmann::json& value) {
    if (value.is_null())
        return env.Null();
    if (value.is_boolean())
        return JsonApi::Boolean::New(env, value.get<bool>());
    if (value.is_number_integer())
        return JsonApi::Number::New(env, static_cast<double>(value.get<int64_t>()));
    if (value.is_number_unsigned())
        return JsonApi::Number::New(env, static_cast<double>(value.get<uint64_t>()));
    if (value.is_number_float())
        return JsonApi::Number::New(env, value.get<double>());
    if (value.is_string())
        return JsonApi::String::New(env, value.get<std::string>());
    if (value.is_array()) {
        JsonApi::Array arr = JsonApi::Array::New(env, value.size());
        for (std::size_t i = 0; i < value.size(); ++i)
            arr.Set(static_cast<uint32_t>(i), opaqueJsonToValue(env, value[i]));
        return arr;
    }

    JsonApi::Object obj = JsonApi::Object::New(env);
    for (auto it = value.begin(); it != value.end(); ++it) {
        // The bridge reads this key as "a buffer at this address"; here it is file data.
        if (it.key() == JsonApi::detail::kType) continue;
        obj.Set(it.key(), opaqueJsonToValue(env, it.value()));
    }
    return obj;
}

nlohmann::json valueToJson(const JsonApi::Value& value) {
    if (value.IsNull() || value.IsUndefined())
        return nullptr;
    if (value.IsBoolean())
        return value.As<JsonApi::Boolean>().Value();
    if (value.IsNumber())
        return value.As<JsonApi::Number>().DoubleValue();
    if (value.IsString())
        return value.As<JsonApi::String>().Utf8Value();
    if (value.IsArray()) {
        JsonApi::Array arr = value.As<JsonApi::Array>();
        nlohmann::json out = nlohmann::json::array();
        const uint32_t len = arr.Length();
        for (uint32_t i = 0; i < len; ++i)
            out.push_back(valueToJson(arr.Get(i)));
        return out;
    }
    if (value.IsObject()) {
        JsonApi::Object obj = value.As<JsonApi::Object>();
        JsonApi::Array keys = obj.GetPropertyNames();
        nlohmann::json out = nlohmann::json::object();
        const uint32_t len = keys.Length();
        for (uint32_t i = 0; i < len; ++i) {
            JsonApi::Value keyValue = keys.Get(i);
            if (!keyValue.IsString()) continue;
            const std::string key = keyValue.As<JsonApi::String>().Utf8Value();
            out[key] = valueToJson(obj.Get(key.c_str()));
        }
        return out;
    }
    return nullptr;
}

// [{ targetTrackId, gain }] for a track's sends (FL multi-wiring).
JsonApi::Array trackSendsToJs(JsonApi::Env env, const TrackInfo& t) {
    JsonApi::Array arr = JsonApi::Array::New(env, t.sends.size());
    for (size_t k = 0; k < t.sends.size(); ++k) {
        JsonApi::Object e = JsonApi::Object::New(env);
        e.Set("targetTrackId", JsonApi::Number::New(env, t.sends[k].targetTrackId));
        e.Set("gain",          JsonApi::Number::New(env, t.sends[k].gain));
        arr.Set(static_cast<uint32_t>(k), e);
    }
    return arr;
}

// Motion view Parent as reported (design 2.1): the stored id, or -1 when there
// is none, it names the track itself, or it is dangling (no such track).
int reportedParentTrackId(const TrackInfo& t) {
    const int p = t.parentTrackId;
    if (p < 0 || p == t.id) return -1;
    if (!g_timeline || !g_timeline->getTrack(p)) return -1;
    return p;
}

// Clones (model/Clone.h): a Clone track's settings as the UI reads them.
//   { cloneOf, kind: 'Voice'|'Trail', voice (1-based; 0 for a Trail or a
//     dangling clone), lensMode, delayTicks, tint, opacity, opacityKeys }
JsonApi::Object cloneToJs(JsonApi::Env env, const TrackInfo& t) {
    JsonApi::Object c = JsonApi::Object::New(env);
    c.Set("cloneOf",  JsonApi::Number::New(env, t.cloneOf));
    c.Set("kind",     JsonApi::String::New(env, clones::cloneKindToString(t.cloneKind)));
    c.Set("voice",    JsonApi::Number::New(env, g_timeline ? clones::voiceNumberOf(*g_timeline, t) : 0));
    c.Set("lensMode", JsonApi::String::New(env, clones::cloneLensModeToString(t.cloneLensMode)));
    c.Set("delayTicks", JsonApi::Number::New(env, t.trail.delayTicks));
    c.Set("tint",     JsonApi::String::New(env, clones::tintToString(t.trail.tintRgb)));
    c.Set("opacity",  JsonApi::Number::New(env, t.trail.opacity));
    c.Set("opacityKeys", opaqueJsonToValue(env, clones::opacityKeysToJson(t.trail.opacityKeys)));
    return c;
}

JsonApi::Object trackToJs(JsonApi::Env env, const TrackInfo& t) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("id",                JsonApi::Number::New(env, t.id));
    o.Set("name",              JsonApi::String::New(env, t.name));
    o.Set("volume",            JsonApi::Number::New(env, t.volume));
    o.Set("pan",               JsonApi::Number::New(env, t.pan));
    o.Set("stereoSpread",      JsonApi::Number::New(env, t.stereoSpread));
    o.Set("muted",             JsonApi::Boolean::New(env, t.muted));
    o.Set("solo",              JsonApi::Boolean::New(env, t.solo));
    o.Set("visualOnly",        JsonApi::Boolean::New(env, t.visualOnly));
    o.Set("videoHidden",       JsonApi::Boolean::New(env, t.videoHidden));
    o.Set("order",             JsonApi::Number::New(env, t.order));
    o.Set("type",              JsonApi::String::New(env, trackTypeToString(t.type)));
    o.Set("fxMode",            JsonApi::String::New(env, trackFxModeToString(t.fxMode)));
    // Motion view Parent: the stored id, -1 = none (dangling / self report -1).
    o.Set("parentTrackId",     JsonApi::Number::New(env, reportedParentTrackId(t)));
    // Clones: the source (-1 = an ordinary track) and, on a Clone, its settings.
    o.Set("cloneOf",           JsonApi::Number::New(env, t.cloneOf));
    if (t.isClone())
        o.Set("clone", cloneToJs(env, t));
    if (t.hasGraphState)
        o.Set("graphState", opaqueJsonToValue(env, t.graphState));
    // videoFlipMode: derived from videoFlipConfig for UI backward compatibility
    // until Phase 5 replaces the context-menu submenu with the v2 Flip Properties panel.
    o.Set("videoFlipMode", JsonApi::String::New(env, videoFlipConfigToLegacyMode(t.videoFlipConfig)));
    {
        // videoFlipConfig: full v2 configuration object (new API).
        const VideoFlipConfig& cfg = t.videoFlipConfig;
        JsonApi::Object fc = JsonApi::Object::New(env);
        fc.Set("enabled",         JsonApi::Boolean::New(env, cfg.enabled));
        fc.Set("startStateIndex", JsonApi::Number::New(env, cfg.startStateIndex));

        JsonApi::Array states = JsonApi::Array::New(env, cfg.states.size());
        for (uint32_t i = 0; i < static_cast<uint32_t>(cfg.states.size()); ++i) {
            JsonApi::Object s = JsonApi::Object::New(env);
            s.Set("id",          JsonApi::String::New(env, cfg.states[i].id));
            s.Set("orientation", JsonApi::String::New(env, orientationToString(cfg.states[i].orientation)));
            s.Set("label",       JsonApi::String::New(env, cfg.states[i].label));
            states[i] = s;
        }
        fc.Set("states", states);

        JsonApi::Object mod = JsonApi::Object::New(env);
        mod.Set("type", JsonApi::String::New(env, videoFlipModifierTypeToString(cfg.modifier.type)));
        JsonApi::Object mcfg = JsonApi::Object::New(env);
        if (cfg.modifier.type == VideoFlipModifier::Type::SpecificPitches) {
            JsonApi::Array pitches = JsonApi::Array::New(env, cfg.modifier.pitches.size());
            for (uint32_t i = 0; i < static_cast<uint32_t>(cfg.modifier.pitches.size()); ++i)
                pitches[i] = JsonApi::Number::New(env, cfg.modifier.pitches[i]);
            mcfg.Set("pitches", pitches);
        } else if (cfg.modifier.type == VideoFlipModifier::Type::EveryNBeats) {
            mcfg.Set("n",           JsonApi::Number::New(env, cfg.modifier.n));
            mcfg.Set("subdivision", JsonApi::String::New(env,
                videoFlipSubdivisionToString(cfg.modifier.subdivision)));
        }
        mod.Set("config", mcfg);
        fc.Set("modifier", mod);
        o.Set("videoFlipConfig", fc);
    }
    o.Set("videoHoldLastFrame", JsonApi::Boolean::New(env, t.videoHoldLastFrame));
    // Negative = unlimited. Emitted as a plain number so the renderer can test
    // `< 0` without a second "isUnlimited" flag to keep in sync.
    o.Set("videoHoldLastFrameThresholdBeats",
          JsonApi::Number::New(env, t.videoHoldLastFrameThresholdBeats));
    o.Set("videoHoldSmart",       JsonApi::Boolean::New(env, t.videoHoldSmart));
    o.Set("videoHoldKeepPlaying", JsonApi::Boolean::New(env, t.videoHoldKeepPlaying));
    o.Set("cornerRadius",      JsonApi::Number::New(env, t.cornerRadius));
    o.Set("gapScaleOverride",  JsonApi::Number::New(env, t.gapScaleOverride));
    o.Set("subdivisionFactor", JsonApi::Number::New(env, t.subdivisionFactor));
    // Pass 6D + 6F — track color metadata (UI-only). Always emit mode; emit
    // slot only for PaletteSlot mode and trackColorCustom only for Custom mode
    // so other modes don't carry stale fields.
    o.Set("trackColorMode", JsonApi::String::New(env, trackColorModeToString(t.trackColorMode)));
    if (t.trackColorMode == TrackColorMode::PaletteSlot
        && t.trackColorSlot >= 1 && t.trackColorSlot <= 16) {
        o.Set("trackColorSlot", JsonApi::Number::New(env, t.trackColorSlot));
    }
    if (t.trackColorMode == TrackColorMode::Custom
        && isValidTrackCustomColor(t.trackColorCustom)) {
        o.Set("trackColorCustom", JsonApi::String::New(env, t.trackColorCustom));
    }
    {
        JsonApi::Object b = JsonApi::Object::New(env);
        b.Set("enabled",      JsonApi::Boolean::New(env, t.bounce.enabled));
        b.Set("directionDeg", JsonApi::Number::New(env, t.bounce.directionDeg));
        b.Set("distance",     JsonApi::Number::New(env, t.bounce.distance));
        b.Set("durationMs",   JsonApi::Number::New(env, t.bounce.durationMs));
        b.Set("squashAmount", JsonApi::Number::New(env, t.bounce.squashAmount));
        b.Set("overshoot",    JsonApi::Number::New(env, t.bounce.overshoot));
        b.Set("repeatCount",  JsonApi::Number::New(env, t.bounce.repeatCount));
        b.Set("easingType",   JsonApi::Number::New(env, t.bounce.easingType));
        o.Set("bounce", b);
    }
    {
        // Serialize ZoomPanRot settings
        JsonApi::Object z = JsonApi::Object::New(env);
        const auto& zpr = t.zoomPanRot;
        z.Set("enabled",        JsonApi::Boolean::New(env, zpr.enabled));
        z.Set("startZoom",      JsonApi::Number::New(env, zpr.startZoom));
        z.Set("targetZoom",     JsonApi::Number::New(env, zpr.targetZoom));
        z.Set("startPanX",      JsonApi::Number::New(env, zpr.startPanX));
        z.Set("startPanY",      JsonApi::Number::New(env, zpr.startPanY));
        z.Set("targetPanX",     JsonApi::Number::New(env, zpr.targetPanX));
        z.Set("targetPanY",     JsonApi::Number::New(env, zpr.targetPanY));
        z.Set("startRotation",  JsonApi::Number::New(env, zpr.startRotation));
        z.Set("targetRotation", JsonApi::Number::New(env, zpr.targetRotation));
        z.Set("durationMs",     JsonApi::Number::New(env, zpr.durationMs));
        z.Set("zoomEasing",     JsonApi::Number::New(env, zpr.zoomEasing));
        z.Set("panEasing",      JsonApi::Number::New(env, zpr.panEasing));
        z.Set("rotEasing",      JsonApi::Number::New(env, zpr.rotEasing));
        z.Set("overshoot",      JsonApi::Number::New(env, zpr.overshoot));
        z.Set("lengthMode",           JsonApi::Number::New(env, static_cast<int>(zpr.lengthMode)));
        z.Set("musicalDivision",      JsonApi::Number::New(env, zpr.musicalDivision));
        z.Set("notePercentage",       JsonApi::Number::New(env, zpr.notePercentage));
        z.Set("onEndMode",            JsonApi::Number::New(env, static_cast<int>(zpr.onEndMode)));
        z.Set("retriggerMode",        JsonApi::Number::New(env, static_cast<int>(zpr.retriggerMode)));
        z.Set("retriggerCrossfadeMs", JsonApi::Number::New(env, zpr.retriggerCrossfadeMs));
        z.Set("presetName",           JsonApi::String::New(env, zpr.presetName));
        z.Set("tracksAuthored",       JsonApi::Boolean::New(env, zpr.tracks.authored));
        z.Set("tracks",               opaqueJsonToValue(env, zprTracksToJson(zpr.tracks)));
        z.Set("motionBlur",           opaqueJsonToValue(env, motionBlurToJson(zpr.motionBlur)));
        o.Set("zoomPanRot", z);
    }
    {
        // Serialize PingPong settings
        JsonApi::Object p = JsonApi::Object::New(env);
        const auto& pp = t.pingPong;
        p.Set("enabled",         JsonApi::Boolean::New(env, pp.enabled));
        p.Set("regionStartPct",  JsonApi::Number::New(env, pp.regionStartPct));
        p.Set("regionEndPct",    JsonApi::Number::New(env, pp.regionEndPct));
        p.Set("crossfadeFrames", JsonApi::Number::New(env, pp.crossfadeFrames));
        p.Set("reverseSpeed",    JsonApi::Number::New(env, pp.reverseSpeed));
        p.Set("maxLoops",        JsonApi::Number::New(env, pp.maxLoops));
        o.Set("pingPong", p);
    }
    {
        // Serialize SlideNoteEffect settings (nested per-effect objects so the
        // slide UI can reuse the same view components as the Visual FX panels).
        JsonApi::Object s = JsonApi::Object::New(env);
        const auto& sl = t.slideNoteEffect;
        s.Set("type",             JsonApi::Number::New(env, static_cast<int>(sl.type)));
        s.Set("durationMode",     JsonApi::Number::New(env, static_cast<int>(sl.durationMode)));
        s.Set("fixedDurationMs",  JsonApi::Number::New(env, sl.fixedDurationMs));
        s.Set("returnStyle",      JsonApi::Number::New(env, static_cast<int>(sl.returnStyle)));
        s.Set("returnTrigger",    JsonApi::Number::New(env, static_cast<int>(sl.returnTrigger)));
        s.Set("returnDurationMs", JsonApi::Number::New(env, sl.returnDurationMs));

        JsonApi::Object sb = JsonApi::Object::New(env);
        sb.Set("directionDeg", JsonApi::Number::New(env, sl.bounce.directionDeg));
        sb.Set("distance",     JsonApi::Number::New(env, sl.bounce.distance));
        sb.Set("squashAmount", JsonApi::Number::New(env, sl.bounce.squashAmount));
        sb.Set("overshoot",    JsonApi::Number::New(env, sl.bounce.overshoot));
        sb.Set("repeatCount",  JsonApi::Number::New(env, sl.bounce.repeatCount));
        sb.Set("easingType",   JsonApi::Number::New(env, sl.bounce.easingType));
        s.Set("bounce", sb);

        JsonApi::Object sz = JsonApi::Object::New(env);
        sz.Set("startZoom",      JsonApi::Number::New(env, sl.zoomPanRot.startZoom));
        sz.Set("targetZoom",     JsonApi::Number::New(env, sl.zoomPanRot.targetZoom));
        sz.Set("startPanX",      JsonApi::Number::New(env, sl.zoomPanRot.startPanX));
        sz.Set("startPanY",      JsonApi::Number::New(env, sl.zoomPanRot.startPanY));
        sz.Set("targetPanX",     JsonApi::Number::New(env, sl.zoomPanRot.targetPanX));
        sz.Set("targetPanY",     JsonApi::Number::New(env, sl.zoomPanRot.targetPanY));
        sz.Set("startRotation",  JsonApi::Number::New(env, sl.zoomPanRot.startRotation));
        sz.Set("targetRotation", JsonApi::Number::New(env, sl.zoomPanRot.targetRotation));
        sz.Set("zoomEasing",     JsonApi::Number::New(env, sl.zoomPanRot.zoomEasing));
        sz.Set("panEasing",      JsonApi::Number::New(env, sl.zoomPanRot.panEasing));
        sz.Set("rotEasing",      JsonApi::Number::New(env, sl.zoomPanRot.rotEasing));
        sz.Set("overshoot",      JsonApi::Number::New(env, sl.zoomPanRot.overshoot));
        // The slide ZPR is edited by the same keyframe editor as the track-level
        // one, so its curves have to make the round trip too — the editor reads
        // them from here and writes them straight back through
        // setTrackSlideNoteEffect.
        sz.Set("tracksAuthored", JsonApi::Boolean::New(env, sl.zoomPanRot.tracks.authored));
        sz.Set("tracks",         opaqueJsonToValue(env, zprTracksToJson(sl.zoomPanRot.tracks)));
        s.Set("zoomPanRot", sz);

        JsonApi::Object stv = JsonApi::Object::New(env);
        stv.Set("intensity",  JsonApi::Number::New(env, sl.tv.intensity));
        stv.Set("rollSpeed",  JsonApi::Number::New(env, sl.tv.rollSpeed));
        stv.Set("scanlines",  JsonApi::Number::New(env, sl.tv.scanlines));
        stv.Set("chroma",     JsonApi::Number::New(env, sl.tv.chroma));
        stv.Set("noise",      JsonApi::Number::New(env, sl.tv.noise));
        stv.Set("jitter",     JsonApi::Number::New(env, sl.tv.jitter));
        stv.Set("colorBleed", JsonApi::Number::New(env, sl.tv.colorBleed));
        s.Set("tv", stv);

        o.Set("slideNoteEffect", s);
    }
    {
        // Serialize the Pattern-track note fade. Sent for every track (the UI
        // decides whether to show the section from track.type), so a Clip track
        // still reports what it has stored rather than an absent key the
        // renderer would have to special-case.
        const auto& nf = t.noteFade;
        auto sideObj = [&](const NoteFadeSettings::Side& sd) {
            JsonApi::Object so = JsonApi::Object::New(env);
            so.Set("mode",                JsonApi::Number::New(env, static_cast<int>(sd.mode)));
            so.Set("percent",             JsonApi::Number::New(env, sd.percent));
            so.Set("divisionDenominator", JsonApi::Number::New(env, sd.divisionDenominator));
            so.Set("ms",                  JsonApi::Number::New(env, sd.ms));
            so.Set("curve",               JsonApi::Number::New(env, static_cast<int>(sd.curve)));
            return so;
        };
        JsonApi::Object n = JsonApi::Object::New(env);
        n.Set("enabled", JsonApi::Boolean::New(env, nf.enabled));
        n.Set("fadeIn",  sideObj(nf.fadeIn));
        n.Set("fadeOut", sideObj(nf.fadeOut));
        o.Set("noteFade", n);
    }
    {
        // Serialize visual effect chain
        JsonApi::Array chainArr = JsonApi::Array::New(env, t.visualEffectChain.size());
        for (size_t i = 0; i < t.visualEffectChain.size(); ++i) {
            const VisualEffect& fx = t.visualEffectChain[i];
            JsonApi::Object fxObj = JsonApi::Object::New(env);
            fxObj.Set("type",     JsonApi::Number::New(env, static_cast<int>(fx.type)));
            fxObj.Set("uid",      JsonApi::Number::New(env, fx.uid));
            fxObj.Set("bypassed", JsonApi::Boolean::New(env, fx.bypassed));
            JsonApi::Array paramsArr = JsonApi::Array::New(env, 16);
            for (int pi = 0; pi < 16; ++pi)
                paramsArr.Set(static_cast<uint32_t>(pi), JsonApi::Number::New(env, fx.params[pi]));
            fxObj.Set("params", paramsArr);
            chainArr.Set(static_cast<uint32_t>(i), fxObj);
        }
        o.Set("visualEffectChain", chainArr);
    }
    // ── Mixer output routing (Prompt 2A) ──────────────────────────────────
    // Always emit outputRoute so the renderer never needs to guess the default.
    {
        JsonApi::Object route = JsonApi::Object::New(env);
        route.Set("targetTrackId", JsonApi::Number::New(env, t.outputRoute.targetTrackId));
        o.Set("outputRoute", route);
        o.Set("sends", trackSendsToJs(env, t));
    }
    return o;
}

JsonApi::Object patternNoteToJs(JsonApi::Env env, const PatternNote& n) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("id",            JsonApi::Number::New(env, n.id));
    o.Set("positionTicks", JsonApi::Number::New(env, static_cast<double>(n.position.ticks)));
    o.Set("durationTicks", JsonApi::Number::New(env, static_cast<double>(n.duration.ticks)));
    o.Set("pitch",         JsonApi::Number::New(env, n.pitch));
    o.Set("velocity",      JsonApi::Number::New(env, n.velocity));
    o.Set("isSlide",       JsonApi::Boolean::New(env, n.isSlide));
    o.Set("slideCurveCx",  JsonApi::Number::New(env, n.slideCurveCx));
    o.Set("slideCurveCy",  JsonApi::Number::New(env, n.slideCurveCy));
    // Absent key = Follow. jsToPatternNote reads it back, so a piano-roll edit
    // that returns this object untouched keeps the override.
    if (n.lensOverride)
        o.Set("lensOverride", opaqueJsonToValue(env, lensroam::lensNoteOverrideToJson(*n.lensOverride)));
    // Clones: absent = Auto. jsToPatternNote reads it back (same reason).
    if (n.voicePin >= 0)
        o.Set("voicePin", JsonApi::Number::New(env, n.voicePin));
    return o;
}

PatternNote jsToPatternNote(const JsonApi::Object& o) {
    PatternNote n;
    if (o.Has("positionTicks") && o.Get("positionTicks").IsNumber())
        n.position.ticks = static_cast<int64_t>(o.Get("positionTicks").As<JsonApi::Number>().DoubleValue());
    if (o.Has("durationTicks") && o.Get("durationTicks").IsNumber())
        n.duration.ticks = static_cast<int64_t>(o.Get("durationTicks").As<JsonApi::Number>().DoubleValue());
    if (o.Has("pitch") && o.Get("pitch").IsNumber())
        n.pitch = o.Get("pitch").As<JsonApi::Number>().Int32Value();
    if (o.Has("velocity") && o.Get("velocity").IsNumber())
        n.velocity = o.Get("velocity").As<JsonApi::Number>().FloatValue();
    if (o.Has("isSlide") && o.Get("isSlide").IsBoolean())
        n.isSlide = o.Get("isSlide").As<JsonApi::Boolean>().Value();
    if (o.Has("slideCurveCx") && o.Get("slideCurveCx").IsNumber())
        n.slideCurveCx = o.Get("slideCurveCx").As<JsonApi::Number>().FloatValue();
    if (o.Has("slideCurveCy") && o.Get("slideCurveCy").IsNumber())
        n.slideCurveCy = o.Get("slideCurveCy").As<JsonApi::Number>().FloatValue();
    // Every note-list RPC (addNote, addNotesBatch, editPatternNotes) comes
    // through here: without this, a piano-roll edit would erase the override.
    if (o.Has("lensOverride")) {
        const nlohmann::json raw = valueToJson(o.Get("lensOverride"));
        n.lensOverride = lensroam::lensNoteOverrideFromJson(raw);
        if (!n.lensOverride && !raw.is_null())
            std::cout << "[Lens] note lensOverride ignored (needs mode Nudge|Own): "
                      << raw.dump() << "\n";
    }
    // Clones: the note's voice pin (absent / null / -1 / out of range = Auto).
    // Every note-list RPC comes through here, so a piano-roll edit keeps it.
    if (o.Has("voicePin") && o.Get("voicePin").IsNumber()) {
        const double p = o.Get("voicePin").As<JsonApi::Number>().DoubleValue();
        if (std::isfinite(p) && p >= 0.0 && p <= kMaxVoicePin && p == std::floor(p))
            n.voicePin = static_cast<int>(p);
    }
    return n;
}

JsonApi::Object patternToJs(JsonApi::Env env, const Pattern& p) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("id",               JsonApi::Number::New(env, p.id));
    o.Set("name",             JsonApi::String::New(env, p.name));
    o.Set("regionId",         JsonApi::Number::New(env, p.regionId));
    o.Set("lengthTicks",      JsonApi::Number::New(env, static_cast<double>(p.length.ticks)));
    o.Set("nextNoteId",       JsonApi::Number::New(env, p.nextNoteId));

    JsonApi::Array arr = JsonApi::Array::New(env, p.notes.size());
    for (size_t i = 0; i < p.notes.size(); ++i)
        arr.Set(static_cast<uint32_t>(i), patternNoteToJs(env, p.notes[i]));
    o.Set("notes", arr);
    return o;
}

JsonApi::Object patternBlockToJs(JsonApi::Env env, const PatternBlock& b) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("id",            JsonApi::Number::New(env, b.id));
    o.Set("trackId",       JsonApi::Number::New(env, b.trackId));
    o.Set("patternId",     JsonApi::Number::New(env, b.patternId));
    o.Set("positionTicks", JsonApi::Number::New(env, static_cast<double>(b.position.ticks)));
    o.Set("durationTicks", JsonApi::Number::New(env, static_cast<double>(b.duration.ticks)));
    o.Set("offsetTicks",   JsonApi::Number::New(env, static_cast<double>(b.offset.ticks)));
    o.Set("loopEnabled",   JsonApi::Boolean::New(env, b.loopEnabled));
    return o;
}

// Post-state of a bounded id set — the pattern-block twin of clipsByIdToJs.
JsonApi::Array patternBlocksByIdToJs(JsonApi::Env env, const std::vector<int>& ids)
{
    JsonApi::Array arr = JsonApi::Array::New(env);
    uint32_t n = 0;
    for (int id : ids) {
        const PatternBlock* b = g_timeline ? g_timeline->getPatternBlock(id) : nullptr;
        if (!b) continue;
        arr.Set(n++, patternBlockToJs(env, *b));
    }
    return arr;
}

// Shared by timeline_addPatternBlocksBatch and timeline_pastePatternBlocksBatch
// so both accept exactly the timeline_addPatternBlock payload shape, plus the
// loopEnabled the single-block path needed a second RPC to set.
std::vector<PatternBlock> jsToPatternBlocks(const JsonApi::Array& arr)
{
    std::vector<PatternBlock> blocks;
    blocks.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); i++) {
        if (!arr.Get(i).IsObject()) continue;
        JsonApi::Object o = arr.Get(i).As<JsonApi::Object>();
        if (!o.Get("trackId").IsNumber() || !o.Get("patternId").IsNumber()
            || !o.Get("positionTicks").IsNumber() || !o.Get("durationTicks").IsNumber())
            continue;
        PatternBlock b;
        b.trackId        = o.Get("trackId").As<JsonApi::Number>().Int32Value();
        b.patternId      = o.Get("patternId").As<JsonApi::Number>().Int32Value();
        b.position.ticks = static_cast<int64_t>(o.Get("positionTicks").As<JsonApi::Number>().DoubleValue());
        b.duration.ticks = static_cast<int64_t>(o.Get("durationTicks").As<JsonApi::Number>().DoubleValue());
        if (o.Has("offsetTicks") && o.Get("offsetTicks").IsNumber())
            b.offset.ticks = static_cast<int64_t>(o.Get("offsetTicks").As<JsonApi::Number>().DoubleValue());
        if (o.Has("loopEnabled") && o.Get("loopEnabled").IsBoolean())
            b.loopEnabled = o.Get("loopEnabled").As<JsonApi::Boolean>().Value();
        blocks.push_back(b);
    }
    return blocks;
}

JsonApi::Object syllableToJs(JsonApi::Env env, const SampleRegion::Syllable& s) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("startTime", JsonApi::Number::New(env, s.startTime));
    o.Set("endTime",   JsonApi::Number::New(env, s.endTime));
    o.Set("number",    JsonApi::Number::New(env, s.number));
    o.Set("text",      JsonApi::String::New(env, s.text));
    o.Set("quickOffsetPercent", JsonApi::Number::New(env, s.quickOffsetPercent));
    return o;
}

SampleRegion::Syllable jsToSyllable(const JsonApi::Object& o) {
    SampleRegion::Syllable s;
    if (o.Has("startTime") && o.Get("startTime").IsNumber())
        s.startTime = o.Get("startTime").As<JsonApi::Number>().DoubleValue();
    if (o.Has("endTime")   && o.Get("endTime").IsNumber())
        s.endTime   = o.Get("endTime").As<JsonApi::Number>().DoubleValue();
    if (o.Has("number")    && o.Get("number").IsNumber())
        s.number    = o.Get("number").As<JsonApi::Number>().Int32Value();
    if (o.Has("text")      && o.Get("text").IsString())
        s.text      = o.Get("text").As<JsonApi::String>().Utf8Value();
    if (o.Has("quickOffsetPercent") && o.Get("quickOffsetPercent").IsNumber()) {
        const double pct = o.Get("quickOffsetPercent").As<JsonApi::Number>().DoubleValue();
        s.quickOffsetPercent = pct < 0.0 ? 0.0 : (pct > 100.0 ? 100.0 : pct);
    }
    return s;
}

// ─── SampleSlot ↔ JS ─────────────────────────────────────────────────────────
// Each slot is exposed as a plain object inside the region's `slots` array.
// Slot 0's fields are ALSO mirrored flat on the region (rootNote/smpStart/
// loop*/fade*/declickMs/destructive flags) so every pre-slot consumer — the
// Sample tab, the waveform editor, the AUTO-loop handler — keeps reading the
// same keys it always did.

// ─── Sampler modulation ⇄ JS ─────────────────────────────────────────────────
// The wire shape mirrors the JSON on disk one-for-one — same keys, same enum
// indices, same tolerant reads — so a config that survives a save/load round
// trip survives a bridge round trip and vice versa.
//
// Every reader is a PATCH: an absent key leaves the current value alone. That
// is what lets the UI send `{lfos:[{},{rateHz:4}]}` to change one LFO's rate
// without having to echo back the other five.

static JsonApi::Object modTimeToJs(JsonApi::Env env, const xleth::sampmod::ModTime& t) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("ms",        JsonApi::Number::New(env, t.ms));
    o.Set("noteValue", JsonApi::Number::New(env, t.noteValue));
    o.Set("triplet",   JsonApi::Boolean::New(env, t.triplet));
    o.Set("dotted",    JsonApi::Boolean::New(env, t.dotted));
    return o;
}

static void jsPatchModTime(const JsonApi::Object& o, xleth::sampmod::ModTime& t) {
    if (o.Has("ms") && o.Get("ms").IsNumber())
        t.ms = o.Get("ms").As<JsonApi::Number>().FloatValue();
    if (o.Has("noteValue") && o.Get("noteValue").IsNumber()) {
        const int v = o.Get("noteValue").As<JsonApi::Number>().Int32Value();
        if (v >= 0 && v < xleth::sampmod::kNumNoteValues) t.noteValue = v;
    }
    if (o.Has("triplet") && o.Get("triplet").IsBoolean())
        t.triplet = o.Get("triplet").As<JsonApi::Boolean>().Value();
    if (o.Has("dotted") && o.Get("dotted").IsBoolean())
        t.dotted = o.Get("dotted").As<JsonApi::Boolean>().Value();
}

// Patch a nested time parameter only when the key really is an object.
static void jsPatchNestedTime(const JsonApi::Object& o, const char* key,
                              xleth::sampmod::ModTime& t) {
    if (o.Has(key) && o.Get(key).IsObject())
        jsPatchModTime(o.Get(key).As<JsonApi::Object>(), t);
}

static float jsF(const JsonApi::Object& o, const char* key, float dflt) {
    if (o.Has(key) && o.Get(key).IsNumber())
        return o.Get(key).As<JsonApi::Number>().FloatValue();
    return dflt;
}
static int jsI(const JsonApi::Object& o, const char* key, int dflt) {
    if (o.Has(key) && o.Get(key).IsNumber())
        return o.Get(key).As<JsonApi::Number>().Int32Value();
    return dflt;
}
static bool jsB(const JsonApi::Object& o, const char* key, bool dflt) {
    if (o.Has(key) && o.Get(key).IsBoolean())
        return o.Get(key).As<JsonApi::Boolean>().Value();
    return dflt;
}
static int jsEnum(const JsonApi::Object& o, const char* key, int dflt, int count) {
    const int v = jsI(o, key, dflt);
    return (v >= 0 && v < count) ? v : dflt;
}

static JsonApi::Object modEnvToJs(JsonApi::Env env, const xleth::sampmod::ModEnvConfig& c) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("tempoSync",      JsonApi::Boolean::New(env, c.tempoSync));
    o.Set("delay",          modTimeToJs(env, c.delay));
    o.Set("attack",         modTimeToJs(env, c.attack));
    o.Set("hold",           modTimeToJs(env, c.hold));
    o.Set("decay",          modTimeToJs(env, c.decay));
    o.Set("release",        modTimeToJs(env, c.release));
    o.Set("sustainPct",     JsonApi::Number::New(env, c.sustainPct));
    o.Set("attackTension",  JsonApi::Number::New(env, c.attackTension));
    o.Set("decayTension",   JsonApi::Number::New(env, c.decayTension));
    o.Set("releaseTension", JsonApi::Number::New(env, c.releaseTension));
    o.Set("outputAmount",   JsonApi::Number::New(env, c.outputAmount));
    return o;
}

static void jsPatchModEnv(const JsonApi::Object& o, xleth::sampmod::ModEnvConfig& c) {
    c.tempoSync = jsB(o, "tempoSync", c.tempoSync);
    jsPatchNestedTime(o, "delay",   c.delay);
    jsPatchNestedTime(o, "attack",  c.attack);
    jsPatchNestedTime(o, "hold",    c.hold);
    jsPatchNestedTime(o, "decay",   c.decay);
    jsPatchNestedTime(o, "release", c.release);
    c.sustainPct     = std::clamp(jsF(o, "sustainPct", c.sustainPct), 0.0f, 100.0f);
    c.attackTension  = std::clamp(jsF(o, "attackTension",  c.attackTension),  -1.0f, 1.0f);
    c.decayTension   = std::clamp(jsF(o, "decayTension",   c.decayTension),   -1.0f, 1.0f);
    c.releaseTension = std::clamp(jsF(o, "releaseTension", c.releaseTension), -1.0f, 1.0f);
    c.outputAmount   = std::clamp(jsF(o, "outputAmount", c.outputAmount), -1.0f, 1.0f);
}

static JsonApi::Object modLfoToJs(JsonApi::Env env, const xleth::sampmod::ModLfoConfig& c) {
    JsonApi::Object o = JsonApi::Object::New(env);
    const int n = std::clamp(c.numPoints, 0, xleth::sampmod::kMaxLfoPoints);
    JsonApi::Array pts = JsonApi::Array::New(env, static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        JsonApi::Object p = JsonApi::Object::New(env);
        p.Set("t",       JsonApi::Number::New(env, c.points[(size_t)i].time));
        p.Set("v",       JsonApi::Number::New(env, c.points[(size_t)i].value));
        p.Set("seg",     JsonApi::Number::New(env, c.points[(size_t)i].segment));
        p.Set("tension", JsonApi::Number::New(env, c.points[(size_t)i].tension));
        pts.Set((uint32_t)i, p);
    }
    o.Set("points",       pts);
    o.Set("tempoSync",    JsonApi::Boolean::New(env, c.tempoSync));
    o.Set("rateHz",       JsonApi::Number::New(env, c.rateHz));
    o.Set("syncRate",     modTimeToJs(env, c.syncRate));
    o.Set("rise",         modTimeToJs(env, c.rise));
    o.Set("delay",        modTimeToJs(env, c.delay));
    o.Set("smooth",       JsonApi::Number::New(env, c.smooth));
    o.Set("phase",        JsonApi::Number::New(env, c.phase));
    o.Set("behavior",     JsonApi::Number::New(env, c.behavior));
    o.Set("mono",         JsonApi::Boolean::New(env, c.mono));
    o.Set("outputAmount", JsonApi::Number::New(env, c.outputAmount));
    return o;
}

static void jsPatchModLfo(const JsonApi::Object& o, xleth::sampmod::ModLfoConfig& c) {
    if (o.Has("points") && o.Get("points").IsArray()) {
        JsonApi::Array a = o.Get("points").As<JsonApi::Array>();
        c.numPoints = 0;
        for (uint32_t i = 0; i < a.Length(); ++i) {
            if (c.numPoints >= xleth::sampmod::kMaxLfoPoints) break;
            if (!a.Get(i).IsObject()) continue;
            JsonApi::Object p = a.Get(i).As<JsonApi::Object>();
            xleth::sampmod::LfoPoint pt;
            pt.time    = std::clamp(jsF(p, "t", 0.0f), 0.0f, 1.0f);
            pt.value   = std::clamp(jsF(p, "v", 0.0f), -1.0f, 1.0f);
            pt.segment = jsEnum(p, "seg", static_cast<int>(xleth::sampmod::LfoSegment::Line), 3);
            pt.tension = std::clamp(jsF(p, "tension", 0.0f), -1.0f, 1.0f);
            c.points[(size_t)c.numPoints++] = pt;
        }
        // The evaluator assumes ordered points; sorting here means the UI never
        // has to guarantee insertion order.
        std::stable_sort(c.points.begin(), c.points.begin() + c.numPoints,
                         [](const xleth::sampmod::LfoPoint& a,
                            const xleth::sampmod::LfoPoint& b) { return a.time < b.time; });
    }
    c.tempoSync = jsB(o, "tempoSync", c.tempoSync);
    c.rateHz    = std::clamp(jsF(o, "rateHz", c.rateHz), 0.01f, 40.0f);
    jsPatchNestedTime(o, "syncRate", c.syncRate);
    jsPatchNestedTime(o, "rise",     c.rise);
    jsPatchNestedTime(o, "delay",    c.delay);
    c.smooth       = std::clamp(jsF(o, "smooth", c.smooth), 0.0f, 100.0f);
    c.phase        = std::clamp(jsF(o, "phase",  c.phase),  0.0f, 100.0f);
    c.behavior     = jsEnum(o, "behavior", c.behavior, 3);
    c.mono         = jsB(o, "mono", c.mono);
    c.outputAmount = std::clamp(jsF(o, "outputAmount", c.outputAmount), -1.0f, 1.0f);
}

static JsonApi::Object modCurveToJs(JsonApi::Env env, const xleth::sampmod::ModCurveConfig& c) {
    JsonApi::Object o = JsonApi::Object::New(env);
    const int n = std::clamp(c.numPoints, 0, xleth::sampmod::kMaxCurvePoints);
    JsonApi::Array pts = JsonApi::Array::New(env, static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        JsonApi::Object p = JsonApi::Object::New(env);
        p.Set("x",       JsonApi::Number::New(env, c.points[(size_t)i].x));
        p.Set("y",       JsonApi::Number::New(env, c.points[(size_t)i].y));
        p.Set("tension", JsonApi::Number::New(env, c.points[(size_t)i].tension));
        pts.Set((uint32_t)i, p);
    }
    o.Set("points",       pts);
    o.Set("outputAmount", JsonApi::Number::New(env, c.outputAmount));
    return o;
}

static void jsPatchModCurve(const JsonApi::Object& o, xleth::sampmod::ModCurveConfig& c) {
    if (o.Has("points") && o.Get("points").IsArray()) {
        JsonApi::Array a = o.Get("points").As<JsonApi::Array>();
        c.numPoints = 0;
        for (uint32_t i = 0; i < a.Length(); ++i) {
            if (c.numPoints >= xleth::sampmod::kMaxCurvePoints) break;
            if (!a.Get(i).IsObject()) continue;
            JsonApi::Object p = a.Get(i).As<JsonApi::Object>();
            xleth::sampmod::CurvePoint pt;
            pt.x       = std::clamp(jsF(p, "x", 0.0f), 0.0f, 1.0f);
            pt.y       = std::clamp(jsF(p, "y", 0.0f), 0.0f, 1.0f);
            pt.tension = std::clamp(jsF(p, "tension", 0.0f), -1.0f, 1.0f);
            c.points[(size_t)c.numPoints++] = pt;
        }
        std::stable_sort(c.points.begin(), c.points.begin() + c.numPoints,
                         [](const xleth::sampmod::CurvePoint& a,
                            const xleth::sampmod::CurvePoint& b) { return a.x < b.x; });
    }
    c.outputAmount = std::clamp(jsF(o, "outputAmount", c.outputAmount), -1.0f, 1.0f);
}

JsonApi::Object modConfigToJs(JsonApi::Env env, const xleth::sampmod::ModConfig& c) {
    JsonApi::Object o = JsonApi::Object::New(env);

    JsonApi::Array envs = JsonApi::Array::New(env, xleth::sampmod::kNumEnvs);
    for (int i = 0; i < xleth::sampmod::kNumEnvs; ++i)
        envs.Set((uint32_t)i, modEnvToJs(env, c.envs[(size_t)i]));
    o.Set("envs", envs);

    JsonApi::Array lfos = JsonApi::Array::New(env, xleth::sampmod::kNumLfos);
    for (int i = 0; i < xleth::sampmod::kNumLfos; ++i)
        lfos.Set((uint32_t)i, modLfoToJs(env, c.lfos[(size_t)i]));
    o.Set("lfos", lfos);

    o.Set("velo", modCurveToJs(env, c.velo));
    o.Set("note", modCurveToJs(env, c.note));

    JsonApi::Array envPresent = JsonApi::Array::New(env, xleth::sampmod::kNumEnvs);
    for (int i = 0; i < xleth::sampmod::kNumEnvs; ++i)
        envPresent.Set((uint32_t)i, JsonApi::Boolean::New(env, c.envPresent[(size_t)i]));
    o.Set("envPresent", envPresent);
    JsonApi::Array lfoPresent = JsonApi::Array::New(env, xleth::sampmod::kNumLfos);
    for (int i = 0; i < xleth::sampmod::kNumLfos; ++i)
        lfoPresent.Set((uint32_t)i, JsonApi::Boolean::New(env, c.lfoPresent[(size_t)i]));
    o.Set("lfoPresent", lfoPresent);

    const int nr = std::clamp(c.numRoutes, 0, xleth::sampmod::kMaxRoutes);
    JsonApi::Array routes = JsonApi::Array::New(env, static_cast<size_t>(nr));
    for (int i = 0; i < nr; ++i) {
        const auto& r = c.routes[(size_t)i];
        JsonApi::Object ro = JsonApi::Object::New(env);
        ro.Set("source",  JsonApi::Number::New(env, r.source));
        ro.Set("target",  JsonApi::Number::New(env, r.target));
        ro.Set("index",   JsonApi::Number::New(env, r.index));
        ro.Set("stage",   JsonApi::Number::New(env, r.stage));
        ro.Set("amount",  JsonApi::Number::New(env, r.amount));
        ro.Set("bipolar", JsonApi::Boolean::New(env, r.bipolar));
        routes.Set((uint32_t)i, ro);
    }
    o.Set("routes", routes);
    return o;
}

// Returns the number of routes the caller SENT that were rejected as invalid,
// so the handler can report it rather than silently dropping them — an invalid
// route is almost always a UI bug and a silent drop is how it stays hidden.
int jsPatchModConfig(const JsonApi::Object& o, xleth::sampmod::ModConfig& c) {
    int rejected = 0;

    if (o.Has("envs") && o.Get("envs").IsArray()) {
        JsonApi::Array a = o.Get("envs").As<JsonApi::Array>();
        for (uint32_t i = 0; i < a.Length() && i < (uint32_t)xleth::sampmod::kNumEnvs; ++i)
            if (a.Get(i).IsObject())
                jsPatchModEnv(a.Get(i).As<JsonApi::Object>(), c.envs[(size_t)i]);
    }
    if (o.Has("lfos") && o.Get("lfos").IsArray()) {
        JsonApi::Array a = o.Get("lfos").As<JsonApi::Array>();
        for (uint32_t i = 0; i < a.Length() && i < (uint32_t)xleth::sampmod::kNumLfos; ++i)
            if (a.Get(i).IsObject())
                jsPatchModLfo(a.Get(i).As<JsonApi::Object>(), c.lfos[(size_t)i]);
    }
    if (o.Has("velo") && o.Get("velo").IsObject())
        jsPatchModCurve(o.Get("velo").As<JsonApi::Object>(), c.velo);
    if (o.Has("note") && o.Get("note").IsObject())
        jsPatchModCurve(o.Get("note").As<JsonApi::Object>(), c.note);

    // Source presence. Replaced wholesale when the key is present, position by
    // position; a shorter array leaves the tail at its previous value, which is
    // the tolerant behaviour every other field here follows.
    if (o.Has("envPresent") && o.Get("envPresent").IsArray()) {
        JsonApi::Array a = o.Get("envPresent").As<JsonApi::Array>();
        for (uint32_t i = 0; i < a.Length() && i < (uint32_t)xleth::sampmod::kNumEnvs; ++i)
            if (a.Get(i).IsBoolean())
                c.envPresent[(size_t)i] = a.Get(i).As<JsonApi::Boolean>().Value();
    }
    if (o.Has("lfoPresent") && o.Get("lfoPresent").IsArray()) {
        JsonApi::Array a = o.Get("lfoPresent").As<JsonApi::Array>();
        for (uint32_t i = 0; i < a.Length() && i < (uint32_t)xleth::sampmod::kNumLfos; ++i)
            if (a.Get(i).IsBoolean())
                c.lfoPresent[(size_t)i] = a.Get(i).As<JsonApi::Boolean>().Value();
    }

    // The route list is REPLACED wholesale when present — a route has no stable
    // identity, so patching one by position would silently retarget it.
    if (o.Has("routes") && o.Get("routes").IsArray()) {
        JsonApi::Array a = o.Get("routes").As<JsonApi::Array>();
        c.numRoutes = 0;
        for (uint32_t i = 0; i < a.Length(); ++i) {
            if (c.numRoutes >= xleth::sampmod::kMaxRoutes) { ++rejected; continue; }
            if (!a.Get(i).IsObject()) { ++rejected; continue; }
            JsonApi::Object ro = a.Get(i).As<JsonApi::Object>();
            xleth::sampmod::ModRoute r;
            r.source  = jsI(ro, "source", -1);
            r.target  = jsEnum(ro, "target", 0, static_cast<int>(xleth::sampmod::ModTarget::Count));
            r.index   = jsI(ro, "index", 0);
            r.stage   = jsI(ro, "stage", 0);
            r.amount  = std::clamp(jsF(ro, "amount", 0.0f), -1.0f, 1.0f);
            r.bipolar = jsB(ro, "bipolar", false);
            if (!xleth::sampmod::isRouteValid(r)) { ++rejected; continue; }
            c.routes[(size_t)c.numRoutes++] = r;
        }
    }

    // ENV 0 (the amp envelope) must always exist, whatever the payload said.
    c.enforceInvariants();
    return rejected;
}

static JsonApi::Object slotToJs(JsonApi::Env env, const SampleSlot& s) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("audioFilePath",    JsonApi::String::New(env, s.audioFilePath));
    o.Set("name",             JsonApi::String::New(env, s.name));
    o.Set("rootNote",         JsonApi::Number::New(env, s.rootNote));
    o.Set("octave",           JsonApi::Number::New(env, s.octave));
    o.Set("semitone",         JsonApi::Number::New(env, s.semitone));
    o.Set("fine",             JsonApi::Number::New(env, s.fine));
    o.Set("coarse",           JsonApi::Number::New(env, s.coarse));
    o.Set("volume",           JsonApi::Number::New(env, s.volume));
    o.Set("pan",              JsonApi::Number::New(env, s.pan));
    o.Set("mute",             JsonApi::Boolean::New(env, s.mute));
    o.Set("solo",             JsonApi::Boolean::New(env, s.solo));
    o.Set("smpStart",         JsonApi::Number::New(env, static_cast<double>(s.smpStart)));
    o.Set("smpLength",        JsonApi::Number::New(env, static_cast<double>(s.smpLength)));
    o.Set("declickMs",        JsonApi::Number::New(env, s.declickMs));
    o.Set("fadeInMs",         JsonApi::Number::New(env, s.fadeInMs));
    o.Set("fadeOutMs",        JsonApi::Number::New(env, s.fadeOutMs));
    o.Set("loopEnabled",      JsonApi::Boolean::New(env, s.loopEnabled));
    o.Set("loopStart",        JsonApi::Number::New(env, static_cast<double>(s.loopStart)));
    o.Set("loopEnd",          JsonApi::Number::New(env, static_cast<double>(s.loopEnd)));
    o.Set("crossfadeSamples", JsonApi::Number::New(env, static_cast<double>(s.crossfadeSamples)));
    o.Set("loopMode",          JsonApi::Number::New(env, s.loopMode));
    o.Set("exitLoopOnRelease", JsonApi::Boolean::New(env, s.exitLoopOnRelease));
    // MANGLE chain — an ordered array of { mode, amount, mix, bypass }.
    JsonApi::Array mangleChain = JsonApi::Array::New(env, s.mangleChain.size());
    for (size_t k = 0; k < s.mangleChain.size(); ++k) {
        const auto& mi = s.mangleChain[k];
        JsonApi::Object e = JsonApi::Object::New(env);
        e.Set("mode",   JsonApi::Number::New(env, mi.mode));
        e.Set("amount", JsonApi::Number::New(env, mi.amount));
        e.Set("mix",    JsonApi::Number::New(env, mi.mix));
        e.Set("bypass", JsonApi::Boolean::New(env, mi.bypass));
        mangleChain.Set(static_cast<uint32_t>(k), e);
    }
    o.Set("mangleChain", mangleChain);
    o.Set("prepAlgorithm",     JsonApi::Number::New(env, s.prepAlgorithm));
    o.Set("prepStretch",       JsonApi::Number::New(env, s.prepStretch));
    o.Set("prepShiftCents",    JsonApi::Number::New(env, s.prepShiftCents));
    o.Set("pitchEngine",       JsonApi::Number::New(env, s.pitchEngine));
    o.Set("longNoteMode",      JsonApi::Number::New(env, s.longNoteMode));
    o.Set("dcOffsetRemoved",  JsonApi::Boolean::New(env, s.dcOffsetRemoved));
    o.Set("normalized",       JsonApi::Boolean::New(env, s.normalized));
    o.Set("polarityReversed", JsonApi::Boolean::New(env, s.polarityReversed));
    o.Set("reversed",         JsonApi::Boolean::New(env, s.reversed));
    return o;
}

// Reads whichever keys are present onto `s`, leaving the rest untouched — so
// the same helper serves a full slot object and a one-field patch.
//
// `identity` gates the two keys whose names COLLIDE with region-level fields:
// `name` and `audioFilePath` mean the region's name/path on a region object but
// the slot's on a slot object. Pass false when patching flat from a region or a
// sampler-settings payload, or slot 0 would inherit the region's name — which
// is exactly what the first GUI smoke run surfaced.
void jsPatchSlot(const JsonApi::Object& o, SampleSlot& s, bool identity) {
    if (identity && o.Has("audioFilePath") && o.Get("audioFilePath").IsString())
        s.audioFilePath = o.Get("audioFilePath").As<JsonApi::String>().Utf8Value();
    if (identity && o.Has("name") && o.Get("name").IsString())
        s.name = o.Get("name").As<JsonApi::String>().Utf8Value();
    if (o.Has("rootNote") && o.Get("rootNote").IsNumber())
        s.rootNote = o.Get("rootNote").As<JsonApi::Number>().Int32Value();
    if (o.Has("octave") && o.Get("octave").IsNumber())
        s.octave = std::clamp(o.Get("octave").As<JsonApi::Number>().Int32Value(), -4, 4);
    if (o.Has("semitone") && o.Get("semitone").IsNumber())
        s.semitone = std::clamp(o.Get("semitone").As<JsonApi::Number>().Int32Value(), -12, 12);
    if (o.Has("fine") && o.Get("fine").IsNumber())
        s.fine = std::clamp(o.Get("fine").As<JsonApi::Number>().FloatValue(), -100.0f, 100.0f);
    if (o.Has("coarse") && o.Get("coarse").IsNumber())
        s.coarse = std::clamp(o.Get("coarse").As<JsonApi::Number>().Int32Value(), -48, 48);
    if (o.Has("volume") && o.Get("volume").IsNumber())
        s.volume = std::clamp(o.Get("volume").As<JsonApi::Number>().FloatValue(), 0.0f, 2.0f);
    if (o.Has("pan") && o.Get("pan").IsNumber())
        s.pan = std::clamp(o.Get("pan").As<JsonApi::Number>().FloatValue(), -1.0f, 1.0f);
    if (o.Has("mute") && o.Get("mute").IsBoolean())
        s.mute = o.Get("mute").As<JsonApi::Boolean>().Value();
    if (o.Has("solo") && o.Get("solo").IsBoolean())
        s.solo = o.Get("solo").As<JsonApi::Boolean>().Value();
    if (o.Has("smpStart") && o.Get("smpStart").IsNumber())
        s.smpStart = static_cast<int64_t>(o.Get("smpStart").As<JsonApi::Number>().DoubleValue());
    if (o.Has("smpLength") && o.Get("smpLength").IsNumber())
        s.smpLength = static_cast<int64_t>(o.Get("smpLength").As<JsonApi::Number>().DoubleValue());
    if (o.Has("declickMs") && o.Get("declickMs").IsNumber())
        s.declickMs = o.Get("declickMs").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeInMs") && o.Get("fadeInMs").IsNumber())
        s.fadeInMs = o.Get("fadeInMs").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeOutMs") && o.Get("fadeOutMs").IsNumber())
        s.fadeOutMs = o.Get("fadeOutMs").As<JsonApi::Number>().FloatValue();
    if (o.Has("loopEnabled") && o.Get("loopEnabled").IsBoolean())
        s.loopEnabled = o.Get("loopEnabled").As<JsonApi::Boolean>().Value();
    if (o.Has("loopStart") && o.Get("loopStart").IsNumber())
        s.loopStart = static_cast<int64_t>(o.Get("loopStart").As<JsonApi::Number>().DoubleValue());
    if (o.Has("loopEnd") && o.Get("loopEnd").IsNumber())
        s.loopEnd = static_cast<int64_t>(o.Get("loopEnd").As<JsonApi::Number>().DoubleValue());
    if (o.Has("crossfadeSamples") && o.Get("crossfadeSamples").IsNumber())
        s.crossfadeSamples = static_cast<int64_t>(o.Get("crossfadeSamples").As<JsonApi::Number>().DoubleValue());
    // loopMode is an ENUM, so an unknown value falls back to Forward rather
    // than clamping — clamping 99 would silently hand the user Reverse, a mode
    // they never asked for. Matches Sampler::setSlotLoop's own guard.
    if (o.Has("loopMode") && o.Get("loopMode").IsNumber()) {
        const int m = o.Get("loopMode").As<JsonApi::Number>().Int32Value();
        s.loopMode = (m >= static_cast<int>(SampleLoopMode::Forward)
                   && m <= static_cast<int>(SampleLoopMode::Reverse))
                   ? m : static_cast<int>(SampleLoopMode::Forward);
    }
    if (o.Has("exitLoopOnRelease") && o.Get("exitLoopOnRelease").IsBoolean())
        s.exitLoopOnRelease = o.Get("exitLoopOnRelease").As<JsonApi::Boolean>().Value();
    // MANGLE chain. When the key is present it REPLACES the whole chain (the
    // UI always sends the full ordered array), so add / remove / reorder are
    // all just "send the new array". Absent ⇒ the chain is left untouched, so
    // this stays a valid one-field patch. Each mode id is an ENUM — an unknown
    // id falls back to Off (no effect) rather than the last mode in the list.
    if (o.Has("mangleChain") && o.Get("mangleChain").IsArray()) {
        JsonApi::Array arr = o.Get("mangleChain").As<JsonApi::Array>();
        s.mangleChain.clear();
        const uint32_t n = arr.Length();
        for (uint32_t k = 0;
             k < n && s.mangleChain.size() < static_cast<size_t>(xleth::mangle::kMaxInstances);
             ++k) {
            JsonApi::Value ev = arr.Get(k);
            if (!ev.IsObject()) continue;
            JsonApi::Object e = ev.As<JsonApi::Object>();
            MangleInstance mi;
            if (e.Has("mode") && e.Get("mode").IsNumber()) {
                const int m = e.Get("mode").As<JsonApi::Number>().Int32Value();
                mi.mode = xleth::mangle::isValidMode(m) ? m : 0;
            }
            if (e.Has("amount") && e.Get("amount").IsNumber())
                mi.amount = std::clamp(e.Get("amount").As<JsonApi::Number>().FloatValue(), 0.0f, 1.0f);
            if (e.Has("mix") && e.Get("mix").IsNumber())
                mi.mix = std::clamp(e.Get("mix").As<JsonApi::Number>().FloatValue(), 0.0f, 1.0f);
            if (e.Has("bypass") && e.Get("bypass").IsBoolean())
                mi.bypass = e.Get("bypass").As<JsonApi::Boolean>().Value();
            s.mangleChain.push_back(mi);
        }
    }
    // PREP. prepAlgorithm is clamped to the real renderers — Global (0) is
    // the timeline's "inherit the preference" sentinel and means nothing here.
    if (o.Has("prepAlgorithm") && o.Get("prepAlgorithm").IsNumber())
        s.prepAlgorithm = std::clamp(o.Get("prepAlgorithm").As<JsonApi::Number>().Int32Value(),
                                     static_cast<int>(StretchMethod::PSOLA),
                                     kLastStretchMethod);
    if (o.Has("prepStretch") && o.Get("prepStretch").IsNumber())
        s.prepStretch = std::clamp(o.Get("prepStretch").As<JsonApi::Number>().FloatValue(),
                                   0.25f, 4.0f);
    if (o.Has("prepShiftCents") && o.Get("prepShiftCents").IsNumber())
        s.prepShiftCents = std::clamp(o.Get("prepShiftCents").As<JsonApi::Number>().FloatValue(),
                                      -2400.0f, 2400.0f);
    // Pitch engine: 0 or a voice-engine StretchMethod; anything else is "off".
    if (o.Has("pitchEngine") && o.Get("pitchEngine").IsNumber()) {
        const int m = o.Get("pitchEngine").As<JsonApi::Number>().Int32Value();
        s.pitchEngine = isVoiceShiftStretchMethod(m) ? m : 0;
    }
    if (o.Has("longNoteMode") && o.Get("longNoteMode").IsNumber())
        s.longNoteMode = o.Get("longNoteMode").As<JsonApi::Number>().Int32Value() == 1 ? 1 : 0;
    if (o.Has("dcOffsetRemoved") && o.Get("dcOffsetRemoved").IsBoolean())
        s.dcOffsetRemoved = o.Get("dcOffsetRemoved").As<JsonApi::Boolean>().Value();
    if (o.Has("normalized") && o.Get("normalized").IsBoolean())
        s.normalized = o.Get("normalized").As<JsonApi::Boolean>().Value();
    if (o.Has("polarityReversed") && o.Get("polarityReversed").IsBoolean())
        s.polarityReversed = o.Get("polarityReversed").As<JsonApi::Boolean>().Value();
    if (o.Has("reversed") && o.Get("reversed").IsBoolean())
        s.reversed = o.Get("reversed").As<JsonApi::Boolean>().Value();
}

JsonApi::Object regionToJs(JsonApi::Env env, const SampleRegion& r) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("id",            JsonApi::Number::New(env, r.id));
    o.Set("sourceId",      JsonApi::Number::New(env, r.sourceId));
    o.Set("name",          JsonApi::String::New(env, r.name));
    o.Set("label",         JsonApi::String::New(env, sampleLabelToString(r.label)));
    o.Set("startTime",     JsonApi::Number::New(env, r.startTime));
    o.Set("endTime",       JsonApi::Number::New(env, r.endTime));
    o.Set("startFrame",    JsonApi::Number::New(env, r.startFrame));
    o.Set("endFrame",      JsonApi::Number::New(env, r.endFrame));
    o.Set("audioFilePath", JsonApi::String::New(env, r.audioFilePath));
    o.Set("swappedAudioPath",        JsonApi::String::New(env, r.swappedAudioPath));
    o.Set("hasSwappedAudio",         JsonApi::Boolean::New(env, r.hasSwappedAudio));
    o.Set("swappedAudioDurationSec", JsonApi::Number::New(env, r.swappedAudioDurationSec));
    o.Set("swappedVideoPath",             JsonApi::String::New(env, r.swappedVideoPath));
    o.Set("hasSwappedVideo",              JsonApi::Boolean::New(env, r.hasSwappedVideo));
    o.Set("swappedVideoDurationSec",      JsonApi::Number::New(env, r.swappedVideoDurationSec));
    o.Set("swappedVideoDurationMismatch", JsonApi::Boolean::New(env, r.swappedVideoDurationMismatch));
    // Slot array (authoritative) + slot-0 flat mirror (back-compat).
    {
        const int n = r.slotCount();
        JsonApi::Array slotsArr = JsonApi::Array::New(env, static_cast<size_t>(n));
        for (int i = 0; i < n; ++i)
            slotsArr.Set(static_cast<uint32_t>(i), slotToJs(env, r.slot(i)));
        o.Set("slots", slotsArr);

        const SampleSlot& s0 = r.slot(0);
        o.Set("rootNote",         JsonApi::Number::New(env, s0.rootNote));
        o.Set("smpStart",         JsonApi::Number::New(env, static_cast<double>(s0.smpStart)));
        o.Set("smpLength",        JsonApi::Number::New(env, static_cast<double>(s0.smpLength)));
        o.Set("declickMs",        JsonApi::Number::New(env, s0.declickMs));
        o.Set("fadeInMs",         JsonApi::Number::New(env, s0.fadeInMs));
        o.Set("fadeOutMs",        JsonApi::Number::New(env, s0.fadeOutMs));
        o.Set("loopEnabled",      JsonApi::Boolean::New(env, s0.loopEnabled));
        o.Set("loopStart",        JsonApi::Number::New(env, static_cast<double>(s0.loopStart)));
        o.Set("loopEnd",          JsonApi::Number::New(env, static_cast<double>(s0.loopEnd)));
        o.Set("crossfadeSamples", JsonApi::Number::New(env, static_cast<double>(s0.crossfadeSamples)));
        o.Set("dcOffsetRemoved",  JsonApi::Boolean::New(env, s0.dcOffsetRemoved));
        o.Set("normalized",       JsonApi::Boolean::New(env, s0.normalized));
        o.Set("polarityReversed", JsonApi::Boolean::New(env, s0.polarityReversed));
        o.Set("reversed",         JsonApi::Boolean::New(env, s0.reversed));
    }
    o.Set("crossfadeEnabled", JsonApi::Boolean::New(env, r.crossfadeEnabled));
    o.Set("monoEnabled",       JsonApi::Boolean::New(env, r.monoEnabled));
    o.Set("portamentoEnabled", JsonApi::Boolean::New(env, r.portamentoEnabled));
    o.Set("portamentoTimeMs",  JsonApi::Number::New(env, r.portamentoTimeMs));
    o.Set("portamentoMode",    JsonApi::Number::New(env, r.portamentoMode));
    o.Set("portamentoCurve",   JsonApi::Number::New(env, r.portamentoCurve));
    o.Set("legatoEnabled",     JsonApi::Boolean::New(env, r.legatoEnabled));
    o.Set("voiceCount",        JsonApi::Number::New(env, r.voiceCount));
    o.Set("arpEnabled",        JsonApi::Boolean::New(env, r.arpEnabled));
    o.Set("arpTempoSync",      JsonApi::Boolean::New(env, r.arpTempoSync));
    o.Set("arpDivision",       JsonApi::Number::New(env, r.arpDivision));
    o.Set("arpFreeTimeMs",     JsonApi::Number::New(env, r.arpFreeTimeMs));
    o.Set("arpGate",           JsonApi::Number::New(env, r.arpGate));
    o.Set("arpRange",          JsonApi::Number::New(env, r.arpRange));
    o.Set("arpDirection",      JsonApi::Number::New(env, r.arpDirection));
    // Modulation system. Always present, so the UI can read the current config
    // straight off a region fetch rather than needing a second round trip.
    o.Set("modulation",            modConfigToJs(env, r.modulation));
    JsonApi::Array arr = JsonApi::Array::New(env, r.syllables.size());
    for (size_t i = 0; i < r.syllables.size(); ++i)
        arr.Set((uint32_t)i, syllableToJs(env, r.syllables[i]));
    o.Set("syllables", arr);
    return o;
}

TrackInfo jsToTrack(const JsonApi::Object& o) {
    TrackInfo t;
    if (o.Has("name")   && o.Get("name").IsString())
        t.name   = o.Get("name").As<JsonApi::String>().Utf8Value();
    if (o.Has("volume") && o.Get("volume").IsNumber())
        t.volume = o.Get("volume").As<JsonApi::Number>().FloatValue();
    if (o.Has("pan")    && o.Get("pan").IsNumber())
        t.pan    = o.Get("pan").As<JsonApi::Number>().FloatValue();
    if (o.Has("stereoSpread") && o.Get("stereoSpread").IsNumber())
        t.stereoSpread = o.Get("stereoSpread").As<JsonApi::Number>().FloatValue();
    if (o.Has("muted")  && o.Get("muted").IsBoolean())
        t.muted  = o.Get("muted").As<JsonApi::Boolean>().Value();
    if (o.Has("solo")   && o.Get("solo").IsBoolean())
        t.solo   = o.Get("solo").As<JsonApi::Boolean>().Value();
    if (o.Has("order")  && o.Get("order").IsNumber())
        t.order  = o.Get("order").As<JsonApi::Number>().Int32Value();
    if (o.Has("videoHoldLastFrame") && o.Get("videoHoldLastFrame").IsBoolean())
        t.videoHoldLastFrame = o.Get("videoHoldLastFrame").As<JsonApi::Boolean>().Value();
    if (o.Has("videoHoldLastFrameThresholdBeats")
        && o.Get("videoHoldLastFrameThresholdBeats").IsNumber()) {
        const double th = o.Get("videoHoldLastFrameThresholdBeats")
                            .As<JsonApi::Number>().DoubleValue();
        t.videoHoldLastFrameThresholdBeats =
            (std::isfinite(th) && th >= 0.0)
                ? th : TrackInfo::kHoldLastFrameThresholdUnlimited;
    }
    if (o.Has("videoHoldSmart") && o.Get("videoHoldSmart").IsBoolean())
        t.videoHoldSmart = o.Get("videoHoldSmart").As<JsonApi::Boolean>().Value();
    if (o.Has("videoHoldKeepPlaying") && o.Get("videoHoldKeepPlaying").IsBoolean())
        t.videoHoldKeepPlaying = o.Get("videoHoldKeepPlaying").As<JsonApi::Boolean>().Value();
    if (o.Has("graphState")) {
        t.hasGraphState = true;
        t.graphState = valueToJson(o.Get("graphState"));
    }
    // Pass 6D + 6F — track color metadata. Sanitize: invalid mode/slot/custom
    // → Auto. New tracks created without these fields default to Auto via
    // TrackInfo's member initializers, so callers may simply omit them.
    if (o.Has("trackColorMode") && o.Get("trackColorMode").IsString()) {
        const std::string m = o.Get("trackColorMode").As<JsonApi::String>().Utf8Value();
        TrackColorMode mode = stringToTrackColorMode(m);
        int slot = 0;
        if (o.Has("trackColorSlot") && o.Get("trackColorSlot").IsNumber())
            slot = o.Get("trackColorSlot").As<JsonApi::Number>().Int32Value();
        std::string customRaw;
        if (o.Has("trackColorCustom") && o.Get("trackColorCustom").IsString())
            customRaw = o.Get("trackColorCustom").As<JsonApi::String>().Utf8Value();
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
    return t;
}

// ─── GridLayout JS bridge helpers ─────────────────────────────────────────────

static JsonApi::Object gridSlotToJs(JsonApi::Env env, const GridSlot& s) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("trackId", JsonApi::Number::New(env, s.trackId));
    o.Set("gridX",   JsonApi::Number::New(env, s.gridX));
    o.Set("gridY",   JsonApi::Number::New(env, s.gridY));
    o.Set("spanX",   JsonApi::Number::New(env, s.spanX));
    o.Set("spanY",   JsonApi::Number::New(env, s.spanY));
    o.Set("opacity", JsonApi::Number::New(env, s.opacity));
    o.Set("zOrder",  JsonApi::Number::New(env, s.zOrder));
    return o;
}

static JsonApi::Object fullscreenLayerToJs(JsonApi::Env env, const FullscreenLayer& fl) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("trackId",   JsonApi::Number::New(env, fl.trackId));
    o.Set("placement", JsonApi::String::New(env,
        fl.placement == FullscreenLayerPlacement::BehindGrid ? "behind" : "front"));
    o.Set("opacity",   JsonApi::Number::New(env, fl.opacity));
    // zOrder: the global compositing key shared with grid slots. Exposed so a
    // future Video-tab reorder UI can read/round-trip it.
    o.Set("zOrder",    JsonApi::Number::New(env, fl.zOrder));
    // Free layer box {x, y, w, h}, canvas-normalized; absent = the whole canvas.
    if (fl.hasBox) {
        JsonApi::Object b = JsonApi::Object::New(env);
        b.Set("x", JsonApi::Number::New(env, fl.boxX));
        b.Set("y", JsonApi::Number::New(env, fl.boxY));
        b.Set("w", JsonApi::Number::New(env, fl.boxW));
        b.Set("h", JsonApi::Number::New(env, fl.boxH));
        o.Set("box", b);
    }
    return o;
}

FullscreenLayer jsToFullscreenLayer(const JsonApi::Object& o) {
    FullscreenLayer fl;
    if (o.Has("trackId") && o.Get("trackId").IsNumber())
        fl.trackId = o.Get("trackId").As<JsonApi::Number>().Int32Value();
    if (o.Has("placement") && o.Get("placement").IsString()) {
        // Unknown placement strings default to BehindGrid for forward compat.
        const std::string p = o.Get("placement").As<JsonApi::String>().Utf8Value();
        fl.placement = (p == "front")
            ? FullscreenLayerPlacement::InFrontOfGrid
            : FullscreenLayerPlacement::BehindGrid;
    }
    if (o.Has("opacity") && o.Get("opacity").IsNumber()) {
        float v = o.Get("opacity").As<JsonApi::Number>().FloatValue();
        if (v < 0.0f) v = 0.0f;
        if (v > 1.0f) v = 1.0f;
        fl.opacity = v;
    }
    // zOrder is optional: the current UI omits it (draw order derived from
    // placement + array position by the caller via assignCanonicalFullscreenZOrders).
    // A future UI that manages interleaving will pass it explicitly.
    if (o.Has("zOrder") && o.Get("zOrder").IsNumber())
        fl.zOrder = o.Get("zOrder").As<JsonApi::Number>().Int32Value();
    // box {x, y, w, h}: all four finite and a positive size, or it is ignored.
    if (o.Has("box") && o.Get("box").IsObject()) {
        JsonApi::Object b = o.Get("box").As<JsonApi::Object>();
        auto num = [&](const char* k, float& out) {
            if (!b.Has(k) || !b.Get(k).IsNumber()) return false;
            out = b.Get(k).As<JsonApi::Number>().FloatValue();
            return std::isfinite(out);
        };
        float x, y, w, h;
        if (num("x", x) && num("y", y) && num("w", w) && num("h", h) && w > 0.0f && h > 0.0f) {
            fl.hasBox = true;
            fl.boxX = x; fl.boxY = y; fl.boxW = w; fl.boxH = h;
        }
    }
    return fl;
}

// True iff at least one JS layer object in the array carries an explicit numeric
// zOrder. When false, the caller must derive canonical placement-based zOrders
// (the current UI's only ordering signal is placement + array order).
bool jsFullscreenLayersHaveZOrder(const JsonApi::Array& arr) {
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        if (!arr.Get(i).IsObject()) continue;
        JsonApi::Object o = arr.Get(i).As<JsonApi::Object>();
        if (o.Has("zOrder") && o.Get("zOrder").IsNumber()) return true;
    }
    return false;
}

JsonApi::Object gridLayoutToJs(JsonApi::Env env, const GridLayout& g) {
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("columns",       JsonApi::Number::New(env, g.columns));
    o.Set("rows",          JsonApi::Number::New(env, g.rows));
    o.Set("previewFps",    JsonApi::Number::New(env, g.previewFps));
    o.Set("canvasWidth",       JsonApi::Number::New(env, g.canvasWidth));
    o.Set("canvasHeight",      JsonApi::Number::New(env, g.canvasHeight));
    o.Set("canvasAspectRatio", JsonApi::String::New(env, g.canvasAspectRatio));
    o.Set("gapScale",      JsonApi::Number::New(env, g.gapScale));
    JsonApi::Array slotsArr = JsonApi::Array::New(env, g.slots.size());
    for (size_t i = 0; i < g.slots.size(); ++i)
        slotsArr.Set((uint32_t)i, gridSlotToJs(env, g.slots[i]));
    o.Set("slots", slotsArr);
    JsonApi::Array layersArr = JsonApi::Array::New(env, g.fullscreenLayers.size());
    for (size_t i = 0; i < g.fullscreenLayers.size(); ++i)
        layersArr.Set((uint32_t)i, fullscreenLayerToJs(env, g.fullscreenLayers[i]));
    o.Set("fullscreenLayers", layersArr);
    return o;
}

static GridSlot jsToGridSlot(const JsonApi::Object& o) {
    GridSlot s;
    if (o.Has("trackId") && o.Get("trackId").IsNumber())
        s.trackId = o.Get("trackId").As<JsonApi::Number>().Int32Value();
    if (o.Has("gridX")   && o.Get("gridX").IsNumber())
        s.gridX   = o.Get("gridX").As<JsonApi::Number>().Int32Value();
    if (o.Has("gridY")   && o.Get("gridY").IsNumber())
        s.gridY   = o.Get("gridY").As<JsonApi::Number>().Int32Value();
    if (o.Has("spanX")   && o.Get("spanX").IsNumber())
        s.spanX   = o.Get("spanX").As<JsonApi::Number>().Int32Value();
    if (o.Has("spanY")   && o.Get("spanY").IsNumber())
        s.spanY   = o.Get("spanY").As<JsonApi::Number>().Int32Value();
    if (o.Has("opacity") && o.Get("opacity").IsNumber())
        s.opacity = o.Get("opacity").As<JsonApi::Number>().FloatValue();
    if (o.Has("zOrder")  && o.Get("zOrder").IsNumber())
        s.zOrder  = o.Get("zOrder").As<JsonApi::Number>().Int32Value();
    return s;
}

GridLayout jsToGridLayout(const JsonApi::Object& o) {
    GridLayout g;
    if (o.Has("columns")       && o.Get("columns").IsNumber())
        g.columns       = o.Get("columns").As<JsonApi::Number>().Int32Value();
    if (o.Has("rows")          && o.Get("rows").IsNumber())
        g.rows          = o.Get("rows").As<JsonApi::Number>().Int32Value();
    if (o.Has("previewFps")    && o.Get("previewFps").IsNumber())
        g.previewFps    = o.Get("previewFps").As<JsonApi::Number>().Int32Value();
    // Project video canvas — normalized to the supported even-pixel range so the
    // UI cannot push an out-of-range or odd dimension into the renderer.
    if (o.Has("canvasWidth")   && o.Get("canvasWidth").IsNumber())
        g.canvasWidth   = normalizeCanvasDim(
            o.Get("canvasWidth").As<JsonApi::Number>().Int32Value(),
            kCanvasMinWidth, kCanvasMaxWidth);
    if (o.Has("canvasHeight")  && o.Get("canvasHeight").IsNumber())
        g.canvasHeight  = normalizeCanvasDim(
            o.Get("canvasHeight").As<JsonApi::Number>().Int32Value(),
            kCanvasMinHeight, kCanvasMaxHeight);
    if (o.Has("canvasAspectRatio") && o.Get("canvasAspectRatio").IsString())
        g.canvasAspectRatio = o.Get("canvasAspectRatio").As<JsonApi::String>().Utf8Value();
    if (o.Has("gapScale")      && o.Get("gapScale").IsNumber()) {
        float v = o.Get("gapScale").As<JsonApi::Number>().FloatValue();
        // Validate range C++-side (Prompt 11): gapScale ∈ [0.0, 0.5].
        if (v < 0.0f) v = 0.0f;
        if (v > 0.5f) v = 0.5f;
        g.gapScale      = v;
    }
    if (o.Has("slots") && o.Get("slots").IsArray()) {
        JsonApi::Array arr = o.Get("slots").As<JsonApi::Array>();
        for (uint32_t i = 0; i < arr.Length(); ++i) {
            if (arr.Get(i).IsObject())
                g.slots.push_back(jsToGridSlot(arr.Get(i).As<JsonApi::Object>()));
        }
    }
    if (o.Has("fullscreenLayers") && o.Get("fullscreenLayers").IsArray()) {
        JsonApi::Array arr = o.Get("fullscreenLayers").As<JsonApi::Array>();
        for (uint32_t i = 0; i < arr.Length(); ++i) {
            if (arr.Get(i).IsObject())
                g.fullscreenLayers.push_back(jsToFullscreenLayer(arr.Get(i).As<JsonApi::Object>()));
        }
        // Derive canonical placement-based zOrders when the UI omitted them, so
        // the full-replace path preserves the legacy behind<grid<front banding.
        if (!jsFullscreenLayersHaveZOrder(arr))
            assignCanonicalFullscreenZOrders(g.fullscreenLayers, g.slots);
    }
    return g;
}

// `base` (optional) is the region being MODIFIED. When given, parsing starts from
// a copy of it and only the keys present on `o` overwrite — so every field this
// parser does not read (swapped audio/video, proxy state, modulation, voicing,
// customLabelName, ...) survives. Without it (addRegion) it builds a fresh region.
// modifyRegion used to parse onto a DEFAULT region and then replace the whole
// stored region with that, so a plain rename/relabel silently reset every
// unparsed field — including a swapped-audio binding.
SampleRegion jsToRegion(const JsonApi::Object& o, const SampleRegion* base) {
    SampleRegion r;
    if (base) r = *base;
    if (o.Has("sourceId")      && o.Get("sourceId").IsNumber())
        r.sourceId = o.Get("sourceId").As<JsonApi::Number>().Int32Value();
    if (o.Has("name")          && o.Get("name").IsString())
        r.name     = o.Get("name").As<JsonApi::String>().Utf8Value();
    if (o.Has("label")         && o.Get("label").IsString())
        r.label    = stringToSampleLabel(o.Get("label").As<JsonApi::String>().Utf8Value());
    if (o.Has("startTime")     && o.Get("startTime").IsNumber())
        r.startTime = o.Get("startTime").As<JsonApi::Number>().DoubleValue();
    if (o.Has("endTime")       && o.Get("endTime").IsNumber())
        r.endTime   = o.Get("endTime").As<JsonApi::Number>().DoubleValue();
    if (o.Has("startFrame")    && o.Get("startFrame").IsNumber())
        r.startFrame = o.Get("startFrame").As<JsonApi::Number>().Int32Value();
    if (o.Has("endFrame")      && o.Get("endFrame").IsNumber())
        r.endFrame   = o.Get("endFrame").As<JsonApi::Number>().Int32Value();
    if (o.Has("audioFilePath") && o.Get("audioFilePath").IsString())
        r.audioFilePath = o.Get("audioFilePath").As<JsonApi::String>().Utf8Value();
    // Slots: a full `slots` array replaces the list; otherwise any flat
    // per-sample keys patch slot 0 (the pre-slot call shape).
    if (o.Has("slots") && o.Get("slots").IsArray()) {
        JsonApi::Array arr = o.Get("slots").As<JsonApi::Array>();
        r.slots.clear();
        for (uint32_t i = 0; i < arr.Length() && r.slots.size() < MAX_SAMPLE_SLOTS; ++i) {
            if (!arr.Get(i).IsObject()) continue;
            // Patch onto the existing slot at the same index so slot fields the
            // payload omits (bake state, etc.) are kept rather than reset.
            SampleSlot s;
            if (base && r.slots.size() < base->slots.size())
                s = base->slots[r.slots.size()];
            jsPatchSlot(arr.Get(i).As<JsonApi::Object>(), s);
            r.slots.push_back(std::move(s));
        }
        if (r.slots.empty()) r.slots.emplace_back();
    } else {
        jsPatchSlot(o, r.slot(0), /*identity=*/false);
    }
    if (o.Has("syllables") && o.Get("syllables").IsArray()) {
        JsonApi::Array arr = o.Get("syllables").As<JsonApi::Array>();
        r.syllables.reserve(arr.Length());
        for (uint32_t i = 0; i < arr.Length(); ++i) {
            if (arr.Get(i).IsObject())
                r.syllables.push_back(jsToSyllable(arr.Get(i).As<JsonApi::Object>()));
        }
    }
    return r;
}

// ─── jsToClip ─────────────────────────────────────────────────────────────────
// Single source of truth for JS-object → Clip unmarshalling. Timeline_AddClip
// and Timeline_AddClipsBatch both go through it, so the batch path can never
// again silently drop fields the single-add path understands (it used to read
// 7 of these ~25, which is why copy/paste could not use it).
Clip jsToClip(const JsonApi::Object& o)
{
    Clip clip;
    clip.trackId         = o.Get("trackId").As<JsonApi::Number>().Int32Value();
    clip.regionId        = o.Get("regionId").As<JsonApi::Number>().Int32Value();
    clip.position.ticks  = static_cast<int64_t>(o.Get("positionTicks").As<JsonApi::Number>().DoubleValue());
    clip.duration.ticks  = static_cast<int64_t>(o.Get("durationTicks").As<JsonApi::Number>().DoubleValue());
    if (o.Has("regionOffsetTicks") && o.Get("regionOffsetTicks").IsNumber())
        clip.regionOffset.ticks = static_cast<int64_t>(o.Get("regionOffsetTicks").As<JsonApi::Number>().DoubleValue());
    if (o.Has("syllableIndex") && o.Get("syllableIndex").IsNumber())
        clip.syllableIndex = o.Get("syllableIndex").As<JsonApi::Number>().Int32Value();
    if (o.Has("pitchOffset") && o.Get("pitchOffset").IsNumber())
        clip.pitchOffset = o.Get("pitchOffset").As<JsonApi::Number>().Int32Value();
    if (o.Has("velocity") && o.Get("velocity").IsNumber())
        clip.velocity = o.Get("velocity").As<JsonApi::Number>().FloatValue();
    if (o.Has("pitchOffsetCents") && o.Get("pitchOffsetCents").IsNumber()) {
        int cents = o.Get("pitchOffsetCents").As<JsonApi::Number>().Int32Value();
        clip.pitchOffsetCents = std::max(-99, std::min(99, cents));
    }
    if (o.Has("reversed") && o.Get("reversed").IsBoolean())
        clip.reversed = o.Get("reversed").As<JsonApi::Boolean>().Value();
    if (o.Has("stretchRatio") && o.Get("stretchRatio").IsNumber()) {
        double ratio = o.Get("stretchRatio").As<JsonApi::Number>().DoubleValue();
        clip.stretchRatio = (ratio <= 0.0) ? 1.0 : ratio;
    }
    if (o.Has("stretchMethod") && o.Get("stretchMethod").IsNumber()) {
        int sm = o.Get("stretchMethod").As<JsonApi::Number>().Int32Value();
        clip.stretchMethod = static_cast<StretchMethod>(
            (sm >= 0 && sm <= kLastStretchMethod) ? sm : 0 /*Global*/);
    }
    if (o.Has("formantPreserve") && o.Get("formantPreserve").IsBoolean())
        clip.formantPreserve = o.Get("formantPreserve").As<JsonApi::Boolean>().Value();

    // Fade envelope — optional, mirrors Timeline_SetClipParams field handling.
    // Legacy tick fields are converted to percentages using the clip duration.
    if (o.Has("fadeInPercent") && o.Get("fadeInPercent").IsNumber())
        clip.fadeInPercent = o.Get("fadeInPercent").As<JsonApi::Number>().FloatValue();
    else if (o.Has("fadeInTicks") && o.Get("fadeInTicks").IsNumber())
        clip.fadeInPercent = legacyFadeTicksToPercent(
            o.Get("fadeInTicks").As<JsonApi::Number>().FloatValue(), clip.duration.ticks);
    if (o.Has("fadeOutPercent") && o.Get("fadeOutPercent").IsNumber())
        clip.fadeOutPercent = o.Get("fadeOutPercent").As<JsonApi::Number>().FloatValue();
    else if (o.Has("fadeOutTicks") && o.Get("fadeOutTicks").IsNumber())
        clip.fadeOutPercent = legacyFadeTicksToPercent(
            o.Get("fadeOutTicks").As<JsonApi::Number>().FloatValue(), clip.duration.ticks);
    normalizeClipFadePercents(clip);
    if (o.Has("fadeInX1")  && o.Get("fadeInX1").IsNumber())  clip.fadeInX1  = o.Get("fadeInX1").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeInY1")  && o.Get("fadeInY1").IsNumber())  clip.fadeInY1  = o.Get("fadeInY1").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeInX2")  && o.Get("fadeInX2").IsNumber())  clip.fadeInX2  = o.Get("fadeInX2").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeInY2")  && o.Get("fadeInY2").IsNumber())  clip.fadeInY2  = o.Get("fadeInY2").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeOutX1") && o.Get("fadeOutX1").IsNumber()) clip.fadeOutX1 = o.Get("fadeOutX1").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeOutY1") && o.Get("fadeOutY1").IsNumber()) clip.fadeOutY1 = o.Get("fadeOutY1").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeOutX2") && o.Get("fadeOutX2").IsNumber()) clip.fadeOutX2 = o.Get("fadeOutX2").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeOutY2") && o.Get("fadeOutY2").IsNumber()) clip.fadeOutY2 = o.Get("fadeOutY2").As<JsonApi::Number>().FloatValue();

    // Clip modulation (Vibrato / Scratch / Video swirl-scratch) — optional.
    // Carried by copy/paste & duplicate so those operations preserve Swirl and
    // Scratch data. Parsed from a default-constructed base so any absent nested
    // field falls back to the engine default rather than leaking another clip's
    // state; a present `modulation` object round-trips clipModulationToJs.
    if (o.Has("modulation") && o.Get("modulation").IsObject())
        clip.modulation = jsToClipModulation(
            o.Get("modulation").As<JsonApi::Object>(), ClipModulation{});

    // Lens: absent = a NEW clip (Clip{} default, fit = Cover); present = a
    // rebuilt clip (paste / split / duplicate) keeping the lens clipToJs
    // emitted. Tolerant reader, the project-load one.
    if (o.Has("lens") && o.Get("lens").IsObject())
        clip.lens = lensroam::lensTrackFromJson(valueToJson(o.Get("lens")));

    // Clip Color Grade: absent = neutral (a new clip, or an ungraded one);
    // present = a rebuilt clip keeping the grade clipToJs emitted.
    if (o.Has("colorGrade") && o.Get("colorGrade").IsObject())
        clip.colorGrade = xleth::grade::colorGradeFromJson(valueToJson(o.Get("colorGrade")));

    return clip;
}

JsonApi::Object trackLayoutToJs(JsonApi::Env env, const TrackLayout& layout) {
    JsonApi::Object out = JsonApi::Object::New(env);
    JsonApi::Array root = JsonApi::Array::New(env, layout.rootOrder.size());
    for (uint32_t i = 0; i < static_cast<uint32_t>(layout.rootOrder.size()); ++i) {
        const auto& item = layout.rootOrder[i];
        JsonApi::Object row = JsonApi::Object::New(env);
        row.Set("kind", JsonApi::String::New(env,
            item.kind == TrackLayoutItem::Kind::Folder ? "folder" : "track"));
        row.Set("id", JsonApi::Number::New(env, item.id));
        root.Set(i, row);
    }
    JsonApi::Array folders = JsonApi::Array::New(env, layout.folders.size());
    for (uint32_t i = 0; i < static_cast<uint32_t>(layout.folders.size()); ++i) {
        const auto& folder = layout.folders[i];
        JsonApi::Object row = JsonApi::Object::New(env);
        row.Set("id", JsonApi::Number::New(env, folder.id));
        row.Set("name", JsonApi::String::New(env, folder.name));
        row.Set("collapsed", JsonApi::Boolean::New(env, folder.collapsed));
        JsonApi::Array trackIds = JsonApi::Array::New(env, folder.trackIds.size());
        for (uint32_t j = 0; j < static_cast<uint32_t>(folder.trackIds.size()); ++j)
            trackIds.Set(j, JsonApi::Number::New(env, folder.trackIds[j]));
        row.Set("trackIds", trackIds);
        folders.Set(i, row);
    }
    out.Set("rootOrder", root);
    out.Set("folders", folders);
    return out;
}

bool jsToTrackLayout(const JsonApi::Value& value, TrackLayout& layout) {
    if (!value.IsObject()) return false;
    JsonApi::Object object = value.As<JsonApi::Object>();
    if (!object.Has("rootOrder") || !object.Get("rootOrder").IsArray()
        || !object.Has("folders") || !object.Get("folders").IsArray())
        return false;

    TrackLayout parsed;
    JsonApi::Array root = object.Get("rootOrder").As<JsonApi::Array>();
    for (uint32_t i = 0; i < root.Length(); ++i) {
        if (!root.Get(i).IsObject()) return false;
        JsonApi::Object row = root.Get(i).As<JsonApi::Object>();
        if (!row.Has("kind") || !row.Get("kind").IsString()
            || !row.Has("id") || !row.Get("id").IsNumber())
            return false;
        const std::string kind = row.Get("kind").As<JsonApi::String>().Utf8Value();
        if (kind != "track" && kind != "folder") return false;
        parsed.rootOrder.push_back({
            kind == "folder" ? TrackLayoutItem::Kind::Folder : TrackLayoutItem::Kind::Track,
            row.Get("id").As<JsonApi::Number>().Int32Value(),
        });
    }

    JsonApi::Array folders = object.Get("folders").As<JsonApi::Array>();
    for (uint32_t i = 0; i < folders.Length(); ++i) {
        if (!folders.Get(i).IsObject()) return false;
        JsonApi::Object row = folders.Get(i).As<JsonApi::Object>();
        if (!row.Has("id") || !row.Get("id").IsNumber()
            || !row.Has("name") || !row.Get("name").IsString()
            || !row.Has("trackIds") || !row.Get("trackIds").IsArray())
            return false;
        TrackFolder folder;
        folder.id = row.Get("id").As<JsonApi::Number>().Int32Value();
        folder.name = row.Get("name").As<JsonApi::String>().Utf8Value();
        folder.collapsed = row.Has("collapsed") && row.Get("collapsed").IsBoolean()
            ? row.Get("collapsed").As<JsonApi::Boolean>().Value() : false;
        JsonApi::Array ids = row.Get("trackIds").As<JsonApi::Array>();
        for (uint32_t j = 0; j < ids.Length(); ++j) {
            if (!ids.Get(j).IsNumber()) return false;
            folder.trackIds.push_back(ids.Get(j).As<JsonApi::Number>().Int32Value());
        }
        parsed.folders.push_back(std::move(folder));
    }
    layout = std::move(parsed);
    return true;
}

JsonApi::Value jsonToValue(JsonApi::Env env, const nlohmann::json& value)
{
    if (value.is_null())
        return env.Null();
    if (value.is_boolean())
        return JsonApi::Boolean::New(env, value.get<bool>());
    if (value.is_number_integer())
        return JsonApi::Number::New(env, static_cast<double>(value.get<int64_t>()));
    if (value.is_number_unsigned())
        return JsonApi::Number::New(env, static_cast<double>(value.get<uint64_t>()));
    if (value.is_number_float())
        return JsonApi::Number::New(env, value.get<double>());
    if (value.is_string())
        return JsonApi::String::New(env, value.get<std::string>());
    if (value.is_array())
    {
        JsonApi::Array arr = JsonApi::Array::New(env, value.size());
        for (std::size_t i = 0; i < value.size(); ++i)
            arr.Set(static_cast<uint32_t>(i), jsonToValue(env, value[i]));
        return arr;
    }

    JsonApi::Object obj = JsonApi::Object::New(env);
    for (auto it = value.begin(); it != value.end(); ++it) {
        if (it.key() == JsonApi::detail::kType) continue;   // see opaqueJsonToValue
        obj.Set(it.key(), jsonToValue(env, it.value()));
    }
    return obj;
}
