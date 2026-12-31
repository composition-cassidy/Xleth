// XlethSvcVisualFx.cpp — Track picture setting, visual effect chain, Master FX and motion blur RPC handlers.

#include "commands/TimelineCommands.h"
#include "commands/UndoManager.h"
#include "model/Timeline.h"
#include "model/Track.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcModelJson.h"
#include "service/XlethSvcVisualFx.h"

using namespace xleth::svc;

// timeline_getMotionBlur() -> { enabled: boolean, shutterAngle: number }
// The project-wide Lens / Roam / Sweep motion blur (MotionBlurSettings).
JsonApi::Value Timeline_GetMotionBlur(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    MotionBlurSettings m;
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        m = g_timeline->getMotionBlur();
    }
    return opaqueJsonToValue(env, motionBlurToJson(m));
}

// timeline_getMasterFx() -> MasterFx[]
// The master video channel: effects over the whole picture, in draw order. Each
// is { id, enabled, type, intensity, geomAngleDeg, zoomAmount, glitchIntensity,
// blurRadiusPx, displacementAmount, displacementScale, pixelateMaxBlockPx,
// glitchBlockPx, effectSeed, keys: [{ pos, value, interp, bez?, elastic? }] }; `keys` are
// the Intensity keys (pos = timeline ticks, value 0..1).
JsonApi::Value Timeline_GetMasterFx(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    return opaqueJsonToValue(env, masterFxToJson(g_timeline->getMasterFx()));
}

// timeline_setMasterFx(list: MasterFx[]) -> MasterFx[] (post-state)
// Replaces the whole channel in one undo step. An entry without an id is a new
// effect and gets one. `type` must be one of pixelate, glitch, blurThrough,
// displacement, zoom, outThenIn; a missing setting takes its default and every
// value is held to its range. No-op = no undo entry.
JsonApi::Value Timeline_SetMasterFx(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const char* sig = "timeline_setMasterFx(list: { type, id?, enabled?, intensity?, keys?, ...settings }[])";
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env, sig).ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const nlohmann::json arr = valueToJson(info[0]);
    std::vector<MasterFx> list = masterFxFromJson(arr);
    if (list.size() != arr.size()) {
        JsonApi::TypeError::New(env, std::string(sig)
            + ": every entry needs a type of pixelate, glitch, blurThrough, displacement, zoom or outThenIn")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.setMasterFx");
    auto cmd = std::make_unique<SetMasterFxCommand>(std::move(list), *g_timeline);
    const bool changed = cmd->changesAnything();
    if (changed) {
        g_undoManager->execute(std::move(cmd), *g_timeline);
        g_previewDirty = true;
    }
    log.done(changed ? "changed" : "(unchanged)");
    return opaqueJsonToValue(env, masterFxToJson(g_timeline->getMasterFx()));
}

// timeline_setMotionBlur({ enabled?: boolean, shutterAngle?: number }) -> object
// A render preference like declickMs, so it bypasses UndoManager. Fields left
// out keep their current value. Written under syncEventsMutex, the lock the
// video tick holds around collectRequests, so a frame never sees half of it.
// Returns the stored (sanitized) settings.
JsonApi::Value Timeline_SetMotionBlur(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_setMotionBlur(settings: { enabled?: boolean, shutterAngle?: number })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    JsonApi::Object o = info[0].As<JsonApi::Object>();
    MotionBlurSettings stored;
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        const MotionBlurSettings before = g_timeline->getMotionBlur();
        MotionBlurSettings m = before;
        if (o.Has("enabled") && o.Get("enabled").IsBoolean())
            m.enabled = o.Get("enabled").As<JsonApi::Boolean>().Value();
        if (o.Has("shutterAngle") && o.Get("shutterAngle").IsNumber())
            m.shutterAngleDeg = o.Get("shutterAngle").As<JsonApi::Number>().FloatValue();
        g_timeline->setMotionBlur(m);
        stored = g_timeline->getMotionBlur();
        if (!(stored == before) && g_undoManager) g_undoManager->markDirty();
    }
    g_previewDirty = true;   // a paused preview re-renders with the new shutter
    std::fprintf(stderr, "[MotionBlur] project: %s, shutter %.0f deg\n",
                 stored.enabled ? "on" : "off", static_cast<double>(stored.shutterAngleDeg));
    return opaqueJsonToValue(env, motionBlurToJson(stored));
}

// timeline_setVideoFlipConfig(trackId, configObj)
// New v2 entry: accepts a full VideoFlipConfig object from the renderer.
void Timeline_SetVideoFlipConfig(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_setVideoFlipConfig(trackId: number, config: VideoFlipConfig)")
            .ThrowAsJavaScriptException();
        return;
    }
    int          trackId = info[0].As<JsonApi::Number>().Int32Value();
    JsonApi::Object obj     = info[1].As<JsonApi::Object>();

    VideoFlipConfig cfg;

    if (obj.Has("enabled") && obj.Get("enabled").IsBoolean())
        cfg.enabled = obj.Get("enabled").As<JsonApi::Boolean>().Value();
    if (obj.Has("startStateIndex") && obj.Get("startStateIndex").IsNumber())
        cfg.startStateIndex = obj.Get("startStateIndex").As<JsonApi::Number>().Int32Value();

    if (obj.Has("states") && obj.Get("states").IsArray()) {
        cfg.states.clear();
        auto arr = obj.Get("states").As<JsonApi::Array>();
        for (uint32_t i = 0; i < arr.Length(); ++i) {
            if (!arr.Get(i).IsObject()) continue;
            JsonApi::Object s = arr.Get(i).As<JsonApi::Object>();
            VideoFlipState st;
            if (s.Has("id") && s.Get("id").IsString())
                st.id = s.Get("id").As<JsonApi::String>().Utf8Value();
            if (s.Has("orientation") && s.Get("orientation").IsString())
                st.orientation = stringToOrientation(
                    s.Get("orientation").As<JsonApi::String>().Utf8Value());
            if (s.Has("label") && s.Get("label").IsString())
                st.label = s.Get("label").As<JsonApi::String>().Utf8Value();
            cfg.states.push_back(st);
        }
    }
    if (cfg.states.empty())
        cfg.states = { {"s0", Orientation::None, ""} };

    if (obj.Has("modifier") && obj.Get("modifier").IsObject()) {
        JsonApi::Object mod = obj.Get("modifier").As<JsonApi::Object>();
        if (mod.Has("type") && mod.Get("type").IsString())
            cfg.modifier.type = stringToVideoFlipModifierType(
                mod.Get("type").As<JsonApi::String>().Utf8Value());
        if (mod.Has("config") && mod.Get("config").IsObject()) {
            JsonApi::Object c = mod.Get("config").As<JsonApi::Object>();
            if (cfg.modifier.type == VideoFlipModifier::Type::SpecificPitches) {
                if (c.Has("pitches") && c.Get("pitches").IsArray()) {
                    cfg.modifier.pitches.clear();
                    auto pa = c.Get("pitches").As<JsonApi::Array>();
                    for (uint32_t i = 0; i < pa.Length(); ++i)
                        if (pa.Get(i).IsNumber())
                            cfg.modifier.pitches.push_back(
                                pa.Get(i).As<JsonApi::Number>().Int32Value());
                }
            } else if (cfg.modifier.type == VideoFlipModifier::Type::EveryNBeats) {
                if (c.Has("n") && c.Get("n").IsNumber())
                    cfg.modifier.n = c.Get("n").As<JsonApi::Number>().Int32Value();
                if (c.Has("subdivision") && c.Get("subdivision").IsString())
                    cfg.modifier.subdivision = stringToVideoFlipSubdivision(
                        c.Get("subdivision").As<JsonApi::String>().Utf8Value());
            }
        }
    }

    // Clamp startStateIndex after parsing.
    if (!cfg.states.empty()) {
        if (cfg.startStateIndex < 0) cfg.startStateIndex = 0;
        if (cfg.startStateIndex >= static_cast<int>(cfg.states.size()))
            cfg.startStateIndex = static_cast<int>(cfg.states.size()) - 1;
    }

    BridgeCallLog log("timeline.setVideoFlipConfig");
    g_undoManager->execute(
        std::make_unique<SetVideoFlipConfigCommand>(trackId, std::move(cfg), *g_timeline),
        *g_timeline);
    log.done();
}

// timeline_setVideoHoldLastFrame(trackId, hold)
void Timeline_SetVideoHoldLastFrame(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsBoolean()) {
        JsonApi::TypeError::New(env, "timeline_setVideoHoldLastFrame(trackId: number, hold: boolean)")
            .ThrowAsJavaScriptException();
        return;
    }
    int  trackId = info[0].As<JsonApi::Number>().Int32Value();
    bool hold    = info[1].As<JsonApi::Boolean>().Value();
    BridgeCallLog log("timeline.setVideoHoldLastFrame");
    g_undoManager->execute(
        std::make_unique<SetTrackVideoHoldLastFrameCommand>(trackId, hold, *g_timeline),
        *g_timeline);
    log.done();
}

// timeline_setVideoHoldBehavior(trackId, { smart?: boolean, keepPlaying?: boolean })
// Omitted keys keep the track's current value. One undo step.
void Timeline_SetVideoHoldBehavior(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_setVideoHoldBehavior(trackId: number, { smart?: boolean, keepPlaying?: boolean })")
            .ThrowAsJavaScriptException();
        return;
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const TrackInfo* t = g_timeline->getTrack(trackId);
    if (!t) {
        JsonApi::Error::New(env, "timeline_setVideoHoldBehavior: track not found").ThrowAsJavaScriptException();
        return;
    }
    const JsonApi::Object o = info[1].As<JsonApi::Object>();
    bool smart       = t->videoHoldSmart;
    bool keepPlaying = t->videoHoldKeepPlaying;
    if (o.Has("smart") && o.Get("smart").IsBoolean())
        smart = o.Get("smart").As<JsonApi::Boolean>().Value();
    if (o.Has("keepPlaying") && o.Get("keepPlaying").IsBoolean())
        keepPlaying = o.Get("keepPlaying").As<JsonApi::Boolean>().Value();
    BridgeCallLog log("timeline.setVideoHoldBehavior");
    g_undoManager->execute(
        std::make_unique<SetTrackVideoHoldBehaviorCommand>(trackId, smart, keepPlaying, *g_timeline),
        *g_timeline);
    log.done();
}

// timeline_setVideoHoldLastFrameThreshold(trackId, thresholdBeats)
// thresholdBeats < 0 (or non-finite) means "unlimited" — hold until the next
// clip, which is the pre-threshold behavior and the default for old projects.
void Timeline_SetVideoHoldLastFrameThreshold(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env,
            "timeline_setVideoHoldLastFrameThreshold(trackId: number, thresholdBeats: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    int    trackId        = info[0].As<JsonApi::Number>().Int32Value();
    double thresholdBeats = info[1].As<JsonApi::Number>().DoubleValue();
    BridgeCallLog log("timeline.setVideoHoldLastFrameThreshold");
    g_undoManager->execute(
        std::make_unique<SetTrackVideoHoldLastFrameThresholdCommand>(
            trackId, thresholdBeats, *g_timeline),
        *g_timeline);
    log.done();
}

// timeline_setTrackCornerRadius(trackId, value)
void Timeline_SetTrackCornerRadius(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_setTrackCornerRadius(trackId: number, value: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    int   trackId = info[0].As<JsonApi::Number>().Int32Value();
    float value   = info[1].As<JsonApi::Number>().FloatValue();
    BridgeCallLog log("timeline.setTrackCornerRadius");
    g_undoManager->execute(
        std::make_unique<SetTrackCornerRadiusCommand>(trackId, value, *g_timeline),
        *g_timeline);
    g_previewDirty = true;
    log.done();
}

static BounceSettings jsToBounceSettings(JsonApi::Object o) {
    BounceSettings b;
    if (o.Has("enabled")      && o.Get("enabled").IsBoolean())
        b.enabled       = o.Get("enabled").As<JsonApi::Boolean>().Value();
    if (o.Has("directionDeg") && o.Get("directionDeg").IsNumber())
        b.directionDeg  = o.Get("directionDeg").As<JsonApi::Number>().FloatValue();
    if (o.Has("distance")     && o.Get("distance").IsNumber())
        b.distance      = o.Get("distance").As<JsonApi::Number>().FloatValue();
    if (o.Has("durationMs")   && o.Get("durationMs").IsNumber())
        b.durationMs    = o.Get("durationMs").As<JsonApi::Number>().FloatValue();
    if (o.Has("squashAmount") && o.Get("squashAmount").IsNumber())
        b.squashAmount  = o.Get("squashAmount").As<JsonApi::Number>().FloatValue();
    if (o.Has("overshoot")    && o.Get("overshoot").IsNumber())
        b.overshoot     = o.Get("overshoot").As<JsonApi::Number>().FloatValue();
    if (o.Has("repeatCount")  && o.Get("repeatCount").IsNumber())
        b.repeatCount   = o.Get("repeatCount").As<JsonApi::Number>().Int32Value();
    if (o.Has("easingType")   && o.Get("easingType").IsNumber())
        b.easingType    = o.Get("easingType").As<JsonApi::Number>().Int32Value();
    return b;
}

// timeline_setTrackBounceSettings(trackId, bounceObj)
void Timeline_SetTrackBounceSettings(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setTrackBounceSettings(trackId: number, bounce: object)")
            .ThrowAsJavaScriptException();
        return;
    }
    int   trackId = info[0].As<JsonApi::Number>().Int32Value();
    BounceSettings settings = jsToBounceSettings(info[1].As<JsonApi::Object>());
    BridgeCallLog log("timeline.setTrackBounceSettings");
    g_undoManager->execute(
        std::make_unique<SetTrackBounceSettingsCommand>(trackId, settings, *g_timeline),
        *g_timeline);
    g_previewDirty = true;
    log.done();
}

static ZoomPanRotSettings jsToZoomPanRotSettings(JsonApi::Object o) {
    ZoomPanRotSettings z;
    auto getF = [&](const char* k, float& v) {
        if (o.Has(k) && o.Get(k).IsNumber()) v = o.Get(k).As<JsonApi::Number>().FloatValue();
    };
    auto getB = [&](const char* k, bool& v) {
        if (o.Has(k) && o.Get(k).IsBoolean()) v = o.Get(k).As<JsonApi::Boolean>().Value();
    };
    auto getI = [&](const char* k, int& v) {
        if (o.Has(k) && o.Get(k).IsNumber()) v = o.Get(k).As<JsonApi::Number>().Int32Value();
    };
    getB("enabled",        z.enabled);
    getF("startZoom",      z.startZoom);
    getF("targetZoom",     z.targetZoom);
    getF("startPanX",      z.startPanX);
    getF("startPanY",      z.startPanY);
    getF("targetPanX",     z.targetPanX);
    getF("targetPanY",     z.targetPanY);
    getF("startRotation",  z.startRotation);
    getF("targetRotation", z.targetRotation);
    getF("durationMs",     z.durationMs);
    getI("zoomEasing",     z.zoomEasing);
    getI("panEasing",      z.panEasing);
    getI("rotEasing",      z.rotEasing);
    getF("overshoot",      z.overshoot);
    {
        int lengthMode = static_cast<int>(z.lengthMode);
        getI("lengthMode", lengthMode);
        z.lengthMode = static_cast<ZoomPanRotSettings::LengthMode>(lengthMode);
    }
    getI("musicalDivision", z.musicalDivision);
    getF("notePercentage",  z.notePercentage);
    {
        int onEndMode = static_cast<int>(z.onEndMode);
        getI("onEndMode", onEndMode);
        z.onEndMode = static_cast<ZoomPanRotSettings::OnEndMode>(onEndMode);
    }
    {
        int retriggerMode = static_cast<int>(z.retriggerMode);
        getI("retriggerMode", retriggerMode);
        z.retriggerMode = static_cast<ZoomPanRotSettings::RetriggerMode>(retriggerMode);
    }
    getF("retriggerCrossfadeMs", z.retriggerCrossfadeMs);
    if (o.Has("presetName") && o.Get("presetName").IsString())
        z.presetName = o.Get("presetName").As<JsonApi::String>().Utf8Value();
    // {enabled, shutterAngle}; absent = default (off). The track setter below
    // keeps the track's own value when the caller omits it.
    if (o.Has("motionBlur") && o.Get("motionBlur").IsObject())
        z.motionBlur = motionBlurFromJson(valueToJson(o.Get("motionBlur")));
    return z;
}

// timeline_setTrackZoomPanRotSettings(trackId, zprObj)
void Timeline_SetTrackZoomPanRotSettings(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setTrackZoomPanRotSettings(trackId: number, zpr: object)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    JsonApi::Object zprObj = info[1].As<JsonApi::Object>();
    ZoomPanRotSettings settings = jsToZoomPanRotSettings(zprObj);
    // Motion blur is a newer field than most callers (presets, older scalar
    // writers): one that does not send it must not switch the track's off.
    if (!zprObj.Has("motionBlur")) {
        if (const TrackInfo* t = g_timeline->getTrack(trackId))
            settings.motionBlur = t->zoomPanRot.motionBlur;
    }
    BridgeCallLog log("timeline.setTrackZoomPanRotSettings");
    g_undoManager->execute(
        std::make_unique<SetTrackZoomPanRotSettingsCommand>(trackId, settings, *g_timeline),
        *g_timeline);
    g_previewDirty = true;
    log.done();
}

// timeline_setTrackZprTracks(trackId, tracksObj)
// tracksObj is the zprTracksToJson shape: { panX, panY, zoomLog2, rotationDeg },
// each { constantValue, keys: [{ t, v, c:[p1x,p1y,p2x,p2y] }] }. This is the
// keyframe-editor authoring seam — unlike setTrackZoomPanRotSettings, it always
// writes the curves and always latches authored=true; there is no scalar
// fallback to protect here because the caller IS the keyframe editor.
void Timeline_SetTrackZprTracks(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setTrackZprTracks(trackId: number, tracks: object)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    nlohmann::json tj = valueToJson(info[1]);
    ZprTracks tracks = zprTracksFromJson(tj);
    BridgeCallLog log("timeline.setTrackZprTracks");
    g_undoManager->execute(
        std::make_unique<SetTrackZprTracksCommand>(trackId, tracks, *g_timeline),
        *g_timeline);
    g_previewDirty = true;
    log.done();
}

static PingPongSettings jsToPingPongSettings(JsonApi::Object o) {
    PingPongSettings p;
    auto getF = [&](const char* k, float& v) {
        if (o.Has(k) && o.Get(k).IsNumber()) v = o.Get(k).As<JsonApi::Number>().FloatValue();
    };
    auto getB = [&](const char* k, bool& v) {
        if (o.Has(k) && o.Get(k).IsBoolean()) v = o.Get(k).As<JsonApi::Boolean>().Value();
    };
    auto getI = [&](const char* k, int& v) {
        if (o.Has(k) && o.Get(k).IsNumber()) v = o.Get(k).As<JsonApi::Number>().Int32Value();
    };
    getB("enabled",         p.enabled);
    getF("regionStartPct",  p.regionStartPct);
    getF("regionEndPct",    p.regionEndPct);
    getI("crossfadeFrames", p.crossfadeFrames);
    getF("reverseSpeed",    p.reverseSpeed);
    getI("maxLoops",        p.maxLoops);
    return p;
}

// timeline_setTrackPingPongSettings(trackId, ppObj)
void Timeline_SetTrackPingPongSettings(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setTrackPingPongSettings(trackId: number, pp: object)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    PingPongSettings settings = jsToPingPongSettings(info[1].As<JsonApi::Object>());
    BridgeCallLog log("timeline.setTrackPingPongSettings");
    g_undoManager->execute(
        std::make_unique<SetTrackPingPongSettingsCommand>(trackId, settings, *g_timeline),
        *g_timeline);
    g_previewDirty = true;
    log.done();
}

static SlideTVSettings jsToSlideTVSettings(JsonApi::Object o) {
    SlideTVSettings t;
    auto getF = [&](const char* k, float& v) {
        if (o.Has(k) && o.Get(k).IsNumber()) v = o.Get(k).As<JsonApi::Number>().FloatValue();
    };
    getF("intensity",  t.intensity);
    getF("rollSpeed",  t.rollSpeed);
    getF("scanlines",  t.scanlines);
    getF("chroma",     t.chroma);
    getF("noise",      t.noise);
    getF("jitter",     t.jitter);
    getF("colorBleed", t.colorBleed);
    return t;
}

static SlideNoteEffectSettings jsToSlideNoteEffectSettings(JsonApi::Object o) {
    SlideNoteEffectSettings s;
    if (o.Has("type") && o.Get("type").IsNumber()) {
        int t = o.Get("type").As<JsonApi::Number>().Int32Value();
        if (t < 0) t = 0;
        if (t > 3) t = 3;
        s.type = static_cast<SlideNoteEffectSettings::EffectType>(t);
    }
    if (o.Has("durationMode") && o.Get("durationMode").IsNumber()) {
        int d = o.Get("durationMode").As<JsonApi::Number>().Int32Value();
        if (d < 0) d = 0;
        if (d > 1) d = 1;
        s.durationMode = static_cast<SlideNoteEffectSettings::DurationMode>(d);
    }
    if (o.Has("fixedDurationMs") && o.Get("fixedDurationMs").IsNumber())
        s.fixedDurationMs = o.Get("fixedDurationMs").As<JsonApi::Number>().FloatValue();

    // Visual return policy (added with the configurable-return system).
    if (o.Has("returnStyle") && o.Get("returnStyle").IsNumber()) {
        int r = o.Get("returnStyle").As<JsonApi::Number>().Int32Value();
        if (r < 0) r = 0; if (r > 1) r = 1;
        s.returnStyle = static_cast<SlideNoteEffectSettings::ReturnStyle>(r);
    }
    if (o.Has("returnTrigger") && o.Get("returnTrigger").IsNumber()) {
        int r = o.Get("returnTrigger").As<JsonApi::Number>().Int32Value();
        if (r < 0) r = 0; if (r > 1) r = 1;
        s.returnTrigger = static_cast<SlideNoteEffectSettings::ReturnTrigger>(r);
    }
    if (o.Has("returnDurationMs") && o.Get("returnDurationMs").IsNumber())
        s.returnDurationMs = o.Get("returnDurationMs").As<JsonApi::Number>().FloatValue();

    // New nested shape — reuse the existing Visual FX converters.
    if (o.Has("bounce") && o.Get("bounce").IsObject()) {
        s.bounce = jsToBounceSettings(o.Get("bounce").As<JsonApi::Object>());
    } else {
        // Legacy migration: flat slideBounce* keys
        if (o.Has("slideBounceDistance") && o.Get("slideBounceDistance").IsNumber())
            s.bounce.distance = o.Get("slideBounceDistance").As<JsonApi::Number>().FloatValue();
        if (o.Has("slideBounceDirDeg") && o.Get("slideBounceDirDeg").IsNumber())
            s.bounce.directionDeg = o.Get("slideBounceDirDeg").As<JsonApi::Number>().FloatValue();
    }

    if (o.Has("zoomPanRot") && o.Get("zoomPanRot").IsObject()) {
        JsonApi::Object zo = o.Get("zoomPanRot").As<JsonApi::Object>();
        s.zoomPanRot = jsToZoomPanRotSettings(zo);
        // Keyframe curves, when the slide's own ZPR editor sent them. Unlike
        // the track-level path there is no separate tracks RPC here: the slide
        // config is written whole, so the curves ride along with it.
        //
        // authored is DERIVED, not taken on trust — exactly the rule
        // loadOrMigrateZprTracks uses. A payload whose curves are just what
        // the scalars would produce stays non-authored, so scalar edits keep
        // working; only genuinely hand-authored keyframes latch the flag and
        // become un-flattenable.
        if (zo.Has("tracks") && zo.Get("tracks").IsObject()) {
            ZprTracks incoming = zprTracksFromJson(valueToJson(zo.Get("tracks")));
            const bool anyKeys =
                !incoming.panX.keys.empty() || !incoming.panY.keys.empty()
                || !incoming.zoomLog2.keys.empty() || !incoming.rotationDeg.keys.empty();
            if (anyKeys) {
                ZprTracks derived;
                buildZprTracks(derived, s.zoomPanRot);
                incoming.authored = !zprTracksEquivalent(incoming, derived);
                s.zoomPanRot.tracks = std::move(incoming);
            }
        }
    } else {
        // Legacy migration: literal value preserved, semantics shift from
        // delta to absolute. Default-valued projects behave identically.
        s.zoomPanRot.startZoom     = 1.0f;
        s.zoomPanRot.startPanX     = 0.0f;
        s.zoomPanRot.startPanY     = 0.0f;
        s.zoomPanRot.startRotation = 0.0f;
        if (o.Has("slideZoomDelta") && o.Get("slideZoomDelta").IsNumber())
            s.zoomPanRot.targetZoom = o.Get("slideZoomDelta").As<JsonApi::Number>().FloatValue();
        if (o.Has("slidePanXDelta") && o.Get("slidePanXDelta").IsNumber())
            s.zoomPanRot.targetPanX = o.Get("slidePanXDelta").As<JsonApi::Number>().FloatValue();
        if (o.Has("slidePanYDelta") && o.Get("slidePanYDelta").IsNumber())
            s.zoomPanRot.targetPanY = o.Get("slidePanYDelta").As<JsonApi::Number>().FloatValue();
        if (o.Has("slideRotationDelta") && o.Get("slideRotationDelta").IsNumber())
            s.zoomPanRot.targetRotation = o.Get("slideRotationDelta").As<JsonApi::Number>().FloatValue();
    }

    if (o.Has("tv") && o.Get("tv").IsObject()) {
        s.tv = jsToSlideTVSettings(o.Get("tv").As<JsonApi::Object>());
    } else if (o.Has("slideTVIntensity") && o.Get("slideTVIntensity").IsNumber()) {
        s.tv.intensity = o.Get("slideTVIntensity").As<JsonApi::Number>().FloatValue();
    }
    return s;
}

static NoteFadeSettings jsToNoteFadeSettings(JsonApi::Object o) {
    NoteFadeSettings s;
    if (o.Has("enabled") && o.Get("enabled").IsBoolean())
        s.enabled = o.Get("enabled").As<JsonApi::Boolean>().Value();

    // Every side field is optional and falls back to the struct default, so the
    // UI can send a partial patch merged onto what it already read back without
    // the engine reinterpreting an absent key as zero.
    auto readSide = [](JsonApi::Object so, NoteFadeSettings::Side& side) {
        if (so.Has("mode") && so.Get("mode").IsNumber()) {
            int m = so.Get("mode").As<JsonApi::Number>().Int32Value();
            if (m < 0) m = 0;
            if (m > 2) m = 2;
            side.mode = static_cast<NoteFadeSettings::LengthMode>(m);
        }
        if (so.Has("percent") && so.Get("percent").IsNumber())
            side.percent = so.Get("percent").As<JsonApi::Number>().FloatValue();
        if (so.Has("divisionDenominator") && so.Get("divisionDenominator").IsNumber())
            side.divisionDenominator = so.Get("divisionDenominator").As<JsonApi::Number>().Int32Value();
        if (so.Has("ms") && so.Get("ms").IsNumber())
            side.ms = so.Get("ms").As<JsonApi::Number>().FloatValue();
        if (so.Has("curve") && so.Get("curve").IsNumber()) {
            int c = so.Get("curve").As<JsonApi::Number>().Int32Value();
            if (c < 0) c = 0;
            if (c > 3) c = 3;
            side.curve = static_cast<NoteFadeSettings::Curve>(c);
        }
    };
    if (o.Has("fadeIn") && o.Get("fadeIn").IsObject())
        readSide(o.Get("fadeIn").As<JsonApi::Object>(), s.fadeIn);
    if (o.Has("fadeOut") && o.Get("fadeOut").IsObject())
        readSide(o.Get("fadeOut").As<JsonApi::Object>(), s.fadeOut);
    return s;
}

// timeline_setTrackNoteFade(trackId, nObj)
//
// Pattern-track exclusive by CONVENTION, not by rejection: a Clip track that
// somehow receives one stores it and renders unchanged (FrameCollector gates on
// the track type). Refusing the call instead would make the setting impossible
// to preserve across a track-type change and would give the UI an error path it
// has no way to trigger.
void Timeline_SetTrackNoteFade(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setTrackNoteFade(trackId: number, n: object)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    NoteFadeSettings settings = jsToNoteFadeSettings(info[1].As<JsonApi::Object>());
    BridgeCallLog log("timeline.setTrackNoteFade");
    g_undoManager->execute(
        std::make_unique<SetTrackNoteFadeCommand>(trackId, settings, *g_timeline),
        *g_timeline);
    g_previewDirty = true;
    log.done();
}

// timeline_setTrackSlideNoteEffect(trackId, sObj)
void Timeline_SetTrackSlideNoteEffect(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setTrackSlideNoteEffect(trackId: number, s: object)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    SlideNoteEffectSettings settings = jsToSlideNoteEffectSettings(info[1].As<JsonApi::Object>());
    BridgeCallLog log("timeline.setTrackSlideNoteEffect");
    g_undoManager->execute(
        std::make_unique<SetTrackSlideNoteEffectCommand>(trackId, settings, *g_timeline),
        *g_timeline);
    g_previewDirty = true;
    log.done();
}

// ── Visual Effect Chain ───────────────────────────────────────────────────────

// Helper: serialise chain → JsonApi::Array (shared by trackToJs and Timeline_GetVisualEffectChain)
static JsonApi::Array visualChainToJs(JsonApi::Env env, const std::vector<VisualEffect>& chain)
{
    JsonApi::Array arr = JsonApi::Array::New(env, chain.size());
    for (size_t i = 0; i < chain.size(); ++i) {
        const VisualEffect& fx = chain[i];
        JsonApi::Object fxObj = JsonApi::Object::New(env);
        fxObj.Set("type",     JsonApi::Number::New(env, static_cast<int>(fx.type)));
        fxObj.Set("uid",      JsonApi::Number::New(env, fx.uid));
        fxObj.Set("bypassed", JsonApi::Boolean::New(env, fx.bypassed));
        JsonApi::Array paramsArr = JsonApi::Array::New(env, 16);
        for (int pi = 0; pi < 16; ++pi)
            paramsArr.Set(static_cast<uint32_t>(pi), JsonApi::Number::New(env, fx.params[pi]));
        fxObj.Set("params", paramsArr);
        arr.Set(static_cast<uint32_t>(i), fxObj);
    }
    return arr;
}

// timeline_addVisualEffect(trackId, effectType) → number (new effect index)
JsonApi::Value Timeline_AddVisualEffect(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_addVisualEffect(trackId: number, effectType: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int trackId    = info[0].As<JsonApi::Number>().Int32Value();
    int effectType = info[1].As<JsonApi::Number>().Int32Value();
    // Keep this upper bound in lockstep with VisualEffect::Type (TimelineTypes.h).
    // A stale bound here fails as a RangeError that the UI's optional-chaining
    // bridge swallows silently, so the effect just never appears.
    if (effectType < 0 || effectType > 8) {
        JsonApi::RangeError::New(env, "effectType must be 0-8").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.addVisualEffect");
    // Bug 1 fix: syncEventsMutex now also guards visualEffectChain
    // mutation, matching the pattern already used by grid-layout/
    // fullscreen-layer bridge functions in XlethSvcGrid.cpp (Timeline_SetGridLayout
    // et al.) — the video thread's FrameCollector copies this same track's
    // chain under the same lock every tick (see FrameCollector.cpp).
    auto* cmd = new AddVisualEffectCommand(trackId,
        static_cast<VisualEffect::Type>(effectType));
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(std::unique_ptr<Command>(cmd), *g_timeline);
    }
    g_previewDirty = true;
    int idx = cmd->getAddedIndex();
    log.done(std::to_string(idx));
    return JsonApi::Number::New(env, idx);
}

// timeline_removeVisualEffect(trackId, effectIndex)
void Timeline_RemoveVisualEffect(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_removeVisualEffect(trackId: number, effectIndex: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId     = info[0].As<JsonApi::Number>().Int32Value();
    int effectIndex = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.removeVisualEffect");
    {
        // Bug 1 fix: see Timeline_AddVisualEffect above.
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<RemoveVisualEffectCommand>(trackId, effectIndex, *g_timeline),
            *g_timeline);
    }
    g_previewDirty = true;
    log.done();
}

// timeline_reorderVisualEffect(trackId, fromIndex, toIndex)
void Timeline_ReorderVisualEffect(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_reorderVisualEffect(trackId, fromIndex, toIndex)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId   = info[0].As<JsonApi::Number>().Int32Value();
    int fromIndex = info[1].As<JsonApi::Number>().Int32Value();
    int toIndex   = info[2].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.reorderVisualEffect");
    {
        // Bug 1 fix: see Timeline_AddVisualEffect above.
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<ReorderVisualEffectCommand>(trackId, fromIndex, toIndex),
            *g_timeline);
    }
    g_previewDirty = true;
    log.done();
}

// timeline_setTrackVisualEffectChainOrder(trackId, newOrder[])
void Timeline_SetTrackVisualEffectChainOrder(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_setTrackVisualEffectChainOrder(trackId, newOrder[])")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    JsonApi::Array arr = info[1].As<JsonApi::Array>();
    std::vector<int> newOrder;
    newOrder.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        JsonApi::Value val = arr[i];
        if (!val.IsNumber()) {
            JsonApi::TypeError::New(env, "newOrder must be an array of numbers")
                .ThrowAsJavaScriptException();
            return;
        }
        newOrder.push_back(val.As<JsonApi::Number>().Int32Value());
    }
    BridgeCallLog log("timeline.setTrackVisualEffectChainOrder");
    {
        // Bug 1 fix: see Timeline_AddVisualEffect above.
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<SetTrackVfxChainOrderCommand>(trackId, newOrder, *g_timeline),
            *g_timeline);
    }
    g_previewDirty = true;
    log.done();
}

// timeline_setVisualEffectParam(trackId, effectIndex, paramIndex, value)
void Timeline_SetVisualEffectParam(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 4 || !info[0].IsNumber() || !info[1].IsNumber()
                          || !info[2].IsNumber() || !info[3].IsNumber()) {
        JsonApi::TypeError::New(env,
            "timeline_setVisualEffectParam(trackId, effectIndex, paramIndex, value)")
            .ThrowAsJavaScriptException();
        return;
    }
    int   trackId     = info[0].As<JsonApi::Number>().Int32Value();
    int   effectIndex = info[1].As<JsonApi::Number>().Int32Value();
    int   paramIndex  = info[2].As<JsonApi::Number>().Int32Value();
    float value       = info[3].As<JsonApi::Number>().FloatValue();
    BridgeCallLog log("timeline.setVisualEffectParam");
    {
        // Bug 1 fix: see Timeline_AddVisualEffect above.
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<SetVisualEffectParamCommand>(trackId, effectIndex,
                                                         paramIndex, value, *g_timeline),
            *g_timeline);
    }
    g_previewDirty = true;
    log.done();
}

// timeline_setVisualEffectBypassed(trackId, effectIndex, bypassed)
void Timeline_SetVisualEffectBypassed(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsBoolean()) {
        JsonApi::TypeError::New(env,
            "timeline_setVisualEffectBypassed(trackId, effectIndex, bypassed)")
            .ThrowAsJavaScriptException();
        return;
    }
    int  trackId     = info[0].As<JsonApi::Number>().Int32Value();
    int  effectIndex = info[1].As<JsonApi::Number>().Int32Value();
    bool bypassed    = info[2].As<JsonApi::Boolean>().Value();
    BridgeCallLog log("timeline.setVisualEffectBypassed");
    {
        // Bug 1 fix: see Timeline_AddVisualEffect above.
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<SetVisualEffectBypassedCommand>(trackId, effectIndex,
                                                            bypassed, *g_timeline),
            *g_timeline);
    }
    g_previewDirty = true;
    log.done();
}

// timeline_setVisualEffectChainPreviewMuted(trackId, muted)
// Preview-only whole-chain mute for the chroma-key eyedropper. Deliberately
// bypasses UndoManager (no undo entry) and Timeline's serialized chain state
// (no save/load effect, no export effect — see Timeline::
// setVisualEffectChainPreviewMuted and FrameCollector's applyPreviewEffectMute).
// Replaces the eyedropper's old per-effect setVisualEffectBypassed loop, which
// left an undoable mute/unmute pair in the stack for every effect on every pick.
void Timeline_SetVisualEffectChainPreviewMuted(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsBoolean()) {
        JsonApi::TypeError::New(env,
            "timeline_setVisualEffectChainPreviewMuted(trackId, muted)")
            .ThrowAsJavaScriptException();
        return;
    }
    int  trackId = info[0].As<JsonApi::Number>().Int32Value();
    bool muted   = info[1].As<JsonApi::Boolean>().Value();
    BridgeCallLog log("timeline.setVisualEffectChainPreviewMuted");
    {
        // Same locking discipline as every other visual-effect-chain mutator:
        // see Timeline_AddVisualEffect above and the FrameCollector.h note on
        // CellFrameRequest::visualChain — collectRequests reads chain state
        // (and now this flag) under this same lock in the preview tick loop.
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_timeline->setVisualEffectChainPreviewMuted(trackId, muted);
    }
    g_previewDirty = true;
    log.done();
}

// timeline_getVisualEffectChain(trackId) → array of {type, bypassed, params[]}
JsonApi::Value Timeline_GetVisualEffectChain(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_getVisualEffectChain(trackId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const auto* chain = g_timeline->getVisualEffectChain(trackId);
    if (!chain) return JsonApi::Array::New(env, 0);
    return visualChainToJs(env, *chain);
}
