// XlethSvcRegions.cpp — Source, region and syllable RPC handlers.

#include "commands/TimelineCommands.h"
#include "commands/UndoManager.h"
#include "model/Timeline.h"

#include <cstdint>
#include <memory>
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
#include "service/XlethSvcProxy.h"
#include "service/XlethSvcRegions.h"

using namespace xleth::svc;

JsonApi::Value Timeline_GetSources(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    auto sources = g_timeline->getAllSources();
    JsonApi::Array arr = JsonApi::Array::New(env, sources.size());
    for (size_t i = 0; i < sources.size(); ++i) {
        const SourceMedia& s = *sources[i];
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("id",         JsonApi::Number::New(env, s.id));
        o.Set("filePath",   JsonApi::String::New(env, s.filePath));
        o.Set("fileName",   JsonApi::String::New(env, s.fileName));
        o.Set("duration",   JsonApi::Number::New(env, s.duration));
        o.Set("width",      JsonApi::Number::New(env, s.width));
        o.Set("height",     JsonApi::Number::New(env, s.height));
        o.Set("fps",        JsonApi::Number::New(env, s.fps));
        o.Set("hasVideo",   JsonApi::Boolean::New(env, s.hasVideo));
        o.Set("proxyReady", JsonApi::Boolean::New(env, s.proxyReady));
        arr.Set(static_cast<uint32_t>(i), o);
    }
    return arr;
}

JsonApi::Value Timeline_GetRegions(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    auto regions = g_timeline->getAllRegions();
    JsonApi::Array arr = JsonApi::Array::New(env, regions.size());
    for (size_t i = 0; i < regions.size(); ++i)
        arr.Set(static_cast<uint32_t>(i), regionToJs(env, *regions[i]));
    return arr;
}

JsonApi::Value Timeline_GetRegionsByLabel(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsString()) {
        JsonApi::TypeError::New(env, "timeline_getRegionsByLabel(label: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    SampleLabel label = stringToSampleLabel(info[0].As<JsonApi::String>().Utf8Value());
    auto regions = g_timeline->getRegionsByLabel(label);
    JsonApi::Array arr = JsonApi::Array::New(env, regions.size());
    for (size_t i = 0; i < regions.size(); ++i)
        arr.Set(static_cast<uint32_t>(i), regionToJs(env, *regions[i]));
    return arr;
}

// timeline_getRegionAudioInfo(regionId)
//   → { audioFilePath, numSamples, originalSampleRate, duration, engineSampleRate } | null
// Region-keyed variant of Timeline_GetPatternAudioInfo. Used by SamplerPanel
// opened from the Sample Selector (which has no pattern in scope).
JsonApi::Value Timeline_GetRegionAudioInfo(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline || !audioEngine || !sampleBank) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_getRegionAudioInfo(regionId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int regionId = info[0].As<JsonApi::Number>().Int32Value();
    // Optional trailing slotIndex: the Sample tab reports the SELECTED slot so
    // its waveform, length and rate describe the layer being edited. Omitted
    // ⇒ slot 0, the pre-slot behaviour.
    const int slotIndex = (info.Length() >= 2 && info[1].IsNumber())
                        ? info[1].As<JsonApi::Number>().Int32Value() : 0;
    const SampleRegion* r = g_timeline->getRegion(regionId);
    if (!r) return env.Null();

    const double engineSR = audioEngine->getSampleRate();
    const int sampleBankId =
        audioEngine->getMixEngine().getSampleIdForRegionSlot(regionId, slotIndex);

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("audioFilePath",
            slotIndex > 0 ? r->slot(slotIndex).audioFilePath : r->audioFilePath);
    out.Set("slotIndex",          slotIndex);
    out.Set("engineSampleRate",   engineSR);

    // A slot with an active PREP bake plays the BAKED buffer, so its length is
    // the one every trim / loop index is measured against. Reporting the raw
    // length here would put the editor's knob ranges — and so its loop points —
    // in the wrong coordinate space entirely.
    const auto prepared =
        audioEngine->getMixEngine().getPreparedSlotBuffer(regionId, slotIndex);
    out.Set("prepared", JsonApi::Boolean::New(env, prepared.buffer != nullptr));

    if (prepared.buffer != nullptr) {
        const auto sInfo = (sampleBankId >= 0 && sampleBank != nullptr)
                         ? sampleBank->getSampleInfo(sampleBankId)
                         : SampleBank::SampleInfo{};
        const int numSamples = prepared.buffer->getNumSamples();
        const double duration = engineSR > 0.0
                              ? static_cast<double>(numSamples) / engineSR : 0.0;
        out.Set("numSamples",         numSamples);
        out.Set("originalSampleRate", sInfo.originalSampleRate);
        out.Set("duration",           duration);
        out.Set("rawNumSamples",      sInfo.numSamples);   // what the bake started from
    } else if (sampleBankId >= 0 && sampleBank != nullptr) {
        const auto sInfo = sampleBank->getSampleInfo(sampleBankId);
        const double duration = engineSR > 0.0
                              ? static_cast<double>(sInfo.numSamples) / engineSR
                              : 0.0;
        out.Set("numSamples",         sInfo.numSamples);
        out.Set("originalSampleRate", sInfo.originalSampleRate);
        out.Set("duration",           duration);
        out.Set("rawNumSamples",      sInfo.numSamples);
    } else {
        out.Set("numSamples",         0);
        out.Set("originalSampleRate", 0);
        out.Set("duration",           0.0);
        out.Set("rawNumSamples",      0);
    }
    return out;
}

// timeline_addRegion({ sourceId?, name, label?, startTime?, endTime?, audioFilePath? }) → id
JsonApi::Value Timeline_AddRegion(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_addRegion({ name, label?, sourceId?, startTime?, endTime?, audioFilePath? })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.addRegion");

    SampleRegion region = jsToRegion(info[0].As<JsonApi::Object>());
    g_undoManager->execute(std::make_unique<AddRegionCommand>(region), *g_timeline);

    auto regions = g_timeline->getAllRegions();
    int newId = regions.empty() ? -1 : regions.back()->id;
    log.done(std::to_string(newId));
    return JsonApi::Number::New(env, newId);
}

// timeline_modifyRegion(id, { name?, label?, startTime?, endTime?, ... })
void Timeline_ModifyRegion(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_modifyRegion(id: number, region: object)")
            .ThrowAsJavaScriptException();
        return;
    }
    int id = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.modifyRegion");

    // Snapshot the region's trim range before executing so we can detect
    // whether a proxy-invalidating change occurred (startTime/endTime).
    double oldStartTime = 0.0, oldEndTime = 0.0;
    bool hadRegion = false;
    if (const SampleRegion* prev = g_timeline->getRegion(id)) {
        oldStartTime = prev->startTime;
        oldEndTime   = prev->endTime;
        hadRegion    = true;
    }

    // Patch semantics: start from the stored region so unparsed fields survive.
    SampleRegion newState = jsToRegion(info[1].As<JsonApi::Object>(),
                                       g_timeline->getRegion(id));
    g_undoManager->execute(
        std::make_unique<ModifyRegionCommand>(id, newState, *g_timeline),
        *g_timeline);
    // The patch can carry slot (sampler) settings. Rebuild this region's
    // samplers if it did; a rename or a label change rebuilds nothing.
    refreshStaleSamplers();

    // If the quote's trim window changed, any existing proxy no longer maps
    // to the right source range — invalidate it and, if the region is still
    // referenced by a clip on a non-Chorus/non-Crash cell, schedule a fresh
    // transcode with the new bounds.
    if (hadRegion) {
        const SampleRegion* now = g_timeline->getRegion(id);
        if (now && (now->startTime != oldStartTime || now->endTime != oldEndTime)) {
            invalidateRegionProxy(id);
            // NOTE: invalidateRegionProxy releases syncEventsMutex before
            // returning — safe to call maybeEnqueueRegionProxy after.
            // maybeEnqueueRegionProxy does NOT take syncEventsMutex today
            // (reads region data lock-free, delegates to ProxyManager which
            // has its own internal mutex). If that ever changes, this
            // ordering will deadlock — keep the two calls sequential and
            // unlocked, or refactor into one helper that takes the lock
            // exactly once.
            const GridLayout& gl = g_timeline->getGridLayout();
            std::unordered_set<int> fullscreenTracks;
            for (const auto& fl : gl.fullscreenLayers) {
                if (fl.trackId >= 0 && !fl.hasBox) fullscreenTracks.insert(fl.trackId);
            }
            for (const Clip* c : g_timeline->getAllClips()) {
                if (!c || c->regionId != id) continue;
                // Skip clips on tracks referenced by any fullscreen layer —
                // those tracks always stream the original, never the proxy.
                if (fullscreenTracks.count(c->trackId)) continue;
                maybeEnqueueRegionProxy(id, c->trackId);
                break;  // dedup in ProxyManager; one trigger is enough
            }
        }
    }

    log.done();
}

// timeline_setSyllables(id, syllables[]) — undoable
void Timeline_SetSyllables(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_setSyllables(id: number, syllables: array)")
            .ThrowAsJavaScriptException();
        return;
    }
    int id = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.setSyllables");

    JsonApi::Array arr = info[1].As<JsonApi::Array>();
    std::vector<SampleRegion::Syllable> syllables;
    syllables.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        if (arr.Get(i).IsObject())
            syllables.push_back(jsToSyllable(arr.Get(i).As<JsonApi::Object>()));
    }

    g_undoManager->execute(
        std::make_unique<SetSyllablesCommand>(id, std::move(syllables), *g_timeline),
        *g_timeline);
    // A processed clip renders from its syllable's start; unmoved ones keep their buffer.
    refreshAllClipCaches();
    log.done(std::to_string(arr.Length()));
}

// timeline_getSyllables(id) → syllables[]
JsonApi::Value Timeline_GetSyllables(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_getSyllables(id: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int id = info[0].As<JsonApi::Number>().Int32Value();

    const SampleRegion* r = g_timeline->getRegion(id);
    if (!r) return JsonApi::Array::New(env, 0);

    JsonApi::Array arr = JsonApi::Array::New(env, r->syllables.size());
    for (size_t i = 0; i < r->syllables.size(); ++i)
        arr.Set((uint32_t)i, syllableToJs(env, r->syllables[i]));
    return arr;
}

// timeline_removeRegion(id)
void Timeline_RemoveRegion(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_removeRegion(id: number)").ThrowAsJavaScriptException();
        return;
    }
    int id = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.removeRegion");
    // Same as removeTrack: only drags whose clip uses the region going away.
    for (auto it = g_clipControlEdits.begin(); it != g_clipControlEdits.end(); ) {
        const Clip* editedClip = g_timeline->getClip(it->second.clipId);
        if (!editedClip || editedClip->regionId == id) {
            restoreClipControlEditSession(it->second);
            it = g_clipControlEdits.erase(it);
        } else {
            ++it;
        }
    }
    g_undoManager->execute(std::make_unique<RemoveRegionCommand>(id, *g_timeline), *g_timeline);
    // Drop the samplers that played it (playback and preview); they used to
    // keep sounding from their own PCM copy. Undo rebuilds them.
    refreshStaleSamplers();
    log.done();
}
