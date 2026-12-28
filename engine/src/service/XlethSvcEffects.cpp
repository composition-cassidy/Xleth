// XlethSvcEffects.cpp — Effect chain, chain preset, graph effect and effect meter RPC handlers.

#include "audio/PluginRegistry.h"
#include "audio/viz/DynamicsVizCollector.h"
#include "audio/viz/DynamicsVizFrame.h"
#include "commands/EffectChainCommands.h"
#include "commands/LiveEditCommand.h"

#include <algorithm>
#include <cstring>

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcHelpers.h"
#include "service/XlethSvcModelJson.h"
#include "service/XlethSvcTracks.h"
#include "service/XlethSvcEffects.h"

using namespace xleth::svc;

// ── Undo for mixer and effect edits ───────────────────────────────────────────
// These controls are applied on every step of a drag, so nothing here delays or
// replaces the write: the handler applies it as before, and the history gets one
// entry per drag holding the value from before it (UndoManager, "Live edits").
// Every handler below takes a trailing `undoable` argument, default true. The FX
// Graph passes false when it re-applies what its own graph state already records.

static bool undoableArg(const JsonApi::CallbackInfo& info, size_t index)
{
    return info.Length() <= index || !info[index].IsBoolean()
        || info[index].As<JsonApi::Boolean>().Value();
}


// The display name an effect edit is described by: a plugin's own name, or a stock
// effect's id, which the renderer turns into its label.
std::string effectLabel(const char* verb, const std::string& name, int trackId)
{
    return std::string(verb) + " effect \"" + name + "\" on " + mixOwnerName(trackId);
}

// Is the effect there, and where: adding and deleting are the same edit in opposite
// directions, and "null" is the effect not being in the chain.
static void recordEffectPresence(int trackId, const std::string& instanceId,
                                 const nlohmann::json& before, const std::string& label)
{
    auto& mix = audioEngine->getMixEngine();
    g_undoManager->recordApplied(std::make_unique<LiveEditCommand<nlohmann::json>>(
        label, before,
        [&mix, trackId, instanceId] {
            return mix.captureEffect(trackId, mix.getEffectNodeIdForInstance(trackId, instanceId));
        },
        [&mix, trackId, instanceId](const nlohmann::json& effect) {
            if (effect.is_object()) { mix.insertEffect(trackId, effect); return; }
            const int nodeId = mix.getEffectNodeIdForInstance(trackId, instanceId);
            if (nodeId < 0) return;
            if (trackId < 0) mix.removeMasterEffect(nodeId);
            else             mix.removeEffect(trackId, nodeId);
        }), {});
}

// A chain edit that one captured effect cannot describe (a missing plugin's placeholder,
// a hand-wired graph): the whole chain before and after, as an FX chain load does it.
static void recordWholeChain(int trackId, const nlohmann::json& before, const std::string& label)
{
    auto& mix = audioEngine->getMixEngine();
    auto read = [&mix, trackId] {
        return trackId < 0 ? mix.getMasterEffectChainJSON() : mix.getEffectChainJSON(trackId);
    };
    g_undoManager->recordApplied(std::make_unique<LiveEditCommand<nlohmann::json>>(
        label, before, read,
        [&mix, trackId](const nlohmann::json& chain) {
            if (trackId < 0) mix.loadMasterEffectChainFromJSON(chain);
            else             mix.loadEffectChainFromJSON(trackId, chain);
        }), {});
}

static int addEffectUndoable(int trackId, const std::string& pluginId, int position, bool undoable)
{
    auto& mix = audioEngine->getMixEngine();
    const int nodeId = trackId < 0 ? mix.addMasterEffect(pluginId, position)
                                   : mix.addEffect(trackId, pluginId, position);
    if (nodeId < 0) return nodeId;
    audioEngine->refreshLivePresentationLatency();
    if (undoable && g_undoManager)
        recordEffectPresence(trackId, mix.getEffectInstanceIdForNode(trackId, nodeId), nullptr,
                             effectLabel("Add", mix.getEffectName(trackId, nodeId), trackId));
    return nodeId;
}

static bool removeEffectUndoable(int trackId, int nodeId, bool undoable)
{
    auto& mix = audioEngine->getMixEngine();
    const bool record = undoable && g_undoManager;
    const std::string id    = mix.getEffectInstanceIdForNode(trackId, nodeId);
    const std::string label = record ? effectLabel("Delete", mix.getEffectName(trackId, nodeId), trackId) : std::string{};
    const nlohmann::json effect = record ? mix.captureEffect(trackId, nodeId) : nlohmann::json(nullptr);
    const nlohmann::json chain  = record && !effect.is_object()
        ? (trackId < 0 ? mix.getMasterEffectChainJSON() : mix.getEffectChainJSON(trackId))
        : nlohmann::json(nullptr);

    const bool ok = trackId < 0 ? mix.removeMasterEffect(nodeId) : mix.removeEffect(trackId, nodeId);
    if (!ok) return false;
    audioEngine->refreshLivePresentationLatency();
    if (record) {
        if (effect.is_object()) recordEffectPresence(trackId, id, effect, label);
        else                    recordWholeChain(trackId, chain, label);
    }
    return true;
}

static bool moveEffectUndoable(int trackId, int nodeId, int newPosition, bool undoable)
{
    auto& mix = audioEngine->getMixEngine();
    const std::string id = mix.getEffectInstanceIdForNode(trackId, nodeId);
    auto read = [&mix, trackId, id] {
        return mix.captureEffect(trackId, mix.getEffectNodeIdForInstance(trackId, id)).value("position", -1);
    };
    auto write = [&mix, trackId, id](const int& position) {
        const int node = mix.getEffectNodeIdForInstance(trackId, id);
        if (node < 0 || position < 0) return false;
        return trackId < 0 ? mix.moveMasterEffect(node, position) : mix.moveEffect(trackId, node, position);
    };
    const bool record = undoable && g_undoManager && mix.captureEffect(trackId, nodeId).is_object();
    const int before = record ? read() : -1;
    const bool ok = trackId < 0 ? mix.moveMasterEffect(nodeId, newPosition)
                                : mix.moveEffect(trackId, nodeId, newPosition);
    if (!ok) return false;
    audioEngine->refreshLivePresentationLatency();
    if (record && read() != before)
        g_undoManager->recordApplied(std::make_unique<LiveEditCommand<int>>(
            effectLabel("Move", mix.getEffectName(trackId, nodeId), trackId), before, read,
            [write](const int& position) { write(position); }), {});
    return true;
}

static bool setEffectBypassUndoable(int trackId, int nodeId, bool bypassed, bool undoable)
{
    auto& mix = audioEngine->getMixEngine();
    const std::string id = mix.getEffectInstanceIdForNode(trackId, nodeId);
    auto read = [&mix, trackId, id] {
        const auto chain = nlohmann::json::parse(trackId < 0 ? mix.getMasterEffectChainState()
                                                             : mix.getEffectChainState(trackId));
        for (const auto& slot : chain)
            if (slot.value("effectInstanceId", std::string{}) == id) return slot.value("bypassed", false);
        return false;
    };
    auto set = [&mix, trackId](int node, bool b) {
        return trackId < 0 ? mix.setMasterEffectBypass(node, b) : mix.setEffectBypass(trackId, node, b);
    };
    const bool record = undoable && g_undoManager && !id.empty();
    const bool before = record && read();
    if (!set(nodeId, bypassed)) return false;
    audioEngine->refreshLivePresentationLatency();
    if (record && before != bypassed)
        g_undoManager->recordApplied(std::make_unique<LiveEditCommand<bool>>(
            effectLabel(bypassed ? "Bypass" : "Enable", mix.getEffectName(trackId, nodeId), trackId),
            before, read,
            [&mix, trackId, id, set](const bool& b) { set(mix.getEffectNodeIdForInstance(trackId, id), b); }), {});
    return true;
}

// ── Effect chain management ─────────────────────────────────────────────────

// audio_addEffect(trackId, pluginId, position) → { nodeId: number }
JsonApi::Value Audio_AddEffect(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsString() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_addEffect(trackId: number, pluginId: string, position: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId          = info[0].As<JsonApi::Number>().Int32Value();
    const std::string pluginId = info[1].As<JsonApi::String>().Utf8Value();
    const int position         = info[2].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.addEffect");

    const int nodeId = addEffectUndoable(trackId, pluginId, position, undoableArg(info, 3));
    if (nodeId < 0) {
        JsonApi::Error::New(env, "Failed to add effect (unknown pluginId or chain full)").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("nodeId", JsonApi::Number::New(env, nodeId));
    log.done(std::to_string(trackId) + " " + pluginId + " → " + std::to_string(nodeId));
    return result;
}

// audio_removeEffect(trackId, nodeId) → bool
JsonApi::Value Audio_RemoveEffect(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_removeEffect(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.removeEffect");

    const bool ok = removeEffectUndoable(trackId, nodeId, undoableArg(info, 2));
#ifdef XLETH_DEBUG
    if (!ok) DBG("[Bridge] removeEffect FAILED track=" + std::to_string(trackId) + " node=" + std::to_string(nodeId));
#endif
    log.done(std::to_string(trackId) + " node=" + std::to_string(nodeId));
    return JsonApi::Boolean::New(env, ok);
}

// audio_moveEffect(trackId, nodeId, newPosition) → bool
JsonApi::Value Audio_MoveEffect(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_moveEffect(trackId: number, nodeId: number, newPosition: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId     = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId      = info[1].As<JsonApi::Number>().Int32Value();
    const int newPosition = info[2].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.moveEffect");

    const bool ok = moveEffectUndoable(trackId, nodeId, newPosition, undoableArg(info, 3));
#ifdef XLETH_DEBUG
    if (!ok) DBG("[Bridge] moveEffect FAILED track=" + std::to_string(trackId) + " node=" + std::to_string(nodeId));
#endif
    log.done(std::to_string(trackId) + " node=" + std::to_string(nodeId) + " → pos=" + std::to_string(newPosition));
    return JsonApi::Boolean::New(env, ok);
}

// audio_setEffectBypass(trackId, nodeId, bypassed) → bool
JsonApi::Value Audio_SetEffectBypass(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsBoolean()) {
        JsonApi::TypeError::New(env, "audio_setEffectBypass(trackId: number, nodeId: number, bypassed: boolean)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int  trackId  = info[0].As<JsonApi::Number>().Int32Value();
    const int  nodeId   = info[1].As<JsonApi::Number>().Int32Value();
    const bool bypassed = info[2].As<JsonApi::Boolean>().Value();
    BridgeCallLog log("audio.setEffectBypass");

    const bool ok = setEffectBypassUndoable(trackId, nodeId, bypassed, undoableArg(info, 3));
#ifdef XLETH_DEBUG
    if (!ok) DBG("[Bridge] setEffectBypass FAILED track=" + std::to_string(trackId) + " node=" + std::to_string(nodeId) + " bypassed=" + (bypassed ? "true" : "false"));
#endif
    log.done(std::to_string(trackId) + " node=" + std::to_string(nodeId) + " bypass=" + (bypassed ? "true" : "false") + " ok=" + (ok ? "true" : "false"));
    return JsonApi::Boolean::New(env, ok);
}

// audio_getEffectChain(trackId) → JSON array [{nodeId, pluginId, position, bypassed}, ...]
JsonApi::Value Audio_GetEffectChain(const JsonApi::CallbackInfo& info)
{
    IPC_TIME_START;
    IPC_GAP_CHECK("audio_getEffectChain");
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_getEffectChain(trackId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();

    const std::string json = audioEngine->getMixEngine().getEffectChainState(trackId);
    IPC_TIME_END("audio_getEffectChain");
    return JsonApi::String::New(env, json);
}

// ── Effect parameter / meter host bridge surface ──────────────────────────────────

// audio_getEffectParameters(trackId, nodeId) → JSON string
// Returns [{id, name, min, max, default, value, unit}, ...] for a track effect node.
JsonApi::Value Audio_GetEffectParameters(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_getEffectParameters(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();

    const std::string json = audioEngine->getMixEngine().getEffectParameters(trackId, nodeId);
    return JsonApi::String::New(env, json);
}

// audio_setEffectParameter(trackId, nodeId, paramId, value) → bool
JsonApi::Value Audio_SetEffectParameter(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 4 || !info[0].IsNumber() || !info[1].IsNumber()
                           || !info[2].IsString() || !info[3].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_setEffectParameter(trackId: number, nodeId: number, paramId: string, value: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int         trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int         nodeId  = info[1].As<JsonApi::Number>().Int32Value();
    const std::string paramId = info[2].As<JsonApi::String>().Utf8Value();
    const float       value   = info[3].As<JsonApi::Number>().FloatValue();
    BridgeCallLog log("audio.setEffectParameter");

    const bool ok = applyEffectStateEdit(trackId, nodeId, undoableArg(info, 4), [&] {
        return audioEngine->getMixEngine().setEffectParameter(trackId, nodeId, paramId, value);
    });
    if (ok) audioEngine->refreshLivePresentationLatency();
#ifdef XLETH_DEBUG
    if (!ok) DBG("[Bridge] setEffectParameter FAILED track=" + std::to_string(trackId) + " node=" + std::to_string(nodeId) + " param=" + paramId);
#endif
    log.done(std::to_string(trackId) + " node=" + std::to_string(nodeId)
             + " " + paramId + "=" + std::to_string(value));
    return JsonApi::Boolean::New(env, ok);
}

// audio_getEffectMeter(trackId, nodeId) → JSON string
// Returns [slot0, slot1, ..., slot7] (8 floats).
JsonApi::Value Audio_GetEffectMeter(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_getEffectMeter(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();

    const std::string json = audioEngine->getMixEngine().getEffectMeter(trackId, nodeId);
#ifdef XLETH_DEBUG
    std::fprintf(stderr, "[MeterSlots] track=%d node=%d len=%zu\n",
                 trackId, nodeId, json.size());
#endif
    return JsonApi::String::New(env, json);
}

// ── Effect visualization (dynamics; opt-in per instance) ────────────────────
//
// audio_setEffectVisualizationEnabled(trackId, nodeId, enabled) → bool
// Allocates / tears down the per-instance ring on the main thread and atomically
// publishes / unpublishes it to the audio thread. While disabled, the audio
// path pays only an acquire-load + null-check per block.
JsonApi::Value Audio_SetEffectVisualizationEnabled(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsBoolean()) {
        JsonApi::TypeError::New(env,
            "audio_setEffectVisualizationEnabled(trackId: number, nodeId: number, enabled: boolean)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int  trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int  nodeId  = info[1].As<JsonApi::Number>().Int32Value();
    const bool enabled = info[2].As<JsonApi::Boolean>().Value();

    const bool ok = audioEngine->getMixEngine()
                        .setEffectVisualizationEnabled(trackId, nodeId, enabled);
    return JsonApi::Boolean::New(env, ok);
}

// audio_drainEffectVizFrames(trackId, nodeId, maxBuckets) →
//   { type: "compressor"|"unknown", schema: number, bucketSize: number,
//     count: number, frames: ArrayBuffer }
//
// Returns a binary payload (ArrayBuffer) of `count` × `bucketSize` bytes.
// On any error / no frames / unknown type, returns a valid object with count=0
// and an empty ArrayBuffer — never throws on empty.
JsonApi::Value Audio_DrainEffectVizFrames(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env,
            "audio_drainEffectVizFrames(trackId: number, nodeId: number, maxBuckets: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId    = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId     = info[1].As<JsonApi::Number>().Int32Value();
    const int maxBuckets = info[2].As<JsonApi::Number>().Int32Value();

    auto& mix = audioEngine->getMixEngine();
    const std::uint32_t typeTag = mix.getEffectVisualizationType(trackId, nodeId);
    const std::uint32_t schema  = mix.getEffectVisualizationSchemaVersion(trackId, nodeId);

    // Resolve bucket size from type tag. Each effect class returns its own
    // type tag from getVisualizationType(); add a branch here when a new
    // dynamics plugin gains a viz pipeline. Unknown types fall through to an
    // empty payload so the JS side renders a safe placeholder.
    std::size_t bucketSize = 0;
    const char* typeStr    = "unknown";
    if (typeTag == xleth::viz::kVizTypeCompressor)
    {
        bucketSize = sizeof(xleth::viz::CompressorBucket);
        typeStr    = "compressor";
    }
    else if (typeTag == xleth::viz::kVizTypeLimiter)
    {
        bucketSize = sizeof(xleth::viz::LimiterBucket);
        typeStr    = "limiter";
    }
    else if (typeTag == xleth::viz::kVizTypeTransient)
    {
        bucketSize = sizeof(xleth::viz::TransientBucket);
        typeStr    = "transient";
    }
    else if (typeTag == xleth::viz::kVizTypeMultiband)
    {
        bucketSize = sizeof(xleth::viz::MultibandBucket);
        typeStr    = "multiband";
    }
    else if (typeTag == xleth::viz::kVizTypeResonance)
    {
        bucketSize = sizeof(xleth::viz::ResonanceBucket);
        typeStr    = "resonance";
    }
    else if (typeTag == xleth::viz::kVizTypeUniFlange)
    {
        bucketSize = sizeof(xleth::viz::UniFlangeBucket);
        typeStr    = "uniflange";
    }
    else if (typeTag == xleth::viz::kVizTypeApex)
    {
        // 4192 bytes/bucket — by far the largest payload here, because it
        // carries a whole 2048-point FFT spectrum. APEX emits at ~43 Hz rather
        // than the shared ~700 Hz cadence, so a 30 Hz drain still fetches only
        // one or two buckets (≈ 8 KB), not a burst.
        bucketSize = sizeof(xleth::viz::ApexBucket);
        typeStr    = "apex";
    }

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("type",       JsonApi::String::New(env, typeStr));
    result.Set("schema",     JsonApi::Number::New(env, static_cast<double>(schema)));
    result.Set("bucketSize", JsonApi::Number::New(env, static_cast<double>(bucketSize)));

    if (bucketSize == 0 || maxBuckets <= 0)
    {
        // Always return a valid empty payload — never throw on empty.
        result.Set("count",  JsonApi::Number::New(env, 0));
        result.Set("frames", JsonApi::ArrayBuffer::New(env, 0));
        return result;
    }

    // Cap maxBuckets at a sane upper bound to avoid wild allocations from the
    // bridge caller (the ring depth is 1024; one drain should never need
    // more, but we double it for safety).
    const std::size_t cappedBuckets = std::min<std::size_t>(
        static_cast<std::size_t>(maxBuckets),
        static_cast<std::size_t>(xleth::viz::kDynamicsVizRingDepth) * 2);
    const std::size_t maxBytes = cappedBuckets * bucketSize;

    // Allocate the ArrayBuffer once and drain directly into it. JS owns the
    // memory; engine never touches it again after we return.
    JsonApi::ArrayBuffer ab = JsonApi::ArrayBuffer::New(env, maxBytes);
    auto* dst = static_cast<std::uint8_t*>(ab.Data());
    const std::size_t bytesWritten = mix.drainEffectVizFrames(trackId, nodeId, dst, maxBytes);
    const std::size_t count        = bytesWritten / bucketSize;

    // If we wrote fewer bytes than allocated, slice the ArrayBuffer to the
    // exact size used. Avoids handing JS a buffer with trailing garbage.
    if (bytesWritten == 0)
    {
        result.Set("count",  JsonApi::Number::New(env, 0));
        result.Set("frames", JsonApi::ArrayBuffer::New(env, 0));
        return result;
    }

    if (bytesWritten < maxBytes)
    {
        // Copy the used prefix into a tightly-sized ArrayBuffer.
        JsonApi::ArrayBuffer trimmed = JsonApi::ArrayBuffer::New(env, bytesWritten);
        std::memcpy(trimmed.Data(), dst, bytesWritten);
        result.Set("count",  JsonApi::Number::New(env, static_cast<double>(count)));
        result.Set("frames", trimmed);
        return result;
    }

    result.Set("count",  JsonApi::Number::New(env, static_cast<double>(count)));
    result.Set("frames", ab);
    return result;
}

// ── Master effect chain variants ────────────────────────────────────────────

// audio_addMasterEffect(pluginId, position) → { nodeId: number }
JsonApi::Value Audio_AddMasterEffect(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsString() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_addMasterEffect(pluginId: string, position: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const std::string pluginId = info[0].As<JsonApi::String>().Utf8Value();
    const int position         = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.addMasterEffect");

    const int nodeId = addEffectUndoable(-1, pluginId, position, undoableArg(info, 2));
    if (nodeId < 0) {
        JsonApi::Error::New(env, "Failed to add master effect (unknown pluginId or chain full)").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("nodeId", JsonApi::Number::New(env, nodeId));
    log.done(pluginId + " → " + std::to_string(nodeId));
    return result;
}

// audio_removeMasterEffect(nodeId) → bool
JsonApi::Value Audio_RemoveMasterEffect(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_removeMasterEffect(nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int nodeId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.removeMasterEffect");

    const bool ok = removeEffectUndoable(-1, nodeId, undoableArg(info, 1));
#ifdef XLETH_DEBUG
    if (!ok) DBG("[Bridge] removeMasterEffect FAILED node=" + std::to_string(nodeId));
#endif
    log.done("node=" + std::to_string(nodeId));
    return JsonApi::Boolean::New(env, ok);
}

// audio_moveMasterEffect(nodeId, newPosition) → bool
JsonApi::Value Audio_MoveMasterEffect(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_moveMasterEffect(nodeId: number, newPosition: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int nodeId      = info[0].As<JsonApi::Number>().Int32Value();
    const int newPosition = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.moveMasterEffect");

    const bool ok = moveEffectUndoable(-1, nodeId, newPosition, undoableArg(info, 2));
#ifdef XLETH_DEBUG
    if (!ok) DBG("[Bridge] moveMasterEffect FAILED node=" + std::to_string(nodeId));
#endif
    log.done("node=" + std::to_string(nodeId) + " → pos=" + std::to_string(newPosition));
    return JsonApi::Boolean::New(env, ok);
}

// audio_setMasterEffectBypass(nodeId, bypassed) → bool
JsonApi::Value Audio_SetMasterEffectBypass(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsBoolean()) {
        JsonApi::TypeError::New(env, "audio_setMasterEffectBypass(nodeId: number, bypassed: boolean)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int  nodeId   = info[0].As<JsonApi::Number>().Int32Value();
    const bool bypassed = info[1].As<JsonApi::Boolean>().Value();
    BridgeCallLog log("audio.setMasterEffectBypass");

    const bool ok = setEffectBypassUndoable(-1, nodeId, bypassed, undoableArg(info, 2));
#ifdef XLETH_DEBUG
    if (!ok) DBG("[Bridge] setMasterEffectBypass FAILED node=" + std::to_string(nodeId) + " bypassed=" + (bypassed ? "true" : "false"));
#endif
    log.done("node=" + std::to_string(nodeId) + " bypass=" + (bypassed ? "true" : "false") + " ok=" + (ok ? "true" : "false"));
    return JsonApi::Boolean::New(env, ok);
}

// audio_getMasterEffectChain() → JSON array
JsonApi::Value Audio_GetMasterEffectChain(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const std::string json = audioEngine->getMixEngine().getMasterEffectChainState();
    return JsonApi::String::New(env, json);
}

// ── FX Chain Library — whole-chain snapshot capture / apply ──────────────────
//
// getEffectChain (above) returns the LIGHT chain view ({nodeId, pluginId,
// position, bypassed}) the mixer strip renders. These four return and consume
// the FULL graph serialization instead — the same blob project save writes —
// which carries each processor's bypass flag AND its complete APVTS/VST state.
// That is what makes a saved chain restore the way it sounded rather than the
// way it was shaped.
//
// Applying goes through the UndoManager as ONE LoadEffectChainCommand, so a
// library load or a drag-drop between tracks is a single global Ctrl+Z step,
// not one step per effect.

namespace {

// Shared body for the track and master apply handlers. `trackId < 0` selects the
// master chain. Returns the JSON result string the RPC hands back.
//
// Order of operations matters: the chain is built FIRST through the ordered
// preset builder, then the before/after pair is handed to the UndoManager with
// alreadyApplied=true. Doing it the other way round — letting the command apply
// a pre-built snapshot — would mean assembling every plugin twice.
std::string applyEffectChainPreset(int trackId,
                                   const std::string& effectsJson,
                                   const std::string& label,
                                   bool replace,
                                   bool undoable)
{
    nlohmann::json effects;
    try {
        effects = nlohmann::json::parse(effectsJson);
    } catch (const std::exception& e) {
        return nlohmann::json{ { "ok", false }, { "reason", "invalid_json" },
                               { "detail", e.what() } }.dump();
    }
    if (!effects.is_array())
        return nlohmann::json{ { "ok", false }, { "reason", "effects_not_an_array" } }.dump();

    auto& mix = audioEngine->getMixEngine();
    const bool isMaster = (trackId < 0);

    const nlohmann::json before = isMaster ? mix.getMasterEffectChainJSON()
                                           : mix.getEffectChainJSON(trackId);

    const nlohmann::json buildResult = mix.applyEffectChainPreset(trackId, effects, replace);
    if (!buildResult.value("ok", false)) {
        return nlohmann::json{
            { "ok",     false },
            { "reason", buildResult.value("reason", std::string("engine_rejected_preset")) },
        }.dump();
    }

    audioEngine->refreshLivePresentationLatency();

    const nlohmann::json after = isMaster ? mix.getMasterEffectChainJSON()
                                          : mix.getEffectChainJSON(trackId);

    // Restoring a whole-chain snapshot is the one operation that can put the
    // track back exactly as it was, including any effect the preset replaced.
    auto restore = [&mix, trackId, isMaster](const nlohmann::json& chain) {
        return isMaster ? mix.loadMasterEffectChainFromJSON(chain)
                        : mix.loadEffectChainFromJSON(trackId, chain);
    };

    bool recorded = false;
    if (undoable && g_undoManager && g_timeline) {
        auto cmd = std::make_unique<LoadEffectChainCommand>(
            trackId, label, before, after, restore, /*alreadyApplied=*/true);
        recorded = cmd->shouldRecordInUndoHistory();
        g_undoManager->execute(std::move(cmd), *g_timeline);
    }

    int effectCount = 0;
    if (after.contains("nodes") && after["nodes"].is_array())
        effectCount = static_cast<int>(after["nodes"].size());

    return nlohmann::json{
        { "ok",          true },
        { "added",       buildResult.value("added", 0) },
        { "skipped",     buildResult.value("skipped", nlohmann::json::array()) },
        { "effectCount", effectCount },
        { "undoable",    recorded },
    }.dump();
}

} // namespace

// audio_getEffectChainSnapshot(trackId) → JSON string (full graph serialization)
JsonApi::Value Audio_GetEffectChainSnapshot(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_getEffectChainSnapshot(trackId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.getEffectChainSnapshot");

    const std::string json = audioEngine->getMixEngine().getEffectChainJSON(trackId).dump();
    log.done(std::to_string(trackId) + " " + std::to_string(json.size()) + " bytes");
    return JsonApi::String::New(env, json);
}

// audio_getMasterEffectChainSnapshot() → JSON string (full graph serialization)
JsonApi::Value Audio_GetMasterEffectChainSnapshot(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("audio.getMasterEffectChainSnapshot");

    const std::string json = audioEngine->getMixEngine().getMasterEffectChainJSON().dump();
    log.done(std::to_string(json.size()) + " bytes");
    return JsonApi::String::New(env, json);
}

// audio_applyEffectChainPreset(trackId, effectsJson, label, replace, undoable) → JSON string
JsonApi::Value Audio_ApplyEffectChainPreset(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString()) {
        JsonApi::TypeError::New(env,
            "audio_applyEffectChainPreset(trackId: number, effects: string, label?: string, replace?: boolean, undoable?: boolean)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int         trackId = info[0].As<JsonApi::Number>().Int32Value();
    const std::string effects = info[1].As<JsonApi::String>().Utf8Value();
    const std::string label   = (info.Length() > 2 && info[2].IsString())
                                    ? info[2].As<JsonApi::String>().Utf8Value()
                                    : std::string{};
    // Replace and undo are both the safe default: a library load means "make the
    // track sound like this", and it must be reversible. Only explicit false opts out.
    const bool replace  = !(info.Length() > 3 && info[3].IsBoolean()
                            && !info[3].As<JsonApi::Boolean>().Value());
    const bool undoable = !(info.Length() > 4 && info[4].IsBoolean()
                            && !info[4].As<JsonApi::Boolean>().Value());
    BridgeCallLog log("audio.applyEffectChainPreset");

    // A negative trackId here would silently retarget the master chain; the
    // caller has a dedicated method for that, so reject it rather than guess.
    if (trackId < 0) {
        JsonApi::TypeError::New(env,
            "audio_applyEffectChainPreset: trackId must be >= 0 (use audio_applyMasterEffectChainPreset)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const std::string result = applyEffectChainPreset(trackId, effects, label, replace, undoable);
    log.done(std::to_string(trackId) + " " + result);
    return JsonApi::String::New(env, result);
}

// audio_applyMasterEffectChainPreset(effectsJson, label, replace, undoable) → JSON string
JsonApi::Value Audio_ApplyMasterEffectChainPreset(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsString()) {
        JsonApi::TypeError::New(env,
            "audio_applyMasterEffectChainPreset(effects: string, label?: string, replace?: boolean, undoable?: boolean)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const std::string effects = info[0].As<JsonApi::String>().Utf8Value();
    const std::string label   = (info.Length() > 1 && info[1].IsString())
                                    ? info[1].As<JsonApi::String>().Utf8Value()
                                    : std::string{};
    const bool replace  = !(info.Length() > 2 && info[2].IsBoolean()
                            && !info[2].As<JsonApi::Boolean>().Value());
    const bool undoable = !(info.Length() > 3 && info[3].IsBoolean()
                            && !info[3].As<JsonApi::Boolean>().Value());
    BridgeCallLog log("audio.applyMasterEffectChainPreset");

    const std::string result = applyEffectChainPreset(-1, effects, label, replace, undoable);
    log.done(result);
    return JsonApi::String::New(env, result);
}

// ── Graph-owned effect instances (FXG.3-b) ──────────────────────────────────
// FX Graph mode owns effect instances keyed by a stable string effectInstanceId.
// These are separate from the chain add/remove APIs and never rewire the linear
// chain. Master track (trackId < 0) is rejected — master stays chain-only.

// audio_addGraphEffectNode(trackId, effectInstanceId, pluginId) → number engineNodeId (-1 on failure)
JsonApi::Value Audio_AddGraphEffectNode(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsString() || !info[2].IsString()) {
        JsonApi::TypeError::New(env, "audio_addGraphEffectNode(trackId: number, effectInstanceId: string, pluginId: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId                  = info[0].As<JsonApi::Number>().Int32Value();
    const std::string effectInstanceId = info[1].As<JsonApi::String>().Utf8Value();
    const std::string pluginId         = info[2].As<JsonApi::String>().Utf8Value();
    if (trackId < 0) {
        JsonApi::TypeError::New(env, "audio_addGraphEffectNode: graph-owned effects are not supported on the master track")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("audio.addGraphEffectNode");

    const int nodeId = audioEngine->getMixEngine().addGraphEffectNode(trackId, effectInstanceId, pluginId);
    if (nodeId >= 0) audioEngine->refreshLivePresentationLatency();
    log.done(std::to_string(trackId) + " " + effectInstanceId + " " + pluginId
             + " → " + std::to_string(nodeId));
    return JsonApi::Number::New(env, nodeId);
}

// audio_removeGraphEffectNode(trackId, effectInstanceId) → bool
JsonApi::Value Audio_RemoveGraphEffectNode(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString()) {
        JsonApi::TypeError::New(env, "audio_removeGraphEffectNode(trackId: number, effectInstanceId: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId                  = info[0].As<JsonApi::Number>().Int32Value();
    const std::string effectInstanceId = info[1].As<JsonApi::String>().Utf8Value();
    if (trackId < 0) {
        JsonApi::TypeError::New(env, "audio_removeGraphEffectNode: graph-owned effects are not supported on the master track")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("audio.removeGraphEffectNode");

    const bool ok = audioEngine->getMixEngine().removeGraphEffectNode(trackId, effectInstanceId);
    if (ok) audioEngine->refreshLivePresentationLatency();
    log.done(std::to_string(trackId) + " " + effectInstanceId + " ok=" + (ok ? "true" : "false"));
    return JsonApi::Boolean::New(env, ok);
}

// audio_getGraphEffectEngineNodeId(trackId, effectInstanceId) → number | null
JsonApi::Value Audio_GetGraphEffectEngineNodeId(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString()) {
        JsonApi::TypeError::New(env, "audio_getGraphEffectEngineNodeId(trackId: number, effectInstanceId: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId                  = info[0].As<JsonApi::Number>().Int32Value();
    const std::string effectInstanceId = info[1].As<JsonApi::String>().Utf8Value();
    if (trackId < 0) return env.Null();  // master track is chain-only

    const int nodeId = audioEngine->getMixEngine().getGraphEffectEngineNodeId(trackId, effectInstanceId);
    if (nodeId < 0) return env.Null();
    return JsonApi::Number::New(env, nodeId);
}

// ── Graph-owned effect parameter descriptors (FXG.4-a) ──────────────────────
// Unified, graph-owned normalized [0,1] parameter access for stock effects and
// host-discovered third-party plugin parameters. Renderer-facing identity is
// (trackId, effectInstanceId, parameterId) — engine node ids stay internal.
// All three return a JSON string ({ ok, ... } / reason).

// audio_getGraphEffectParameters(trackId, effectInstanceId) → JSON string
JsonApi::Value Audio_GetGraphEffectParameters(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString()) {
        JsonApi::TypeError::New(env, "audio_getGraphEffectParameters(trackId: number, effectInstanceId: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId                  = info[0].As<JsonApi::Number>().Int32Value();
    const std::string effectInstanceId = info[1].As<JsonApi::String>().Utf8Value();

    const std::string json =
        audioEngine->getMixEngine().getGraphEffectParameters(trackId, effectInstanceId);
    return JsonApi::String::New(env, json);
}

// audio_getGraphEffectParameterValue(trackId, effectInstanceId, parameterId) → JSON string
JsonApi::Value Audio_GetGraphEffectParameterValue(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsString() || !info[2].IsString()) {
        JsonApi::TypeError::New(env,
            "audio_getGraphEffectParameterValue(trackId: number, effectInstanceId: string, parameterId: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId                  = info[0].As<JsonApi::Number>().Int32Value();
    const std::string effectInstanceId = info[1].As<JsonApi::String>().Utf8Value();
    const std::string parameterId      = info[2].As<JsonApi::String>().Utf8Value();

    const std::string json = audioEngine->getMixEngine()
        .getGraphEffectParameterValue(trackId, effectInstanceId, parameterId);
    return JsonApi::String::New(env, json);
}

// audio_setGraphEffectParameterNormalized(trackId, effectInstanceId, parameterId, normalizedValue) → JSON string
JsonApi::Value Audio_SetGraphEffectParameterNormalized(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 4 || !info[0].IsNumber() || !info[1].IsString()
                           || !info[2].IsString() || !info[3].IsNumber()) {
        JsonApi::TypeError::New(env,
            "audio_setGraphEffectParameterNormalized(trackId: number, effectInstanceId: string, parameterId: string, normalizedValue: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId                  = info[0].As<JsonApi::Number>().Int32Value();
    const std::string effectInstanceId = info[1].As<JsonApi::String>().Utf8Value();
    const std::string parameterId      = info[2].As<JsonApi::String>().Utf8Value();
    const double normalizedValue       = info[3].As<JsonApi::Number>().DoubleValue();
    BridgeCallLog log("audio.setGraphEffectParameterNormalized");

    const std::string json = audioEngine->getMixEngine()
        .setGraphEffectParameterNormalized(trackId, effectInstanceId, parameterId, normalizedValue);
    audioEngine->refreshLivePresentationLatency();
    log.done(std::to_string(trackId) + " " + effectInstanceId + " " + parameterId);
    return JsonApi::String::New(env, json);
}

// ── Master graph-mode routing ────────────────────────────────────────────────

// audio_hydrateGraphEffectNodes(trackId, graphEffectNodes) -> { ok, mapping, skipped, failures }
JsonApi::Value Audio_HydrateGraphEffectNodes(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) {
        JsonApi::TypeError::New(env, "audio_hydrateGraphEffectNodes(trackId: number, graphEffectNodes: array)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const nlohmann::json graphEffectNodes = valueToJson(info[1]);
    BridgeCallLog log("audio.hydrateGraphEffectNodes");

    nlohmann::json result =
        audioEngine->getMixEngine().hydrateGraphEffectNodes(trackId, graphEffectNodes);
    const bool ok = result.value("ok", false);
    const std::size_t mappedCount =
        result.contains("mapping") && result["mapping"].is_object()
            ? result["mapping"].size()
            : 0;
    if (ok && mappedCount > 0)
        audioEngine->refreshLivePresentationLatency();
    log.done(std::to_string(trackId) + " mapped=" + std::to_string(mappedCount));
    return opaqueJsonToValue(env, result);
}

// audio_syncLinearGraphTopology(trackId, topology) -> { ok, reason?, ... }
JsonApi::Value Audio_SyncLinearGraphTopology(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "audio_syncLinearGraphTopology(trackId: number, topology: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const nlohmann::json topology = valueToJson(info[1]);
    BridgeCallLog log("audio.syncLinearGraphTopology");

    nlohmann::json result =
        audioEngine->getMixEngine().syncLinearGraphTopology(trackId, topology);
    audioEngine->refreshLivePresentationLatency();
    log.done(std::to_string(trackId) + " ok="
             + std::string(result.value("ok", false) ? "true" : "false")
             + " reason=" + result.value("reason", std::string{}));
    return opaqueJsonToValue(env, result);
}

// audio_syncGraphTopology(trackId, topology) -> { ok, mode?, reason?, ... }
// FXG.3-d: rebuild graph-mode runtime routing (linear OR parallel) from a
// renderer graphState topology. Graph mode owns the connection space; the
// engine clears prior chain/graph wiring and fail-closes to silence.
JsonApi::Value Audio_SyncGraphTopology(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "audio_syncGraphTopology(trackId: number, topology: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const nlohmann::json topology = valueToJson(info[1]);
    BridgeCallLog log("audio.syncGraphTopology");

    nlohmann::json result =
        audioEngine->getMixEngine().syncGraphTopology(trackId, topology);
    audioEngine->refreshLivePresentationLatency();
    log.done(std::to_string(trackId) + " ok="
             + std::string(result.value("ok", false) ? "true" : "false")
             + " mode=" + result.value("mode", std::string{})
             + " reason=" + result.value("reason", std::string{}));
    return opaqueJsonToValue(env, result);
}

// audio_adoptGraphEffectNodes(trackId, mapping) -> { ok, adopted, skipped }
// FXG.3-d: register already-allocated chain processors as graph-owned (preserves
// parameter state) when a Mixer Chain is converted to a graph.
JsonApi::Value Audio_AdoptGraphEffectNodes(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) {
        JsonApi::TypeError::New(env, "audio_adoptGraphEffectNodes(trackId: number, mapping: array)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const nlohmann::json mapping = valueToJson(info[1]);
    BridgeCallLog log("audio.adoptGraphEffectNodes");

    nlohmann::json result =
        audioEngine->getMixEngine().adoptGraphEffectNodes(trackId, mapping);
    const std::size_t adoptedCount =
        result.contains("adopted") && result["adopted"].is_object()
            ? result["adopted"].size()
            : 0;
    log.done(std::to_string(trackId) + " adopted=" + std::to_string(adoptedCount));
    return opaqueJsonToValue(env, result);
}
