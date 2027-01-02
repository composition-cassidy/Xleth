// XlethSvcClips.cpp — Clip RPC handlers and live clip control edits.

#include "commands/AddClipsBatchCommand.h"
#include "commands/ClipBatchCommands.h"
#include "commands/QuantizeClipsBatchCommand.h"
#include "commands/TimelineCommands.h"
#include "commands/UndoManager.h"
#include "model/ClipSourceAnchor.h"
#include "model/ClipSplit.h"
#include "model/Timeline.h"
#include "render/RenderClock.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcModelJson.h"
#include "service/XlethSvcProxy.h"
#include "service/XlethSvcClips.h"

using namespace xleth::svc;

// The drag preview writes the live model outside UndoManager, so it publishes
// the audio thread's timeline copy itself (see MixEngine::refreshTimelineSnapshot).
// While an export owns MixEngine the live model is not what it plays.
void publishLiveTimelineEdit(int onlyClipId)
{
    if (!audioEngine || g_mixOnExportTimeline) return;
    if (onlyClipId >= 0) audioEngine->getMixEngine().refreshTimelineSnapshotForClip(onlyClipId);
    else                 audioEngine->getMixEngine().refreshTimelineSnapshot();
}

// Roll one session's clip back to the values captured when it opened.
void restoreClipControlEditSession(const ClipControlEditSession& edit)
{
    if (!g_timeline) return;
    if (Clip* clip = g_timeline->getClipMutable(edit.clipId)) {
        clip->velocity = edit.initialVelocity;
        clip->pan = edit.initialPan;
        clip->fadeInPercent = edit.initialFadeInPercent;
        clip->fadeOutPercent = edit.initialFadeOutPercent;
        publishLiveTimelineEdit(edit.clipId);
    }
}

// Abandon EVERY in-flight session, restoring each clip. Used by the paths that
// invalidate the whole timeline underneath a drag (project load, undo/redo,
// clip removal), where no session can still be meaningful.
void restoreAndClearClipControlEdit()
{
    for (const auto& [sessionId, edit] : g_clipControlEdits)
        restoreClipControlEditSession(edit);
    g_clipControlEdits.clear();
}

// Abandon just the sessions targeting `clipId`. Keeps re-grabbing one clip
// mid-drag behaving exactly as it did when only one session could exist.
static void restoreAndClearClipControlEditsForClip(int clipId)
{
    for (auto it = g_clipControlEdits.begin(); it != g_clipControlEdits.end(); ) {
        if (it->second.clipId == clipId) {
            restoreClipControlEditSession(it->second);
            it = g_clipControlEdits.erase(it);
        } else {
            ++it;
        }
    }
}

JsonApi::Value Timeline_GetClips(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    auto clips = g_timeline->getAllClips();
    JsonApi::Array arr = JsonApi::Array::New(env, clips.size());
    for (size_t i = 0; i < clips.size(); ++i)
        arr.Set(static_cast<uint32_t>(i), clipToJs(env, *clips[i]));
    return arr;
}

JsonApi::Value Timeline_GetClipsOnTrack(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_getClipsOnTrack(trackId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    auto clips = g_timeline->getClipsOnTrack(trackId);
    JsonApi::Array arr = JsonApi::Array::New(env, clips.size());
    for (size_t i = 0; i < clips.size(); ++i)
        arr.Set(static_cast<uint32_t>(i), clipToJs(env, *clips[i]));
    return arr;
}

JsonApi::Value Timeline_GetClipsInRange(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_getClipsInRange(startBeat: number, endBeat: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    double startBeat = info[0].As<JsonApi::Number>().DoubleValue();
    double endBeat   = info[1].As<JsonApi::Number>().DoubleValue();

    auto clips = g_timeline->getClipsInRange(
        TickTime::fromBeats(startBeat),
        TickTime::fromBeats(endBeat));

    JsonApi::Array arr = JsonApi::Array::New(env, clips.size());
    for (size_t i = 0; i < clips.size(); ++i)
        arr.Set(static_cast<uint32_t>(i), clipToJs(env, *clips[i]));
    return arr;
}

// timeline_addClip({ trackId, regionId, positionTicks, durationTicks,
//                    regionOffsetTicks?, syllableIndex?, velocity?, pitchOffset?,
//                    pitchOffsetCents?, reversed?, stretchRatio?, stretchMethod?, formantPreserve?,
//                    fadeInPercent?, fadeOutPercent?, fadeInX1?, fadeInY1?, fadeInX2?, fadeInY2?,
//                    fadeOutX1?, fadeOutY1?, fadeOutX2?, fadeOutY2?,
//                    modulation? }) → id
JsonApi::Value Timeline_AddClip(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_addClip({ trackId, regionId, positionTicks, durationTicks, velocity? })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.addClip");

    JsonApi::Object o = info[0].As<JsonApi::Object>();
    Clip clip = jsToClip(o);

#ifdef XLETH_DEBUG
    // Per-field "present/defaulted" map — reveals whether a missing JS key
    // or a wrong type (IsNumber/IsBoolean guard failure) caused a default.
    auto presence = [&](const char* key) -> const char* {
        if (!o.Has(key))                    return "MISSING";
        auto v = o.Get(key);
        if (v.IsUndefined() || v.IsNull())  return "undef/null";
        if (v.IsNumber())                   return "number";
        if (v.IsBoolean())                  return "bool";
        return "OTHER-TYPE";
    };
    fprintf(stderr,
        "[XlethAddon_AddClip] presence: regionOffsetTicks=%s syllableIndex=%s "
        "pitchOffset=%s pitchOffsetCents=%s reversed=%s stretchRatio=%s "
        "stretchMethod=%s formantPreserve=%s velocity=%s "
        "fadeInPercent=%s fadeOutPercent=%s legacyFadeInTicks=%s legacyFadeOutTicks=%s "
        "fadeInX1=%s fadeInY1=%s fadeInX2=%s fadeInY2=%s "
        "fadeOutX1=%s fadeOutY1=%s fadeOutX2=%s fadeOutY2=%s\n",
        presence("regionOffsetTicks"), presence("syllableIndex"),
        presence("pitchOffset"),       presence("pitchOffsetCents"),
        presence("reversed"),          presence("stretchRatio"),
        presence("stretchMethod"),     presence("formantPreserve"),
        presence("velocity"),
        presence("fadeInPercent"),     presence("fadeOutPercent"),
        presence("fadeInTicks"),       presence("fadeOutTicks"),
        presence("fadeInX1"),          presence("fadeInY1"),
        presence("fadeInX2"),          presence("fadeInY2"),
        presence("fadeOutX1"),         presence("fadeOutY1"),
        presence("fadeOutX2"),         presence("fadeOutY2"));
    fprintf(stderr,
        "[XlethAddon_AddClip] received: trackId=%d regionId=%d pos=%lld dur=%lld "
        "pitchOffset=%d pitchCents=%d reversed=%d stretchRatio=%.3f "
        "stretchMethod=%d formantPreserve=%d velocity=%.3f "
        "fadeIn=%.2f fadeOut=%.2f bezierIn=[%.2f,%.2f,%.2f,%.2f] "
        "bezierOut=[%.2f,%.2f,%.2f,%.2f]\n",
        clip.trackId, clip.regionId,
        (long long)clip.position.ticks, (long long)clip.duration.ticks,
        clip.pitchOffset, clip.pitchOffsetCents,
        clip.reversed ? 1 : 0, clip.stretchRatio,
        (int)clip.stretchMethod, clip.formantPreserve ? 1 : 0, clip.velocity,
        clip.fadeInPercent, clip.fadeOutPercent,
        clip.fadeInX1, clip.fadeInY1, clip.fadeInX2, clip.fadeInY2,
        clip.fadeOutX1, clip.fadeOutY1, clip.fadeOutX2, clip.fadeOutY2);
    fflush(stderr);
#endif

    g_undoManager->execute(std::make_unique<AddClipCommand>(clip), *g_timeline);

    auto clips = g_timeline->getAllClips();
    int newId = clips.empty() ? -1 : clips.back()->id;

    if (audioEngine && newId >= 0)
        audioEngine->getMixEngine().invalidateClipCache(newId, "addClip");

    // Trigger on-demand region proxy generation if this clip is on a
    // non-Chorus / non-Crash cell. No-op when region already has a ready proxy.
    maybeEnqueueRegionProxy(clip.regionId, clip.trackId);

    log.done(std::to_string(newId));
    return JsonApi::Number::New(env, newId);
}

// timeline_addClipsBatch([{ ...same shape as timeline_addClip... }, ...]) → [id, ...]
// Inserts N clips as a single undoable command and a single RPC round trip.
// Field handling is shared with timeline_addClip via jsToClip(), so paste /
// duplicate keep stretch, pitch, fades and modulation intact.
JsonApi::Value Timeline_AddClipsBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_addClipsBatch(clips: Array)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.addClipsBatch");

    JsonApi::Array arr = info[0].As<JsonApi::Array>();
    std::vector<Clip> clips;
    clips.reserve(arr.Length());

    for (uint32_t i = 0; i < arr.Length(); i++) {
        if (!arr.Get(i).IsObject()) continue;
        clips.push_back(jsToClip(arr.Get(i).As<JsonApi::Object>()));
    }

    if (clips.empty()) {
        log.done("0");
        return JsonApi::Array::New(env, 0);
    }

    // Distinct regions touched — the proxy enqueue below is per-region, and a
    // paste routinely spans several. The old code only ever looked at clips[0].
    std::vector<std::pair<int,int>> regionTrackPairs;
    for (const auto& c : clips) {
        const std::pair<int,int> pr{c.regionId, c.trackId};
        if (std::find(regionTrackPairs.begin(), regionTrackPairs.end(), pr)
            == regionTrackPairs.end())
            regionTrackPairs.push_back(pr);
    }

    auto cmd = std::make_unique<AddClipsBatchCommand>(clips);
    AddClipsBatchCommand* cmdPtr = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);

    const auto& ids = cmdPtr->getAssignedIds();
    if (audioEngine)
        audioEngine->getMixEngine().invalidateClipCaches(ids, "addClipsBatch");
    for (const auto& pr : regionTrackPairs)
        maybeEnqueueRegionProxy(pr.first, pr.second);

    JsonApi::Array result = JsonApi::Array::New(env, ids.size());
    for (size_t i = 0; i < ids.size(); i++)
        result.Set(static_cast<uint32_t>(i), JsonApi::Number::New(env, ids[i]));

    log.done(std::to_string(ids.size()));
    return result;
}

// timeline_pasteClipsBatch({ removeClipIds: [id,...], clips: [ ...addClip shape... ] })
//   → { newIds: [id,...], removedCount }
// The atomic paste: overwrite + insert as ONE undoable operation and ONE round
// trip. Splitting it into removeClipsBatch + addClipsBatch left a single Ctrl+Z
// in the half-applied state between the two halves.
JsonApi::Value Timeline_PasteClipsBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_pasteClipsBatch({ removeClipIds?: number[], clips: Array })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.pasteClipsBatch");

    JsonApi::Object arg = info[0].As<JsonApi::Object>();

    std::vector<int> removeIds;
    if (arg.Has("removeClipIds") && arg.Get("removeClipIds").IsArray()) {
        JsonApi::Array r = arg.Get("removeClipIds").As<JsonApi::Array>();
        removeIds.reserve(r.Length());
        for (uint32_t i = 0; i < r.Length(); i++) {
            if (!r.Get(i).IsNumber()) continue;
            removeIds.push_back(r.Get(i).As<JsonApi::Number>().Int32Value());
        }
    }

    std::vector<Clip> clips;
    if (arg.Has("clips") && arg.Get("clips").IsArray()) {
        JsonApi::Array c = arg.Get("clips").As<JsonApi::Array>();
        clips.reserve(c.Length());
        for (uint32_t i = 0; i < c.Length(); i++) {
            if (!c.Get(i).IsObject()) continue;
            clips.push_back(jsToClip(c.Get(i).As<JsonApi::Object>()));
        }
    }

    JsonApi::Object result = JsonApi::Object::New(env);
    if (clips.empty() && removeIds.empty()) {
        result.Set("newIds", JsonApi::Array::New(env, 0));
        result.Set("removedCount", JsonApi::Number::New(env, 0));
        log.done("0");
        return result;
    }

    // Distinct region/track pairs — proxy generation is per region and a paste
    // routinely spans several.
    std::vector<std::pair<int,int>> regionTrackPairs;
    for (const auto& c : clips) {
        const std::pair<int,int> pr{c.regionId, c.trackId};
        if (std::find(regionTrackPairs.begin(), regionTrackPairs.end(), pr)
            == regionTrackPairs.end())
            regionTrackPairs.push_back(pr);
    }

    auto cmd = std::make_unique<ReplaceClipsBatchCommand>(
        std::move(removeIds), std::move(clips), *g_timeline);
    ReplaceClipsBatchCommand* cmdPtr = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);

    const auto& newIds = cmdPtr->getAssignedIds();
    if (audioEngine) {
        audioEngine->getMixEngine().invalidateClipCaches(
            cmdPtr->getRemovedIds(), "pasteClipsBatch/removed");
        audioEngine->getMixEngine().invalidateClipCaches(newIds, "pasteClipsBatch");
    }
    for (const auto& pr : regionTrackPairs)
        maybeEnqueueRegionProxy(pr.first, pr.second);

    result.Set("newIds", intVectorToJs(env, newIds));
    result.Set("removedCount",
               JsonApi::Number::New(env, static_cast<int>(cmdPtr->getRemovedIds().size())));
    // Post-state, so the renderer splices instead of refetching the project:
    // `clips` are the inserted clips as the engine now holds them (ids, and any
    // field the engine normalized on the way in), `removedIds` exactly what the
    // overwrite buried. newIds/removedCount stay for callers that only needed
    // the ids — they are derivable from these but cheap to keep.
    result.Set("clips", clipsByIdToJs(env, newIds));
    result.Set("removedIds", intVectorToJs(env, cmdPtr->getRemovedIds()));

    log.done(std::to_string(newIds.size()));
    return result;
}

// timeline_moveClipsBatch([{ clipId, trackId, positionTicks }, ...])
//   → Clip[]  (post-move state of every clip that resolved)
// Repositions N clips in one undoable command and one RPC round trip.
// Dragging a multi-clip selection used to fire one moveClip per clip, each a
// full renderer→main→worker round trip AND its own undo entry.
//
// The return used to be a bare count, which forced the renderer to follow every
// move with a full timeline_getClips() — the entire project's clips, 26 scalar
// fields plus a nested modulation object each, structured-cloned across two
// process hops and then rebuilt into fresh JS objects that invalidated every
// clips-keyed memo. Handing back the post-state of the touched clips (a bounded
// set the command already knows, MoveClipsBatchCommand::getMovedIds) removes
// that refetch entirely. Same rationale for removeClipsBatch/pasteClipsBatch
// below; the unbounded refetch survives only for undo/redo and project load.
JsonApi::Value Timeline_MoveClipsBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env,
            "timeline_moveClipsBatch(moves: Array<{clipId, trackId, positionTicks}>)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.moveClipsBatch");

    JsonApi::Array arr = info[0].As<JsonApi::Array>();
    std::vector<MoveClipsBatchCommand::Move> moves;
    moves.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); i++) {
        if (!arr.Get(i).IsObject()) continue;
        JsonApi::Object o = arr.Get(i).As<JsonApi::Object>();
        if (!o.Get("clipId").IsNumber() || !o.Get("trackId").IsNumber()
            || !o.Get("positionTicks").IsNumber()) continue;
        MoveClipsBatchCommand::Move m;
        m.clipId              = o.Get("clipId").As<JsonApi::Number>().Int32Value();
        m.newTrackId          = o.Get("trackId").As<JsonApi::Number>().Int32Value();
        m.newPosition.ticks   = static_cast<int64_t>(
            o.Get("positionTicks").As<JsonApi::Number>().DoubleValue());
        moves.push_back(m);
    }

    if (moves.empty()) { log.done("0"); return JsonApi::Array::New(env, 0); }

    auto cmd = std::make_unique<MoveClipsBatchCommand>(std::move(moves), *g_timeline);
    MoveClipsBatchCommand* cmdPtr = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);

    // A move leaves every CacheKey input untouched, so this resolves to a
    // no-op for each clip — it exists only so a move that DID cross a
    // region/rate boundary still re-points the cache correctly.
    const auto& ids = cmdPtr->getMovedIds();
    if (audioEngine)
        audioEngine->getMixEngine().invalidateClipCaches(ids, "moveClipsBatch");

    log.done(std::to_string(ids.size()));
    return clipsByIdToJs(env, ids);
}

// timeline_removeClipsBatch([id, ...]) → number[]  (ids actually removed)
// Deletes N clips in one undoable command. Ctrl+Z restores the whole selection.
// Returns the ids rather than a count so the renderer can drop exactly those
// clips from its list instead of refetching the whole project.
JsonApi::Value Timeline_RemoveClipsBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_removeClipsBatch(ids: Array<number>)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.removeClipsBatch");

    JsonApi::Array arr = info[0].As<JsonApi::Array>();
    std::vector<int> ids;
    ids.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); i++) {
        if (!arr.Get(i).IsNumber()) continue;
        ids.push_back(arr.Get(i).As<JsonApi::Number>().Int32Value());
    }

    if (ids.empty()) { log.done("0"); return JsonApi::Array::New(env, 0); }

    auto cmd = std::make_unique<RemoveClipsBatchCommand>(std::move(ids), *g_timeline);
    RemoveClipsBatchCommand* cmdPtr = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);

    const auto& removed = cmdPtr->getRemovedIds();
    if (audioEngine)
        audioEngine->getMixEngine().invalidateClipCaches(removed, "removeClipsBatch");

    log.done(std::to_string(removed.size()));
    return intVectorToJs(env, removed);
}

// timeline_removeClip(id)
void Timeline_RemoveClip(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_removeClip(id: number)").ThrowAsJavaScriptException();
        return;
    }
    int id = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.removeClip");
    restoreAndClearClipControlEditsForClip(id);
    if (audioEngine)
        audioEngine->getMixEngine().invalidateClipCache(id, "removeClip");
    g_undoManager->execute(std::make_unique<RemoveClipCommand>(id, *g_timeline), *g_timeline);
    log.done();
}

// timeline_setClipParams(clipId: number, params: object) → clipObject
// params: { pitchOffset?, pitchOffsetCents?, reversed?, stretchRatio?,
//           stretchMethod?, formantPreserve?, velocity?, pan?, fadeInPercent?, fadeOutPercent? }
static SetClipParamsCommand::Params clipParamsFromClip(const Clip& clip)
{
    SetClipParamsCommand::Params p;
    p.pitchOffsetSemis = clip.pitchOffset;
    p.pitchOffsetCents = clip.pitchOffsetCents;
    p.reversed = clip.reversed;
    p.stretchRatio = clip.stretchRatio;
    p.stretchMethod = clip.stretchMethod;
    p.formantPreserve = clip.formantPreserve;
    p.velocity = clip.velocity;
    p.pan = clip.pan;
    p.fadeInPercent = clip.fadeInPercent;
    p.fadeOutPercent = clip.fadeOutPercent;
    p.fadeInX1 = clip.fadeInX1;
    p.fadeInY1 = clip.fadeInY1;
    p.fadeInX2 = clip.fadeInX2;
    p.fadeInY2 = clip.fadeInY2;
    p.fadeOutX1 = clip.fadeOutX1;
    p.fadeOutY1 = clip.fadeOutY1;
    p.fadeOutX2 = clip.fadeOutX2;
    p.fadeOutY2 = clip.fadeOutY2;
    return p;
}

static void applyClipControlPatch(Clip& clip, const JsonApi::Object& patch)
{
    bool fadeTouched = false;
    if (patch.Has("velocity") && patch.Get("velocity").IsNumber()) {
        const float value = patch.Get("velocity").As<JsonApi::Number>().FloatValue();
        clip.velocity = std::isfinite(value) ? std::max(0.0f, std::min(2.0f, value)) : 1.0f;
    }
    if (patch.Has("pan") && patch.Get("pan").IsNumber())
        clip.pan = clampClipPan(patch.Get("pan").As<JsonApi::Number>().FloatValue());
    if (patch.Has("fadeInPercent") && patch.Get("fadeInPercent").IsNumber()) {
        fadeTouched = true;
        const float value = patch.Get("fadeInPercent").As<JsonApi::Number>().FloatValue();
        clip.fadeInPercent = std::isfinite(value) ? value : 0.0f;
    }
    if (patch.Has("fadeOutPercent") && patch.Get("fadeOutPercent").IsNumber()) {
        fadeTouched = true;
        const float value = patch.Get("fadeOutPercent").As<JsonApi::Number>().FloatValue();
        clip.fadeOutPercent = std::isfinite(value) ? value : 0.0f;
    }
    if (fadeTouched)
        normalizeClipFadePercents(clip.fadeInPercent, clip.fadeOutPercent);
}

static bool validateClipControlPatch(JsonApi::Env env, const JsonApi::Object& patch)
{
    const JsonApi::Array keys = patch.GetPropertyNames();
    for (uint32_t i = 0; i < keys.Length(); ++i) {
        const JsonApi::Value keyValue = keys.Get(i);
        if (!keyValue.IsString()) continue;
        const std::string key = keyValue.As<JsonApi::String>().Utf8Value();
        if (key != "velocity" && key != "pan" && key != "fadeInPercent" && key != "fadeOutPercent") {
            JsonApi::TypeError::New(env, "Clip control patches accept only velocity, pan, fadeInPercent, and fadeOutPercent")
                .ThrowAsJavaScriptException();
            return false;
        }
        if (!patch.Get(key).IsNumber()) {
            JsonApi::TypeError::New(env, "Clip control patch values must be numbers")
                .ThrowAsJavaScriptException();
            return false;
        }
    }
    return true;
}

static ClipControlEditSession* requireClipControlEdit(
    JsonApi::Env env, const JsonApi::CallbackInfo& info, const char* signature)
{
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return nullptr;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, signature).ThrowAsJavaScriptException();
        return nullptr;
    }
    const uint32_t sessionId = info[0].As<JsonApi::Number>().Uint32Value();
    auto it = g_clipControlEdits.find(sessionId);
    if (it == g_clipControlEdits.end()) {
        JsonApi::Error::New(env, "Stale clip control edit session")
            .ThrowAsJavaScriptException();
        return nullptr;
    }
    if (!g_timeline->getClip(it->second.clipId)) {
        g_clipControlEdits.erase(it);
        JsonApi::Error::New(env, "Clip control edit target no longer exists")
            .ThrowAsJavaScriptException();
        return nullptr;
    }
    return &it->second;
}

JsonApi::Value Timeline_BeginClipControlEdit(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_beginClipControlEdit(clipId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const int clipId = info[0].As<JsonApi::Number>().Int32Value();
    // Only sessions on THIS clip are superseded. Sessions on other clips belong
    // to sibling members of a multi-clip drag and must survive.
    restoreAndClearClipControlEditsForClip(clipId);

    const Clip* clip = g_timeline->getClip(clipId);
    if (!clip) {
        JsonApi::Error::New(env, "Clip not found").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    ClipControlEditSession edit;
    edit.sessionId = g_nextClipControlEditSessionId++;
    if (edit.sessionId == 0)
        edit.sessionId = g_nextClipControlEditSessionId++;
    edit.clipId = clipId;
    edit.initialVelocity = clip->velocity;
    edit.initialPan = clip->pan;
    edit.initialFadeInPercent = clip->fadeInPercent;
    edit.initialFadeOutPercent = clip->fadeOutPercent;

    JsonApi::Object initial = JsonApi::Object::New(env);
    initial.Set("velocity", JsonApi::Number::New(env, edit.initialVelocity));
    initial.Set("pan", JsonApi::Number::New(env, edit.initialPan));
    initial.Set("fadeInPercent", JsonApi::Number::New(env, edit.initialFadeInPercent));
    initial.Set("fadeOutPercent", JsonApi::Number::New(env, edit.initialFadeOutPercent));
    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("sessionId", JsonApi::Number::New(env, edit.sessionId));
    result.Set("initial", initial);
    g_clipControlEdits[edit.sessionId] = edit;
    g_undoManager->noteGestureStep();
    return result;
}

JsonApi::Value Timeline_PreviewClipControlEdit(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    ClipControlEditSession* edit = requireClipControlEdit(
        env, info, "timeline_previewClipControlEdit(sessionId: number, patch: object)");
    if (!edit) return env.Undefined();
    if (info.Length() < 2 || !info[1].IsObject()) {
        JsonApi::TypeError::New(
            env, "timeline_previewClipControlEdit(sessionId: number, patch: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    Clip* clip = g_timeline->getClipMutable(edit->clipId);
    JsonApi::Object patch = info[1].As<JsonApi::Object>();
    if (!validateClipControlPatch(env, patch)) return env.Undefined();
    applyClipControlPatch(*clip, patch);
    g_undoManager->noteGestureStep();
    publishLiveTimelineEdit(edit->clipId);
    g_previewDirty.store(true);
    return clipToJs(env, *clip);
}

JsonApi::Value Timeline_CancelClipControlEdit(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    ClipControlEditSession* edit = requireClipControlEdit(
        env, info, "timeline_cancelClipControlEdit(sessionId: number)");
    if (!edit) return env.Undefined();
    const int clipId = edit->clipId;
    const uint32_t sessionId = edit->sessionId;
    restoreClipControlEditSession(*edit);
    g_clipControlEdits.erase(sessionId);   // invalidates `edit`
    g_previewDirty.store(true);
    const Clip* clip = g_timeline->getClip(clipId);
    return clip ? clipToJs(env, *clip) : env.Undefined();
}

JsonApi::Value Timeline_CommitClipControlEdit(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    ClipControlEditSession* edit = requireClipControlEdit(
        env, info, "timeline_commitClipControlEdit(sessionId: number, finalPatch: object)");
    if (!edit) return env.Undefined();
    if (info.Length() < 2 || !info[1].IsObject()) {
        JsonApi::TypeError::New(
            env, "timeline_commitClipControlEdit(sessionId: number, finalPatch: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    Clip* preview = g_timeline->getClipMutable(edit->clipId);
    JsonApi::Object finalPatch = info[1].As<JsonApi::Object>();
    if (!validateClipControlPatch(env, finalPatch)) return env.Undefined();
    applyClipControlPatch(*preview, finalPatch);
    const int clipId = edit->clipId;
    const float finalVelocity = preview->velocity;
    const float finalPan = preview->pan;
    const float finalFadeInPercent = preview->fadeInPercent;
    const float finalFadeOutPercent = preview->fadeOutPercent;
    const bool changed =
        std::abs(finalVelocity - edit->initialVelocity) > 1.0e-6f ||
        std::abs(finalPan - edit->initialPan) > 1.0e-6f ||
        std::abs(finalFadeInPercent - edit->initialFadeInPercent) > 1.0e-5f ||
        std::abs(finalFadeOutPercent - edit->initialFadeOutPercent) > 1.0e-5f;

    // Roll THIS clip back to its pre-drag values so the undo command below
    // records a real before/after pair, then drop only this session — sibling
    // sessions from the same multi-clip drag are still waiting to commit.
    const uint32_t sessionId = edit->sessionId;
    restoreClipControlEditSession(*edit);
    g_clipControlEdits.erase(sessionId);   // invalidates `edit`

    if (changed) {
        const Clip* baseline = g_timeline->getClip(clipId);
        if (!baseline) {
            JsonApi::Error::New(env, "Clip no longer exists").ThrowAsJavaScriptException();
            return env.Undefined();
        }
        SetClipParamsCommand::Params params = clipParamsFromClip(*baseline);
        params.velocity = finalVelocity;
        params.pan = finalPan;
        params.fadeInPercent = finalFadeInPercent;
        params.fadeOutPercent = finalFadeOutPercent;
        g_undoManager->execute(
            std::make_unique<SetClipParamsCommand>(clipId, params, *g_timeline),
            *g_timeline);
    }
    g_previewDirty.store(true);
    const Clip* committed = g_timeline->getClip(clipId);
    return committed ? clipToJs(env, *committed) : env.Undefined();
}

JsonApi::Value Timeline_SetClipParams(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setClipParams(clipId: number, params: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    int clipId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.setClipParams");

    // A normal parameter command supersedes any in-flight transient preview.
    restoreAndClearClipControlEdit();

    const Clip* existing = g_timeline->getClip(clipId);
    if (!existing) {
        JsonApi::Error::New(env, "Clip not found").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    JsonApi::Object o = info[1].As<JsonApi::Object>();
    SetClipParamsCommand::Params p;
    p.pitchOffsetSemis = existing->pitchOffset;
    p.pitchOffsetCents = existing->pitchOffsetCents;
    p.reversed         = existing->reversed;
    p.stretchRatio     = existing->stretchRatio;
    p.stretchMethod    = existing->stretchMethod;
    p.formantPreserve  = existing->formantPreserve;
    p.velocity         = existing->velocity;
    p.pan              = existing->pan;
    p.fadeInPercent    = existing->fadeInPercent;
    p.fadeOutPercent   = existing->fadeOutPercent;
    p.fadeInX1         = existing->fadeInX1;
    p.fadeInY1         = existing->fadeInY1;
    p.fadeInX2         = existing->fadeInX2;
    p.fadeInY2         = existing->fadeInY2;
    p.fadeOutX1        = existing->fadeOutX1;
    p.fadeOutY1        = existing->fadeOutY1;
    p.fadeOutX2        = existing->fadeOutX2;
    p.fadeOutY2        = existing->fadeOutY2;

    if (o.Has("pitchOffset") && o.Get("pitchOffset").IsNumber())
        p.pitchOffsetSemis = o.Get("pitchOffset").As<JsonApi::Number>().Int32Value();
    if (o.Has("pitchOffsetCents") && o.Get("pitchOffsetCents").IsNumber()) {
        int c = o.Get("pitchOffsetCents").As<JsonApi::Number>().Int32Value();
        p.pitchOffsetCents = std::max(-99, std::min(99, c));
    }
    if (o.Has("reversed") && o.Get("reversed").IsBoolean())
        p.reversed = o.Get("reversed").As<JsonApi::Boolean>().Value();
    if (o.Has("stretchRatio") && o.Get("stretchRatio").IsNumber()) {
        double r = o.Get("stretchRatio").As<JsonApi::Number>().DoubleValue();
        p.stretchRatio = (r <= 0.0) ? 1.0 : r;
    }
    if (o.Has("stretchMethod") && o.Get("stretchMethod").IsNumber()) {
        int sm = o.Get("stretchMethod").As<JsonApi::Number>().Int32Value();
        p.stretchMethod = static_cast<StretchMethod>(
            (sm >= 0 && sm <= kLastStretchMethod) ? sm : 0 /*Global*/);
    }
    if (o.Has("formantPreserve") && o.Get("formantPreserve").IsBoolean())
        p.formantPreserve = o.Get("formantPreserve").As<JsonApi::Boolean>().Value();
    if (o.Has("velocity") && o.Get("velocity").IsNumber())
        p.velocity = o.Get("velocity").As<JsonApi::Number>().FloatValue();
    if (o.Has("pan") && o.Get("pan").IsNumber())
        p.pan = clampClipPan(o.Get("pan").As<JsonApi::Number>().FloatValue());
    if (o.Has("fadeInPercent") && o.Get("fadeInPercent").IsNumber())
        p.fadeInPercent = o.Get("fadeInPercent").As<JsonApi::Number>().FloatValue();
    else if (o.Has("fadeInTicks") && o.Get("fadeInTicks").IsNumber())
        p.fadeInPercent = legacyFadeTicksToPercent(
            o.Get("fadeInTicks").As<JsonApi::Number>().FloatValue(), existing->duration.ticks);
    if (o.Has("fadeOutPercent") && o.Get("fadeOutPercent").IsNumber())
        p.fadeOutPercent = o.Get("fadeOutPercent").As<JsonApi::Number>().FloatValue();
    else if (o.Has("fadeOutTicks") && o.Get("fadeOutTicks").IsNumber())
        p.fadeOutPercent = legacyFadeTicksToPercent(
            o.Get("fadeOutTicks").As<JsonApi::Number>().FloatValue(), existing->duration.ticks);
    normalizeClipFadePercents(p.fadeInPercent, p.fadeOutPercent);
    if (o.Has("fadeInX1") && o.Get("fadeInX1").IsNumber())
        p.fadeInX1 = o.Get("fadeInX1").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeInY1") && o.Get("fadeInY1").IsNumber())
        p.fadeInY1 = o.Get("fadeInY1").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeInX2") && o.Get("fadeInX2").IsNumber())
        p.fadeInX2 = o.Get("fadeInX2").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeInY2") && o.Get("fadeInY2").IsNumber())
        p.fadeInY2 = o.Get("fadeInY2").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeOutX1") && o.Get("fadeOutX1").IsNumber())
        p.fadeOutX1 = o.Get("fadeOutX1").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeOutY1") && o.Get("fadeOutY1").IsNumber())
        p.fadeOutY1 = o.Get("fadeOutY1").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeOutX2") && o.Get("fadeOutX2").IsNumber())
        p.fadeOutX2 = o.Get("fadeOutX2").As<JsonApi::Number>().FloatValue();
    if (o.Has("fadeOutY2") && o.Get("fadeOutY2").IsNumber())
        p.fadeOutY2 = o.Get("fadeOutY2").As<JsonApi::Number>().FloatValue();

    // Only invalidate render cache for pitch/stretch/reverse changes (not volume/pan/fade)
    const bool needsCacheInvalidation =
        p.pitchOffsetSemis != existing->pitchOffset ||
        p.pitchOffsetCents != existing->pitchOffsetCents ||
        p.reversed         != existing->reversed ||
        std::abs(p.stretchRatio - existing->stretchRatio) > 1e-9 ||
        p.stretchMethod    != existing->stretchMethod ||
        p.formantPreserve  != existing->formantPreserve;

    g_undoManager->execute(
        std::make_unique<SetClipParamsCommand>(clipId, p, *g_timeline),
        *g_timeline);

    if (audioEngine && needsCacheInvalidation)
        audioEngine->getMixEngine().invalidateClipCache(clipId, "setClipParams");

    const Clip* updated = g_timeline->getClip(clipId);
    if (!updated) return env.Undefined();
    log.done(std::to_string(clipId));
    return clipToJs(env, *updated);
}

// timeline_setClipModulation(clipId: number, modulation: object) → clipObject
// Partial-update: missing nested objects/fields preserve existing values.
// Unknown fields are ignored. Invalid enum strings fall back to the existing
// value. Modulation edits refresh preview state, but do not invalidate
// ClipRenderCache because vibrato/scratch now run after the processed clip
// buffer.
JsonApi::Value Timeline_SetClipModulation(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setClipModulation(clipId: number, modulation: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    int clipId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.setClipModulation");

    const Clip* existing = g_timeline->getClip(clipId);
    if (!existing) {
        JsonApi::Error::New(env, "Clip not found").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    JsonApi::Object o = info[1].As<JsonApi::Object>();
    ClipModulation merged = jsToClipModulation(o, existing->modulation);

    g_undoManager->execute(
        std::make_unique<SetClipModulationCommand>(clipId, merged, *g_timeline),
        *g_timeline);

    // ClipRenderCache stores only pre-modulation clip processing
    // (source/trim/stretch/static pitch/reverse/formant). Vibrato and Scratch
    // run after that buffer, so modulation edits refresh preview state without
    // evicting or rebuilding the stretch cache.
    g_previewDirty.store(true);

    const Clip* updated = g_timeline->getClip(clipId);
    if (!updated) return env.Undefined();
    log.done(std::to_string(clipId));
    return clipToJs(env, *updated);
}

// timeline_setClipModulationBatch([{ clipId, modulation }, ...]) → Clip[]
// The batched form of timeline_setClipModulation: N clips, ONE undo entry, ONE
// round trip. Each `modulation` is a PARTIAL patch merged onto that clip's own
// existing descriptor — identical semantics to the single-clip call, so the
// caller can send just `{ video: { vibratoSwirlEnabled: true, swirlAmount } }`
// without having to echo back the vibrato/scratch blocks it isn't touching.
//
// Written for "apply my default video companion FX to every video clip that
// doesn't have it on": that walks the whole project, and a serial loop of
// setClipModulation pushed one undo entry per clip (UndoManager caps at 100, so
// a large project silently lost its history and Ctrl+Z reverted one clip).
// Unknown clip ids are skipped, not an error — the renderer's clip list can be
// a frame stale relative to the engine.
JsonApi::Value Timeline_SetClipModulationBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env,
            "timeline_setClipModulationBatch(edits: Array<{clipId, modulation}>)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.setClipModulationBatch");

    JsonApi::Array arr = info[0].As<JsonApi::Array>();
    std::vector<SetClipModulationBatchCommand::Edit> edits;
    edits.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        if (!arr.Get(i).IsObject()) continue;
        JsonApi::Object o = arr.Get(i).As<JsonApi::Object>();
        if (!o.Has("clipId") || !o.Get("clipId").IsNumber()) continue;
        if (!o.Has("modulation") || !o.Get("modulation").IsObject()) continue;

        int clipId = o.Get("clipId").As<JsonApi::Number>().Int32Value();
        const Clip* existing = g_timeline->getClip(clipId);
        if (!existing) continue;

        SetClipModulationBatchCommand::Edit e;
        e.clipId     = clipId;
        e.modulation = jsToClipModulation(o.Get("modulation").As<JsonApi::Object>(),
                                          existing->modulation);
        edits.push_back(std::move(e));
    }
    if (edits.empty()) { log.done("0"); return JsonApi::Array::New(env, 0); }

    auto cmd = std::make_unique<SetClipModulationBatchCommand>(std::move(edits), *g_timeline);
    SetClipModulationBatchCommand* cmdPtr = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);

    // Same reasoning as timeline_setClipModulation: vibrato/scratch run after
    // the ClipRenderCache buffer, so this refreshes preview state without
    // evicting the stretch cache.
    g_previewDirty.store(true);

    const auto& ids = cmdPtr->getEditedIds();
    log.done(std::to_string(ids.size()));
    return clipsByIdToJs(env, ids);
}


// timeline_moveClip(id, trackId, posTicks) -> clipObject | undefined
// trackId is the destination Clip track (enables cross-track clip moves);
// Timeline::moveClip rejects a Pattern-track destination.
//
// Returns the moved clip's post-state (undefined if the id no longer resolves)
// so the caller can splice one clip into its list. Every single-clip mutation
// below answers the same way, for the same reason as the batch ops: a bare void
// forced the renderer to refetch the WHOLE project to learn one clip's new
// position.
JsonApi::Value Timeline_MoveClip(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_moveClip(id: number, trackId: number, posTicks: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int     id       = info[0].As<JsonApi::Number>().Int32Value();
    int     trackId  = info[1].As<JsonApi::Number>().Int32Value();
    int64_t posTicks = static_cast<int64_t>(info[2].As<JsonApi::Number>().DoubleValue());
    BridgeCallLog log("timeline.moveClip");

    TickTime newPos; newPos.ticks = posTicks;
    g_undoManager->execute(std::make_unique<MoveClipCommand>(id, trackId, newPos, *g_timeline), *g_timeline);
    if (audioEngine) audioEngine->getMixEngine().invalidateClipCache(id, "moveClip");
    log.done();
    const Clip* moved = g_timeline->getClip(id);
    return moved ? clipToJs(env, *moved) : env.Undefined();
}

// timeline_resizeClip(id, durTicks) -> clipObject | undefined
JsonApi::Value Timeline_ResizeClip(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_resizeClip(id: number, durTicks: number, regionOffsetTicks?: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int     id       = info[0].As<JsonApi::Number>().Int32Value();
    int64_t durTicks = static_cast<int64_t>(info[1].As<JsonApi::Number>().DoubleValue());
    BridgeCallLog log("timeline.resizeClip");

    TickTime newDur; newDur.ticks = durTicks;
    // The optional third argument re-anchors the clip in its source as part of
    // the same edit: a right-edge trim of a reversed clip (see ResizeClipCommand).
    if (info.Length() > 2 && info[2].IsNumber()) {
        TickTime newOffset;
        newOffset.ticks = static_cast<int64_t>(info[2].As<JsonApi::Number>().DoubleValue());
        g_undoManager->execute(
            std::make_unique<ResizeClipCommand>(id, newDur, newOffset, *g_timeline), *g_timeline);
    } else {
        g_undoManager->execute(std::make_unique<ResizeClipCommand>(id, newDur, *g_timeline), *g_timeline);
    }
    if (audioEngine) audioEngine->getMixEngine().invalidateClipCache(id, "resizeClip");
    log.done();
    const Clip* resized = g_timeline->getClip(id);
    return resized ? clipToJs(env, *resized) : env.Undefined();
}

// timeline_resizeClipLeft(id, posTicks, durTicks, regionOffsetTicks) -> clipObject | undefined
JsonApi::Value Timeline_ResizeClipLeft(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 4 || !info[0].IsNumber() || !info[1].IsNumber() ||
        !info[2].IsNumber() || !info[3].IsNumber()) {
        JsonApi::TypeError::New(env,
            "timeline_resizeClipLeft(id: number, posTicks: number, durTicks: number, regionOffsetTicks: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int     id          = info[0].As<JsonApi::Number>().Int32Value();
    int64_t posTicks    = static_cast<int64_t>(info[1].As<JsonApi::Number>().DoubleValue());
    int64_t durTicks    = static_cast<int64_t>(info[2].As<JsonApi::Number>().DoubleValue());
    int64_t offsetTicks = static_cast<int64_t>(info[3].As<JsonApi::Number>().DoubleValue());
    BridgeCallLog log("timeline.resizeClipLeft");
#ifdef XLETH_DEBUG
    fprintf(stderr, "[BridgeStretch] timeline_resizeClipLeft(clip=%d, pos=%lld, dur=%lld, offset=%lld)\n",
            id, (long long)posTicks, (long long)durTicks, (long long)offsetTicks);
#endif

    TickTime newPos;    newPos.ticks    = posTicks;
    TickTime newDur;    newDur.ticks    = durTicks;
    TickTime newOffset; newOffset.ticks = offsetTicks;
    g_undoManager->execute(
        std::make_unique<ResizeClipLeftCommand>(id, newPos, newDur, newOffset, *g_timeline),
        *g_timeline);
    if (audioEngine) audioEngine->getMixEngine().invalidateClipCache(id, "resizeClipLeft");
    log.done();
    const Clip* updated = g_timeline->getClip(id);
    return updated ? clipToJs(env, *updated) : env.Undefined();
}

// timeline_stretchClip(id, durTicks) -> clipObject | undefined
// Changes duration + recomputes stretchRatio so audio fills the new length.
JsonApi::Value Timeline_StretchClip(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_stretchClip(id: number, durTicks: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int     id       = info[0].As<JsonApi::Number>().Int32Value();
    int64_t durTicks = static_cast<int64_t>(info[1].As<JsonApi::Number>().DoubleValue());
    BridgeCallLog log("timeline.stretchClip");
#ifdef XLETH_DEBUG
    fprintf(stderr, "[BridgeStretch] timeline_stretchClip(clip=%d, newDur=%lld)\n",
            id, (long long)durTicks);
#endif

    TickTime newDur; newDur.ticks = durTicks;
    g_undoManager->execute(std::make_unique<StretchClipCommand>(id, newDur, *g_timeline), *g_timeline);
    if (audioEngine) audioEngine->getMixEngine().invalidateClipCache(id, "stretchClip");
    log.done();
    const Clip* updated = g_timeline->getClip(id);
    return updated ? clipToJs(env, *updated) : env.Undefined();
}

// timeline_stretchClipLeft(id, posTicks, durTicks) -> clipObject | undefined
// Left-edge stretch: changes position + duration, recomputes stretchRatio.
JsonApi::Value Timeline_StretchClipLeft(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env,
            "timeline_stretchClipLeft(id: number, posTicks: number, durTicks: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int     id       = info[0].As<JsonApi::Number>().Int32Value();
    int64_t posTicks = static_cast<int64_t>(info[1].As<JsonApi::Number>().DoubleValue());
    int64_t durTicks = static_cast<int64_t>(info[2].As<JsonApi::Number>().DoubleValue());
    BridgeCallLog log("timeline.stretchClipLeft");
#ifdef XLETH_DEBUG
    fprintf(stderr, "[BridgeStretch] timeline_stretchClipLeft(clip=%d, newPos=%lld, newDur=%lld)\n",
            id, (long long)posTicks, (long long)durTicks);
#endif

    TickTime newPos; newPos.ticks = posTicks;
    TickTime newDur; newDur.ticks = durTicks;
    g_undoManager->execute(
        std::make_unique<StretchClipLeftCommand>(id, newPos, newDur, *g_timeline),
        *g_timeline);
    if (audioEngine) audioEngine->getMixEngine().invalidateClipCache(id, "stretchClipLeft");
    log.done();
    const Clip* updated = g_timeline->getClip(id);
    return updated ? clipToJs(env, *updated) : env.Undefined();
}

// timeline_pitchShiftClip(clipId, semitoneDelta, centsDelta) → clipObject
// Applies pitch delta with cents→semitone carry/wrap. Semitones clamped [-48,48].
JsonApi::Value Timeline_PitchShiftClip(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env,
            "timeline_pitchShiftClip(clipId: number, semitoneDelta: number, centsDelta: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int clipId       = info[0].As<JsonApi::Number>().Int32Value();
    int semiDelta    = info[1].As<JsonApi::Number>().Int32Value();
    int centsDelta   = info[2].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.pitchShiftClip");
#ifdef XLETH_DEBUG
    fprintf(stderr, "[BridgeStretch] timeline_pitchShiftClip(clip=%d, semiDelta=%d, centsDelta=%d)\n",
            clipId, semiDelta, centsDelta);
#endif

    const Clip* existing = g_timeline->getClip(clipId);
    if (!existing) {
        JsonApi::Error::New(env, "Clip not found").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    // Carry cents overflow into semitones
    int newCents = existing->pitchOffsetCents + centsDelta;
    int carry    = newCents / 100;   // truncation toward zero — correct for ±
    newCents     = newCents % 100;
    int newSemis = std::max(-48, std::min(48, existing->pitchOffset + semiDelta + carry));

    g_undoManager->execute(
        std::make_unique<PitchShiftClipCommand>(clipId, newSemis, newCents, *g_timeline),
        *g_timeline);

    if (audioEngine) audioEngine->getMixEngine().invalidateClipCache(clipId, "pitchShiftClip");
#ifdef XLETH_DEBUG
    fprintf(stderr, "[BridgeStretch] timeline_pitchShiftClip → result: %dst %dc\n",
            newSemis, newCents);
#endif

    const Clip* updated = g_timeline->getClip(clipId);
    if (!updated) return env.Undefined();
    log.done(std::to_string(clipId));
    return clipToJs(env, *updated);
}

// timeline_reverseClip(clipId) → clipObject
// Toggles the reversed flag on the clip.
JsonApi::Value Timeline_ReverseClip(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_reverseClip(clipId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int clipId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.reverseClip");
#ifdef XLETH_DEBUG
    fprintf(stderr, "[BridgeStretch] timeline_reverseClip(clip=%d)\n", clipId);
#endif

    const Clip* existing = g_timeline->getClip(clipId);
    if (!existing) {
        JsonApi::Error::New(env, "Clip not found").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    bool newReversed = !existing->reversed;
    g_undoManager->execute(
        std::make_unique<ReverseClipCommand>(clipId, newReversed, *g_timeline),
        *g_timeline);

    if (audioEngine) audioEngine->getMixEngine().invalidateClipCache(clipId, "reverseClip");
#ifdef XLETH_DEBUG
    fprintf(stderr, "[BridgeStretch] timeline_reverseClip → reversed=%d\n", (int)newReversed);
#endif

    const Clip* updated = g_timeline->getClip(clipId);
    if (!updated) return env.Undefined();
    log.done(std::to_string(clipId));
    return clipToJs(env, *updated);
}

// timeline_spliceClipsAtPlayhead([{clipId, splitTick}, ...])
//   → { pairs: [[leftId, rightId], ...], clips: Clip[], removedIds: number[] }
// The one implementation of "split a clip": the S key and the Split tool both
// end up here.
//   → [[leftId, rightId], ...]   (one pair per successfully split clip)
// Splits N clips atomically in a single undo step. Clips where splitTick is
// exactly at the start or end are silently skipped (zero-length would be invalid).
JsonApi::Value Timeline_SpliceClipsAtPlayhead(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Null();
    }
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env,
            "timeline_spliceClipsAtPlayhead(entries: [{clipId, splitTick}])")
            .ThrowAsJavaScriptException();
        return env.Null();
    }

    auto arr = info[0].As<JsonApi::Array>();
    std::vector<SpliceClipsCommand::Entry> entries;
    entries.reserve(arr.Length());

    for (uint32_t i = 0; i < arr.Length(); ++i) {
        JsonApi::Value item = arr.Get(i);
        if (!item.IsObject()) continue;
        auto obj = item.As<JsonApi::Object>();
        if (!obj.Has("clipId") || !obj.Has("splitTick")) continue;
        if (!obj.Get("clipId").IsNumber() || !obj.Get("splitTick").IsNumber()) continue;

        int     clipId    = obj.Get("clipId").As<JsonApi::Number>().Int32Value();
        int64_t splitTick = static_cast<int64_t>(
            obj.Get("splitTick").As<JsonApi::Number>().Int64Value());

        const Clip* c = g_timeline->getClip(clipId);
        if (!c) continue;

        // A cut on either edge would leave a zero-length piece.
        if (!xleth::clipedit::canSplitClipAt(*c, splitTick)) continue;

        // The source window and fade rules live in model/ClipSplit.h.
        xleth::clipedit::SplitClips pieces = xleth::clipedit::splitClipAt(*c, splitTick);

        SpliceClipsCommand::Entry e;
        e.original = *c;
        e.left     = std::move(pieces.left);
        e.right    = std::move(pieces.right);
        entries.push_back(std::move(e));
    }

    auto reply = [&](const std::vector<std::pair<int,int>>& pairs,
                     const std::vector<int>& removedIds) {
        auto pairsJs = JsonApi::Array::New(env, pairs.size());
        std::vector<int> newIds;
        newIds.reserve(pairs.size() * 2);
        for (size_t i = 0; i < pairs.size(); ++i) {
            auto pair = JsonApi::Array::New(env, 2);
            pair.Set(0u, JsonApi::Number::New(env, pairs[i].first));
            pair.Set(1u, JsonApi::Number::New(env, pairs[i].second));
            pairsJs.Set(static_cast<uint32_t>(i), std::move(pair));
            newIds.push_back(pairs[i].first);
            newIds.push_back(pairs[i].second);
        }
        // Post-state, like every other clip mutation: the pieces as the engine
        // now holds them and the ids they replaced, so the renderer splices
        // them in instead of refetching every clip in the project.
        JsonApi::Object out = JsonApi::Object::New(env);
        out.Set("pairs",      std::move(pairsJs));
        out.Set("clips",      clipsByIdToJs(env, newIds));
        out.Set("removedIds", intVectorToJs(env, removedIds));
        return out;
    };

    if (entries.empty()) {
        return reply({}, {});
    }

    std::vector<int> removedIds;
    removedIds.reserve(entries.size());
    for (const auto& e : entries) removedIds.push_back(e.original.id);

    std::vector<std::pair<int,int>> outIds;
    outIds.reserve(entries.size());
    BridgeCallLog log("timeline.spliceClipsAtPlayhead");
    g_undoManager->execute(
        std::make_unique<SpliceClipsCommand>(std::move(entries), &outIds),
        *g_timeline);

    // Invalidate render cache for all new clip IDs
    if (audioEngine) {
        for (const auto& p : outIds) {
            audioEngine->getMixEngine().invalidateClipCache(p.first,  "spliceLeft");
            audioEngine->getMixEngine().invalidateClipCache(p.second, "spliceRight");
        }
    }

    log.done(std::to_string(outIds.size()) + " clips split");
    return reply(outIds, removedIds);
}

// timeline_quantizeClipsBatch(specs[])
// specs = [{ id, isPatternBlock, newStartTicks, newEndTicks, newOffsetTicks,
//            newStretchRatio }, ...]
// The UI pre-computes the new geometry; this handler snapshots the current
// state for undo and applies all changes in one atomic command.
JsonApi::Value Timeline_QuantizeClipsBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_quantizeClipsBatch(specs: array)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    JsonApi::Array arr = info[0].As<JsonApi::Array>();
    std::vector<QuantizeClipsBatchCommand::QuantizeClipSnapshot> snaps;
    snaps.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        JsonApi::Value v = arr.Get(i);
        if (!v.IsObject()) continue;
        JsonApi::Object o = v.As<JsonApi::Object>();
        if (!o.Has("id") || !o.Has("isPatternBlock")
            || !o.Has("newStartTicks") || !o.Has("newEndTicks")
            || !o.Has("newOffsetTicks")) continue;

        QuantizeClipsBatchCommand::QuantizeClipSnapshot s;
        s.id             = o.Get("id").As<JsonApi::Number>().Int32Value();
        s.isPatternBlock = o.Get("isPatternBlock").As<JsonApi::Boolean>().Value();
        s.newStart       = static_cast<int64_t>(o.Get("newStartTicks").As<JsonApi::Number>().DoubleValue());
        s.newEnd         = static_cast<int64_t>(o.Get("newEndTicks").As<JsonApi::Number>().DoubleValue());
        s.newOffset      = static_cast<int64_t>(o.Get("newOffsetTicks").As<JsonApi::Number>().DoubleValue());
        s.newStretch     = o.Has("newStretchRatio")
            ? o.Get("newStretchRatio").As<JsonApi::Number>().DoubleValue()
            : 1.0;

        // Capture old state from the timeline.
        if (s.isPatternBlock) {
            const PatternBlock* pb = g_timeline->getPatternBlock(s.id);
            if (!pb) {
                std::cerr << "[Quantize] patternBlock id=" << s.id << " not found, skipping\n";
                continue;
            }
            s.oldStart   = pb->position.ticks;
            s.oldEnd     = pb->position.ticks + pb->duration.ticks;
            s.oldOffset  = pb->offset.ticks;
            s.oldStretch = 1.0;
            s.newStretch = 1.0; // ignored for pattern blocks
        } else {
            const Clip* c = g_timeline->getClip(s.id);
            if (!c) {
                std::cerr << "[Quantize] clip id=" << s.id << " not found, skipping\n";
                continue;
            }
            s.oldStart   = c->position.ticks;
            s.oldEnd     = c->position.ticks + c->duration.ticks;
            s.oldOffset  = c->regionOffset.ticks;
            s.oldStretch = c->stretchRatio;
        }
        snaps.push_back(s);
    }
    if (snaps.empty()) return JsonApi::Array::New(env, 0);
    BridgeCallLog log("timeline.quantizeClipsBatch");
    // Post-state of the CLIP entries only (pattern blocks have their own list
    // renderer-side and are refetched with it); the caller reconciles from this
    // instead of refetching every clip in the project.
    std::vector<int> clipIds;
    clipIds.reserve(snaps.size());
    for (const auto& s : snaps)
        if (!s.isPatternBlock) clipIds.push_back(s.id);

    g_undoManager->execute(
        std::make_unique<QuantizeClipsBatchCommand>(std::move(snaps)),
        *g_timeline);
    log.done();
    return clipsByIdToJs(env, clipIds);
}

// timeline_autoTrimClip(clipId, thresholdDb) →
//   { success, trimmed, newOffset?, newDuration?, reason? }
// Detects the silence this clip plays first — measured over the clip's own
// source window, from whichever end of it plays first — and removes it: the
// window loses that much, and the duration shrinks to match.
// The clip's timeline position is NOT touched — audible content now begins at
// the clip's left edge.
JsonApi::Value Timeline_AutoTrimClip(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager || !sampleBank || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_autoTrimClip(clipId: number, thresholdDb: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    int   clipId      = info[0].As<JsonApi::Number>().Int32Value();
    float thresholdDb = static_cast<float>(info[1].As<JsonApi::Number>().DoubleValue());
    BridgeCallLog log("timeline.autoTrimClip");

    auto makeFailure = [&](const char* reason) {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, false));
        o.Set("reason",  JsonApi::String::New(env, reason));
        log.done(reason);
        return o;
    };

    const Clip* clip = g_timeline->getClip(clipId);
    if (!clip)                     return makeFailure("clip not found");
    const int sampleId = audioEngine->getMixEngine().getSampleIdForRegion(clip->regionId);
    if (sampleId < 0)              return makeFailure("sample not loaded");

    // The silence that matters is the silence THIS CLIP plays first, so it is
    // measured over the clip's own source window — where it starts in the
    // sample (syllable start + regionOffset, exactly as
    // MixEngine::buildClipCacheKey places it) and how much source it consumes
    // (duration / stretchRatio). Measuring from sample 0 and adding the result
    // to regionOffset trimmed an already-trimmed clip a second time, and cut
    // into any clip that started past the sample's opening silence (the right
    // half of a split, a syllable clip, a clip trimmed by hand).
    const double bpm        = audioEngine->getTransport().getBPM();
    const double bufferRate = sampleBank->getSampleBufferRate(sampleId);
    if (!(bpm > 0.0) || !(bufferRate > 0.0)) return makeFailure("invalid sample");

    double windowStartSec = xleth::anchoring::ticksToSeconds(
        std::max<int64_t>(0, clip->regionOffset.ticks), bpm);
    if (clip->syllableIndex >= 0) {
        const SampleRegion* region = g_timeline->getRegion(clip->regionId);
        if (region && clip->syllableIndex < static_cast<int>(region->syllables.size()))
            windowStartSec += region->syllables[static_cast<size_t>(clip->syllableIndex)].startTime;
    }
    const double windowLengthSec =
        xleth::anchoring::ticksToSeconds(clip->duration.ticks, bpm)
        / xleth::anchoring::effectiveStretchRatio(clip->stretchRatio);

    const int64_t windowStart  = static_cast<int64_t>(std::floor(windowStartSec * bufferRate));
    const int64_t windowLength = static_cast<int64_t>(std::llround(windowLengthSec * bufferRate));

    // A reversed clip plays its window backwards: what it plays first is the
    // END of the window, so that is the end the silence is counted from.
    const bool reversed = clip->reversed;
    int64_t silenceSamples = sampleBank->countEdgeSilence(
        sampleId, thresholdDb, windowStart, windowLength, reversed);
    if (silenceSamples < 0)        return makeFailure("invalid sample");

    // Samples → ticks at the buffer's own rate.
    int64_t silenceTicks = 0;
    if (silenceSamples > 0) {
        // AV_ROUND_ZERO keeps the truncation of the old double expression, so
        // the trim never eats a partial tick of audio.
        silenceTicks = RenderClock::sampleToPPQ(
            silenceSamples, static_cast<int>(std::llround(bufferRate)), bpm, AV_ROUND_ZERO);
    }

    if (silenceTicks <= 0) {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, true));
        o.Set("trimmed", JsonApi::Number::New(env, 0));
        log.done("trimmed=0");
        return o;
    }

    // silenceTicks came from a sample count, so it is a SOURCE-domain length. The
    // regionOffset advances by that, but the duration is TIMELINE-domain: skipping
    // silenceTicks of source removes silenceTicks * stretchRatio of timeline, so a
    // stretched clip must shrink by the scaled amount to leave its audible content
    // ending where it did (see model/ClipSourceAnchor.h). Equal at unity ratio.
    int64_t durationTrimTicks =
        xleth::anchoring::timelineTicksForSourceTicks(silenceTicks, clip->stretchRatio);

    // Clamp so at least a minimal audible tail remains (1/32 note ≈ 120 ticks).
    constexpr int64_t kMinClipTicks = 120;
    if (durationTrimTicks >= clip->duration.ticks - kMinClipTicks) {
        durationTrimTicks = std::max<int64_t>(0, clip->duration.ticks - kMinClipTicks);
        silenceTicks = xleth::anchoring::sourceTicksForTimelineTicks(
            durationTrimTicks, clip->stretchRatio);
    }

    std::cout << "[AutoTrim] clipId=" << clipId
              << " silence=" << silenceSamples << " samples ("
              << silenceTicks << " source ticks, "
              << durationTrimTicks << " timeline ticks at "
              << clip->stretchRatio << "x)\n" << std::flush;

    // Forward clip: the window's start moves past the silence. Reversed clip:
    // the silence is at the window's end, so the window only gets shorter.
    g_undoManager->execute(
        std::make_unique<AutoTrimClipCommand>(clipId, reversed ? 0 : silenceTicks, durationTrimTicks),
        *g_timeline);
    if (audioEngine) audioEngine->getMixEngine().invalidateClipCache(clipId, "autoTrimClip");

    // Re-read clip state for return payload.
    const Clip* updated = g_timeline->getClip(clipId);
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("success",     JsonApi::Boolean::New(env, true));
    o.Set("trimmed",     JsonApi::Number::New(env, static_cast<double>(silenceTicks)));
    if (updated) {
        o.Set("newOffset",   JsonApi::Number::New(env, static_cast<double>(updated->regionOffset.ticks)));
        o.Set("newDuration", JsonApi::Number::New(env, static_cast<double>(updated->duration.ticks)));
        // Post-state, so the renderer splices this one clip in.
        o.Set("clip", clipToJs(env, *updated));
    }
    log.done("trimmed=" + std::to_string(silenceTicks));
    return o;
}
