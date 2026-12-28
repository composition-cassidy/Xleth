// XlethSvcTracks.cpp — Track, track folder, routing, send and sidechain RPC handlers.

#include "audio/TrackRouting.h"
#include "commands/LiveEditCommand.h"
#include "commands/TimelineCommands.h"
#include "commands/UndoManager.h"
#include "model/Timeline.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcHelpers.h"
#include "service/XlethSvcClips.h"
#include "service/XlethSvcModelJson.h"
#include "service/XlethSvcTracks.h"

using namespace xleth::svc;

// Used by the mixer and effect handlers ("Undo for mixer and effect edits") and the sends.
std::string mixOwnerName(int trackId)
{
    const TrackInfo* t = (trackId >= 0 && g_timeline) ? g_timeline->getTrack(trackId) : nullptr;
    return t ? t->name : std::string("Master");
}

// A fader, pan, width or send: one float, already written.
void recordMixValue(const std::string& key, const std::string& label, float before,
                           std::function<float()> read, std::function<void(const float&)> write)
{
    if (!g_undoManager || read() == before || g_undoManager->continuesLiveEdit(key)) return;
    g_undoManager->recordApplied(std::make_unique<LiveEditCommand<float>>(
        label, before, std::move(read), std::move(write)), key);
}

JsonApi::Value Timeline_GetTracks(const JsonApi::CallbackInfo& info)
{
    IPC_TIME_START;
    IPC_GAP_CHECK("timeline_getTracks");
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    auto tracks = g_timeline->getAllTracks();
    JsonApi::Array arr = JsonApi::Array::New(env, tracks.size());
    for (size_t i = 0; i < tracks.size(); ++i)
        arr.Set(static_cast<uint32_t>(i), trackToJs(env, *tracks[i]));
    IPC_TIME_END("timeline_getTracks");
    return arr;
}

JsonApi::Value Timeline_GetTrackLayout(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    return trackLayoutToJs(env, g_timeline->getTrackLayout());
}

// timeline_setTrackRoutes(trackId, { targetTrackId, sends: [{ targetTrackId, gain }] })
// — FL multi-wiring. Replaces the track's WHOLE audible destination set (primary
// output, -1 = Master, plus extra sends) in one undo step. Returns
// { ok: true, targetTrackId, sends } or { ok: false, reason }.
JsonApi::Value Timeline_SetTrackRoutes(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_setTrackRoutes(trackId: number, routes: { targetTrackId, sends })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int sourceTrackId = info[0].As<JsonApi::Number>().Int32Value();
    JsonApi::Object payload = info[1].As<JsonApi::Object>();
    BridgeCallLog log("timeline.setTrackRoutes");

    const int targetTrackId = payload.Has("targetTrackId") && payload.Get("targetTrackId").IsNumber()
        ? payload.Get("targetTrackId").As<JsonApi::Number>().Int32Value() : -1;
    std::vector<TrackSend> sends;
    if (payload.Has("sends") && payload.Get("sends").IsArray()) {
        JsonApi::Array arr = payload.Get("sends").As<JsonApi::Array>();
        for (uint32_t k = 0; k < arr.Length(); ++k) {
            if (!arr.Get(k).IsObject()) continue;
            JsonApi::Object e = arr.Get(k).As<JsonApi::Object>();
            TrackSend send;
            send.targetTrackId = e.Has("targetTrackId") && e.Get("targetTrackId").IsNumber()
                ? e.Get("targetTrackId").As<JsonApi::Number>().Int32Value() : -1;
            send.gain = e.Has("gain") && e.Get("gain").IsNumber()
                ? e.Get("gain").As<JsonApi::Number>().FloatValue() : 1.0f;
            sends.push_back(send);
        }
    }

    auto result = xleth::validateTrackRoutes(*g_timeline, sourceTrackId, targetTrackId, sends);
    JsonApi::Object ret = JsonApi::Object::New(env);
    if (!result.ok()) {
        ret.Set("ok",     JsonApi::Boolean::New(env, false));
        ret.Set("reason", JsonApi::String::New(env, result.reasonString()));
        log.done(std::string("rejected:") + result.reasonString());
        return ret;
    }

    g_undoManager->execute(
        std::make_unique<SetTrackRoutesCommand>(sourceTrackId, targetTrackId, sends, *g_timeline),
        *g_timeline);
    audioEngine->refreshLivePresentationLatency();

    const TrackInfo* t = g_timeline->getTrack(sourceTrackId);
    ret.Set("ok",            JsonApi::Boolean::New(env, true));
    ret.Set("targetTrackId", JsonApi::Number::New(env, targetTrackId));
    if (t) ret.Set("sends", trackSendsToJs(env, *t));
    log.done(std::to_string(sourceTrackId) + "->" + std::to_string(targetTrackId)
             + " +" + std::to_string(sends.size()) + " sends");
    return ret;
}

// timeline_setTrackSendGain(trackId, targetTrackId, gain) — live level of one
// existing send (knob drag). Not undo-tracked, like the fader. { ok } | { ok:false, reason }.
JsonApi::Value Timeline_SetTrackSendGain(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env,
            "timeline_setTrackSendGain(trackId: number, targetTrackId: number, gain: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int   sourceTrackId = info[0].As<JsonApi::Number>().Int32Value();
    const int   targetTrackId = info[1].As<JsonApi::Number>().Int32Value();
    const float gain          = info[2].As<JsonApi::Number>().FloatValue();
    // A live knob: applied and published per step, one undo entry per drag.
    auto read = [sourceTrackId, targetTrackId] {
        if (const TrackInfo* t = g_timeline->getTrack(sourceTrackId))
            for (const auto& send : t->sends)
                if (send.targetTrackId == targetTrackId) return send.gain;
        return 0.0f;
    };
    const float before = read();
    const auto result = g_timeline->setTrackSendGain(sourceTrackId, targetTrackId, gain);
    if (result.ok()) {
        publishLiveTimelineEdit();
        recordMixValue("send:" + std::to_string(sourceTrackId) + ":" + std::to_string(targetTrackId),
            "Send from " + mixOwnerName(sourceTrackId) + " to " + mixOwnerName(targetTrackId), before, read,
            [sourceTrackId, targetTrackId](const float& g) {
                g_timeline->setTrackSendGain(sourceTrackId, targetTrackId, g);   // the undo hook publishes
            });
    }
    JsonApi::Object ret = JsonApi::Object::New(env);
    ret.Set("ok", JsonApi::Boolean::New(env, result.ok()));
    if (!result.ok())
        ret.Set("reason", JsonApi::String::New(env, result.reasonString()));
    return ret;
}

// timeline_setTrackOutputRoute(trackId, targetTrackId) — undo-tracked route change.
// targetTrackId = -1 means Master (default). Returns { ok: bool, targetTrackId? }
// or { ok: false, reason: string }.
JsonApi::Value Timeline_SetTrackOutputRoute(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env,
            "timeline_setTrackOutputRoute(trackId: number, targetTrackId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int sourceTrackId  = info[0].As<JsonApi::Number>().Int32Value();
    int targetTrackId  = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.setTrackOutputRoute");

    auto result = xleth::validateTrackOutputRoute(*g_timeline, sourceTrackId, targetTrackId);

    JsonApi::Object ret = JsonApi::Object::New(env);
    if (!result.ok()) {
        ret.Set("ok",     JsonApi::Boolean::New(env, false));
        ret.Set("reason", JsonApi::String::New(env, result.reasonString()));
        log.done(std::string("rejected:") + result.reasonString());
        return ret;
    }

    g_undoManager->execute(
        std::make_unique<SetTrackOutputRouteCommand>(sourceTrackId, targetTrackId, *g_timeline),
        *g_timeline);

    ret.Set("ok",           JsonApi::Boolean::New(env, true));
    ret.Set("targetTrackId", JsonApi::Number::New(env, targetTrackId));
    log.done(std::to_string(sourceTrackId) + "->" + std::to_string(targetTrackId));
    return ret;
}

// timeline_getRouting() — returns an array of per-track routing entries:
//   { trackId, outputRoute: { targetTrackId }, sidechainRoutes: [ … ] }
// Each sidechain entry carries a stable `status` (ok | stale_target_track |
// stale_effect_instance | invalid) computed against live engine state — NEVER an
// APG node id. Read-only; the output-route shape is unchanged for backward compat
// with the Prompt 3 mixer store. Effect-instance resolution is best-effort: when
// the audio engine is not initialised it is skipped (status falls back to ok /
// stale_target_track), so stale routes are reported, never silently dropped.
JsonApi::Value Timeline_GetRouting(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    auto tracks = g_timeline->getAllTracks();
    JsonApi::Array arr = JsonApi::Array::New(env, tracks.size());
    for (size_t i = 0; i < tracks.size(); ++i) {
        const TrackInfo& t = *tracks[i];
        JsonApi::Object entry = JsonApi::Object::New(env);
        entry.Set("trackId", JsonApi::Number::New(env, t.id));
        JsonApi::Object route = JsonApi::Object::New(env);
        route.Set("targetTrackId", JsonApi::Number::New(env, t.outputRoute.targetTrackId));
        entry.Set("outputRoute", route);
        entry.Set("sends", trackSendsToJs(env, t));

        JsonApi::Array scArr = JsonApi::Array::New(env, t.sidechainRoutes.size());
        for (size_t k = 0; k < t.sidechainRoutes.size(); ++k) {
            const SidechainRoute& sc = t.sidechainRoutes[k];
            JsonApi::Object e = JsonApi::Object::New(env);
            e.Set("routeId",                JsonApi::String::New(env, sc.routeId));
            e.Set("sourceTrackId",          JsonApi::Number::New(env, t.id));
            e.Set("targetTrackId",          JsonApi::Number::New(env, sc.targetTrackId));
            e.Set("targetEffectInstanceId", JsonApi::String::New(env, sc.targetEffectInstanceId));
            e.Set("gain",                   JsonApi::Number::New(env, sc.gain));
            e.Set("preFader",               JsonApi::Boolean::New(env, sc.preFader));
            e.Set("enabled",                JsonApi::Boolean::New(env, sc.enabled));

            // Status: stale_target_track (track gone) > stale_effect_instance
            // (track present, effect missing) > unsupported (resolves but exposes
            // no sidechain input — e.g. a now-incapable VST after re-probe) >
            // invalid (structurally broken) > ok. Never crashes / never deletes.
            // A track-level route (empty effect id, FL "Sidechain to this
            // track") only needs its target track to exist.
            const char* status = "ok";
            if (!g_timeline->getTrack(sc.targetTrackId)) {
                status = "stale_target_track";
            } else if (sc.targetEffectInstanceId.empty()) {
                status = "ok";
            } else if (isInitialised()) {
                auto& mix = audioEngine->getMixEngine();
                int nodeId = mix.getEffectNodeIdForInstance(sc.targetTrackId,
                                                            sc.targetEffectInstanceId);
                if (nodeId < 0) status = "stale_effect_instance";
                else if (!mix.isEffectInstanceSidechainCapable(sc.targetTrackId,
                                                               sc.targetEffectInstanceId))
                    status = "unsupported";
            }
            e.Set("status", JsonApi::String::New(env, status));
            scArr.Set(static_cast<uint32_t>(k), e);
        }
        entry.Set("sidechainRoutes", scArr);
        arr.Set(static_cast<uint32_t>(i), entry);
    }
    return arr;
}

// ─── Sidechain route mutations (Prompt 4B) ────────────────────────────────────
// Build a resolver answering whether targetEffectInstanceId resolves on a target
// track via the Prompt 4A lookup. Returns an empty std::function when the audio
// engine is not initialised so the model-only validation path is used.
static xleth::SidechainEffectResolver makeSidechainEffectResolver()
{
    if (!isInitialised())
        return {};
    return [](int targetTrackId, const std::string& effectInstanceId) -> bool {
        return audioEngine->getMixEngine()
                   .getEffectNodeIdForInstance(targetTrackId, effectInstanceId) >= 0;
    };
}

// VST-SC.3: build a resolver answering whether a (resolvable) target effect
// instance is actually sidechain-capable — used after the existence resolver so
// an incapable target (stereo-only VST) is rejected with sidechain_unsupported
// instead of silently stored. Empty when the engine is not initialised (the
// capability check is then skipped, matching the existence resolver).
static xleth::SidechainCapabilityResolver makeSidechainCapabilityResolver()
{
    if (!isInitialised())
        return {};
    return [](int targetTrackId, const std::string& effectInstanceId) -> bool {
        return audioEngine->getMixEngine()
                   .isEffectInstanceSidechainCapable(targetTrackId, effectInstanceId);
    };
}

// timeline_addSidechainRoute(sourceTrackId, { targetTrackId, targetEffectInstanceId,
//   gain?, preFader?, enabled? }) → { ok:true, routeId } | { ok:false, reason }.
// routeId is generated here (never supplied by the renderer); undo-tracked.
JsonApi::Value Timeline_AddSidechainRoute(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_addSidechainRoute(sourceTrackId: number, route: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int sourceTrackId   = info[0].As<JsonApi::Number>().Int32Value();
    JsonApi::Object payload = info[1].As<JsonApi::Object>();
    BridgeCallLog log("timeline.addSidechainRoute");

    SidechainRoute route;
    route.routeId = juce::Uuid().toDashedString().toStdString();
    route.targetTrackId = payload.Has("targetTrackId") && payload.Get("targetTrackId").IsNumber()
        ? payload.Get("targetTrackId").As<JsonApi::Number>().Int32Value() : -1;
    route.targetEffectInstanceId =
        payload.Has("targetEffectInstanceId") && payload.Get("targetEffectInstanceId").IsString()
            ? payload.Get("targetEffectInstanceId").As<JsonApi::String>().Utf8Value() : std::string{};
    route.gain = payload.Has("gain") && payload.Get("gain").IsNumber()
        ? payload.Get("gain").As<JsonApi::Number>().FloatValue() : 1.0f;
    route.preFader = payload.Has("preFader") && payload.Get("preFader").IsBoolean()
        ? payload.Get("preFader").As<JsonApi::Boolean>().Value() : false;
    route.enabled = payload.Has("enabled") && payload.Get("enabled").IsBoolean()
        ? payload.Get("enabled").As<JsonApi::Boolean>().Value() : true;

    auto result = xleth::validateSidechainRoute(*g_timeline, sourceTrackId, route,
                                                makeSidechainEffectResolver(),
                                                makeSidechainCapabilityResolver());

    JsonApi::Object ret = JsonApi::Object::New(env);
    if (!result.ok()) {
        ret.Set("ok",     JsonApi::Boolean::New(env, false));
        ret.Set("reason", JsonApi::String::New(env, result.reasonString()));
        log.done(std::string("rejected:") + result.reasonString());
        return ret;
    }

    g_undoManager->execute(
        std::make_unique<AddSidechainRouteCommand>(sourceTrackId, route), *g_timeline);
    audioEngine->refreshLivePresentationLatency();

    ret.Set("ok",      JsonApi::Boolean::New(env, true));
    ret.Set("routeId", JsonApi::String::New(env, route.routeId));
    log.done(std::to_string(sourceTrackId) + "->" + std::to_string(route.targetTrackId)
             + " " + route.routeId);
    return ret;
}

// timeline_removeSidechainRoute(sourceTrackId, routeId) → { ok } | { ok:false, reason }.
JsonApi::Value Timeline_RemoveSidechainRoute(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString()) {
        JsonApi::TypeError::New(env,
            "timeline_removeSidechainRoute(sourceTrackId: number, routeId: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int         sourceTrackId = info[0].As<JsonApi::Number>().Int32Value();
    std::string routeId       = info[1].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("timeline.removeSidechainRoute");

    // Validate existence first so a no-op never creates an undo entry.
    JsonApi::Object ret = JsonApi::Object::New(env);
    const TrackInfo* t = g_timeline->getTrack(sourceTrackId);
    bool exists = false;
    if (t) {
        for (const auto& r : t->sidechainRoutes)
            if (r.routeId == routeId) { exists = true; break; }
    }
    if (!exists) {
        ret.Set("ok",     JsonApi::Boolean::New(env, false));
        ret.Set("reason", JsonApi::String::New(env, t ? "unknown_route" : "unknown_source_track"));
        log.done("rejected");
        return ret;
    }

    g_undoManager->execute(
        std::make_unique<RemoveSidechainRouteCommand>(sourceTrackId, routeId, *g_timeline),
        *g_timeline);
    audioEngine->refreshLivePresentationLatency();

    ret.Set("ok", JsonApi::Boolean::New(env, true));
    log.done(std::to_string(sourceTrackId) + " " + routeId);
    return ret;
}

// timeline_setSidechainRouteParams(sourceTrackId, routeId, { gain?, preFader?,
//   enabled? }) → { ok } | { ok:false, reason }. Target is immutable; only the
// mutable params change. Undo-tracked.
JsonApi::Value Timeline_SetSidechainRouteParams(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsString() || !info[2].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_setSidechainRouteParams(sourceTrackId: number, routeId: string, params: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int          sourceTrackId = info[0].As<JsonApi::Number>().Int32Value();
    std::string  routeId       = info[1].As<JsonApi::String>().Utf8Value();
    JsonApi::Object payload       = info[2].As<JsonApi::Object>();
    BridgeCallLog log("timeline.setSidechainRouteParams");

    // Seed params from the existing route so omitted keys are left unchanged.
    JsonApi::Object ret = JsonApi::Object::New(env);
    const TrackInfo* t = g_timeline->getTrack(sourceTrackId);
    const SidechainRoute* cur = nullptr;
    if (t) {
        for (const auto& r : t->sidechainRoutes)
            if (r.routeId == routeId) { cur = &r; break; }
    }
    if (!cur) {
        ret.Set("ok",     JsonApi::Boolean::New(env, false));
        ret.Set("reason", JsonApi::String::New(env, t ? "unknown_route" : "unknown_source_track"));
        log.done("rejected");
        return ret;
    }

    xleth::SidechainRouteParams params;
    params.gain = payload.Has("gain") && payload.Get("gain").IsNumber()
        ? payload.Get("gain").As<JsonApi::Number>().FloatValue() : cur->gain;
    params.preFader = payload.Has("preFader") && payload.Get("preFader").IsBoolean()
        ? payload.Get("preFader").As<JsonApi::Boolean>().Value() : cur->preFader;
    params.enabled = payload.Has("enabled") && payload.Get("enabled").IsBoolean()
        ? payload.Get("enabled").As<JsonApi::Boolean>().Value() : cur->enabled;

    if (!std::isfinite(params.gain)) {
        ret.Set("ok",     JsonApi::Boolean::New(env, false));
        ret.Set("reason", JsonApi::String::New(env, "invalid_gain"));
        log.done("rejected:invalid_gain");
        return ret;
    }

    g_undoManager->execute(
        std::make_unique<SetSidechainRouteParamsCommand>(sourceTrackId, routeId, params, *g_timeline),
        *g_timeline);
    audioEngine->refreshLivePresentationLatency();

    ret.Set("ok", JsonApi::Boolean::New(env, true));
    log.done(std::to_string(sourceTrackId) + " " + routeId);
    return ret;
}

// timeline_setTrackMuted(trackId, muted) — undo-tracked mute toggle
void Timeline_SetTrackMuted(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsBoolean()) {
        JsonApi::TypeError::New(env, "timeline_setTrackMuted(trackId: number, muted: boolean)")
            .ThrowAsJavaScriptException();
        return;
    }
    int  trackId = info[0].As<JsonApi::Number>().Int32Value();
    bool muted   = info[1].As<JsonApi::Boolean>().Value();
    BridgeCallLog log("timeline.setTrackMuted");

    g_undoManager->execute(
        std::make_unique<SetTrackMutedCommand>(trackId, muted, *g_timeline),
        *g_timeline);
    audioEngine->refreshLivePresentationLatency();
    // Grid compositor checks track mute live per tick, so no rebuild needed.
    log.done(std::to_string(trackId) + "=" + (muted ? "1" : "0"));
}

// timeline_setTrackVisualOnly(trackId, visualOnly) — undo-tracked visual-only toggle
void Timeline_SetTrackVisualOnly(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsBoolean()) {
        JsonApi::TypeError::New(env, "timeline_setTrackVisualOnly(trackId: number, visualOnly: boolean)")
            .ThrowAsJavaScriptException();
        return;
    }
    int  trackId    = info[0].As<JsonApi::Number>().Int32Value();
    bool visualOnly = info[1].As<JsonApi::Boolean>().Value();
    BridgeCallLog log("timeline.setTrackVisualOnly");

    g_undoManager->execute(
        std::make_unique<SetTrackVisualOnlyCommand>(trackId, visualOnly, *g_timeline),
        *g_timeline);
    audioEngine->refreshLivePresentationLatency();
    log.done(std::to_string(trackId) + "=" + (visualOnly ? "1" : "0"));
}

// timeline_setTrackVideoHidden(trackId, hidden) — undo-tracked: hide or show the track's
// picture, its audio untouched.
void Timeline_SetTrackVideoHidden(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsBoolean()) {
        JsonApi::TypeError::New(env, "timeline_setTrackVideoHidden(trackId: number, hidden: boolean)")
            .ThrowAsJavaScriptException();
        return;
    }
    int  trackId = info[0].As<JsonApi::Number>().Int32Value();
    bool hidden  = info[1].As<JsonApi::Boolean>().Value();
    BridgeCallLog log("timeline.setTrackVideoHidden");

    g_undoManager->execute(
        std::make_unique<SetTrackVideoHiddenCommand>(trackId, hidden, *g_timeline),
        *g_timeline);
    log.done(std::to_string(trackId) + "=" + (hidden ? "1" : "0"));
}

// timeline_setTrackSolo(trackId, solo) — undo-tracked solo toggle (audio only)
void Timeline_SetTrackSolo(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsBoolean()) {
        JsonApi::TypeError::New(env, "timeline_setTrackSolo(trackId: number, solo: boolean)")
            .ThrowAsJavaScriptException();
        return;
    }
    int  trackId = info[0].As<JsonApi::Number>().Int32Value();
    bool solo    = info[1].As<JsonApi::Boolean>().Value();
    BridgeCallLog log("timeline.setTrackSolo");

    g_undoManager->execute(
        std::make_unique<SetTrackSoloCommand>(trackId, solo, *g_timeline),
        *g_timeline);
    // Solo does not affect video — do NOT rebuild video events.
    audioEngine->refreshLivePresentationLatency();
    log.done(std::to_string(trackId) + "=" + (solo ? "1" : "0"));
}

// timeline_setTrackOrder(trackIds[]) - undo-tracked visible track order
JsonApi::Value Timeline_SetTrackOrder(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_setTrackOrder(trackIds: number[])")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    JsonApi::Array arr = info[0].As<JsonApi::Array>();
    std::vector<int> trackIds;
    trackIds.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        JsonApi::Value v = arr.Get(i);
        if (!v.IsNumber()) {
            JsonApi::TypeError::New(env, "timeline_setTrackOrder(trackIds: number[])")
                .ThrowAsJavaScriptException();
            return env.Undefined();
        }
        trackIds.push_back(v.As<JsonApi::Number>().Int32Value());
    }

    BridgeCallLog log("timeline.setTrackOrder");
    if (trackIds.size() != g_timeline->getAllTracks().size()) {
        log.done("rejected:count-mismatch");
        return JsonApi::Boolean::New(env, false);
    }

    std::unordered_set<int> seenTrackIds;
    for (int id : trackIds) {
        if (!g_timeline->getTrack(id)) {
            log.done("rejected:track-not-found");
            return JsonApi::Boolean::New(env, false);
        }
        if (!seenTrackIds.insert(id).second) {
            log.done("rejected:duplicate-track");
            return JsonApi::Boolean::New(env, false);
        }
    }

    g_undoManager->execute(
        std::make_unique<SetTrackOrderCommand>(trackIds, *g_timeline),
        *g_timeline);
    log.done("stored");
    return JsonApi::Boolean::New(env, true);
}

JsonApi::Value Timeline_SetTrackLayout(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    TrackLayout layout;
    if (info.Length() < 1 || !jsToTrackLayout(info[0], layout)) {
        JsonApi::TypeError::New(env, "timeline_setTrackLayout({ rootOrder, folders })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (!g_timeline->isTrackLayoutValid(layout))
        return JsonApi::Boolean::New(env, false);
    g_undoManager->execute(
        std::make_unique<SetTrackLayoutCommand>(std::move(layout), *g_timeline),
        *g_timeline);
    return JsonApi::Boolean::New(env, true);
}

JsonApi::Value Timeline_CreateTrackFolder(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_createTrackFolder({ name, trackIds?, rootIndex? })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    JsonApi::Object payload = info[0].As<JsonApi::Object>();
    if (!payload.Has("name") || !payload.Get("name").IsString())
        return JsonApi::Number::New(env, -1);
    std::string name = payload.Get("name").As<JsonApi::String>().Utf8Value();
    const auto first = name.find_first_not_of(" \t\r\n");
    const auto last = name.find_last_not_of(" \t\r\n");
    if (first == std::string::npos) return JsonApi::Number::New(env, -1);
    name = name.substr(first, last - first + 1);

    std::vector<int> trackIds;
    if (payload.Has("trackIds")) {
        if (!payload.Get("trackIds").IsArray()) return JsonApi::Number::New(env, -1);
        JsonApi::Array ids = payload.Get("trackIds").As<JsonApi::Array>();
        std::set<int> seen;
        for (uint32_t i = 0; i < ids.Length(); ++i) {
            if (!ids.Get(i).IsNumber()) return JsonApi::Number::New(env, -1);
            const int id = ids.Get(i).As<JsonApi::Number>().Int32Value();
            if (!g_timeline->getTrack(id) || !seen.insert(id).second)
                return JsonApi::Number::New(env, -1);
            trackIds.push_back(id);
        }
    }
    int rootIndex = static_cast<int>(g_timeline->getTrackLayout().rootOrder.size());
    if (payload.Has("rootIndex")) {
        if (!payload.Get("rootIndex").IsNumber()) return JsonApi::Number::New(env, -1);
        rootIndex = payload.Get("rootIndex").As<JsonApi::Number>().Int32Value();
    }
    auto command = std::make_unique<CreateTrackFolderCommand>(
        name, trackIds, rootIndex, *g_timeline);
    auto* commandPtr = command.get();
    g_undoManager->execute(std::move(command), *g_timeline);
    return JsonApi::Number::New(env, commandPtr->folderId());
}

JsonApi::Value Timeline_SetTrackFolderName(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString())
        return JsonApi::Boolean::New(env, false);
    const int folderId = info[0].As<JsonApi::Number>().Int32Value();
    std::string name = info[1].As<JsonApi::String>().Utf8Value();
    const auto first = name.find_first_not_of(" \t\r\n");
    const auto last = name.find_last_not_of(" \t\r\n");
    if (first == std::string::npos) return JsonApi::Boolean::New(env, false);
    name = name.substr(first, last - first + 1);
    bool exists = false;
    for (const auto& folder : g_timeline->getTrackLayout().folders)
        if (folder.id == folderId) exists = true;
    if (!exists) return JsonApi::Boolean::New(env, false);
    g_undoManager->execute(
        std::make_unique<RenameTrackFolderCommand>(folderId, name, *g_timeline),
        *g_timeline);
    return JsonApi::Boolean::New(env, true);
}

JsonApi::Value Timeline_SetTrackFolderCollapsed(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsBoolean())
        return JsonApi::Boolean::New(env, false);
    const int folderId = info[0].As<JsonApi::Number>().Int32Value();
    bool exists = false;
    for (const auto& folder : g_timeline->getTrackLayout().folders)
        if (folder.id == folderId) exists = true;
    if (!exists) return JsonApi::Boolean::New(env, false);
    g_undoManager->execute(std::make_unique<SetTrackFolderCollapsedCommand>(
        folderId, info[1].As<JsonApi::Boolean>().Value(), *g_timeline), *g_timeline);
    return JsonApi::Boolean::New(env, true);
}

JsonApi::Value Timeline_RemoveTrackFolder(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber())
        return JsonApi::Boolean::New(env, false);
    const int folderId = info[0].As<JsonApi::Number>().Int32Value();
    bool exists = false;
    for (const auto& folder : g_timeline->getTrackLayout().folders)
        if (folder.id == folderId) exists = true;
    if (!exists) return JsonApi::Boolean::New(env, false);
    g_undoManager->execute(
        std::make_unique<RemoveTrackFolderCommand>(folderId, *g_timeline),
        *g_timeline);
    return JsonApi::Boolean::New(env, true);
}

// timeline_setTrackName(trackId, name) — undo-tracked rename
void Timeline_SetTrackName(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString()) {
        JsonApi::TypeError::New(env, "timeline_setTrackName(trackId: number, name: string)")
            .ThrowAsJavaScriptException();
        return;
    }
    int         trackId = info[0].As<JsonApi::Number>().Int32Value();
    std::string name    = info[1].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("timeline.setTrackName");

    g_undoManager->execute(
        std::make_unique<SetTrackNameCommand>(trackId, name, *g_timeline),
        *g_timeline);
    log.done(std::to_string(trackId) + "=\"" + name + "\"");
}

// timeline_setTrackFxMode(trackId, mode) -> true on success, false for unknown track.
// Undo-tracked: FX ownership transfer is a timeline mutation like any other.
JsonApi::Value Timeline_SetTrackFxMode(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString()) {
        JsonApi::TypeError::New(env, "timeline_setTrackFxMode(trackId: number, mode: 'chain'|'graph')")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const std::string modeString = info[1].As<JsonApi::String>().Utf8Value();
    const TrackFxMode mode = stringToTrackFxMode(modeString);
    BridgeCallLog log("timeline.setTrackFxMode");

    const bool ok = g_timeline->getTrack(trackId) != nullptr;
    if (ok) {
        g_undoManager->execute(
            std::make_unique<SetTrackFxModeCommand>(trackId, mode, *g_timeline),
            *g_timeline);
    }
    // Envelope modulation is active only for graph-mode tracks, so switching mode
    // arms or disarms this track's envelopes. The UndoManager post-mutation hook
    // already refreshes on execute/undo/redo — no explicit call needed here.
    log.done(ok ? trackFxModeToString(mode) : "track-not-found");
    return JsonApi::Boolean::New(env, ok);
}

// timeline_setTrackGraphState(trackId, graphState, undoable?) -> true on success.
// Renderer owns graphState semantics; the engine stores this JSON opaquely.
//
// Undo-tracked by default: an FX Graph structural edit is a timeline mutation, and
// leaving it off the stack made a global Ctrl+Z revert whatever unrelated edit came
// before it. Pass undoable === false for writes that are not user edits — camera
// pan/zoom, and the load-time repair write-back — so they never become undo steps.
JsonApi::Value Timeline_SetTrackGraphState(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_setTrackGraphState(trackId: number, graphState: any, undoable?: boolean)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const nlohmann::json graphState = valueToJson(info[1]);
    const bool undoable = !(info.Length() >= 3 && info[2].IsBoolean()
                            && !info[2].As<JsonApi::Boolean>().Value());
    BridgeCallLog log("timeline.setTrackGraphState");

    bool ok = false;
    if (undoable) {
        ok = g_timeline->getTrack(trackId) != nullptr;
        if (ok) {
            g_undoManager->execute(
                std::make_unique<SetTrackGraphStateCommand>(trackId, graphState, *g_timeline),
                *g_timeline);
        }
    } else {
        ok = g_timeline->setTrackGraphState(trackId, graphState);
        // The engine still stores graphState opaquely — it is never interpreted here.
        // But the Envelope Controller's and LFO Modulator's DEFINITIONS live inside
        // it, so the engine-side snapshots have to be rebuilt whenever it changes.
        // On the undoable path the UndoManager post-mutation hook does this for
        // execute/undo/redo alike.
        if (ok && audioEngine) {
            audioEngine->getMixEngine().refreshEnvelopeDefinitions();
            audioEngine->getMixEngine().refreshLfoDefinitions();
        }
    }
    log.done(ok ? (undoable ? "stored" : "stored(no-undo)") : "track-not-found");
    return JsonApi::Boolean::New(env, ok);
}

// timeline_addTrack({ name, volume?, pan?, muted?, solo?, order? }) → id
JsonApi::Value Timeline_AddTrack(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_addTrack({ name, volume?, pan?, muted?, solo?, order? })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.addTrack");

    TrackInfo t = jsToTrack(info[0].As<JsonApi::Object>());
    g_undoManager->execute(std::make_unique<AddTrackCommand>(t), *g_timeline);
    syncMixerTrackSlots(false);

    // The newly added track always has the highest ID; getAllTracks() returns
    // visible timeline order, so compute the max explicitly.
    auto tracks = g_timeline->getAllTracks();
    int newId = -1;
    for (const auto* track : tracks) {
        if (track)
            newId = std::max(newId, track->id);
    }
    log.done(std::to_string(newId));
    return JsonApi::Number::New(env, newId);
}

// timeline_removeTrack(id, opts?) — cascades to clips on that track.
// opts (optional, STRICT): { keepOnScreenTick?: number >= 0 }. Motion view:
// the removed track's children detach in the SAME undo step, each keeping its
// on-screen pose at keepOnScreenTick (default 0). Unknown field, wrong type or
// a non-finite / negative tick throws.
void Timeline_RemoveTrack(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    const char* sig = "timeline_removeTrack(id: number, opts?: { keepOnScreenTick?: number })";
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, sig).ThrowAsJavaScriptException();
        return;
    }
    int id = info[0].As<JsonApi::Number>().Int32Value();
    double keepOnScreenTick = 0.0;
    if (info.Length() >= 2 && !info[1].IsUndefined() && !info[1].IsNull()) {
        if (!info[1].IsObject() || info[1].IsArray()) {
            JsonApi::TypeError::New(env, std::string(sig) + ": opts must be an object").ThrowAsJavaScriptException();
            return;
        }
        const nlohmann::json opts = valueToJson(info[1]);
        for (auto it = opts.begin(); it != opts.end(); ++it) {
            if (it.key() != "keepOnScreenTick") {
                JsonApi::TypeError::New(env, std::string(sig) + ": unknown field '" + it.key()
                    + "' (keepOnScreenTick)").ThrowAsJavaScriptException();
                return;
            }
        }
        if (opts.contains("keepOnScreenTick")) {
            const nlohmann::json& t = opts["keepOnScreenTick"];
            // Upper bound 2^53: the keep-on-screen solve casts the tick to int64.
            if (!t.is_number() || !std::isfinite(t.get<double>()) || t.get<double>() < 0.0
                || t.get<double>() > 9007199254740992.0) {
                JsonApi::TypeError::New(env, std::string(sig)
                    + ": keepOnScreenTick must be a finite number in [0, 2^53]").ThrowAsJavaScriptException();
                return;
            }
            keepOnScreenTick = t.get<double>();
        }
    }
    BridgeCallLog log("timeline.removeTrack");
    // Abandon any in-flight drag whose clip lives on the track going away (or
    // whose clip has already vanished). Sessions on other tracks are untouched.
    for (auto it = g_clipControlEdits.begin(); it != g_clipControlEdits.end(); ) {
        const Clip* editedClip = g_timeline->getClip(it->second.clipId);
        if (!editedClip || editedClip->trackId == id) {
            restoreClipControlEditSession(it->second);
            it = g_clipControlEdits.erase(it);
        } else {
            ++it;
        }
    }
    {
        // Cascades into grid slots / chorus / crash — hold syncEventsMutex
        // so the video thread sees a consistent GridLayout.
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(std::make_unique<RemoveTrackCommand>(id, *g_timeline, keepOnScreenTick),
                               *g_timeline);
    }
    // Close any open plugin editor windows for this track before tearing it down.
    if (audioEngine) audioEngine->getMixEngine().closePluginEditorsForTrack(id);
    // Release every sampler pair this track owned (no-op if it was a clip track).
    if (audioEngine) audioEngine->getMixEngine().unloadSamplersForTrack(id);
    syncMixerTrackSlots(false);
    log.done();
}

// timeline_setTrackColor(trackId, {
//     mode: 'auto' | 'paletteSlot' | 'custom',
//     slot?: 1..16,
//     customColor?: '#RRGGBB'
// })
//
// Pass 6D + 6F — UI-only metadata. Sanitization: unknown mode → Auto.
// PaletteSlot mode requires slot ∈ 1..16; Custom mode requires a valid
// #RRGGBB customColor. Otherwise the engine collapses to Auto with slot=0
// and trackColorCustom="" inside Timeline::setTrackColor. Undo-tracked.
void Timeline_SetTrackColor(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_setTrackColor(trackId: number, { mode: 'auto'|'paletteSlot'|'custom', slot?: 1..16, customColor?: '#RRGGBB' })")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    JsonApi::Object o = info[1].As<JsonApi::Object>();

    TrackColorMode mode = TrackColorMode::Auto;
    if (o.Has("mode") && o.Get("mode").IsString()) {
        mode = stringToTrackColorMode(o.Get("mode").As<JsonApi::String>().Utf8Value());
    }
    int slot = 0;
    if (o.Has("slot") && o.Get("slot").IsNumber()) {
        slot = o.Get("slot").As<JsonApi::Number>().Int32Value();
    }
    std::string customColor;
    if (o.Has("customColor") && o.Get("customColor").IsString()) {
        customColor = o.Get("customColor").As<JsonApi::String>().Utf8Value();
    }

    BridgeCallLog log("timeline.setTrackColor");
    g_undoManager->execute(
        std::make_unique<SetTrackColorCommand>(
            trackId, mode, slot, std::move(customColor), *g_timeline),
        *g_timeline);
    log.done();
}
