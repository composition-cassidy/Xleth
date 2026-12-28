// XlethSvcGrid.cpp — Grid layout, grid snapshot, cue and preview frame rate RPC handlers.

#include "commands/TimelineCommands.h"
#include "commands/UndoManager.h"
#include "model/Timeline.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcModelJson.h"
#include "service/XlethSvcProxy.h"
#include "service/XlethSvcGrid.h"

using namespace xleth::svc;

// ─── Grid Layout bridge functions ─────────────────────────────────────────────

// timeline_getGridLayout() → { columns, rows, slots, fullscreenLayers, previewFps, gapScale }
static JsonApi::Value createGridSnapshotBridge(const JsonApi::CallbackInfo& info,
                                                bool cloneActive,
                                                const char* signature)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsString()) {
        JsonApi::TypeError::New(env, signature).ThrowAsJavaScriptException();
        return env.Undefined();
    }
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    return JsonApi::String::New(env, g_timeline->createGridSnapshot(
        cloneActive, info[0].As<JsonApi::String>().Utf8Value()));
}

JsonApi::Value Timeline_CreateSnapshot(const JsonApi::CallbackInfo& info) {
    return createGridSnapshotBridge(info, false,
        "timeline_createSnapshot(name: string)");
}

JsonApi::Value Timeline_DuplicateSnapshot(const JsonApi::CallbackInfo& info) {
    return createGridSnapshotBridge(info, true,
        "timeline_duplicateSnapshot(name: string)");
}

JsonApi::Value Timeline_DeleteSnapshot(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsString()) {
        JsonApi::TypeError::New(env, "timeline_deleteSnapshot(id: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    return JsonApi::Boolean::New(env, g_timeline->deleteGridSnapshot(
        info[0].As<JsonApi::String>().Utf8Value()));
}

JsonApi::Value Timeline_RenameSnapshot(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsString() || !info[1].IsString()) {
        JsonApi::TypeError::New(env,
            "timeline_renameSnapshot(id: string, name: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    return JsonApi::Boolean::New(env, g_timeline->renameGridSnapshot(
        info[0].As<JsonApi::String>().Utf8Value(),
        info[1].As<JsonApi::String>().Utf8Value()));
}

JsonApi::Value Timeline_SetActiveSnapshot(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsString()) {
        JsonApi::TypeError::New(env, "timeline_setActiveSnapshot(id: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    return JsonApi::Boolean::New(env, g_timeline->setActiveGridSnapshot(
        info[0].As<JsonApi::String>().Utf8Value()));
}

JsonApi::Value Timeline_ListSnapshots(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    const auto& snapshots = g_timeline->getGridSnapshots();
    JsonApi::Array result = JsonApi::Array::New(env, snapshots.size());
    for (size_t i = 0; i < snapshots.size(); ++i) {
        JsonApi::Object item = JsonApi::Object::New(env);
        item.Set("id", JsonApi::String::New(env, snapshots[i].id));
        item.Set("name", JsonApi::String::New(env, snapshots[i].name));
        item.Set("active", JsonApi::Boolean::New(
            env, snapshots[i].id == g_timeline->getActiveSnapshotId()));
        // Which tracks this snapshot places, and how (additive; Landing UI).
        // The cue inspector offers a landing only for a track with a GRID slot
        // in the cue's snapshot, and "Where it was" only for a track the
        // outgoing snapshot places at all (a slot or a fullscreen layer).
        JsonApi::Array slotTracks = JsonApi::Array::New(env, snapshots[i].slots.size());
        for (size_t k = 0; k < snapshots[i].slots.size(); ++k) {
            slotTracks.Set(static_cast<uint32_t>(k), JsonApi::Number::New(
                env, static_cast<double>(snapshots[i].slots[k].trackId)));
        }
        item.Set("slotTrackIds", slotTracks);
        JsonApi::Array fullscreenTracks =
            JsonApi::Array::New(env, snapshots[i].fullscreenLayers.size());
        for (size_t k = 0; k < snapshots[i].fullscreenLayers.size(); ++k) {
            fullscreenTracks.Set(static_cast<uint32_t>(k), JsonApi::Number::New(
                env, static_cast<double>(snapshots[i].fullscreenLayers[k].trackId)));
        }
        item.Set("fullscreenTrackIds", fullscreenTracks);
        result.Set(static_cast<uint32_t>(i), item);
    }
    return result;
}

// ─── Grid Cue bridge functions ────────────────────────────────────────────────
// Time-based snapshot cues: a cue { tick, snapshotId } says "at absolute project
// tick `tick`, switch the grid arrangement to snapshot `snapshotId`". The engine
// (Timeline cue API + gridLayoutAt resolver) owns all logic — sorted insert,
// exact-tick replace, dangling-ref tolerance. These handlers are thin marshalling
// over that API and add NO validation of their own.

// Marshal the engine's ascending-ordered cue vector to a JS array of
// { tick: <integer ticks>, snapshotId: <string> }. tick uses the same
// double-encoded integer-tick convention as clip position/duration (see
// clipToJs / Timeline_MoveClip): a TickTime.ticks (int64) carried in a JS
// number. Exact integers are lossless up to 2^53, i.e. ~9.0e15 ticks
// (~9.4e12 quarter-notes @ 960 PPQ) — far above any realistic timeline.
static JsonApi::Value gridCuesToJs(JsonApi::Env env, const std::vector<GridCue>& cues) {
    const auto easingCurveToJs = [env](const SnapshotTransitionEasingCurve& curve) {
        JsonApi::Object result = JsonApi::Object::New(env);
        result.Set("x1", JsonApi::Number::New(env, curve.x1));
        result.Set("y1", JsonApi::Number::New(env, curve.y1));
        result.Set("x2", JsonApi::Number::New(env, curve.x2));
        result.Set("y2", JsonApi::Number::New(env, curve.y2));
        return result;
    };
    JsonApi::Array result = JsonApi::Array::New(env, cues.size());
    for (size_t i = 0; i < cues.size(); ++i) {
        JsonApi::Object item = JsonApi::Object::New(env);
        item.Set("tick",       JsonApi::Number::New(env, static_cast<double>(cues[i].tick.ticks)));
        item.Set("snapshotId", JsonApi::String::New(env, cues[i].snapshotId));
        // Boundary animation, always present in the JS shape (offsets in ticks,
        // matching the tick convention above). enabled=false = a hard cut.
        const SnapshotTransition& tr = cues[i].transition;
        JsonApi::Object trJs = JsonApi::Object::New(env);
        trJs.Set("enabled",          JsonApi::Boolean::New(env, tr.enabled));
        trJs.Set("startOffsetTicks", JsonApi::Number::New(env, static_cast<double>(tr.startOffsetTicks)));
        trJs.Set("endOffsetTicks",   JsonApi::Number::New(env, static_cast<double>(tr.endOffsetTicks)));
        trJs.Set("type",             JsonApi::String::New(env, snapshotTransitionTypeToString(tr.type)));
        trJs.Set("geomAngleDeg",     JsonApi::Number::New(env, static_cast<double>(tr.geomAngleDeg)));
        trJs.Set("edgeSoftness",     JsonApi::Number::New(env, static_cast<double>(tr.edgeSoftness)));
        trJs.Set("zoomAmount",       JsonApi::Number::New(env, static_cast<double>(tr.zoomAmount)));
        trJs.Set("dissolveGrainPx",  JsonApi::Number::New(env, static_cast<double>(tr.dissolveGrainPx)));
        trJs.Set("radialOriginX",    JsonApi::Number::New(env, static_cast<double>(tr.radialOriginX)));
        trJs.Set("radialOriginY",    JsonApi::Number::New(env, static_cast<double>(tr.radialOriginY)));
        trJs.Set("pixelateMaxBlockPx", JsonApi::Number::New(env, static_cast<double>(tr.pixelateMaxBlockPx)));
        trJs.Set("glitchIntensity",  JsonApi::Number::New(env, static_cast<double>(tr.glitchIntensity)));
        trJs.Set("glitchBlockPx",    JsonApi::Number::New(env, static_cast<double>(tr.glitchBlockPx)));
        trJs.Set("blurRadiusPx",     JsonApi::Number::New(env, static_cast<double>(tr.blurRadiusPx)));
        trJs.Set("displacementAmount", JsonApi::Number::New(env, static_cast<double>(tr.displacementAmount)));
        trJs.Set("displacementScale", JsonApi::Number::New(env, static_cast<double>(tr.displacementScale)));
        trJs.Set("effectSeed",       JsonApi::Number::New(env, static_cast<double>(tr.effectSeed)));
        JsonApi::Object easingJs = JsonApi::Object::New(env);
        easingJs.Set("startToPin", easingCurveToJs(tr.startToPinEasing));
        easingJs.Set("pinToEnd", easingCurveToJs(tr.pinToEndEasing));
        trJs.Set("easing", easingJs);
        item.Set("transition", trJs);
        // Landings (docs/XLETH_LANDING_SPEC.md): present ONLY when the cue has
        // some, so a cue without landings has exactly the shape it had before.
        // Lead-in in ticks, like every other tick in this object.
        const std::vector<TrackLanding>& landings = cues[i].landings;
        if (!landings.empty()) {
            JsonApi::Array landingsJs = JsonApi::Array::New(env, landings.size());
            for (size_t k = 0; k < landings.size(); ++k) {
                const TrackLanding& l = landings[k];
                JsonApi::Object lJs = JsonApi::Object::New(env);
                lJs.Set("trackId",      JsonApi::Number::New(env, static_cast<double>(l.trackId)));
                lJs.Set("leadInTicks",  JsonApi::Number::New(env, static_cast<double>(l.leadInTicks)));
                lJs.Set("from",         JsonApi::String::New(env, trackLandingFromToString(l.from)));
                lJs.Set("edgeAngleDeg", JsonApi::Number::New(env, static_cast<double>(l.edgeAngleDeg)));
                JsonApi::Object customJs = JsonApi::Object::New(env);
                customJs.Set("x", JsonApi::Number::New(env, static_cast<double>(l.customX)));
                customJs.Set("y", JsonApi::Number::New(env, static_cast<double>(l.customY)));
                customJs.Set("w", JsonApi::Number::New(env, static_cast<double>(l.customW)));
                customJs.Set("h", JsonApi::Number::New(env, static_cast<double>(l.customH)));
                lJs.Set("custom", customJs);
                lJs.Set("fromOpacity",  JsonApi::Number::New(env, static_cast<double>(l.fromOpacity)));
                lJs.Set("easing", easingCurveToJs(l.easing));
                landingsJs.Set(static_cast<uint32_t>(k), lJs);
            }
            item.Set("landings", landingsJs);
        }
        result.Set(static_cast<uint32_t>(i), item);
    }
    return result;
}

// timeline_addCue(tick: number, snapshotId: string) → GridCue[] (post-mutation)
// Engine does the sorted insert and, on an exact-tick collision, REPLACES the
// existing snapshotId (never a double-insert — the bridge does not pre-check).
// snapshotId is passed through verbatim: a reference to a non-existent snapshot
// is deliberately NOT rejected here (the resolver skips dangling cues at render
// time). Returns the resulting cue list so the renderer gets the new state in one
// round-trip (Timeline::addGridCue itself returns void; mirroring the read-style
// snapshot methods for a useful bridge return).
JsonApi::Value Timeline_AddCue(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString()) {
        JsonApi::TypeError::New(env, "timeline_addCue(tick: number, snapshotId: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    TickTime tick; tick.ticks = static_cast<int64_t>(info[0].As<JsonApi::Number>().DoubleValue());
    const std::string snapshotId = info[1].As<JsonApi::String>().Utf8Value();
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    g_timeline->addGridCue(tick, snapshotId);
    return gridCuesToJs(env, g_timeline->getGridCues());
}

// timeline_moveCue(oldTick: number, newTick: number) → bool
// Relocates the cue at oldTick to newTick. Engine returns false if no cue exists
// at oldTick; that bool is propagated unchanged (no throw on a missing cue).
JsonApi::Value Timeline_MoveCue(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_moveCue(oldTick: number, newTick: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    TickTime oldTick; oldTick.ticks = static_cast<int64_t>(info[0].As<JsonApi::Number>().DoubleValue());
    TickTime newTick; newTick.ticks = static_cast<int64_t>(info[1].As<JsonApi::Number>().DoubleValue());
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    return JsonApi::Boolean::New(env, g_timeline->moveGridCue(oldTick, newTick));
}

// timeline_removeCue(tick: number) → bool
// Deletes the cue at the exact tick. Engine returns false if none exists there;
// that bool is propagated unchanged (no throw on a missing cue).
JsonApi::Value Timeline_RemoveCue(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_removeCue(tick: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    TickTime tick; tick.ticks = static_cast<int64_t>(info[0].As<JsonApi::Number>().DoubleValue());
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    return JsonApi::Boolean::New(env, g_timeline->removeGridCue(tick));
}

// timeline_listCues() → GridCue[] in ascending tick order (as stored by the engine).
JsonApi::Value Timeline_ListCues(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    return gridCuesToJs(env, g_timeline->getGridCues());
}

// timeline_setCueTransition(tick: number, transition: object) → GridCue[] (post-mutation)
// Replaces the boundary animation on the cue at `tick`. The transition object is
// { enabled, startOffsetTicks, endOffsetTicks, type, geomAngleDeg,
//   edgeSoftness, zoomAmount, dissolveGrainPx, radialOriginX, radialOriginY,
//   pixelateMaxBlockPx, glitchIntensity, glitchBlockPx, blurRadiusPx,
//   displacementAmount, displacementScale, effectSeed,
//   easing: { startToPin: {x1,y1,x2,y2}, pinToEnd: {x1,y1,x2,y2} } };
// missing fields fall back to the SnapshotTransition defaults (a disabled/hard-cut
// transition). No-op in the engine if no cue exists at that exact tick. Returns the
// resulting cue list so the renderer refreshes in one round-trip (mirrors
// Timeline_AddCue). Offsets are in ticks (same convention as the cue tick itself).
JsonApi::Value Timeline_SetCueTransition(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setCueTransition(tick: number, transition: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    TickTime tick; tick.ticks = static_cast<int64_t>(info[0].As<JsonApi::Number>().DoubleValue());
    JsonApi::Object trJs = info[1].As<JsonApi::Object>();

    SnapshotTransition tr;  // defaults = disabled hard cut
    if (trJs.Has("enabled") && trJs.Get("enabled").IsBoolean())
        tr.enabled = trJs.Get("enabled").As<JsonApi::Boolean>().Value();
    if (trJs.Has("startOffsetTicks") && trJs.Get("startOffsetTicks").IsNumber()) {
        const double value = trJs.Get("startOffsetTicks").As<JsonApi::Number>().DoubleValue();
        if (std::isfinite(value)) {
            tr.startOffsetTicks = static_cast<int64_t>(
                std::clamp(value, -9007199254740991.0, 9007199254740991.0));
        }
    }
    if (trJs.Has("endOffsetTicks") && trJs.Get("endOffsetTicks").IsNumber()) {
        const double value = trJs.Get("endOffsetTicks").As<JsonApi::Number>().DoubleValue();
        if (std::isfinite(value)) {
            tr.endOffsetTicks = static_cast<int64_t>(
                std::clamp(value, -9007199254740991.0, 9007199254740991.0));
        }
    }
    if (trJs.Has("type") && trJs.Get("type").IsString())
        tr.type = stringToSnapshotTransitionType(trJs.Get("type").As<JsonApi::String>().Utf8Value());
    if (trJs.Has("geomAngleDeg") && trJs.Get("geomAngleDeg").IsNumber())
        tr.geomAngleDeg = static_cast<float>(trJs.Get("geomAngleDeg").As<JsonApi::Number>().DoubleValue());
    if (trJs.Has("edgeSoftness") && trJs.Get("edgeSoftness").IsNumber())
        tr.edgeSoftness = static_cast<float>(trJs.Get("edgeSoftness").As<JsonApi::Number>().DoubleValue());
    if (trJs.Has("zoomAmount") && trJs.Get("zoomAmount").IsNumber())
        tr.zoomAmount = static_cast<float>(trJs.Get("zoomAmount").As<JsonApi::Number>().DoubleValue());
    if (trJs.Has("dissolveGrainPx") && trJs.Get("dissolveGrainPx").IsNumber()) {
        const double value = trJs.Get("dissolveGrainPx").As<JsonApi::Number>().DoubleValue();
        if (std::isfinite(value)) {
            tr.dissolveGrainPx = static_cast<int>(std::lround(std::clamp(value, 1.0, 8.0)));
        }
    }
    const auto readFloat = [&trJs](const char* key, float& out) {
        if (!trJs.Has(key) || !trJs.Get(key).IsNumber()) return;
        const double value = trJs.Get(key).As<JsonApi::Number>().DoubleValue();
        if (std::isfinite(value)) out = static_cast<float>(value);
    };
    const auto readInt = [&trJs](const char* key, int& out, double minValue, double maxValue) {
        if (!trJs.Has(key) || !trJs.Get(key).IsNumber()) return;
        const double value = trJs.Get(key).As<JsonApi::Number>().DoubleValue();
        if (std::isfinite(value)) {
            out = static_cast<int>(std::lround(std::clamp(value, minValue, maxValue)));
        }
    };
    readFloat("radialOriginX", tr.radialOriginX);
    readFloat("radialOriginY", tr.radialOriginY);
    readInt("pixelateMaxBlockPx", tr.pixelateMaxBlockPx, 1.0, 128.0);
    readFloat("glitchIntensity", tr.glitchIntensity);
    readInt("glitchBlockPx", tr.glitchBlockPx, 4.0, 128.0);
    readFloat("blurRadiusPx", tr.blurRadiusPx);
    readFloat("displacementAmount", tr.displacementAmount);
    readFloat("displacementScale", tr.displacementScale);
    readInt("effectSeed", tr.effectSeed, 0.0, 65535.0);
    if (trJs.Has("easing") && trJs.Get("easing").IsObject()) {
        JsonApi::Object easingJs = trJs.Get("easing").As<JsonApi::Object>();
        const auto readCurve = [&easingJs](const char* key,
                                           SnapshotTransitionEasingCurve& out) {
            if (!easingJs.Has(key) || !easingJs.Get(key).IsObject()) return;
            JsonApi::Object curveJs = easingJs.Get(key).As<JsonApi::Object>();
            if (!curveJs.Has("x1") || !curveJs.Get("x1").IsNumber()
                || !curveJs.Has("y1") || !curveJs.Get("y1").IsNumber()
                || !curveJs.Has("x2") || !curveJs.Get("x2").IsNumber()
                || !curveJs.Has("y2") || !curveJs.Get("y2").IsNumber()) return;
            SnapshotTransitionEasingCurve parsed;
            parsed.x1 = static_cast<float>(curveJs.Get("x1").As<JsonApi::Number>().DoubleValue());
            parsed.y1 = static_cast<float>(curveJs.Get("y1").As<JsonApi::Number>().DoubleValue());
            parsed.x2 = static_cast<float>(curveJs.Get("x2").As<JsonApi::Number>().DoubleValue());
            parsed.y2 = static_cast<float>(curveJs.Get("y2").As<JsonApi::Number>().DoubleValue());
            parsed.normalize();
            out = parsed;
        };
        readCurve("startToPin", tr.startToPinEasing);
        readCurve("pinToEnd", tr.pinToEndEasing);
    }

    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    g_timeline->setCueTransition(tick, tr);
    return gridCuesToJs(env, g_timeline->getGridCues());
}

// timeline_setCueLandings(tick: number, landings: object[]) → GridCue[] (post-mutation)
// Replaces the landing list on the cue at `tick` (docs/XLETH_LANDING_SPEC.md).
// Each entry is
//   { trackId, leadInTicks, from, edgeAngleDeg, custom: {x,y,w,h}, fromOpacity,
//     easing: {x1,y1,x2,y2} }
// with `from` one of "edge" | "grow" | "whereItWas" | "custom" (anything else
// reads as "edge"). Like timeline_setCueTransition, parsing is lenient: a
// missing or wrong-typed field falls back to the TrackLanding default, and the
// engine then normalizes, de-duplicates by trackId (the later entry wins) and
// caps the list at TrackLanding::kMaxLandingsPerCue. An entry that is not an
// object, or has no trackId, is dropped. No-op in the engine if no cue exists at
// that exact tick. Not on the UndoManager, matching every other cue edit.
// Returns the resulting cue list so the renderer refreshes in one round-trip.
JsonApi::Value Timeline_SetCueLandings(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_setCueLandings(tick: number, landings: object[])")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    TickTime tick; tick.ticks = static_cast<int64_t>(info[0].As<JsonApi::Number>().DoubleValue());
    JsonApi::Array listJs = info[1].As<JsonApi::Array>();

    std::vector<TrackLanding> landings;
    landings.reserve(listJs.Length());
    for (uint32_t i = 0; i < listJs.Length(); ++i) {
        JsonApi::Value itemValue = listJs.Get(i);
        if (!itemValue.IsObject()) continue;
        JsonApi::Object item = itemValue.As<JsonApi::Object>();

        TrackLanding l;  // defaults: one beat, from the bottom edge, no fade, "Land"
        const auto readFloat = [](JsonApi::Object obj, const char* key, float& out) {
            if (!obj.Has(key) || !obj.Get(key).IsNumber()) return;
            const double value = obj.Get(key).As<JsonApi::Number>().DoubleValue();
            if (std::isfinite(value)) out = static_cast<float>(value);
        };
        if (item.Has("trackId") && item.Get("trackId").IsNumber()) {
            const double value = item.Get("trackId").As<JsonApi::Number>().DoubleValue();
            if (std::isfinite(value) && value >= 0.0 && value <= 2147483647.0)
                l.trackId = static_cast<int>(value);
        }
        if (item.Has("leadInTicks") && item.Get("leadInTicks").IsNumber()) {
            const double value = item.Get("leadInTicks").As<JsonApi::Number>().DoubleValue();
            if (std::isfinite(value)) {
                l.leadInTicks = static_cast<int64_t>(
                    std::clamp(value, -9007199254740991.0, 9007199254740991.0));
            }
        }
        if (item.Has("from") && item.Get("from").IsString())
            l.from = stringToTrackLandingFrom(item.Get("from").As<JsonApi::String>().Utf8Value());
        readFloat(item, "edgeAngleDeg", l.edgeAngleDeg);
        if (item.Has("custom") && item.Get("custom").IsObject()) {
            JsonApi::Object customJs = item.Get("custom").As<JsonApi::Object>();
            readFloat(customJs, "x", l.customX);
            readFloat(customJs, "y", l.customY);
            readFloat(customJs, "w", l.customW);
            readFloat(customJs, "h", l.customH);
        }
        readFloat(item, "fromOpacity", l.fromOpacity);
        if (item.Has("easing") && item.Get("easing").IsObject()) {
            JsonApi::Object easingJs = item.Get("easing").As<JsonApi::Object>();
            readFloat(easingJs, "x1", l.easing.x1);
            readFloat(easingJs, "y1", l.easing.y1);
            readFloat(easingJs, "x2", l.easing.x2);
            readFloat(easingJs, "y2", l.easing.y2);
        }
        landings.push_back(l);
    }

    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    g_timeline->setCueLandings(tick, landings);
    return gridCuesToJs(env, g_timeline->getGridCues());
}

// timeline_reflowCueLandings(tick: number, leadInTicks: number) → GridCue[] (post-mutation)
// Reflow: adds or replaces a "whereItWas" landing, with this lead-in, for every
// track whose canvas rect differs between the outgoing snapshot and this cue's
// snapshot. Tracks that are in the cue's snapshot but not in the outgoing one are
// left alone, and landings for other tracks are kept. No-op if no cue exists at
// that tick or its snapshot no longer resolves. Returns the resulting cue list.
JsonApi::Value Timeline_ReflowCueLandings(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_reflowCueLandings(tick: number, leadInTicks?: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    TickTime tick; tick.ticks = static_cast<int64_t>(info[0].As<JsonApi::Number>().DoubleValue());
    int64_t leadInTicks = TrackLanding::kDefaultLeadInTicks;
    if (info.Length() >= 2 && info[1].IsNumber()) {
        const double value = info[1].As<JsonApi::Number>().DoubleValue();
        if (std::isfinite(value)) {
            leadInTicks = static_cast<int64_t>(std::clamp(
                value, 0.0, static_cast<double>(TrackLanding::kMaxLeadInTicks)));
        }
    }

    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    g_timeline->reflowCueLandings(tick, leadInTicks);
    return gridCuesToJs(env, g_timeline->getGridCues());
}

// timeline_getDefaultSnapshot() → string (the default/"Base" snapshot id).
JsonApi::Value Timeline_GetDefaultSnapshot(const JsonApi::CallbackInfo& info) {
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    return JsonApi::String::New(env, g_timeline->getDefaultSnapshotId());
}

JsonApi::Value Timeline_GetGridLayout(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    return gridLayoutToJs(env, g_timeline->getGridLayout());
}

// timeline_setGridLayout(layout) — replaces entire grid layout, undo-tracked
void Timeline_SetGridLayout(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setGridLayout(layout: object)")
            .ThrowAsJavaScriptException();
        return;
    }
    BridgeCallLog log("timeline.setGridLayout");
    GridLayout layout = jsToGridLayout(info[0].As<JsonApi::Object>());
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<SetGridLayoutCommand>(std::move(layout), *g_timeline),
            *g_timeline);
    }
    log.done();
}

// timeline_assignTrackToGrid(trackId, gridX, gridY, spanX, spanY)
void Timeline_AssignTrackToGrid(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 5 || !info[0].IsNumber() || !info[1].IsNumber() ||
        !info[2].IsNumber() || !info[3].IsNumber() || !info[4].IsNumber()) {
        JsonApi::TypeError::New(env,
            "timeline_assignTrackToGrid(trackId, gridX, gridY, spanX, spanY)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    int gridX   = info[1].As<JsonApi::Number>().Int32Value();
    int gridY   = info[2].As<JsonApi::Number>().Int32Value();
    int spanX   = info[3].As<JsonApi::Number>().Int32Value();
    int spanY   = info[4].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.assignTrackToGrid");
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<AssignTrackToGridCommand>(trackId, gridX, gridY, spanX, spanY, *g_timeline),
            *g_timeline);
    }

    // Track is now on a normal grid cell (AssignTrackToGridCommand never
    // targets chorus/crash — those use SetChorusTrack / SetCrashOverlay).
    // Enqueue proxies for every unique region referenced by clips on this
    // track. maybeEnqueueRegionProxy is idempotent (skips regions that
    // already have a valid on-disk proxy), so no-op for unchanged regions.
    {
        std::unordered_set<int> seenRegions;
        for (const Clip* c : g_timeline->getAllClips()) {
            if (!c || c->trackId != trackId) continue;
            if (!seenRegions.insert(c->regionId).second) continue;
            maybeEnqueueRegionProxy(c->regionId, trackId);
        }
    }

    log.done(std::to_string(trackId));
}

// timeline_assignTrackToGridWithZOrder(trackId, gridX, gridY, spanX, spanY, zOrder)
// Atomic placement with explicit zOrder — used by drag-to-place so the new
// slot can land on top in a single undo step.
void Timeline_AssignTrackToGridWithZOrder(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 6 || !info[0].IsNumber() || !info[1].IsNumber() ||
        !info[2].IsNumber() || !info[3].IsNumber() || !info[4].IsNumber() ||
        !info[5].IsNumber()) {
        JsonApi::TypeError::New(env,
            "timeline_assignTrackToGridWithZOrder(trackId, gridX, gridY, spanX, spanY, zOrder)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    int gridX   = info[1].As<JsonApi::Number>().Int32Value();
    int gridY   = info[2].As<JsonApi::Number>().Int32Value();
    int spanX   = info[3].As<JsonApi::Number>().Int32Value();
    int spanY   = info[4].As<JsonApi::Number>().Int32Value();
    int zOrder  = info[5].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.assignTrackToGridWithZOrder");
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<AssignTrackToGridCommand>(trackId, gridX, gridY,
                                                       spanX, spanY, zOrder,
                                                       *g_timeline),
            *g_timeline);
    }

    // Mirror the proxy enqueue side effect from the standard assign path —
    // ensures clips on this track have on-disk proxies for the preview.
    {
        std::unordered_set<int> seenRegions;
        for (const Clip* c : g_timeline->getAllClips()) {
            if (!c || c->trackId != trackId) continue;
            if (!seenRegions.insert(c->regionId).second) continue;
            maybeEnqueueRegionProxy(c->regionId, trackId);
        }
    }

    log.done(std::to_string(trackId));
}

// timeline_removeTrackFromGrid(trackId)
void Timeline_RemoveTrackFromGrid(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_removeTrackFromGrid(trackId: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.removeTrackFromGrid");
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<RemoveTrackFromGridCommand>(trackId, *g_timeline),
            *g_timeline);
    }
    log.done(std::to_string(trackId));
}

// timeline_setFullscreenLayers(layers: Array<{trackId, placement, opacity}>)
// Atomically replaces the entire fullscreen layer stack.
void Timeline_SetFullscreenLayers(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env,
            "timeline_setFullscreenLayers(layers: Array<{trackId, placement, opacity}>)")
            .ThrowAsJavaScriptException();
        return;
    }

    JsonApi::Array arr = info[0].As<JsonApi::Array>();
    std::vector<FullscreenLayer> layers;
    layers.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        if (!arr.Get(i).IsObject()) continue;
        layers.push_back(jsToFullscreenLayer(arr.Get(i).As<JsonApi::Object>()));
    }
    // The current UI has no per-layer zOrder concept — its only ordering signal
    // is placement + array position. Derive canonical zOrders (behind<grid<front)
    // relative to the current grid so setFullscreenLayers stores a valid global
    // ordering; the command/undo then preserve those exact values verbatim. A
    // future interleaving UI will pass explicit zOrders and skip this.
    if (!jsFullscreenLayersHaveZOrder(arr))
        assignCanonicalFullscreenZOrders(layers, g_timeline->getGridLayout().slots);

    BridgeCallLog log("timeline.setFullscreenLayers");
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<SetFullscreenLayersCommand>(layers, *g_timeline),
            *g_timeline);
    }

    // Fullscreen layers always stream from the original — drop region proxies
    // for clips on every referenced track. Dedup by (trackId, regionId) so a
    // shared track or shared region isn't invalidated multiple times.
    std::unordered_set<int> referencedTracks;
    // A boxed (free) layer is cell-sized: it keeps its region proxies like a
    // grid cell did, so moving or arranging layers never churns them.
    for (const auto& fl : layers) {
        if (fl.trackId >= 0 && !fl.hasBox) referencedTracks.insert(fl.trackId);
    }
    if (!referencedTracks.empty()) {
        std::unordered_set<int> seenRegions;
        for (const Clip* c : g_timeline->getAllClips()) {
            if (!c || !referencedTracks.count(c->trackId)) continue;
            if (!seenRegions.insert(c->regionId).second) continue;
            invalidateRegionProxy(c->regionId);
        }
    }

    log.done("count=" + std::to_string(layers.size()));
}

// timeline_setPlacementZOrder(trackId, zOrder)
// Sets the single, globally-comparable compositing zOrder for a track's video
// placement — grid slot OR fullscreen layer — in one undo step. This is the
// engine entry point a future Video-tab reorder UI calls to slide a fullscreen
// layer between two grid cells (or reorder grid cells). Compositing order only;
// unrelated to timeline_setTrackOrder (audio/mixer arrangement).
void Timeline_SetPlacementZOrder(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_setPlacementZOrder(trackId: number, zOrder: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    int zOrder  = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.setPlacementZOrder");
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<SetPlacementZOrderCommand>(trackId, zOrder, *g_timeline),
            *g_timeline);
    }
    log.done(std::to_string(trackId) + " z=" + std::to_string(zOrder));
}

// timeline_setPreviewFps(fps)
void Timeline_SetPreviewFps(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_setPreviewFps(fps: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    int fps = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.setPreviewFps");
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<SetPreviewFpsCommand>(fps, *g_timeline),
            *g_timeline);
    }
    log.done(std::to_string(fps));
}
