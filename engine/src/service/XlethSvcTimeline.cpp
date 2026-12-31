// XlethSvcTimeline.cpp — Tempo, loop region, stretch method, sampler status and undo RPC handlers.

#include "commands/TimelineCommands.h"
#include "commands/UndoManager.h"
#include "model/Timeline.h"
#include "render/RenderClock.h"
#include "video/FrameServer.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcHelpers.h"
#include "service/XlethSvcClips.h"
#include "service/XlethSvcColorGrade.h"
#include "service/XlethSvcTimeline.h"

using namespace xleth::svc;

// timeline_getSlotBakeStatus(regionId?: number)
//   → { pending: [{regionId, slotIndex}], analysing: [slotIndex], changed: boolean }
//
// Pumps the bake pipeline (pumpSlotBakes) and reports. `changed` means a baked
// buffer was swapped in since the previous status call - by this pump or by the
// transport poll's - so the caller can refetch the waveform and the (now
// baked-length) sample bounds. `analysing` (only with a regionId) lists that
// region's slots whose XLETH voice-engine analysis is still running: they play
// classic resample until it lands.
//
// Omit regionId to report every pending bake; pass one to filter.
JsonApi::Value Timeline_GetSlotBakeStatus(const JsonApi::CallbackInfo& info)
{
    auto env = info.Env();
    JsonApi::Object out = JsonApi::Object::New(env);
    if (!audioEngine) {
        out.Set("pending", JsonApi::Array::New(env, 0));
        out.Set("changed", JsonApi::Boolean::New(env, false));
        return out;
    }

    const int filterRegion = (info.Length() >= 1 && info[0].IsNumber())
                           ? info[0].As<JsonApi::Number>().Int32Value() : -1;

    auto& mix = audioEngine->getMixEngine();
    pumpSlotBakes();
    // Sticky: the transport poll may have done the publishing since our last call.
    const bool changed = mix.consumeSlotBakeChange();

    const auto jobs = mix.getPendingSlotBakes();
    JsonApi::Array arr = JsonApi::Array::New(env);
    uint32_t n = 0;
    for (const auto& j : jobs) {
        if (filterRegion >= 0 && j.regionId != filterRegion) continue;
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("regionId",  JsonApi::Number::New(env, j.regionId));
        o.Set("slotIndex", JsonApi::Number::New(env, j.slotIndex));
        arr.Set(n++, o);
    }
    out.Set("pending", arr);
    JsonApi::Array analysing = JsonApi::Array::New(env);
    if (filterRegion >= 0) {
        uint32_t k = 0;
        for (int slot = 0; slot < MAX_SAMPLE_SLOTS; ++slot)
            if (mix.isVoiceAnalysisPending(filterRegion, slot))
                analysing.Set(k++, JsonApi::Number::New(env, slot));
    }
    out.Set("analysing", analysing);
    out.Set("changed", JsonApi::Boolean::New(env, changed));
    return out;
}

// timeline_getSamplerPlayPositions(regionId) -> { positions: number[] }
//
// Where each of a region's slots is currently reading from, in SOURCE samples,
// or -1 for a slot that is not sounding. Drives the playhead on the sampler
// editor's waveform.
//
// Reads the PREVIEW sampler, not a track's playback sampler: the editor's
// audition (timeline_previewNote, which the panel's keyboard drives) is exactly
// what plays through that instance, so this reports the notes the user is
// actually auditioning rather than whatever the arrangement happens to be
// doing on the same region.
//
// A poll, not a push: the value is advisory UI telemetry published once per
// audio block, and the panel only asks for it while a note is held.
JsonApi::Value Timeline_GetSamplerPlayPositions(const JsonApi::CallbackInfo& info)
{
    auto env = info.Env();
    JsonApi::Object out = JsonApi::Object::New(env);
    JsonApi::Array arr = JsonApi::Array::New(env);

    if (!audioEngine || info.Length() < 1 || !info[0].IsNumber()) {
        out.Set("positions", arr);
        return out;
    }

    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    Sampler* s = audioEngine->getMixEngine().getPreviewSamplerPtr(regionId);
    if (s == nullptr) {
        // No preview sampler for this region yet (nothing auditioned since it
        // was opened). An empty array, not an error — the panel treats that as
        // "no playhead", which is the truth.
        out.Set("positions", arr);
        return out;
    }

    for (int i = 0; i < MAX_SAMPLE_SLOTS; ++i) {
        arr.Set(static_cast<uint32_t>(i),
                JsonApi::Number::New(env, static_cast<double>(s->playPositionForSlot(i))));
    }
    out.Set("positions", arr);
    return out;
}

// ─────────────────────────────────────────────────────────────────────────────
// Phase 1 — Timeline queries
// ─────────────────────────────────────────────────────────────────────────────

JsonApi::Value Timeline_GetBPM(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    return JsonApi::Number::New(env, g_timeline->getBPM());
}

// timeline_getGlobalStretchMethod() -> number
JsonApi::Value Timeline_GetGlobalStretchMethod(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    return JsonApi::Number::New(env, g_timeline->getGlobalStretchMethod());
}

// timeline_setGlobalStretchMethod(method: number) -> void
void Timeline_SetGlobalStretchMethod(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_setGlobalStretchMethod(method: number)")
            .ThrowAsJavaScriptException();
        return;
    }

    const int method = info[0].As<JsonApi::Number>().Int32Value();
    const int before = g_timeline->getGlobalStretchMethod();
    g_timeline->setGlobalStretchMethod(method);
    const int sanitized = g_timeline->getGlobalStretchMethod();
    if (sanitized != before && g_undoManager) g_undoManager->markDirty();
    if (audioEngine) {
        auto& mix = audioEngine->getMixEngine();
        mix.setGlobalStretchMethod(sanitized);
        mix.invalidateAllGlobalMethodClips();
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Phase 1 — Timeline mutations (all via UndoManager)
// ─────────────────────────────────────────────────────────────────────────────

// ── Loop / render region ──────────────────────────────────────────────────────

void syncTransportLoopFromTimeline()
{
    if (!audioEngine || !g_timeline) return;
    const LoopRegion& lr = g_timeline->getLoopRegion();
    Transport& t = audioEngine->getTransport();
    const double bpm = t.getBPM();
    const int    sr  = static_cast<int>(t.getSampleRate());
    // ticks -> samples, TRUNCATED toward zero — not RenderClock's half-away
    // default. The trap's bounds must land in the same sample domain as the
    // pattern-note dispatch in MixEngine::processPatternBlock, which resolves a
    // note tick with ppqToSample(..., AV_ROUND_ZERO). Rounding the bounds up
    // while notes round down puts loopStartSamples one sample AFTER a note on
    // the loop-start tick, and the note's sample-membership filter then drops
    // it on every lap.
    const int64_t startSamples =
        RenderClock::ppqToSample(lr.startTick, sr, bpm, AV_ROUND_ZERO);
    const int64_t endSamples   =
        RenderClock::ppqToSample(lr.endTick,   sr, bpm, AV_ROUND_ZERO);
    t.setLoopBounds(startSamples, endSamples, lr.loopEnabled);
}

// timeline_getLoopRegion() → { startTick, endTick, loopEnabled, renderOrigin,
//                              tailMode, tailThresholdDb, tailMaxSeconds,
//                              renderScoped (derived, read-only) }
JsonApi::Value Timeline_GetLoopRegion(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const LoopRegion& lr = g_timeline->getLoopRegion();
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("startTick",       JsonApi::Number::New(env, static_cast<double>(lr.startTick)));
    o.Set("endTick",         JsonApi::Number::New(env, static_cast<double>(lr.endTick)));
    o.Set("loopEnabled",     JsonApi::Boolean::New(env, lr.loopEnabled));
    o.Set("renderOrigin",    JsonApi::String::New(env, loopRenderOriginToString(lr.renderOrigin)));
    o.Set("tailMode",        JsonApi::String::New(env, loopTailModeToString(lr.tailMode)));
    o.Set("tailThresholdDb", JsonApi::Number::New(env, lr.tailThresholdDb));
    o.Set("tailMaxSeconds",  JsonApi::Number::New(env, lr.tailMaxSeconds));
    // Derived — never stored. Exposed read-only so the UI never persists it.
    o.Set("renderScoped",    JsonApi::Boolean::New(env, g_timeline->isRenderScoped()));
    return o;
}

// timeline_setLoopRegion(region, minLengthTicks) — undo-tracked, syncs transport.
// region may be a partial patch; absent fields keep their current values.
void Timeline_SetLoopRegion(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_setLoopRegion(region: object, minLengthTicks?: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    JsonApi::Object o = info[0].As<JsonApi::Object>();
    LoopRegion r = g_timeline->getLoopRegion();  // start from current; patch fields
    if (o.Has("startTick"))
        r.startTick = static_cast<int64_t>(o.Get("startTick").As<JsonApi::Number>().DoubleValue());
    if (o.Has("endTick"))
        r.endTick = static_cast<int64_t>(o.Get("endTick").As<JsonApi::Number>().DoubleValue());
    if (o.Has("loopEnabled"))
        r.loopEnabled = o.Get("loopEnabled").As<JsonApi::Boolean>().Value();
    if (o.Has("renderOrigin"))
        r.renderOrigin = stringToLoopRenderOrigin(o.Get("renderOrigin").As<JsonApi::String>().Utf8Value());
    if (o.Has("tailMode"))
        r.tailMode = stringToLoopTailMode(o.Get("tailMode").As<JsonApi::String>().Utf8Value());
    if (o.Has("tailThresholdDb"))
        r.tailThresholdDb = o.Get("tailThresholdDb").As<JsonApi::Number>().DoubleValue();
    if (o.Has("tailMaxSeconds"))
        r.tailMaxSeconds = o.Get("tailMaxSeconds").As<JsonApi::Number>().DoubleValue();

    int64_t minLen = 1;
    if (info.Length() >= 2 && info[1].IsNumber())
        minLen = static_cast<int64_t>(info[1].As<JsonApi::Number>().DoubleValue());

    BridgeCallLog log("timeline.setLoopRegion");
    g_undoManager->execute(
        std::make_unique<SetLoopRegionCommand>(r, minLen, *g_timeline), *g_timeline);
    syncTransportLoopFromTimeline();
    log.done("");
}

// timeline_setBPM(bpm) — undo-tracked BPM change, syncs transport
void Timeline_SetBPM(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_setBPM(bpm: number)").ThrowAsJavaScriptException();
        return;
    }
    double bpm = info[0].As<JsonApi::Number>().DoubleValue();
    BridgeCallLog log("timeline.setBPM");

    // Every tick/second conversion divides by the tempo, and the tempo-locked
    // stretch rescale divides the old tempo by the new one: a zero, negative or
    // non-finite BPM turned stretch ratios into NaN and negative numbers that
    // were then saved with the project. The transport bar offers 20..999; this
    // is the engine's own, wider, floor and ceiling.
    if (!std::isfinite(bpm) || bpm < 1.0 || bpm > 2000.0) {
        JsonApi::RangeError::New(env, "timeline_setBPM: bpm must be between 1 and 2000")
            .ThrowAsJavaScriptException();
        return;
    }

    g_undoManager->execute(std::make_unique<SetBPMCommand>(bpm, *g_timeline), *g_timeline);
    // Sync live transport to match the timeline's committed BPM
    audioEngine->getTransport().setBPM(g_timeline->getBPM());
    // The command's own hook flagged a rebuild BEFORE the transport caught up,
    // and the rebuild reads the transport's tempo; flag it again so a rebuild
    // that ran in between is redone at the right one.
    g_videoEventsDirty.store(true, std::memory_order_release);
    // Loop bounds are tick-based; re-derive sample bounds at the new tempo.
    syncTransportLoopFromTimeline();
    // Invalidate all stretched clips on BPM change. Required because the render
    // loop never submits new jobs on cache miss — only explicit invalidation
    // triggers job resubmission. Without this, stretched clips fall back to raw
    // PCM permanently after a tempo change.
    // tempoLocked clips also have their stretchRatio rescaled by SetBPMCommand,
    // so their new job picks up both the corrected ratio and the new durationSamples.
    if (audioEngine && g_timeline) {
        for (const Clip* c : g_timeline->getAllClips()) {
            if (!c) continue;
            if (audioEngine->getMixEngine().clipNeedsCacheRender(*c))
                audioEngine->getMixEngine().invalidateClipCache(c->id, "setBPM");
        }
    }
    log.done(std::to_string(bpm));
}

// timeline_getTempoLocked() → boolean
JsonApi::Value Timeline_GetTempoLocked(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    return JsonApi::Boolean::New(env, g_timeline->getTempoLocked());
}

// timeline_setTempoLocked(locked: boolean) → void
void Timeline_SetTempoLocked(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsBoolean()) {
        JsonApi::TypeError::New(env, "timeline_setTempoLocked(locked: boolean)")
            .ThrowAsJavaScriptException();
        return;
    }
    const bool locked = info[0].As<JsonApi::Boolean>().Value();
    if (locked != g_timeline->getTempoLocked() && g_undoManager) g_undoManager->markDirty();
    g_timeline->setTempoLocked(locked);
}

// ─────────────────────────────────────────────────────────────────────────────
// Phase 1 — Undo / Redo
// ─────────────────────────────────────────────────────────────────────────────

static std::set<int> timelineSourceIds()
{
    std::set<int> ids;
    for (const SourceMedia* s : g_timeline->getAllSources()) ids.insert(s->id);
    return ids;
}

// An undo or redo can bring media back or take it away (RemoveSourceCommand).
// Close and open its frame-server decoder to match.
static void followSourceChanges(const std::set<int>& before)
{
    const std::set<int> now = timelineSourceIds();
    if (now == before) return;
    for (int id : before)
        if (!now.count(id) && g_frameServer) g_frameServer->closeSource(id);

    bool restored = false;
    for (int id : now) {
        if (before.count(id)) continue;
        restored = true;
        if (g_frameServer && g_timeline->getSource(id)->hasVideo)
            g_frameServer->openSourceFromTimeline(id, *g_timeline);
    }
    if (!restored) return;
    // A proxy or poster that finished while its source was away was dropped, and
    // these sets allow one try per session. Let the video thread look again; a
    // file already on disk is picked up without a rebuild.
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    g_posterEnqueued.clear();
    g_proxyEnqueuedRegions.clear();
    g_thumbnailEnqueued.clear();
    g_sourcePreviewEnqueued.clear();
}

JsonApi::Value Undo_Undo(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_undoManager || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("undo.undo");
    restoreAndClearClipControlEdit();
    restoreAndClearColorGradeEdits();
    const std::set<int> sourcesBefore = timelineSourceIds();
    bool ok;
    {
        // Undo may touch GridLayout (grid-slot/chorus/crash/preview-fps commands) —
        // hold syncEventsMutex so the video thread sees consistent state.
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        ok = g_undoManager->undo(*g_timeline);
    }
    if (ok) followSourceChanges(sourcesBefore);
    // Sync transport BPM in case a SetBPMCommand was undone
    if (ok && audioEngine)
        audioEngine->getTransport().setBPM(g_timeline->getBPM());
    // Re-sync the loop trap in case a SetLoopRegionCommand (or BPM change) was undone.
    if (ok) syncTransportLoopFromTimeline();
    // Patterns may have been restored/mutated — rebuild samplers to stay in sync.
    if (ok) rebuildAllSamplers();
    if (ok) refreshAllClipCaches();
    // Routing commands (routes, sends, sidechain) may have been undone: re-sync
    // the sidechain key buses and the live latency snapshot. Idempotent.
    if (ok && isInitialised()) audioEngine->refreshLivePresentationLatency();
    log.done(ok ? "true" : "false (nothing to undo)");
    return JsonApi::Boolean::New(env, ok);
}

JsonApi::Value Undo_Redo(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_undoManager || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("undo.redo");
    restoreAndClearClipControlEdit();
    restoreAndClearColorGradeEdits();
    const std::set<int> sourcesBefore = timelineSourceIds();
    bool ok;
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        ok = g_undoManager->redo(*g_timeline);
    }
    if (ok) followSourceChanges(sourcesBefore);
    if (ok && audioEngine)
        audioEngine->getTransport().setBPM(g_timeline->getBPM());
    if (ok) syncTransportLoopFromTimeline();
    if (ok) rebuildAllSamplers();
    if (ok) refreshAllClipCaches();
    if (ok && isInitialised()) audioEngine->refreshLivePresentationLatency();
    log.done(ok ? "true" : "false (nothing to redo)");
    return JsonApi::Boolean::New(env, ok);
}

// undo_beginGroup(label?) → token
// Everything recorded until the matching undo_endGroup(token) becomes ONE undo
// entry. For gestures that take several calls (a bulk pitch shift, a bulk
// delete of pattern blocks): one Ctrl+Z reverses the gesture, and a gesture
// larger than the history cap can still be undone in full. See
// UndoManager::beginGroup for why an abandoned group cannot stay open.
JsonApi::Value Undo_BeginGroup(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_undoManager) return JsonApi::Number::New(env, 0);
    std::string label;
    if (info.Length() > 0 && info[0].IsString())
        label = info[0].As<JsonApi::String>().Utf8Value();
    return JsonApi::Number::New(env, g_undoManager->beginGroup(std::move(label)));
}

// undo_setGesture(active) → undefined
// The pointer went down (true) or up (false) anywhere in the app. One press is one
// undo entry for whatever live control it drags. See UndoManager, "Live edits".
JsonApi::Value Undo_SetGesture(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (g_undoManager && info.Length() > 0 && info[0].IsBoolean())
        g_undoManager->setGesture(info[0].As<JsonApi::Boolean>().Value());
    return env.Undefined();
}

// undo_endGroup(token) → bool  (false: that group was already closed)
JsonApi::Value Undo_EndGroup(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_undoManager || info.Length() < 1 || !info[0].IsNumber())
        return JsonApi::Boolean::New(env, false);
    const int token = info[0].As<JsonApi::Number>().Int32Value();
    return JsonApi::Boolean::New(env, g_undoManager->endGroup(token));
}

JsonApi::Value Undo_CanUndo(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_undoManager) return JsonApi::Boolean::New(env, false);
    return JsonApi::Boolean::New(env, g_undoManager->canUndo());
}

JsonApi::Value Undo_CanRedo(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_undoManager) return JsonApi::Boolean::New(env, false);
    return JsonApi::Boolean::New(env, g_undoManager->canRedo());
}

JsonApi::Value Undo_GetUndoDescription(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_undoManager) return JsonApi::String::New(env, "");
    return JsonApi::String::New(env, g_undoManager->getUndoDescription());
}

JsonApi::Value Undo_GetRedoDescription(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_undoManager) return JsonApi::String::New(env, "");
    return JsonApi::String::New(env, g_undoManager->getRedoDescription());
}
