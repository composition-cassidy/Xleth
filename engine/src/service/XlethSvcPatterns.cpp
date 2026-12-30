// XlethSvcPatterns.cpp — Pattern, pattern block, note, pattern audition and sampler RPC handlers.

#include "commands/AddNotesBatchCommand.h"
#include "commands/PatternBlockBatchCommands.h"
#include "commands/TimelineCommands.h"
#include "commands/UndoManager.h"
#include "dsp/AutoLoopPolicy.h"
#include "import/FscScoreParser.h"
#include "model/Timeline.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcHelpers.h"
#include "service/XlethSvcModelJson.h"
#include "service/XlethSvcPatterns.h"

using namespace xleth::svc;

// Look up a pattern's region and refresh every sampler pair bound to it.
// Used after pattern-level mutations (including Pattern.regionId changes).
static void refreshSamplerForPattern(int patternId)
{
    if (!audioEngine || !g_timeline) return;
    const Pattern* p = g_timeline->getPattern(patternId);
    if (p == nullptr) return;
    refreshSamplerForRegion(p->regionId);
}

// timeline_setPatternName(patternId, name) — undo-tracked rename
void Timeline_SetPatternName(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString()) {
        JsonApi::TypeError::New(env, "timeline_setPatternName(patternId: number, name: string)")
            .ThrowAsJavaScriptException();
        return;
    }
    int         patternId = info[0].As<JsonApi::Number>().Int32Value();
    std::string name      = info[1].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("timeline.setPatternName");

    g_undoManager->execute(
        std::make_unique<SetPatternNameCommand>(patternId, name, *g_timeline),
        *g_timeline);
    log.done(std::to_string(patternId) + "=\"" + name + "\"");
}

// timeline_setPatternRegion(patternId, regionId) — undo-tracked region change
void Timeline_SetPatternRegion(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_setPatternRegion(patternId: number, regionId: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    int patternId = info[0].As<JsonApi::Number>().Int32Value();
    int regionId  = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.setPatternRegion");

    g_undoManager->execute(
        std::make_unique<SetPatternRegionCommand>(patternId, regionId, *g_timeline),
        *g_timeline);
    refreshSamplerForPattern(patternId);
    log.done(std::to_string(patternId) + " region=" + std::to_string(regionId));
}

// ─────────────────────────────────────────────────────────────────────────────
// Pattern / PatternBlock / Note bridge methods
// ─────────────────────────────────────────────────────────────────────────────

// timeline_addPattern({ name, regionId, lengthTicks }) → patternId
// Note: sampler fields (rootNote/ADSR/loop/crossfade) now live on SampleRegion.
// Use timeline_updateSamplerSettings(regionId, …) to configure them.
JsonApi::Value Timeline_AddPattern(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_addPattern({ name, regionId, lengthTicks, ... })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.addPattern");

    JsonApi::Object o = info[0].As<JsonApi::Object>();
    Pattern p;
    if (o.Has("name") && o.Get("name").IsString())
        p.name = o.Get("name").As<JsonApi::String>().Utf8Value();
    p.regionId       = o.Get("regionId").As<JsonApi::Number>().Int32Value();
    p.length.ticks   = static_cast<int64_t>(o.Get("lengthTicks").As<JsonApi::Number>().DoubleValue());

    g_undoManager->execute(std::make_unique<AddPatternCommand>(p), *g_timeline);

    // Recover the newly assigned ID by scanning patterns for the max.
    int newId = -1;
    for (const auto& [id, pat] : g_timeline->getAllPatterns())
        if (id > newId) newId = id;
    refreshSamplerForPattern(newId);
    log.done(std::to_string(newId));
    return JsonApi::Number::New(env, newId);
}

// timeline_getPattern(patternId) → Pattern | null
JsonApi::Value Timeline_GetPattern(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_getPattern(id: number)").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int id = info[0].As<JsonApi::Number>().Int32Value();
    const Pattern* p = g_timeline->getPattern(id);
    if (!p) return env.Null();
    return patternToJs(env, *p);
}

// timeline_getPatternAudioInfo(patternId)
//   → { audioFilePath, numSamples, originalSampleRate, duration } | null
// Returns info needed by the UI to render a waveform for the pattern's sample
// and to map loop-point sample indices (engine-rate) onto pixel positions.
JsonApi::Value Timeline_GetPatternAudioInfo(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline || !audioEngine || !sampleBank) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_getPatternAudioInfo(patternId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int patternId = info[0].As<JsonApi::Number>().Int32Value();
    const Pattern* p = g_timeline->getPattern(patternId);
    if (!p) return env.Null();
    const SampleRegion* r = g_timeline->getRegion(p->regionId);
    if (!r) return env.Null();

    const double engineSR = audioEngine->getSampleRate();
    const int sampleBankId = audioEngine->getMixEngine().getSampleIdForRegion(p->regionId);

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("audioFilePath",      r->audioFilePath);
    out.Set("engineSampleRate",   engineSR);

    if (sampleBankId >= 0 && sampleBank != nullptr) {
        const auto sInfo = sampleBank->getSampleInfo(sampleBankId);
        const double duration = engineSR > 0.0
                              ? static_cast<double>(sInfo.numSamples) / engineSR
                              : 0.0;
        out.Set("numSamples",         sInfo.numSamples);
        out.Set("originalSampleRate", sInfo.originalSampleRate);
        out.Set("duration",           duration);
    } else {
        // Region not yet mapped to a SampleBank slot — UI still needs the file
        // path to render a waveform preview via getWaveformData.
        out.Set("numSamples",         0);
        out.Set("originalSampleRate", 0);
        out.Set("duration",           0.0);
    }
    return out;
}

// timeline_getAllPatterns() → Pattern[]
JsonApi::Value Timeline_GetAllPatterns(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const auto& patterns = g_timeline->getAllPatterns();
    JsonApi::Array arr = JsonApi::Array::New(env, patterns.size());
    uint32_t i = 0;
    for (const auto& [id, p] : patterns)
        arr.Set(i++, patternToJs(env, p));
    return arr;
}

// timeline_removePattern(id)
void Timeline_RemovePattern(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_removePattern(id: number)").ThrowAsJavaScriptException();
        return;
    }
    int id = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.removePattern");
    // Samplers are per-track now, so pattern deletion doesn't orphan a sampler
    // — the track still owns its sampler regardless of which pattern(s) it
    // references. Just execute the command and return.
    g_undoManager->execute(std::make_unique<RemovePatternCommand>(id, *g_timeline), *g_timeline);
    log.done();
}

// timeline_updateSamplerSettings(regionId, { rootNote?, attackMs?, decayMs?, sustain?,
//                                             releaseMs?, loopEnabled?, loopStart?,
//                                             loopEnd?, crossfadeEnabled? })
// Sampler settings are per-SampleRegion (per-instrument) — every pattern that
// binds to this region shares the same sampler and the same settings.
void Timeline_UpdateSamplerSettings(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_updateSamplerSettings(regionId: number, settings: object)")
            .ThrowAsJavaScriptException();
        return;
    }
    int regionId = info[0].As<JsonApi::Number>().Int32Value();
    const SampleRegion* r = g_timeline->getRegion(regionId);
    if (!r) {
        JsonApi::Error::New(env, "Region not found.").ThrowAsJavaScriptException();
        return;
    }
    JsonApi::Object o = info[1].As<JsonApi::Object>();
    BridgeCallLog log("timeline.updateSamplerSettings");

    // Start from the region's current settings so caller can supply a partial object.
    SamplerSettings s;
    s.slots            = r->slots;
    s.crossfadeEnabled = r->crossfadeEnabled;
    s.monoEnabled       = r->monoEnabled;
    s.portamentoEnabled = r->portamentoEnabled;
    s.portamentoTimeMs  = r->portamentoTimeMs;
    s.portamentoMode    = r->portamentoMode;
    s.portamentoCurve   = r->portamentoCurve;
    s.legatoEnabled     = r->legatoEnabled;
    s.voiceCount        = r->voiceCount;
    s.arpEnabled        = r->arpEnabled;
    s.arpTempoSync      = r->arpTempoSync;
    s.arpDivision       = r->arpDivision;
    s.arpFreeTimeMs     = r->arpFreeTimeMs;
    s.arpGate           = r->arpGate;
    s.arpRange          = r->arpRange;
    s.arpDirection      = r->arpDirection;
    s.modulation            = r->modulation;
    // ── Slot targeting ───────────────────────────────────────────────────────
    // A full `slots` array replaces the whole list (used by the slot list for
    // add/remove/reorder). Otherwise the flat per-sample keys patch ONE slot:
    // `slotIndex` if given, else slot 0 — which is exactly the pre-slot call
    // shape, so the existing Sample tab keeps working unchanged.
    if (o.Has("slots") && o.Get("slots").IsArray()) {
        JsonApi::Array arr = o.Get("slots").As<JsonApi::Array>();
        s.slots.clear();
        for (uint32_t i = 0; i < arr.Length() && s.slots.size() < MAX_SAMPLE_SLOTS; ++i) {
            if (!arr.Get(i).IsObject()) continue;
            SampleSlot slot;
            jsPatchSlot(arr.Get(i).As<JsonApi::Object>(), slot);
            s.slots.push_back(std::move(slot));
        }
        if (s.slots.empty()) s.slots.emplace_back();
    } else {
        int slotIndex = 0;
        if (o.Has("slotIndex") && o.Get("slotIndex").IsNumber())
            slotIndex = o.Get("slotIndex").As<JsonApi::Number>().Int32Value();
        if (s.slots.empty()) s.slots.emplace_back();
        if (slotIndex < 0 || slotIndex >= static_cast<int>(s.slots.size())) slotIndex = 0;
        jsPatchSlot(o, s.slots[static_cast<size_t>(slotIndex)], /*identity=*/false);
    }
    // The amp/pitch envelopes and three drawable LFOs are gone from the region —
    // they are the modulation system's job now (setSamplerModulation). Any old
    // keys a stale caller still sends are simply ignored.
    if (o.Has("crossfadeEnabled") && o.Get("crossfadeEnabled").IsBoolean())
        s.crossfadeEnabled = o.Get("crossfadeEnabled").As<JsonApi::Boolean>().Value();
    if (o.Has("monoEnabled")       && o.Get("monoEnabled").IsBoolean())
        s.monoEnabled       = o.Get("monoEnabled").As<JsonApi::Boolean>().Value();
    if (o.Has("portamentoEnabled") && o.Get("portamentoEnabled").IsBoolean())
        s.portamentoEnabled = o.Get("portamentoEnabled").As<JsonApi::Boolean>().Value();
    if (o.Has("portamentoTimeMs")  && o.Get("portamentoTimeMs").IsNumber())
        s.portamentoTimeMs  = o.Get("portamentoTimeMs").As<JsonApi::Number>().FloatValue();
    if (o.Has("portamentoMode")    && o.Get("portamentoMode").IsNumber())
        s.portamentoMode    = o.Get("portamentoMode").As<JsonApi::Number>().Int32Value();
    if (o.Has("portamentoCurve")   && o.Get("portamentoCurve").IsNumber())
        s.portamentoCurve   = o.Get("portamentoCurve").As<JsonApi::Number>().FloatValue();
    if (o.Has("legatoEnabled")     && o.Get("legatoEnabled").IsBoolean())
        s.legatoEnabled     = o.Get("legatoEnabled").As<JsonApi::Boolean>().Value();
    if (o.Has("voiceCount")        && o.Get("voiceCount").IsNumber())
        s.voiceCount        = o.Get("voiceCount").As<JsonApi::Number>().Int32Value();
    if (o.Has("arpEnabled")        && o.Get("arpEnabled").IsBoolean())
        s.arpEnabled        = o.Get("arpEnabled").As<JsonApi::Boolean>().Value();
    if (o.Has("arpTempoSync")      && o.Get("arpTempoSync").IsBoolean())
        s.arpTempoSync      = o.Get("arpTempoSync").As<JsonApi::Boolean>().Value();
    if (o.Has("arpDivision")       && o.Get("arpDivision").IsNumber())
        s.arpDivision       = o.Get("arpDivision").As<JsonApi::Number>().Int32Value();
    if (o.Has("arpFreeTimeMs")     && o.Get("arpFreeTimeMs").IsNumber())
        s.arpFreeTimeMs     = o.Get("arpFreeTimeMs").As<JsonApi::Number>().FloatValue();
    if (o.Has("arpGate")           && o.Get("arpGate").IsNumber())
        s.arpGate           = o.Get("arpGate").As<JsonApi::Number>().FloatValue();
    if (o.Has("arpRange")          && o.Get("arpRange").IsNumber())
        s.arpRange          = o.Get("arpRange").As<JsonApi::Number>().Int32Value();
    if (o.Has("arpDirection")      && o.Get("arpDirection").IsNumber())
        s.arpDirection      = o.Get("arpDirection").As<JsonApi::Number>().Int32Value();

    // Modulation system. Accepted here as well as through the dedicated
    // timeline_setSamplerModulation call, so a panel that already sends one
    // bulk settings object does not need a second RPC.
    if (o.Has("modulation") && o.Get("modulation").IsObject())
        jsPatchModConfig(o.Get("modulation").As<JsonApi::Object>(), s.modulation);

    g_undoManager->execute(std::make_unique<SetSamplerSettingsCommand>(regionId, s, *g_timeline),
                           *g_timeline);
    refreshSamplerForRegion(regionId);
    log.done();
}

// ─── Timeline_SetSamplerModulation ───────────────────────────────────────────
// Patch a sampler's modulation config. Routes through the SAME undoable
// SetSamplerSettingsCommand as every other sampler edit, so one Ctrl+Z restores
// the previous config wholesale — including a route list the user had just
// cleared. Returns the number of routes that were rejected as invalid plus the
// number that survived, so a UI bug shows up as a number instead of silence.
JsonApi::Value Timeline_SetSamplerModulation(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_setSamplerModulation(regionId: number, modulation: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    const SampleRegion* r = g_timeline->getRegion(regionId);
    if (!r) {
        JsonApi::Error::New(env, "Region not found.").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    SamplerSettings s = samplerSettingsFromRegion(*r);
    const int rejected = jsPatchModConfig(info[1].As<JsonApi::Object>(), s.modulation);

    g_undoManager->execute(
        std::make_unique<SetSamplerSettingsCommand>(regionId, s, *g_timeline), *g_timeline);
    refreshSamplerForRegion(regionId);

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("routeCount",     JsonApi::Number::New(env, s.modulation.numRoutes));
    out.Set("rejectedRoutes", JsonApi::Number::New(env, rejected));
    return out;
}

// ─── Timeline_GetSamplerModulation ───────────────────────────────────────────
JsonApi::Value Timeline_GetSamplerModulation(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_getSamplerModulation(regionId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const SampleRegion* r = g_timeline->getRegion(info[0].As<JsonApi::Number>().Int32Value());
    if (!r) {
        JsonApi::Error::New(env, "Region not found.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    return modConfigToJs(env, r->modulation);
}

// timeline_autoLoopForSelection(regionId, selStart?, selEnd?, slotIndex?)
//   → { valid, loopStart, loopEnd, crossfadeSamples, period, periodMultiple,
//       spanDriftCents, driftCutCents, spansConsidered, spansKept, longestSpan,
//       sampleDurationSec, engineSampleRate, gatesBound: string[], reason }
//
// Runs the selection-first AUTO loop policy (policy v2 port, dsp/AutoLoopPolicy.h)
// over the region's decoded ENGINE-domain buffer, then — when a loop is found —
// writes loopStart/loopEnd/crossfadeSamples (+ loopEnabled/crossfadeEnabled) to
// the region through the SAME undoable SetSamplerSettingsCommand path the manual
// knobs use, so AUTO is a single undo step and both the preview and playback
// samplers rebuild from it. selStart/selEnd are engine-buffer samples; passing
// selEnd <= selStart (or omitting them) auto-loops the whole sample.
//
// All work is on the UI action thread — allocations fine, never the audio
// callback. The engine rate is MEASURED (audioEngine->getSampleRate()), never
// assumed, because SampleBank stores at the device rate (44100 on some machines).
JsonApi::Value Timeline_AutoLoopForSelection(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager || !audioEngine || !sampleBank) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_autoLoopForSelection(regionId, selStart?, selEnd?, slotIndex?)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    const SampleRegion* r = g_timeline->getRegion(regionId);
    if (!r) { JsonApi::Error::New(env, "Region not found.").ThrowAsJavaScriptException(); return env.Undefined(); }

    // Optional 4th arg: which slot to analyse and write the loop onto.
    // Omitted ⇒ slot 0 (the pre-slot behaviour).
    const int slotIndex = (info.Length() >= 4 && info[3].IsNumber())
                        ? info[3].As<JsonApi::Number>().Int32Value() : 0;

    const double engineSR = audioEngine->getSampleRate();
    const int sampleBankId =
        audioEngine->getMixEngine().getSampleIdForRegionSlot(regionId, slotIndex);
    const juce::AudioBuffer<float>* buf =
        sampleBankId >= 0 ? sampleBank->getSample(sampleBankId) : nullptr;

    auto emit = [&](const xleth::dsp::AutoLoopResult& res, double durSec) {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("valid", res.valid);
        o.Set("loopStart",        static_cast<double>(res.loopStart));
        o.Set("loopEnd",          static_cast<double>(res.loopEnd));
        o.Set("crossfadeSamples", static_cast<double>(res.crossfadeSamples));
        o.Set("period",           res.period);
        o.Set("periodMultiple",   res.periodMultiple);
        o.Set("spanDriftCents",   res.spanDriftCents);
        o.Set("driftCutCents",    res.driftCutCents);
        o.Set("spansConsidered",  res.spansConsidered);
        o.Set("spansKept",        res.spansKept);
        o.Set("longestSpan",      static_cast<double>(res.longestSpan));
        o.Set("sampleDurationSec", durSec);
        o.Set("engineSampleRate", engineSR);
        o.Set("reason",           res.reason);
        JsonApi::Array gates = JsonApi::Array::New(env, res.gatesBound.size());
        for (size_t i = 0; i < res.gatesBound.size(); ++i)
            gates.Set(static_cast<uint32_t>(i), JsonApi::String::New(env, res.gatesBound[i]));
        o.Set("gatesBound", gates);
        return o;
    };

    if (!buf || buf->getNumSamples() == 0 || engineSR <= 0.0) {
        xleth::dsp::AutoLoopResult none;
        none.reason = "region has no decoded audio";
        return emit(none, 0.0);
    }

    const int N   = buf->getNumSamples();
    const int nch = buf->getNumChannels();
    const double durSec = static_cast<double>(N) / engineSR;

    // Merge to mono — the policy measures a single seam, and AUTO's target
    // (monophonic tonal material) has near-identical channels.
    std::vector<float> mono(static_cast<size_t>(N), 0.0f);
    for (int ch = 0; ch < nch; ++ch) {
        const float* src = buf->getReadPointer(ch);
        for (int i = 0; i < N; ++i) mono[static_cast<size_t>(i)] += src[i];
    }
    if (nch > 1) {
        const float inv = 1.0f / static_cast<float>(nch);
        for (int i = 0; i < N; ++i) mono[static_cast<size_t>(i)] *= inv;
    }

    int64_t selStart = 0, selEnd = N;
    if (info.Length() >= 3 && info[1].IsNumber() && info[2].IsNumber()) {
        selStart = static_cast<int64_t>(info[1].As<JsonApi::Number>().DoubleValue());
        selEnd   = static_cast<int64_t>(info[2].As<JsonApi::Number>().DoubleValue());
    }
    if (selEnd <= selStart) { selStart = 0; selEnd = N; }  // no selection → whole sample

    BridgeCallLog log("timeline.autoLoopForSelection");
    const xleth::dsp::AutoLoopResult res =
        xleth::dsp::autoLoopForSelection(mono.data(), N, engineSR, selStart, selEnd);

    if (res.valid) {
        SamplerSettings s = samplerSettingsFromRegion(*r);
        // Loop points are per-slot; sustained mode is sampler-level.
        s.crossfadeEnabled = true;
        if (s.slots.empty()) s.slots.emplace_back();
        const int target = (slotIndex >= 0 && slotIndex < static_cast<int>(s.slots.size()))
                         ? slotIndex : 0;
        SampleSlot& sl = s.slots[static_cast<size_t>(target)];
        sl.loopEnabled      = true;
        sl.loopStart        = res.loopStart;
        sl.loopEnd          = res.loopEnd;
        sl.crossfadeSamples = res.crossfadeSamples;
        g_undoManager->execute(std::make_unique<SetSamplerSettingsCommand>(regionId, s, *g_timeline),
                               *g_timeline);
        refreshSamplerForRegion(regionId);
    }
    log.done(res.valid ? "loop" : res.reason);
    return emit(res, durSec);
}

// timeline_addPatternBlock({ trackId, patternId, positionTicks, durationTicks, offsetTicks?, transposeSemis? })
//   → blockId, or -1 when the add was REFUSED and nothing was added: an unknown
//   track or pattern, or an exact {trackId, patternId, positionTicks} duplicate
//   of a block already on the timeline. Callers must check for -1 before using
//   the id; it is never the id of some other, existing block.
JsonApi::Value Timeline_AddPatternBlock(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_addPatternBlock({ trackId, patternId, positionTicks, durationTicks, offsetTicks?, loopEnabled?, transposeSemis? })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.addPatternBlock");

    JsonApi::Object o = info[0].As<JsonApi::Object>();
    PatternBlock b;
    b.trackId        = o.Get("trackId").As<JsonApi::Number>().Int32Value();
    b.patternId      = o.Get("patternId").As<JsonApi::Number>().Int32Value();
    b.position.ticks = static_cast<int64_t>(o.Get("positionTicks").As<JsonApi::Number>().DoubleValue());
    b.duration.ticks = static_cast<int64_t>(o.Get("durationTicks").As<JsonApi::Number>().DoubleValue());
    if (o.Has("offsetTicks") && o.Get("offsetTicks").IsNumber())
        b.offset.ticks = static_cast<int64_t>(o.Get("offsetTicks").As<JsonApi::Number>().DoubleValue());
    if (o.Has("loopEnabled") && o.Get("loopEnabled").IsBoolean())
        b.loopEnabled = o.Get("loopEnabled").As<JsonApi::Boolean>().Value();
    if (o.Has("transposeSemis") && o.Get("transposeSemis").IsNumber())
        b.transposeSemis = clampBlockTranspose(o.Get("transposeSemis").As<JsonApi::Number>().Int32Value());
    if (const TrackInfo* t = g_timeline->getTrack(b.trackId); t && t->isClone()) {
        JsonApi::Error::New(env, "timeline.addPatternBlock: track " + std::to_string(b.trackId)
                                 + " is a Clone (it plays its source's blocks)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    auto cmd = std::make_unique<AddPatternBlockCommand>(b);
    AddPatternBlockCommand* cmdPtr = cmd.get();   // stays alive after execute(), recorded or not
    g_undoManager->execute(std::move(cmd), *g_timeline);

    // A refused add is not applied (and not on the undo stack). Report it as -1:
    // "the newest block" below would be some OTHER block's id.
    if (!cmdPtr->shouldRecordInUndoHistory()) {
        bool known = false;
        for (const PatternBlock* e : g_timeline->getAllPatternBlocks())
            if (e->trackId == b.trackId && e->patternId == b.patternId
                && e->position.ticks == b.position.ticks) { known = true; break; }
        log.done(known ? "refused: a block already exists at the same track/pattern/position"
                       : "refused: track or pattern does not exist");
        return JsonApi::Number::New(env, -1);
    }

    auto blocks = g_timeline->getAllPatternBlocks();
    int newId = blocks.empty() ? -1 : blocks.back()->id;
    log.done(std::to_string(newId));
    return JsonApi::Number::New(env, newId);
}

// timeline_addPatternBlocksBatch([{ trackId, patternId, positionTicks, durationTicks,
//                                  offsetTicks?, loopEnabled?, transposeSemis? }, ...]) → PatternBlock[]
// Inserts N pattern blocks in ONE undoable command and ONE round trip, and
// hands back their post-state so the caller need not refetch.
//
// Ctrl+V / Ctrl+D used to run a serial for-loop of awaited addPatternBlock, plus
// a SECOND awaited setPatternBlockLoop for every looped block — a 64-block paste
// was 64+ stacked round trips and 64+ undo entries. loopEnabled rides on the
// block here, so the loop flag costs nothing: Timeline::addPatternBlock stores
// the whole struct. (The drag paths had already pipelined their calls with
// Promise.all; the keyboard paths never were.)
JsonApi::Value Timeline_AddPatternBlocksBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_addPatternBlocksBatch(blocks: Array)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.addPatternBlocksBatch");

    std::vector<PatternBlock> blocks = jsToPatternBlocks(info[0].As<JsonApi::Array>());
    if (blocks.empty()) { log.done("0"); return JsonApi::Array::New(env, 0); }

    auto cmd = std::make_unique<AddPatternBlocksBatchCommand>(std::move(blocks));
    AddPatternBlocksBatchCommand* cmdPtr = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);

    const auto& ids = cmdPtr->getAssignedIds();
    log.done(std::to_string(ids.size()));
    return patternBlocksByIdToJs(env, ids);
}

// timeline_pastePatternBlocksBatch({ removeBlockIds: [id,...], blocks: [...] })
//   → { blocks: PatternBlock[], removedIds: number[] }
// The atomic pattern-block paste: overwrite + insert as ONE undoable operation
// and ONE round trip, exactly like timeline_pasteClipsBatch. Splitting it into
// removes + adds left a single Ctrl+Z in the half-applied state between them.
JsonApi::Value Timeline_PastePatternBlocksBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_pastePatternBlocksBatch({ removeBlockIds?: number[], blocks: Array })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.pastePatternBlocksBatch");

    JsonApi::Object arg = info[0].As<JsonApi::Object>();

    std::vector<int> removeIds;
    if (arg.Has("removeBlockIds") && arg.Get("removeBlockIds").IsArray()) {
        JsonApi::Array r = arg.Get("removeBlockIds").As<JsonApi::Array>();
        removeIds.reserve(r.Length());
        for (uint32_t i = 0; i < r.Length(); i++) {
            if (!r.Get(i).IsNumber()) continue;
            removeIds.push_back(r.Get(i).As<JsonApi::Number>().Int32Value());
        }
    }

    std::vector<PatternBlock> blocks;
    if (arg.Has("blocks") && arg.Get("blocks").IsArray())
        blocks = jsToPatternBlocks(arg.Get("blocks").As<JsonApi::Array>());

    JsonApi::Object result = JsonApi::Object::New(env);
    if (blocks.empty() && removeIds.empty()) {
        result.Set("blocks", JsonApi::Array::New(env, 0));
        result.Set("removedIds", JsonApi::Array::New(env, 0));
        log.done("0");
        return result;
    }

    auto cmd = std::make_unique<ReplacePatternBlocksBatchCommand>(
        std::move(removeIds), std::move(blocks), *g_timeline);
    ReplacePatternBlocksBatchCommand* cmdPtr = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);

    result.Set("blocks", patternBlocksByIdToJs(env, cmdPtr->getAssignedIds()));
    result.Set("removedIds", intVectorToJs(env, cmdPtr->getRemovedIds()));
    log.done(std::to_string(cmdPtr->getAssignedIds().size()));
    return result;
}

// timeline_getPatternBlocks() → PatternBlock[]
JsonApi::Value Timeline_GetPatternBlocks(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    auto blocks = g_timeline->getAllPatternBlocks();
    JsonApi::Array arr = JsonApi::Array::New(env, blocks.size());
    for (size_t i = 0; i < blocks.size(); ++i)
        arr.Set(static_cast<uint32_t>(i), patternBlockToJs(env, *blocks[i]));
    return arr;
}

// timeline_removePatternBlock(id)
void Timeline_RemovePatternBlock(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_removePatternBlock(id: number)").ThrowAsJavaScriptException();
        return;
    }
    int id = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.removePatternBlock");
    g_undoManager->execute(std::make_unique<RemovePatternBlockCommand>(id, *g_timeline), *g_timeline);
    log.done();
}

// timeline_movePatternBlock(id, trackId, posTicks)
void Timeline_MovePatternBlock(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_movePatternBlock(id, trackId, posTicks)")
            .ThrowAsJavaScriptException();
        return;
    }
    int     id       = info[0].As<JsonApi::Number>().Int32Value();
    int     trackId  = info[1].As<JsonApi::Number>().Int32Value();
    int64_t posTicks = static_cast<int64_t>(info[2].As<JsonApi::Number>().DoubleValue());
    BridgeCallLog log("timeline.movePatternBlock");

    TickTime newPos; newPos.ticks = posTicks;
    g_undoManager->execute(std::make_unique<MovePatternBlockCommand>(id, trackId, newPos, *g_timeline),
                           *g_timeline);
    log.done();
}

// timeline_resizePatternBlock(id, durTicks)
void Timeline_ResizePatternBlock(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_resizePatternBlock(id, durTicks)")
            .ThrowAsJavaScriptException();
        return;
    }
    int     id       = info[0].As<JsonApi::Number>().Int32Value();
    int64_t durTicks = static_cast<int64_t>(info[1].As<JsonApi::Number>().DoubleValue());
    BridgeCallLog log("timeline.resizePatternBlock");

    TickTime newDur; newDur.ticks = durTicks;
    g_undoManager->execute(std::make_unique<ResizePatternBlockCommand>(id, newDur, *g_timeline),
                           *g_timeline);
    log.done();
}

// timeline_resizePatternBlockLeft(id, newPosTicks, newDurTicks, newOffsetTicks)
void Timeline_ResizePatternBlockLeft(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 4 || !info[0].IsNumber() || !info[1].IsNumber() ||
        !info[2].IsNumber() || !info[3].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_resizePatternBlockLeft(id, newPosTicks, newDurTicks, newOffsetTicks)")
            .ThrowAsJavaScriptException();
        return;
    }
    int     id             = info[0].As<JsonApi::Number>().Int32Value();
    int64_t newPosTicks    = static_cast<int64_t>(info[1].As<JsonApi::Number>().DoubleValue());
    int64_t newDurTicks    = static_cast<int64_t>(info[2].As<JsonApi::Number>().DoubleValue());
    int64_t newOffsetTicks = static_cast<int64_t>(info[3].As<JsonApi::Number>().DoubleValue());
    BridgeCallLog log("timeline.resizePatternBlockLeft");

    TickTime newPos; newPos.ticks = newPosTicks;
    TickTime newDur; newDur.ticks = newDurTicks;
    TickTime newOff; newOff.ticks = newOffsetTicks;
    g_undoManager->execute(
        std::make_unique<ResizePatternBlockLeftCommand>(id, newPos, newDur, newOff, *g_timeline),
        *g_timeline);
    log.done();
}

// timeline_setPatternBlockLoop(id, enabled)
void Timeline_SetPatternBlockLoop(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsBoolean()) {
        JsonApi::TypeError::New(env, "timeline_setPatternBlockLoop(id, enabled: boolean)")
            .ThrowAsJavaScriptException();
        return;
    }
    int  id      = info[0].As<JsonApi::Number>().Int32Value();
    bool enabled = info[1].As<JsonApi::Boolean>().Value();
    BridgeCallLog log("timeline.setPatternBlockLoop");
    g_undoManager->execute(std::make_unique<SetPatternBlockLoopCommand>(id, enabled, *g_timeline),
                           *g_timeline);
    log.done();
}

// timeline_transposePatternBlocksBatch(blockIds: number[], deltaSemis) → PatternBlock[]
// Moves every listed block by deltaSemis (clamped per block) in ONE undo entry and
// returns their post-state. Unknown ids are skipped: the renderer's list can be stale.
JsonApi::Value Timeline_TransposePatternBlocksBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsArray() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_transposePatternBlocksBatch(blockIds: number[], deltaSemis: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("timeline.transposePatternBlocksBatch");

    JsonApi::Array arr = info[0].As<JsonApi::Array>();
    std::vector<int> ids;
    ids.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); i++)
        if (arr.Get(i).IsNumber()) ids.push_back(arr.Get(i).As<JsonApi::Number>().Int32Value());

    g_undoManager->execute(std::make_unique<TransposePatternBlocksBatchCommand>(
                               ids, info[1].As<JsonApi::Number>().Int32Value(), *g_timeline),
                           *g_timeline);
    log.done(std::to_string(ids.size()));
    return patternBlocksByIdToJs(env, ids);
}

// timeline_addNote(patternId, { positionTicks, durationTicks, pitch, velocity? }) → noteId
JsonApi::Value Timeline_AddNote(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_addNote(patternId: number, note: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int patternId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.addNote");

    PatternNote n = jsToPatternNote(info[1].As<JsonApi::Object>());
    g_undoManager->execute(std::make_unique<AddNoteCommand>(patternId, n), *g_timeline);

    // Recover new note ID: it's the last note in the pattern.
    const Pattern* p = g_timeline->getPattern(patternId);
    int newId = (p && !p->notes.empty()) ? p->notes.back().id : -1;
    log.done(std::to_string(newId));
    return JsonApi::Number::New(env, newId);
}

// timeline_removeNote(patternId, noteId)
void Timeline_RemoveNote(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_removeNote(patternId, noteId)")
            .ThrowAsJavaScriptException();
        return;
    }
    int patternId = info[0].As<JsonApi::Number>().Int32Value();
    int noteId    = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.removeNote");
    g_undoManager->execute(std::make_unique<RemoveNoteCommand>(patternId, noteId, *g_timeline),
                           *g_timeline);
    log.done();
}

// timeline_moveNote(patternId, noteId, posTicks, pitch)
void Timeline_MoveNote(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 4 || !info[0].IsNumber() || !info[1].IsNumber()
        || !info[2].IsNumber() || !info[3].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_moveNote(patternId, noteId, posTicks, pitch)")
            .ThrowAsJavaScriptException();
        return;
    }
    int     patternId = info[0].As<JsonApi::Number>().Int32Value();
    int     noteId    = info[1].As<JsonApi::Number>().Int32Value();
    int64_t posTicks  = static_cast<int64_t>(info[2].As<JsonApi::Number>().DoubleValue());
    int     pitch     = info[3].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.moveNote");

    TickTime newPos; newPos.ticks = posTicks;
    g_undoManager->execute(
        std::make_unique<MoveNoteCommand>(patternId, noteId, newPos, pitch, *g_timeline),
        *g_timeline);
    log.done();
}

// timeline_moveNotesBatch(patternId, moves[])
// moves = [{ noteId, positionTicks, pitch }, ...]
// Folds N moves into a single undo entry.
void Timeline_MoveNotesBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_moveNotesBatch(patternId, moves: array)")
            .ThrowAsJavaScriptException();
        return;
    }
    int patternId = info[0].As<JsonApi::Number>().Int32Value();
    JsonApi::Array arr = info[1].As<JsonApi::Array>();
    std::vector<MoveNotesBatchCommand::Move> moves;
    moves.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        JsonApi::Value v = arr.Get(i);
        if (!v.IsObject()) continue;
        JsonApi::Object o = v.As<JsonApi::Object>();
        if (!o.Has("noteId") || !o.Has("positionTicks") || !o.Has("pitch")) continue;
        MoveNotesBatchCommand::Move m;
        m.noteId = o.Get("noteId").As<JsonApi::Number>().Int32Value();
        m.newPosition.ticks = static_cast<int64_t>(
            o.Get("positionTicks").As<JsonApi::Number>().DoubleValue());
        m.newPitch = o.Get("pitch").As<JsonApi::Number>().Int32Value();
        moves.push_back(m);
    }
    if (moves.empty()) return;
    BridgeCallLog log("timeline.moveNotesBatch");
    g_undoManager->execute(
        std::make_unique<MoveNotesBatchCommand>(patternId, std::move(moves), *g_timeline),
        *g_timeline);
    log.done();
}

// timeline_addNotesBatch(patternId, notes[])
// notes = [{ positionTicks, durationTicks, pitch, velocity, isSlide,
//            slideCurveCx?, slideCurveCy? }, ...]
// Inserts N notes into an existing pattern as a single undoable command.
// Returns the array of real note IDs the pattern assigned (one per inserted
// note, in insertion order). Invalid note entries are skipped defensively.
JsonApi::Value Timeline_AddNotesBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_addNotesBatch(patternId: number, notes: array)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int patternId = info[0].As<JsonApi::Number>().Int32Value();
    JsonApi::Array arr = info[1].As<JsonApi::Array>();

    std::vector<PatternNote> notes;
    notes.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        JsonApi::Value v = arr.Get(i);
        if (!v.IsObject()) continue;
        JsonApi::Object o = v.As<JsonApi::Object>();
        // Reject malformed entries: require the minimum geometry fields.
        if (!o.Has("positionTicks") || !o.Has("durationTicks") || !o.Has("pitch"))
            continue;
        PatternNote n = jsToPatternNote(o);   // id stays 0 → assigned by the command
        n.id = 0;
        notes.push_back(n);
    }

    BridgeCallLog log("timeline.addNotesBatch");

    auto cmd = std::make_unique<AddNotesBatchCommand>(patternId, std::move(notes));
    AddNotesBatchCommand* cmdPtr = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);

    // Return the real IDs the pattern assigned during execute().
    const std::vector<int>& ids = cmdPtr->getAssignedIds();
    JsonApi::Array out = JsonApi::Array::New(env, ids.size());
    for (size_t i = 0; i < ids.size(); ++i)
        out.Set(static_cast<uint32_t>(i), JsonApi::Number::New(env, ids[i]));
    log.done(std::to_string(ids.size()) + " note(s)");
    return out;
}

// timeline_editPatternNotes(patternId, notes[])
// notes = the pattern's COMPLETE note list after the edit. Entries with an
// `id` > 0 keep it; entries without one are new notes. One undo entry.
// Returns the resulting note list (with every id filled in).
JsonApi::Value Timeline_EditPatternNotes(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_editPatternNotes(patternId: number, notes: array)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int patternId = info[0].As<JsonApi::Number>().Int32Value();
    if (!g_timeline->getPattern(patternId)) return env.Null();
    JsonApi::Array arr = info[1].As<JsonApi::Array>();

    std::vector<PatternNote> notes;
    notes.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        JsonApi::Value v = arr.Get(i);
        if (!v.IsObject()) continue;
        JsonApi::Object o = v.As<JsonApi::Object>();
        if (!o.Has("positionTicks") || !o.Has("durationTicks") || !o.Has("pitch"))
            continue;
        PatternNote n = jsToPatternNote(o);
        n.id = (o.Has("id") && o.Get("id").IsNumber())
            ? o.Get("id").As<JsonApi::Number>().Int32Value() : 0;
        if (n.position.ticks < 0) n.position.ticks = 0;
        if (n.duration.ticks < 1) n.duration.ticks = 1;
        if (n.pitch < 0) n.pitch = 0;
        if (n.pitch > 127) n.pitch = 127;
        notes.push_back(n);
    }

    BridgeCallLog log("timeline.editPatternNotes");
    auto cmd = std::make_unique<EditPatternNotesCommand>(patternId, std::move(notes), *g_timeline);
    EditPatternNotesCommand* cmdPtr = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);

    const std::vector<PatternNote>& after = cmdPtr->getAfter();
    JsonApi::Array out = JsonApi::Array::New(env, after.size());
    for (size_t i = 0; i < after.size(); ++i)
        out.Set(static_cast<uint32_t>(i), patternNoteToJs(env, after[i]));
    log.done(std::to_string(after.size()) + " note(s)");
    return out;
}

// fsc_parse(filePath)
// Pure read-only FL Studio Score (.fsc) parse. Wraps FscScoreParser::parseFile.
// Does NOT touch Timeline / Pattern / undo / project state. Returns neutral
// note data converted to Xleth's 960 PPQ, preserving droppedCount and the
// source (FL) timing for diagnostics.
JsonApi::Value Fsc_Parse(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (info.Length() < 1 || !info[0].IsString()) {
        JsonApi::TypeError::New(env, "fsc_parse(filePath: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const std::string filePath = info[0].As<JsonApi::String>().Utf8Value();

    BridgeCallLog log("fsc.parse");
    const xleth::import::FscParseResult res =
        xleth::import::FscScoreParser::parseFile(filePath);

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("ok",           JsonApi::Boolean::New(env, res.ok));
    if (!res.error.empty())
        out.Set("error",    JsonApi::String::New(env, res.error));
    out.Set("sourcePpq",    JsonApi::Number::New(env, res.sourcePpq));
    out.Set("xlethPpq",     JsonApi::Number::New(env, res.xlethPpq));
    out.Set("droppedCount", JsonApi::Number::New(env, res.droppedCount));

    JsonApi::Array notes = JsonApi::Array::New(env, res.notes.size());
    for (size_t i = 0; i < res.notes.size(); ++i) {
        const xleth::import::ImportedFscNote& n = res.notes[i];
        JsonApi::Object jn = JsonApi::Object::New(env);
        // Converted Xleth 960-PPQ timing.
        jn.Set("positionTicks",       JsonApi::Number::New(env, static_cast<double>(n.xlethStartTick)));
        jn.Set("lengthTicks",         JsonApi::Number::New(env, static_cast<double>(n.xlethLengthTick)));
        jn.Set("pitch",               JsonApi::Number::New(env, n.key));
        jn.Set("velocity",            JsonApi::Number::New(env, n.velocity));
        jn.Set("isSlide",             JsonApi::Boolean::New(env, n.isSlide));
        jn.Set("markerByte",          JsonApi::Number::New(env, n.markerByte));
        // Source (FL) timing + raw fields for diagnostics.
        jn.Set("sourcePositionTicks", JsonApi::Number::New(env, static_cast<double>(n.sourcePositionTicks)));
        jn.Set("sourceLengthTicks",   JsonApi::Number::New(env, static_cast<double>(n.sourceLengthTicks)));
        jn.Set("flags",               JsonApi::Number::New(env, n.flags));
        jn.Set("group",               JsonApi::Number::New(env, n.group));
        notes.Set(static_cast<uint32_t>(i), jn);
    }
    out.Set("notes", notes);

    log.done(res.ok ? (std::to_string(res.notes.size()) + " note(s)") : res.error);
    return out;
}

// timeline_resizeNotesBatch(patternId, resizes[])
// resizes = [{ noteId, durationTicks }, ...]
// Folds N resizes into a single undo entry.
void Timeline_ResizeNotesBatch(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) {
        JsonApi::TypeError::New(env, "timeline_resizeNotesBatch(patternId, resizes: array)")
            .ThrowAsJavaScriptException();
        return;
    }
    int patternId = info[0].As<JsonApi::Number>().Int32Value();
    JsonApi::Array arr = info[1].As<JsonApi::Array>();
    std::vector<ResizeNotesBatchCommand::Resize> resizes;
    resizes.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        JsonApi::Value v = arr.Get(i);
        if (!v.IsObject()) continue;
        JsonApi::Object o = v.As<JsonApi::Object>();
        if (!o.Has("noteId") || !o.Has("durationTicks")) continue;
        ResizeNotesBatchCommand::Resize r;
        r.noteId = o.Get("noteId").As<JsonApi::Number>().Int32Value();
        r.newDuration.ticks = static_cast<int64_t>(
            o.Get("durationTicks").As<JsonApi::Number>().DoubleValue());
        resizes.push_back(r);
    }
    if (resizes.empty()) return;
    BridgeCallLog log("timeline.resizeNotesBatch");
    g_undoManager->execute(
        std::make_unique<ResizeNotesBatchCommand>(patternId, std::move(resizes), *g_timeline),
        *g_timeline);
    log.done();
}

// timeline_resizeNote(patternId, noteId, durTicks)
void Timeline_ResizeNote(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_resizeNote(patternId, noteId, durTicks)")
            .ThrowAsJavaScriptException();
        return;
    }
    int     patternId = info[0].As<JsonApi::Number>().Int32Value();
    int     noteId    = info[1].As<JsonApi::Number>().Int32Value();
    int64_t durTicks  = static_cast<int64_t>(info[2].As<JsonApi::Number>().DoubleValue());
    BridgeCallLog log("timeline.resizeNote");

    TickTime newDur; newDur.ticks = durTicks;
    g_undoManager->execute(
        std::make_unique<ResizeNoteCommand>(patternId, noteId, newDur, *g_timeline),
        *g_timeline);
    log.done();
}

// timeline_setNoteVelocity(patternId, noteId, velocity)
void Timeline_SetNoteVelocity(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_setNoteVelocity(patternId, noteId, velocity)")
            .ThrowAsJavaScriptException();
        return;
    }
    int   patternId = info[0].As<JsonApi::Number>().Int32Value();
    int   noteId    = info[1].As<JsonApi::Number>().Int32Value();
    float velocity  = info[2].As<JsonApi::Number>().FloatValue();
    BridgeCallLog log("timeline.setNoteVelocity");
    g_undoManager->execute(
        std::make_unique<SetNoteVelocityCommand>(patternId, noteId, velocity, *g_timeline),
        *g_timeline);
    log.done();
}

// timeline_previewNote(regionId, pitch, velocity, lengthSec?) — fires noteOn on
// the region's Sampler for audition while transport is stopped. Not undoable.
// lengthSec (optional, > 0) plays the note as if drawn that long, which is what a
// slot set to stretch to the note needs to audition the way it will play.
void Timeline_PreviewNote(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_previewNote(regionId, pitch, velocity)")
            .ThrowAsJavaScriptException();
        return;
    }
    int   regionId = info[0].As<JsonApi::Number>().Int32Value();
    int   pitch    = info[1].As<JsonApi::Number>().Int32Value();
    float velocity = info[2].As<JsonApi::Number>().FloatValue();
    const double lengthSec = (info.Length() >= 4 && info[3].IsNumber())
                           ? info[3].As<JsonApi::Number>().DoubleValue() : -1.0;

    auto& mix = audioEngine->getMixEngine();
    if (!mix.hasPreviewSampler(regionId)) mix.ensurePreviewSampler(regionId);
    if (mix.getPreviewSamplerPtr(regionId) == nullptr) return;
    // Resolve the audition's effect route here, at note-on: the arrangement may
    // have changed since the last preview, and this is the one point where a
    // fresh answer is always cheap and always correct.
    mix.refreshPreviewRoute(regionId);
    // Queued: the audio thread is the only writer of a sampler's voices.
    mix.previewNoteOn(regionId, pitch, velocity,
                      lengthSec > 0.0 ? lengthSec * mix.getPreparedSampleRate() : -1.0);
}

// sampler_getPreviewRouting() → { mode, selectedTrackId }
// mode: 0 = dedicated (follow the sample's own track), 1 = selected track,
// 2 = off (audition dry).
JsonApi::Value Sampler_GetPreviewRouting(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || audioEngine == nullptr) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    auto& mix = audioEngine->getMixEngine();
    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("mode", JsonApi::Number::New(env,
        static_cast<int>(mix.getSamplerPreviewRouteMode())));
    out.Set("selectedTrackId", JsonApi::Number::New(env, mix.getSamplerPreviewSelectedTrack()));
    return out;
}

// sampler_setPreviewRouting(mode: number, selectedTrackId: number) → void
// Not undoable: this is a monitoring preference, not a project edit.
void Sampler_SetPreviewRouting(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || audioEngine == nullptr) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "sampler_setPreviewRouting(mode: number, selectedTrackId?: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    const int rawMode = info[0].As<JsonApi::Number>().Int32Value();
    if (rawMode < 0 || rawMode > 2) {
        JsonApi::TypeError::New(env, "sampler_setPreviewRouting: mode must be 0, 1 or 2")
            .ThrowAsJavaScriptException();
        return;
    }
    auto& mix = audioEngine->getMixEngine();
    mix.setSamplerPreviewRouteMode(static_cast<xleth::SamplerPreviewRouteMode>(rawMode));
    if (info.Length() >= 2 && info[1].IsNumber())
        mix.setSamplerPreviewSelectedTrack(info[1].As<JsonApi::Number>().Int32Value());
}

// sampler_getPreviewRouteTrack(regionId) → number
// The track id an audition of this region would be heard through right now, or
// -1 when it would play dry. Drives the UI's "routed through X" readout.
JsonApi::Value Sampler_GetPreviewRouteTrack(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || audioEngine == nullptr) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "sampler_getPreviewRouteTrack(regionId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    auto& mix = audioEngine->getMixEngine();
    return JsonApi::Number::New(env, mix.refreshPreviewRoute(regionId));
}

// timeline_previewNoteOff(regionId, pitch) — fires noteOff for a previously
// auditioned note so sustained envelopes release cleanly. Not undoable.
void Timeline_PreviewNoteOff(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_previewNoteOff(regionId, pitch)")
            .ThrowAsJavaScriptException();
        return;
    }
    int regionId = info[0].As<JsonApi::Number>().Int32Value();
    int pitch    = info[1].As<JsonApi::Number>().Int32Value();

    auto& mix = audioEngine->getMixEngine();
    if (!mix.hasPreviewSampler(regionId)) return;
    mix.previewNoteOff(regionId, pitch);
}

// timeline_previewAllNotesOff(regionId) — releases every held preview note on
// the region's Sampler. Used when the piano roll loses focus/unmounts to
// prevent stuck notes. Not undoable.
void Timeline_PreviewAllNotesOff(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_previewAllNotesOff(regionId)")
            .ThrowAsJavaScriptException();
        return;
    }
    int regionId = info[0].As<JsonApi::Number>().Int32Value();

    auto& mix = audioEngine->getMixEngine();
    if (!mix.hasPreviewSampler(regionId)) return;
    mix.previewAllNotesOff(regionId);
}

// timeline_startPatternAudition(patternId, loop) → boolean
// Plays one pattern on its own (no arrangement), through its track's effects.
// Pauses the transport first: the track chains belong to playback while it
// rolls. Returns false when the pattern has no sample / no length. Not undoable.
JsonApi::Value Timeline_StartPatternAudition(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || audioEngine == nullptr) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_startPatternAudition(patternId, loop?)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int patternId = info[0].As<JsonApi::Number>().Int32Value();
    const bool loop = info.Length() > 1 && info[1].IsBoolean()
                      && info[1].As<JsonApi::Boolean>().Value();

    if (audioEngine->getTransport().isPlaying()) {
        audioEngine->getTransport().pause();
        audioEngine->getMixEngine().silenceAllSamplers();
        g_previewPauseForPosterLoad.store(false);
    }
    const bool started = audioEngine->getMixEngine().startPatternAudition(patternId, loop);
    return JsonApi::Boolean::New(env, started);
}

// timeline_stopPatternAudition() — ends a pattern audition; its voices release.
void Timeline_StopPatternAudition(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || audioEngine == nullptr) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    audioEngine->getMixEngine().stopPatternAudition();
}

// timeline_setPatternAuditionLoop(loop) — live: off lets the current pass finish.
void Timeline_SetPatternAuditionLoop(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || audioEngine == nullptr) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    const bool loop = info.Length() > 0 && info[0].IsBoolean()
                      && info[0].As<JsonApi::Boolean>().Value();
    audioEngine->getMixEngine().setPatternAuditionLoop(loop);
}

// timeline_getPatternAuditionState() → { active, patternId, loop, positionTicks }
JsonApi::Value Timeline_GetPatternAuditionState(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || audioEngine == nullptr) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const auto s = audioEngine->getMixEngine().getPatternAuditionState();
    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("active", JsonApi::Boolean::New(env, s.active));
    out.Set("patternId", JsonApi::Number::New(env, s.patternId));
    out.Set("loop", JsonApi::Boolean::New(env, s.loop));
    out.Set("positionTicks", JsonApi::Number::New(env, static_cast<double>(s.positionTicks)));
    return out;
}

// timeline_convertToPatternTrack(trackId)
void Timeline_ConvertToPatternTrack(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_convertToPatternTrack(trackId)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.convertToPatternTrack");
    g_undoManager->execute(
        std::make_unique<ConvertTrackTypeCommand>(trackId, TrackInfo::Type::Pattern,
                                                  *g_timeline),
        *g_timeline);
    // Pattern tracks are now sample-agnostic — samplers get created lazily
    // per {trackId, regionId} as PatternBlocks are dropped onto the track.
    log.done();
}

// timeline_convertToClipTrack(trackId)
void Timeline_ConvertToClipTrack(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_convertToClipTrack(trackId)").ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    if (const TrackInfo* t = g_timeline->getTrack(trackId); t && t->isClone()) {
        JsonApi::Error::New(env, "timeline.convertToClipTrack: track " + std::to_string(trackId)
                                 + " is a Clone (Clones are always video-only Pattern tracks)")
            .ThrowAsJavaScriptException();
        return;
    }
    BridgeCallLog log("timeline.convertToClipTrack");
    g_undoManager->execute(
        std::make_unique<ConvertTrackTypeCommand>(trackId, TrackInfo::Type::Clip, *g_timeline),
        *g_timeline);
    // Release every sampler pair this track owned — clip tracks don't need any.
    if (audioEngine) audioEngine->getMixEngine().unloadSamplersForTrack(trackId);
    log.done();
}

// timeline_setNoteSlide(patternId, noteId, isSlide, curveCx?, curveCy?)
void Timeline_SetNoteSlide(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsBoolean()) {
        JsonApi::TypeError::New(env, "timeline_setNoteSlide(patternId, noteId, isSlide, cx?, cy?)")
            .ThrowAsJavaScriptException();
        return;
    }
    int   patternId = info[0].As<JsonApi::Number>().Int32Value();
    int   noteId    = info[1].As<JsonApi::Number>().Int32Value();
    bool  isSlide   = info[2].As<JsonApi::Boolean>().Value();
    float cx = 0.5f, cy = 0.5f;
    if (info.Length() >= 4 && info[3].IsNumber()) cx = info[3].As<JsonApi::Number>().FloatValue();
    if (info.Length() >= 5 && info[4].IsNumber()) cy = info[4].As<JsonApi::Number>().FloatValue();

    BridgeCallLog log("timeline.setNoteSlide");
    g_undoManager->execute(
        std::make_unique<SetNoteSlideCommand>(patternId, noteId, isSlide, cx, cy, *g_timeline),
        *g_timeline);
    g_previewDirty = true;
    log.done();
}
