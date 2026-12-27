// XlethSvcSandbox.cpp — Sample Sandbox RPC handlers and the helpers only they use.

#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcHelpers.h"
#include "service/XlethSvcSandbox.h"

#include "sandbox/SandboxCommands.h"

using namespace xleth::svc;

// ─── Sample Sandbox bridge (SB-2) ────────────────────────────────────────────
// Thin RPC surface over xleth::sandbox::SandboxCore + SandboxRenderer (SB-1).
//
// ── Why every mutation is pre-validated before the Command is built ──────────
// UndoManager::execute() takes its Command by value and, when the command's
// first execute() rejects the edit (shouldRecordInUndoHistory() == false),
// the Command is destroyed before execute() returns — it was never moved onto
// the undo stack. A raw pointer kept to read the command's result back (the
// pattern used elsewhere in this file, e.g. AddClipsBatchCommand::cmdPtr)
// would dangle in that case. Every handler below instead re-checks SandboxCore's
// OWN rejection condition — unknown layer, unknown op, out-of-range index, a
// value already at the target — via its read accessors first, and returns an
// honest {success:false, reason} without ever constructing the command when
// the edit would be rejected. That guarantees the command IS accepted by the
// time it is built, so reading its result back afterward is safe. A thrown
// JS exception stays reserved for malformed calls / an uninitialised engine,
// matching every other handler in this file — a routine rejected edit is not
// an exceptional call, so it comes back as data, not a throw.
namespace {

bool sandboxReady() {
    return isInitialised() && g_sandboxCore && g_sandboxRenderer && sampleBank;
}

JsonApi::Value sandboxFail(JsonApi::Env env, const char* reason) {
    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success", JsonApi::Boolean::New(env, false));
    out.Set("reason",  JsonApi::String::New(env, reason));
    return out;
}

} // namespace

// sandbox_open(sourceRef: number, name?: string, source?: object)
//   → { success, layerId, sourceBufferId, bufferSampleRate, name }
//   → { success:false, reason }
// `sourceRef` is a SampleBank sample id — the caller loads audio into the bank
// first (loadSample / loadSampleFromSource / an existing region source) and
// opens a sandbox layer against it. Undoable: AddSandboxLayerCommand.
//
// `source` is the OPTIONAL durable source reference (SB-6):
//   { filePath: string, startTime?: number, endTime?: number }
// — the same triple SampleBank::loadSampleFromSource takes. SampleBank ids are
// minted fresh on every project load, so without this a persisted workspace
// cannot re-resolve its audio; the layer still reloads with its op-stack
// intact, just unbound. Callers that opened the layer from a real file (the
// Sample Selector path) should always pass it; a layer over an in-memory
// asset (a composite bake) has nothing to pass and omits it.
JsonApi::Value Sandbox_Open(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!sandboxReady()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "sandbox_open(sourceRef: number, name?: string, source?: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int sourceRef = info[0].As<JsonApi::Number>().Int32Value();
    if (!sampleBank->getSample(sourceRef))
        return sandboxFail(env, "source not found");

    const double rate = sampleBank->getSampleBufferRate(sourceRef);
    if (rate <= 0.0)
        return sandboxFail(env, "source has no known sample rate");

    const std::string name = (info.Length() >= 2 && info[1].IsString())
        ? info[1].As<JsonApi::String>().Utf8Value()
        : sampleBank->getSampleInfo(sourceRef).name.toStdString();

    std::string srcPath;
    double srcStart = 0.0, srcEnd = 0.0;
    if (info.Length() >= 3 && info[2].IsObject()) {
        JsonApi::Object so = info[2].As<JsonApi::Object>();
        if (so.Has("filePath") && so.Get("filePath").IsString())
            srcPath = so.Get("filePath").As<JsonApi::String>().Utf8Value();
        if (so.Has("startTime") && so.Get("startTime").IsNumber())
            srcStart = so.Get("startTime").As<JsonApi::Number>().DoubleValue();
        if (so.Has("endTime") && so.Get("endTime").IsNumber())
            srcEnd = so.Get("endTime").As<JsonApi::Number>().DoubleValue();
    }

    BridgeCallLog log("sandbox.open");
    auto cmd = std::make_unique<xleth::sandbox::AddSandboxLayerCommand>(
        *g_sandboxCore, name, sourceRef, rate, srcPath, srcStart, srcEnd);
    auto* cmdPtr = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);
    // addLayer() has no failure path (see SandboxCore::addLayer) — a fresh
    // open() is always accepted, so cmdPtr is guaranteed still alive here.
    const int layerId = cmdPtr->layerId();
    log.done(std::to_string(layerId));

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success",          JsonApi::Boolean::New(env, true));
    out.Set("layerId",          JsonApi::Number::New(env, layerId));
    out.Set("sourceBufferId",   JsonApi::Number::New(env, sourceRef));
    out.Set("bufferSampleRate", JsonApi::Number::New(env, rate));
    out.Set("name",             JsonApi::String::New(env, name));
    out.Set("sourceFilePath",   JsonApi::String::New(env, srcPath));
    out.Set("sourceStartTime",  JsonApi::Number::New(env, srcStart));
    out.Set("sourceEndTime",    JsonApi::Number::New(env, srcEnd));
    return out;
}

// sandbox_duplicateLayer(layerId: number, name?: string)
//   → { success, layerId, name, sourceBufferId, bufferSampleRate,
//       sourceFilePath, sourceStartTime, sourceEndTime, opCount }
//   → { success:false, reason }
//
// Copies a layer WITH its whole op-stack and mix params into a new layer
// directly after it. Undoable: DuplicateSandboxLayerCommand.
//
// No audio is loaded or copied: the duplicate points at the SAME SampleBank
// source id, and SandboxRenderer's prefix cache is keyed on
// (sourceBufferId, stack hash, rate) rather than on a layer id — so the copy's
// first render is served entirely out of the original's cache entries, and the
// two only diverge once one of them is edited. Duplicating a 40 MB layer costs
// a vector copy.
//
// `name` defaults to the original's with " copy" appended. Done HERE rather
// than in SandboxCore for the reason its duplicateLayer comment gives: the
// model does not invent display names.
JsonApi::Value Sandbox_DuplicateLayer(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!sandboxReady()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "sandbox_duplicateLayer(layerId: number, name?: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int layerId = info[0].As<JsonApi::Number>().Int32Value();
    const xleth::sandbox::SandboxLayer* src = g_sandboxCore->findLayer(layerId);
    if (!src)
        return sandboxFail(env, "layer not found");

    const std::string name = (info.Length() >= 2 && info[1].IsString())
        ? info[1].As<JsonApi::String>().Utf8Value()
        : (src->name.empty() ? std::string{} : src->name + " copy");

    BridgeCallLog log("sandbox.duplicateLayer");
    auto cmd = std::make_unique<xleth::sandbox::DuplicateSandboxLayerCommand>(
        *g_sandboxCore, layerId, name);
    auto* cmdPtr = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);
    // The layer was confirmed to exist above and duplicateLayer has no other
    // failure path, so the command was accepted and cmdPtr is still alive —
    // the same guarantee every handler in this file establishes before
    // reading a command back (see the section header).
    const int newLayerId = cmdPtr->layerId();
    log.done(std::to_string(newLayerId));

    const xleth::sandbox::SandboxLayer* copy = g_sandboxCore->findLayer(newLayerId);
    if (!copy)
        return sandboxFail(env, "duplicate rejected");

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success",          JsonApi::Boolean::New(env, true));
    out.Set("layerId",          JsonApi::Number::New(env, copy->id));
    out.Set("name",             JsonApi::String::New(env, copy->name));
    out.Set("sourceBufferId",   JsonApi::Number::New(env, copy->sourceBufferId));
    out.Set("bufferSampleRate", JsonApi::Number::New(env, copy->bufferSampleRate));
    out.Set("sourceFilePath",   JsonApi::String::New(env, copy->sourceFilePath));
    out.Set("sourceStartTime",  JsonApi::Number::New(env, copy->sourceStartTime));
    out.Set("sourceEndTime",    JsonApi::Number::New(env, copy->sourceEndTime));
    out.Set("opCount",          JsonApi::Number::New(env, static_cast<int>(copy->ops.size())));
    return out;
}

// sandbox_close(layerId: number) → { success[, reason] }
// Undoable: RemoveSandboxLayerCommand. Also drops any cached/published render
// for this layer — SandboxRenderer does not know a layer disappeared on its
// own, since it is a separate object from SandboxCore.
JsonApi::Value Sandbox_Close(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!sandboxReady()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "sandbox_close(layerId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int layerId = info[0].As<JsonApi::Number>().Int32Value();
    if (!g_sandboxCore->findLayer(layerId))
        return sandboxFail(env, "layer not found");

    BridgeCallLog log("sandbox.close");
    g_undoManager->execute(
        std::make_unique<xleth::sandbox::RemoveSandboxLayerCommand>(*g_sandboxCore, layerId),
        *g_timeline);
    g_sandboxRenderer->unpublish(layerId);
    log.done();

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success", JsonApi::Boolean::New(env, true));
    return out;
}

// sandbox_stackAdd(layerId: number, op: object, index?: number)
//   → { success, opId }  |  { success:false, reason }
// `op` is the {type, params[, enabled]} shape SandboxOp::opToJson writes; any
// `id` field is ignored — the server always mints a fresh one. `index` < 0 or
// omitted appends. Undoable: AddSandboxOpCommand.
JsonApi::Value Sandbox_StackAdd(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!sandboxReady()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "sandbox_stackAdd(layerId: number, op: object, index?: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int layerId = info[0].As<JsonApi::Number>().Int32Value();
    if (!g_sandboxCore->findLayer(layerId))
        return sandboxFail(env, "layer not found");

    xleth::sandbox::SandboxOp op;
    if (!xleth::sandbox::opFromJson(info[1].raw(), op))
        return sandboxFail(env, "unknown op type");
    op.id = 0;   // always mint fresh — this is not a redo replay

    const int index = (info.Length() >= 3 && info[2].IsNumber())
        ? info[2].As<JsonApi::Number>().Int32Value() : -1;

    BridgeCallLog log("sandbox.stackAdd");
    auto cmd = std::make_unique<xleth::sandbox::AddSandboxOpCommand>(
        *g_sandboxCore, layerId, op, index);
    auto* cmdPtr = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);
    // addOp()'s only rejection cause is an unknown layer (opFromJson guarantees
    // op.consistent()), which was already ruled out above — always accepted.
    const int opId = cmdPtr->opId();
    log.done(std::to_string(opId));

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success", JsonApi::Boolean::New(env, true));
    out.Set("opId",    JsonApi::Number::New(env, opId));
    return out;
}

// sandbox_stackRemove(layerId: number, opId: number) → { success[, reason] }
// Undoable: RemoveSandboxOpCommand.
JsonApi::Value Sandbox_StackRemove(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!sandboxReady()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "sandbox_stackRemove(layerId: number, opId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int layerId = info[0].As<JsonApi::Number>().Int32Value();
    const int opId     = info[1].As<JsonApi::Number>().Int32Value();

    const xleth::sandbox::SandboxLayer* layer = g_sandboxCore->findLayer(layerId);
    if (!layer) return sandboxFail(env, "layer not found");
    if (layer->indexOfOp(opId) < 0) return sandboxFail(env, "op not found");

    BridgeCallLog log("sandbox.stackRemove");
    g_undoManager->execute(
        std::make_unique<xleth::sandbox::RemoveSandboxOpCommand>(*g_sandboxCore, layerId, opId),
        *g_timeline);
    log.done();

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success", JsonApi::Boolean::New(env, true));
    return out;
}

// sandbox_stackReorder(layerId: number, fromIndex: number, toIndex: number)
//   → { success[, reason] }
// Undoable: ReorderSandboxOpCommand.
JsonApi::Value Sandbox_StackReorder(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!sandboxReady()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env,
            "sandbox_stackReorder(layerId: number, fromIndex: number, toIndex: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int layerId   = info[0].As<JsonApi::Number>().Int32Value();
    const int fromIndex = info[1].As<JsonApi::Number>().Int32Value();
    const int toIndex    = info[2].As<JsonApi::Number>().Int32Value();

    const xleth::sandbox::SandboxLayer* layer = g_sandboxCore->findLayer(layerId);
    if (!layer) return sandboxFail(env, "layer not found");
    const int n = static_cast<int>(layer->ops.size());
    if (fromIndex < 0 || fromIndex >= n) return sandboxFail(env, "fromIndex out of range");
    if (toIndex   < 0 || toIndex   >= n) return sandboxFail(env, "toIndex out of range");
    if (fromIndex == toIndex)            return sandboxFail(env, "not an edit");

    BridgeCallLog log("sandbox.stackReorder");
    g_undoManager->execute(
        std::make_unique<xleth::sandbox::ReorderSandboxOpCommand>(
            *g_sandboxCore, layerId, fromIndex, toIndex),
        *g_timeline);
    log.done();

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success", JsonApi::Boolean::New(env, true));
    return out;
}

// sandbox_stackSetParam(layerId: number, opId: number, op: object)
//   → { success[, reason] }
// `op` is {type, params} — `type` must name the SAME type opId already has
// (this replaces params wholesale, it cannot retype an op). Undoable:
// SetSandboxOpParamsCommand. The UI's drag contract is: preview locally while
// dragging, call this once on release.
JsonApi::Value Sandbox_StackSetParam(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!sandboxReady()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsObject()) {
        JsonApi::TypeError::New(env,
            "sandbox_stackSetParam(layerId: number, opId: number, op: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int layerId = info[0].As<JsonApi::Number>().Int32Value();
    const int opId     = info[1].As<JsonApi::Number>().Int32Value();

    const xleth::sandbox::SandboxLayer* layer = g_sandboxCore->findLayer(layerId);
    if (!layer) return sandboxFail(env, "layer not found");
    const xleth::sandbox::SandboxOp* existing = layer->findOp(opId);
    if (!existing) return sandboxFail(env, "op not found");

    xleth::sandbox::SandboxOp parsed;
    if (!xleth::sandbox::opFromJson(info[2].raw(), parsed))
        return sandboxFail(env, "unknown op type");
    if (parsed.type != existing->type)
        return sandboxFail(env, "param type does not match this op");
    if (parsed.params == existing->params)
        return sandboxFail(env, "not an edit");

    BridgeCallLog log("sandbox.stackSetParam");
    g_undoManager->execute(
        std::make_unique<xleth::sandbox::SetSandboxOpParamsCommand>(
            *g_sandboxCore, layerId, opId, parsed.params),
        *g_timeline);
    log.done();

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success", JsonApi::Boolean::New(env, true));
    return out;
}

// sandbox_stackSetBypassed(layerId: number, opId: number, bypassed: boolean)
//   → { success[, reason] }
// Undoable: SetSandboxOpBypassedCommand.
JsonApi::Value Sandbox_StackSetBypassed(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!sandboxReady()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsBoolean()) {
        JsonApi::TypeError::New(env,
            "sandbox_stackSetBypassed(layerId: number, opId: number, bypassed: boolean)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int layerId    = info[0].As<JsonApi::Number>().Int32Value();
    const int opId        = info[1].As<JsonApi::Number>().Int32Value();
    const bool bypassed   = info[2].As<JsonApi::Boolean>().Value();

    const xleth::sandbox::SandboxLayer* layer = g_sandboxCore->findLayer(layerId);
    if (!layer) return sandboxFail(env, "layer not found");
    const xleth::sandbox::SandboxOp* existing = layer->findOp(opId);
    if (!existing) return sandboxFail(env, "op not found");
    if (existing->enabled == !bypassed)
        return sandboxFail(env, bypassed ? "already bypassed" : "already enabled");

    BridgeCallLog log("sandbox.stackSetBypassed");
    g_undoManager->execute(
        std::make_unique<xleth::sandbox::SetSandboxOpBypassedCommand>(
            *g_sandboxCore, layerId, opId, bypassed),
        *g_timeline);
    log.done();

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success", JsonApi::Boolean::New(env, true));
    return out;
}

// sandbox_render(layerId: number, trigger?: string) → { success, queued, pending }
//   → { success:false, reason }
// Queues an async render job on SandboxRenderer's worker pool (submit() is a
// no-op-but-true-ish coalesce when an identical job is already in flight —
// see `pending`). Not undoable — a render is not an edit. `trigger` is a
// free-form diagnostic tag (which UI action asked for this render); it does
// not change behaviour. Poll sandbox_getRenderedBuffer for the result.
JsonApi::Value Sandbox_Render(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!sandboxReady()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "sandbox_render(layerId: number, trigger?: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int layerId = info[0].As<JsonApi::Number>().Int32Value();
    const std::string trigger = (info.Length() >= 2 && info[1].IsString())
        ? info[1].As<JsonApi::String>().Utf8Value() : "manual";

    const xleth::sandbox::SandboxLayer* layer = g_sandboxCore->findLayer(layerId);
    if (!layer) return sandboxFail(env, "layer not found");
    if (layer->sourceBufferId < 0) return sandboxFail(env, "layer has no bound source");

    const juce::AudioBuffer<float>* src = sampleBank->getSample(layer->sourceBufferId);
    if (!src) return sandboxFail(env, "source sample no longer available");

    const std::string logName = "sandbox.render(" + trigger + ")";
    BridgeCallLog log(logName.c_str());
    const bool queued = g_sandboxRenderer->submit(
        layerId, layer->sourceBufferId, *src, layer->ops, layer->bufferSampleRate);
    const bool pending = g_sandboxRenderer->isPending(layerId);
    log.done(queued ? "queued" : "coalesced");

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success", JsonApi::Boolean::New(env, true));
    out.Set("queued",  JsonApi::Boolean::New(env, queued));
    out.Set("pending", JsonApi::Boolean::New(env, pending));
    return out;
}

// sandbox_getRenderedBuffer(layerId: number)
//   → { ready:true, numChannels, numSamples, sampleRate, data: Buffer,
//       refusedOps, refusalReason }
//   → { ready:false, reason }
// `data` is interleaved 32-bit float PCM (numChannels * numSamples samples),
// little-endian, at `sampleRate`. Lock-free read of whatever SandboxRenderer
// last published for this layer — never blocks, never throws "not ready yet"
// as an error; that is an ordinary, expected poll result.
JsonApi::Value Sandbox_GetRenderedBuffer(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!sandboxReady()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "sandbox_getRenderedBuffer(layerId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int layerId = info[0].As<JsonApi::Number>().Int32Value();

    auto readyFail = [&](const char* reason) {
        JsonApi::Object out = JsonApi::Object::New(env);
        out.Set("ready",  JsonApi::Boolean::New(env, false));
        out.Set("reason", JsonApi::String::New(env, reason));
        return out;
    };

    const xleth::sandbox::SandboxLayer* layer = g_sandboxCore->findLayer(layerId);
    if (!layer) return readyFail("layer not found");

    xleth::sandbox::SandboxBufferPtr buf = g_sandboxRenderer->publishedOutput(layerId);
    if (!buf) return readyFail("not rendered yet");

    const int numChannels = buf->getNumChannels();
    const int numSamples  = buf->getNumSamples();
    std::vector<float> interleaved(static_cast<size_t>(numChannels) * static_cast<size_t>(numSamples));
    for (int ch = 0; ch < numChannels; ++ch) {
        const float* chanData = buf->getReadPointer(ch);
        for (int i = 0; i < numSamples; ++i)
            interleaved[static_cast<size_t>(i) * static_cast<size_t>(numChannels) + static_cast<size_t>(ch)]
                = chanData[i];
    }

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("ready",       JsonApi::Boolean::New(env, true));
    out.Set("numChannels", JsonApi::Number::New(env, numChannels));
    out.Set("numSamples",  JsonApi::Number::New(env, numSamples));
    out.Set("sampleRate",  JsonApi::Number::New(env, layer->bufferSampleRate));
    out.Set("data",        JsonApi::Buffer<float>::Copy(env, interleaved.data(), interleaved.size()));
    // Ops that are BUILT but declined this input and passed it through — today
    // only AUTOTUNE, on material its pitch analysis judges non-monophonic.
    // Reported on the same poll that fetches the audio because that is the one
    // the UI already runs: an op that quietly did nothing is indistinguishable
    // from a bug unless the reason arrives with the buffer. `refusalReason` is
    // the analysis's own wording and is safe to show the user verbatim.
    const auto refusal = g_sandboxRenderer->lastRefusal(layerId);
    out.Set("refusedOps",    JsonApi::Number::New(env, refusal.count));
    out.Set("refusalReason", JsonApi::String::New(env, refusal.reason));
    return out;
}

// sandbox_getSpectrogram(layerId: number)
//   → { ready:true, numFrames, numBins, hopSize, sampleRate, minDb, maxDb, data: Buffer }
//   → { ready:false, reason }
// STFT magnitude analysis of the layer's currently published render — the
// same post-op-stack buffer sandbox_getRenderedBuffer reads, never the raw
// source (P3-1). `data` is one uint8 token per (frame, bin), row-major
// [frame][bin] — token 0 = minDb, token 255 = maxDb. SandboxSpectrogramAnalyzer
// caches by the buffer's own content hash, so this naturally recomputes only
// when the render actually changed (e.g. a gain-envelope edit's auto-render)
// and is a cache hit on every repeat poll/redraw in between.
JsonApi::Value Sandbox_GetSpectrogram(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!sandboxReady()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "sandbox_getSpectrogram(layerId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int layerId = info[0].As<JsonApi::Number>().Int32Value();

    auto readyFail = [&](const char* reason) {
        JsonApi::Object out = JsonApi::Object::New(env);
        out.Set("ready",  JsonApi::Boolean::New(env, false));
        out.Set("reason", JsonApi::String::New(env, reason));
        return out;
    };

    const xleth::sandbox::SandboxLayer* layer = g_sandboxCore->findLayer(layerId);
    if (!layer) return readyFail("layer not found");

    xleth::sandbox::SandboxBufferPtr buf = g_sandboxRenderer->publishedOutput(layerId);
    if (!buf) return readyFail("not rendered yet");

    const xleth::sandbox::SandboxSpectrogramResult result =
        g_sandboxSpectrogram->analyze(*buf, layer->bufferSampleRate);
    if (!result.valid()) return readyFail("analysis failed");

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("ready",      JsonApi::Boolean::New(env, true));
    out.Set("numFrames",  JsonApi::Number::New(env, result.numFrames));
    out.Set("numBins",    JsonApi::Number::New(env, result.numBins));
    out.Set("hopSize",    JsonApi::Number::New(env, result.hopSize));
    out.Set("sampleRate", JsonApi::Number::New(env, result.sampleRate));
    out.Set("minDb",      JsonApi::Number::New(env, result.minDb));
    out.Set("maxDb",      JsonApi::Number::New(env, result.maxDb));
    out.Set("data",       JsonApi::Buffer<uint8_t>::Copy(env, result.tokens->data(), result.tokens->size()));
    return out;
}

// sandbox_getPitchTrack(layerId: number)
//   → { ready:true, sampleRate, hopSamples, numFrames, monophonic, reason,
//       notes:[{startSample,endSample,medianF0Hz,noteName}], frames: Buffer }
//   → { ready:false, reason }
// AUTOTUNE's detection pass: NSDF pitch curve + note segmentation over the
// layer's RAW SOURCE buffer (sampleBank->getSample, same lookup
// Sandbox_Render uses) — never the rendered composite, since the pitch curve
// describes the source content AUTOTUNE would correct, not a downstream
// effect chain's output. `frames` is interleaved (f0Hz, confidence) float32
// pairs, one pair per frame at `hopSamples`; an unvoiced frame has f0Hz 0.
// `monophonic:false` is a legitimate result, not an error — the UI's cue to
// refuse AUTOTUNE with `reason`. Cached by sourceBufferId (SandboxPitchTrack.h);
// a repeat poll after the same source is a cache hit.
JsonApi::Value Sandbox_GetPitchTrack(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!sandboxReady()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "sandbox_getPitchTrack(layerId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int layerId = info[0].As<JsonApi::Number>().Int32Value();

    auto readyFail = [&](const char* reason) {
        JsonApi::Object out = JsonApi::Object::New(env);
        out.Set("ready",  JsonApi::Boolean::New(env, false));
        out.Set("reason", JsonApi::String::New(env, reason));
        return out;
    };

    const xleth::sandbox::SandboxLayer* layer = g_sandboxCore->findLayer(layerId);
    if (!layer) return readyFail("layer not found");
    if (layer->sourceBufferId < 0) return readyFail("layer has no bound source");

    const juce::AudioBuffer<float>* src = sampleBank->getSample(layer->sourceBufferId);
    if (!src) return readyFail("source sample no longer available");

    const xleth::sandbox::SandboxPitchTrackResult result =
        g_sandboxPitchTrack->analyze(layer->sourceBufferId, *src, layer->bufferSampleRate);
    if (!result.valid()) return readyFail("analysis failed");

    const xleth::dsp::PitchTrackResult& track = *result.track;

    std::vector<float> packed(track.frames.size() * 2);
    for (size_t i = 0; i < track.frames.size(); ++i) {
        packed[2 * i]     = track.frames[i].f0Hz;
        packed[2 * i + 1] = track.frames[i].confidence;
    }

    JsonApi::Array notes = JsonApi::Array::New(env);
    uint32_t n = 0;
    for (const auto& seg : track.notes) {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("startSample", JsonApi::Number::New(env, static_cast<double>(seg.startSample)));
        o.Set("endSample",   JsonApi::Number::New(env, static_cast<double>(seg.endSample)));
        o.Set("medianF0Hz",  JsonApi::Number::New(env, seg.medianF0Hz));
        o.Set("noteName",    JsonApi::String::New(env, seg.noteName));
        notes.Set(n++, o);
    }

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("ready",       JsonApi::Boolean::New(env, true));
    out.Set("sampleRate",  JsonApi::Number::New(env, track.sampleRate));
    out.Set("hopSamples",  JsonApi::Number::New(env, track.hopSamples));
    out.Set("numFrames",   JsonApi::Number::New(env, static_cast<double>(track.frames.size())));
    out.Set("monophonic",  JsonApi::Boolean::New(env, track.monophonic));
    out.Set("reason",      JsonApi::String::New(env, track.reason));
    out.Set("notes",       notes);
    out.Set("frames",      JsonApi::Buffer<float>::Copy(env, packed.data(), packed.size()));
    return out;
}

// sandbox_bake(layerId: number) → { success, numChannels, numSamples }
//   → { success:false, reason }
// Commits the layer's current published render as its clean baseline
// (SandboxCore::markLayerRendered — clears every op's dirty flag). SB-1 has
// no SampleBank-persistence story yet (that lands with SB-5/SB-6 per the
// SandboxRenderer header), so this is deliberately scoped to the one
// "bake"-shaped primitive that already exists: committing the render, not
// writing a new playable sample. Requires a render to already be published —
// call sandbox_render first.
JsonApi::Value Sandbox_Bake(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!sandboxReady()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "sandbox_bake(layerId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int layerId = info[0].As<JsonApi::Number>().Int32Value();
    if (!g_sandboxCore->findLayer(layerId))
        return sandboxFail(env, "layer not found");

    xleth::sandbox::SandboxBufferPtr buf = g_sandboxRenderer->publishedOutput(layerId);
    if (!buf) return sandboxFail(env, "not rendered yet");

    BridgeCallLog log("sandbox.bake");
    g_sandboxCore->markLayerRendered(layerId);
    log.done();

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success",     JsonApi::Boolean::New(env, true));
    out.Set("numChannels", JsonApi::Number::New(env, buf->getNumChannels()));
    out.Set("numSamples",  JsonApi::Number::New(env, buf->getNumSamples()));
    return out;
}

// sandbox_copySelection(layerId: number, startSample: number, endSample: number)
//   → { success, clipboardId, numSamples }
//   → { success:false, reason }
// Captures [startSample, endSample) of the layer's CURRENT published render
// into SandboxRenderer's session-local clipboard store and returns its id.
// Not undoable — capturing into the clipboard is not a content edit; the
// caller pairs this with sandbox_stackAdd for CUT (a Cut op over the same
// range) and passes the returned clipboardId back through a Paste op's params
// for PASTE. INSERT SILENCE needs no clipboard at all — clipboardId: -1 with
// the desired clipboardLengthSamples is a Paste op the renderer resolves to
// silence (see PasteParams). No new op or command exists for copy/cut/paste;
// they all compose the existing generic stack primitives.
JsonApi::Value Sandbox_CopySelection(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!sandboxReady()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env,
            "sandbox_copySelection(layerId: number, startSample: number, endSample: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int layerId = info[0].As<JsonApi::Number>().Int32Value();
    const int64_t startSample = static_cast<int64_t>(info[1].As<JsonApi::Number>().DoubleValue());
    const int64_t endSample   = static_cast<int64_t>(info[2].As<JsonApi::Number>().DoubleValue());

    if (!g_sandboxCore->findLayer(layerId))
        return sandboxFail(env, "layer not found");

    xleth::sandbox::SandboxBufferPtr src = g_sandboxRenderer->publishedOutput(layerId);
    if (!src) return sandboxFail(env, "not rendered yet");

    BridgeCallLog log("sandbox.copySelection");
    const int clipboardId = g_sandboxRenderer->captureClipboard(*src, startSample, endSample);
    if (clipboardId < 0) return sandboxFail(env, "empty selection");
    // Read the length back from the buffer that was actually stored, rather
    // than re-deriving the clamped range here — one resolveRange, in one file.
    xleth::sandbox::SandboxBufferPtr captured = g_sandboxRenderer->clipboardBuffer(clipboardId);
    log.done(std::to_string(clipboardId));

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success",     JsonApi::Boolean::New(env, true));
    out.Set("clipboardId", JsonApi::Number::New(env, clipboardId));
    out.Set("numSamples",  JsonApi::Number::New(env, captured ? captured->getNumSamples() : 0));
    return out;
}

// sandbox_setLayerMix(layerId: number, gainDb: number, pan: number, offsetSamples: number)
//   → { success[, reason] }
// Layer-level mix params live OUTSIDE the op-stack (SandboxCore.h) — this does
// NOT dirty the stack or invalidate a cached per-layer render; it only changes
// how the layer is weighted at composite time. Undoable: SetSandboxLayerMixCommand.
JsonApi::Value Sandbox_SetLayerMix(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!sandboxReady()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 4 || !info[0].IsNumber() || !info[1].IsNumber()
        || !info[2].IsNumber() || !info[3].IsNumber()) {
        JsonApi::TypeError::New(env,
            "sandbox_setLayerMix(layerId: number, gainDb: number, pan: number, offsetSamples: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int     layerId       = info[0].As<JsonApi::Number>().Int32Value();
    const double  gainDb        = info[1].As<JsonApi::Number>().DoubleValue();
    const double  pan           = info[2].As<JsonApi::Number>().DoubleValue();
    const int64_t offsetSamples = static_cast<int64_t>(info[3].As<JsonApi::Number>().DoubleValue());

    const xleth::sandbox::SandboxLayer* layer = g_sandboxCore->findLayer(layerId);
    if (!layer) return sandboxFail(env, "layer not found");
    // Mirrors SandboxCore::setLayerMix's own no-op condition exactly, so the
    // command below is guaranteed accepted by the time it is built.
    if (layer->gainDb == gainDb && layer->pan == pan && layer->offsetSamples == offsetSamples)
        return sandboxFail(env, "not an edit");

    BridgeCallLog log("sandbox.setLayerMix");
    g_undoManager->execute(
        std::make_unique<xleth::sandbox::SetSandboxLayerMixCommand>(
            *g_sandboxCore, layerId, gainDb, pan, offsetSamples),
        *g_timeline);
    log.done();

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success", JsonApi::Boolean::New(env, true));
    return out;
}

// sandbox_setLayerMuted(layerId: number, muted: boolean) → { success[, reason] }
// Undoable: SetSandboxLayerMutedCommand.
JsonApi::Value Sandbox_SetLayerMuted(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!sandboxReady()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsBoolean()) {
        JsonApi::TypeError::New(env, "sandbox_setLayerMuted(layerId: number, muted: boolean)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int  layerId = info[0].As<JsonApi::Number>().Int32Value();
    const bool muted    = info[1].As<JsonApi::Boolean>().Value();

    const xleth::sandbox::SandboxLayer* layer = g_sandboxCore->findLayer(layerId);
    if (!layer) return sandboxFail(env, "layer not found");
    if (layer->muted == muted) return sandboxFail(env, muted ? "already muted" : "already unmuted");

    BridgeCallLog log("sandbox.setLayerMuted");
    g_undoManager->execute(
        std::make_unique<xleth::sandbox::SetSandboxLayerMutedCommand>(*g_sandboxCore, layerId, muted),
        *g_timeline);
    log.done();

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success", JsonApi::Boolean::New(env, true));
    return out;
}

// sandbox_setLayerSoloed(layerId: number, soloed: boolean) → { success[, reason] }
// Undoable: SetSandboxLayerSoloedCommand.
JsonApi::Value Sandbox_SetLayerSoloed(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!sandboxReady()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsBoolean()) {
        JsonApi::TypeError::New(env, "sandbox_setLayerSoloed(layerId: number, soloed: boolean)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int  layerId = info[0].As<JsonApi::Number>().Int32Value();
    const bool soloed   = info[1].As<JsonApi::Boolean>().Value();

    const xleth::sandbox::SandboxLayer* layer = g_sandboxCore->findLayer(layerId);
    if (!layer) return sandboxFail(env, "layer not found");
    if (layer->soloed == soloed) return sandboxFail(env, soloed ? "already soloed" : "already unsoloed");

    BridgeCallLog log("sandbox.setLayerSoloed");
    g_undoManager->execute(
        std::make_unique<xleth::sandbox::SetSandboxLayerSoloedCommand>(*g_sandboxCore, layerId, soloed),
        *g_timeline);
    log.done();

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success", JsonApi::Boolean::New(env, true));
    return out;
}

// sandbox_renderComposite()
//   → { ready:true, numChannels, numSamples, sampleRate, layersMixed, data: Buffer }
//   → { ready:false, reason }
// Mixes every layer's CURRENT published render by its mix params (gain/pan/
// offset/mute/solo) — the (4) "solo/mute in playback preview" primitive.
// Computed synchronously: it is pure summation over buffers SandboxRenderer's
// worker pool already produced, never audio-thread DSP, so there is no async
// job to poll for. Requires every layer to already be rendered — call
// sandbox_render (and poll sandbox_getRenderedBuffer) for each layer first.
JsonApi::Value Sandbox_RenderComposite(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!sandboxReady()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    auto readyFail = [&](const std::string& reason) {
        JsonApi::Object out = JsonApi::Object::New(env);
        out.Set("ready",  JsonApi::Boolean::New(env, false));
        out.Set("reason", JsonApi::String::New(env, reason));
        return out;
    };

    const auto& layers = g_sandboxCore->layers();
    if (layers.empty()) return readyFail("no layers");

    std::vector<xleth::sandbox::SandboxLayerMixInput> mixInputs;
    mixInputs.reserve(layers.size());
    for (const auto& l : layers) {
        // Unbound (sourceBufferId < 0 — its durable source reference could
        // not be re-resolved on load, see SandboxLayer's own comment)
        // contributes no audio and never WILL: nothing calls sandbox_render
        // for it. Treat it like a muted layer rather than blocking the whole
        // composite forever on a layer that can structurally never render.
        if (l.sourceBufferId < 0) continue;
        xleth::sandbox::SandboxBufferPtr buf = g_sandboxRenderer->publishedOutput(l.id);
        if (!buf) return readyFail("layer \"" + l.name + "\" not rendered yet");
        mixInputs.push_back({ buf, l.bufferSampleRate, l.gainDb, l.pan, l.offsetSamples, l.muted, l.soloed });
    }
    if (mixInputs.empty()) return readyFail("no bound layers to mix");

    BridgeCallLog log("sandbox.renderComposite");
    const auto composite = xleth::sandbox::SandboxRenderer::renderComposite(mixInputs);
    if (!composite.valid()) {
        log.done("empty");
        return readyFail("composite is empty");
    }
    log.done(std::to_string(composite.buffer->getNumSamples()));

    const int numChannels = composite.buffer->getNumChannels();
    const int numSamples  = composite.buffer->getNumSamples();
    std::vector<float> interleaved(static_cast<size_t>(numChannels) * static_cast<size_t>(numSamples));
    for (int ch = 0; ch < numChannels; ++ch) {
        const float* chanData = composite.buffer->getReadPointer(ch);
        for (int i = 0; i < numSamples; ++i)
            interleaved[static_cast<size_t>(i) * static_cast<size_t>(numChannels) + static_cast<size_t>(ch)]
                = chanData[i];
    }

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("ready",       JsonApi::Boolean::New(env, true));
    out.Set("numChannels", JsonApi::Number::New(env, numChannels));
    out.Set("numSamples",  JsonApi::Number::New(env, numSamples));
    out.Set("sampleRate",  JsonApi::Number::New(env, composite.sampleRate));
    out.Set("layersMixed", JsonApi::Number::New(env, composite.layersMixed));
    out.Set("data",        JsonApi::Buffer<float>::Copy(env, interleaved.data(), interleaved.size()));
    return out;
}

// sandbox_bakeComposite(name?: string)
//   → { success, sampleId, name, numChannels, numSamples, sampleRate }
//   → { success:false, reason }
// Renders the CURRENT composite (every layer, current mix params) and
// registers it as a brand-new SampleBank asset — never touches any layer's
// stack. Requires every layer to already be rendered (same precondition as
// sandbox_renderComposite). Undoable: BakeSandboxCompositeCommand — undo
// tombstones the new asset, redo restores the exact same content at the same
// id rather than re-rendering. The new asset can be added back into the
// workspace as an ordinary layer via sandbox_open(sampleId).
//
// The baked sample id is read back through `state->sampleId`, a shared_ptr
// THIS function still holds directly — not through the command pointer. A
// bake CAN legitimately be rejected (every layer trimmed to zero length), and
// per this file's own dangling-cmdPtr rule (see the sandbox section's header
// comment), a rejected command is destroyed inside g_undoManager->execute()
// before it returns, so reading a raw command pointer back in that case would
// be a use-after-free. The closures' captured `state` has no such lifetime
// dependency.
JsonApi::Value Sandbox_BakeComposite(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!sandboxReady()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const auto& layers = g_sandboxCore->layers();
    if (layers.empty()) return sandboxFail(env, "no layers to bake");

    std::vector<xleth::sandbox::SandboxLayerMixInput> mixInputs;
    mixInputs.reserve(layers.size());
    std::string firstLayerName;
    for (const auto& l : layers) {
        // See Sandbox_RenderComposite's identical skip — an unbound layer can
        // never render, so it must not block a bake either.
        if (l.sourceBufferId < 0) continue;
        xleth::sandbox::SandboxBufferPtr buf = g_sandboxRenderer->publishedOutput(l.id);
        if (!buf) return sandboxFail(env, ("layer \"" + l.name + "\" not rendered yet").c_str());
        if (firstLayerName.empty()) firstLayerName = l.name;
        mixInputs.push_back({ buf, l.bufferSampleRate, l.gainDb, l.pan, l.offsetSamples, l.muted, l.soloed });
    }
    if (mixInputs.empty()) return sandboxFail(env, "no bound layers to bake");

    const std::string requestedName = (info.Length() >= 1 && info[0].IsString())
        ? info[0].As<JsonApi::String>().Utf8Value()
        : (firstLayerName.empty() ? "Sandbox Composite" : firstLayerName + " (composite)");

    auto mixInputsPtr = std::make_shared<std::vector<xleth::sandbox::SandboxLayerMixInput>>(std::move(mixInputs));

    struct BakeState {
        xleth::sandbox::SandboxBufferPtr buffer;
        double      sampleRate = 0.0;
        std::string name;
        int         sampleId   = -1;
    };
    auto state = std::make_shared<BakeState>();

    xleth::sandbox::BakeSandboxCompositeCommand::BakeFn bakeFn =
        [mixInputsPtr, requestedName, state]() -> int {
            const auto composite = xleth::sandbox::SandboxRenderer::renderComposite(*mixInputsPtr);
            if (!composite.valid()) { state->sampleId = -1; return -1; }
            const int id = sampleBank->addSampleFromBuffer(*composite.buffer, composite.sampleRate, requestedName);
            if (id < 0) { state->sampleId = -1; return -1; }
            state->buffer     = composite.buffer;
            state->sampleRate = composite.sampleRate;
            state->name       = sampleBank->getSampleInfo(id).name.toStdString();
            state->sampleId   = id;
            return id;
        };
    xleth::sandbox::BakeSandboxCompositeCommand::UndoFn undoFn =
        [](int sampleId) { sampleBank->unloadSample(sampleId); };
    xleth::sandbox::BakeSandboxCompositeCommand::RestoreFn restoreFn =
        [state](int sampleId) -> bool {
            if (!state->buffer) return false;
            SampleBank::SampleInfo info;
            info.name               = juce::String(state->name);
            info.numChannels        = state->buffer->getNumChannels();
            info.numSamples         = state->buffer->getNumSamples();
            info.originalSampleRate = state->sampleRate;
            info.bufferSampleRate   = state->sampleRate;
            return sampleBank->restoreSample(sampleId, *state->buffer, info);
        };

    BridgeCallLog log("sandbox.bakeComposite");
    g_undoManager->execute(
        std::make_unique<xleth::sandbox::BakeSandboxCompositeCommand>(
            requestedName, std::move(bakeFn), std::move(undoFn), std::move(restoreFn)),
        *g_timeline);

    const int sampleId = state->sampleId;
    if (sampleId < 0) {
        log.done("failed");
        return sandboxFail(env, "composite is empty");
    }
    log.done(std::to_string(sampleId));

    const SampleBank::SampleInfo bakedInfo = sampleBank->getSampleInfo(sampleId);
    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success",     JsonApi::Boolean::New(env, true));
    out.Set("sampleId",    JsonApi::Number::New(env, sampleId));
    out.Set("name",        JsonApi::String::New(env, bakedInfo.name.toStdString()));
    out.Set("numChannels", JsonApi::Number::New(env, bakedInfo.numChannels));
    out.Set("numSamples",  JsonApi::Number::New(env, bakedInfo.numSamples));
    out.Set("sampleRate",  JsonApi::Number::New(env, bakedInfo.bufferSampleRate));
    return out;
}

// sandbox_extractSelection(layerId: number, dabs: array, name?: string)
//   → { success, sampleId, name, numChannels, numSamples, sampleRate }
//   → { success:false, reason }
// SPC selection's COPY TO NEW LAYER: renders a NEW buffer containing ONLY the
// audio inside `dabs`' time x frequency footprints (SandboxRenderer::
// extractSelection — the complement of SPECTRAL_PAINT) and registers it as a
// brand-new SampleBank asset, exactly like sandbox_bakeComposite does for a
// full mix. Never touches the source layer's own op-stack — the extraction is
// additive, not an edit, same as bakeComposite isn't an edit to any layer.
//
// `dabs` is JSON-shaped exactly like a SPECTRAL_PAINT op's own params.dabs
// (SandboxOp.h's SpectralPaintDab) — reusing opFromJson via a throwaway
// spectralPaint-typed op is what gives every field (missing/wrong-typed) the
// SAME defaulting SetSandboxOpParamsCommand already relies on, rather than a
// second hand-rolled parser for the same shape. amountDb is accepted but
// ignored by extractSelection (keep/silence has no "how much").
//
// Undoable via the same generic BakeSandboxCompositeCommand
// sandbox_bakeComposite uses — the command is already parameterised entirely
// by injected closures (bakeFn/undoFn/restoreFn), so "bake a composite" and
// "bake an extraction" are the same undo step shape, just fed a different
// render.
JsonApi::Value Sandbox_ExtractSelection(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!sandboxReady()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) {
        JsonApi::TypeError::New(env,
            "sandbox_extractSelection(layerId: number, dabs: array, name?: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int layerId = info[0].As<JsonApi::Number>().Int32Value();

    const xleth::sandbox::SandboxLayer* layer = g_sandboxCore->findLayer(layerId);
    if (!layer) return sandboxFail(env, "layer not found");

    nlohmann::json dabsOp;
    dabsOp["type"]           = "spectralPaint";
    dabsOp["enabled"]        = true;
    dabsOp["params"]         = nlohmann::json::object();
    dabsOp["params"]["dabs"] = info[1].raw();
    xleth::sandbox::SandboxOp parsedOp;
    if (!xleth::sandbox::opFromJson(dabsOp, parsedOp))
        return sandboxFail(env, "invalid dabs");
    const auto& dabs = std::get<xleth::sandbox::SpectralPaintParams>(parsedOp.params).dabs;
    if (dabs.empty()) return sandboxFail(env, "empty selection");

    xleth::sandbox::SandboxBufferPtr src = g_sandboxRenderer->publishedOutput(layerId);
    if (!src) return sandboxFail(env, "not rendered yet");

    const std::string requestedName = (info.Length() >= 3 && info[2].IsString())
        ? info[2].As<JsonApi::String>().Utf8Value()
        : (layer->name + " (extract)");
    const double layerRate = layer->bufferSampleRate;

    struct ExtractState {
        xleth::sandbox::SandboxBufferPtr buffer;
        double      sampleRate = 0.0;
        std::string name;
        int         sampleId   = -1;
    };
    auto state = std::make_shared<ExtractState>();

    xleth::sandbox::BakeSandboxCompositeCommand::BakeFn bakeFn =
        [src, dabs, layerRate, requestedName, state]() -> int {
            auto extracted = std::make_shared<const xleth::sandbox::SandboxBuffer>(
                xleth::sandbox::SandboxRenderer::extractSelection(*src, dabs, layerRate));
            const int id = sampleBank->addSampleFromBuffer(*extracted, layerRate, requestedName);
            if (id < 0) { state->sampleId = -1; return -1; }
            state->buffer     = extracted;
            state->sampleRate = layerRate;
            state->name       = sampleBank->getSampleInfo(id).name.toStdString();
            state->sampleId   = id;
            return id;
        };
    xleth::sandbox::BakeSandboxCompositeCommand::UndoFn undoFn =
        [](int sampleId) { sampleBank->unloadSample(sampleId); };
    xleth::sandbox::BakeSandboxCompositeCommand::RestoreFn restoreFn =
        [state](int sampleId) -> bool {
            if (!state->buffer) return false;
            SampleBank::SampleInfo info;
            info.name               = juce::String(state->name);
            info.numChannels        = state->buffer->getNumChannels();
            info.numSamples         = state->buffer->getNumSamples();
            info.originalSampleRate = state->sampleRate;
            info.bufferSampleRate   = state->sampleRate;
            return sampleBank->restoreSample(sampleId, *state->buffer, info);
        };

    BridgeCallLog log("sandbox.extractSelection");
    g_undoManager->execute(
        std::make_unique<xleth::sandbox::BakeSandboxCompositeCommand>(
            requestedName, std::move(bakeFn), std::move(undoFn), std::move(restoreFn)),
        *g_timeline);

    const int sampleId = state->sampleId;
    if (sampleId < 0) {
        log.done("failed");
        return sandboxFail(env, "extraction is empty");
    }
    log.done(std::to_string(sampleId));

    const SampleBank::SampleInfo extractedInfo = sampleBank->getSampleInfo(sampleId);
    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success",     JsonApi::Boolean::New(env, true));
    out.Set("sampleId",    JsonApi::Number::New(env, sampleId));
    out.Set("name",        JsonApi::String::New(env, extractedInfo.name.toStdString()));
    out.Set("numChannels", JsonApi::Number::New(env, extractedInfo.numChannels));
    out.Set("numSamples",  JsonApi::Number::New(env, extractedInfo.numSamples));
    out.Set("sampleRate",  JsonApi::Number::New(env, extractedInfo.bufferSampleRate));
    return out;
}

// ─── Sample Sandbox swap-in / workspace / history (SB-6) ─────────────────────

namespace {

// Everything about a region's slot-0 audio binding that a swap changes, so
// undo/redo is a straight restore of a captured struct rather than a
// reconstruction. `sampleId` is a SampleBank id that stays LIVE for the whole
// session (nothing here tombstones it), which is what makes the restore an
// id swap instead of a re-decode.
struct SandboxRegionBinding {
    int         sampleId        = -1;
    bool        hasSwappedAudio = false;
    std::string swappedAudioPath;
    double      swappedAudioDurationSec = 0.0;
};

SandboxRegionBinding captureRegionBinding(int regionId)
{
    SandboxRegionBinding b;
    if (!audioEngine || !g_timeline) return b;
    b.sampleId = audioEngine->getMixEngine().getSampleIdForRegion(regionId);
    if (const SampleRegion* r = g_timeline->getRegion(regionId)) {
        b.hasSwappedAudio         = r->hasSwappedAudio;
        b.swappedAudioPath        = r->swappedAudioPath;
        b.swappedAudioDurationSec = r->swappedAudioDurationSec;
    }
    return b;
}

// Point `regionId` at `b`. This is the ONE place the swap, its undo and its
// redo all go through, so the three can never drift apart.
//
// ATOMIC HANDOFF: every field here names an ALREADY-COMPLETE SampleBank id.
// Nothing writes into a buffer the audio thread may be reading —
// mapRegionToSample publishes a different id, buildSamplerForRegion takes its
// own copy of the PCM, and the old asset is left live and untouched for the
// whole session. That is also why undo is cheap: there is nothing to re-decode.
bool applyRegionBinding(int regionId, const SandboxRegionBinding& b)
{
    if (!audioEngine || !g_timeline) return false;
    SampleRegion* region = g_timeline->getRegionMutable(regionId);
    if (!region) return false;
    if (b.sampleId < 0) return false;

    auto& mix = audioEngine->getMixEngine();
    mix.mapRegionToSample(regionId, b.sampleId);

    region->hasSwappedAudio         = b.hasSwappedAudio;
    region->swappedAudioPath        = b.swappedAudioPath;
    region->swappedAudioDurationSec = b.swappedAudioDurationSec;

    // Rebuild every {trackId, regionId} sampler that plays this region plus its
    // preview sampler — this is what makes ALL placed instances follow the swap.
    refreshSamplerForRegion(regionId);

    // Clip instances of the region resolve through regionToSampleMap_ too, but
    // a clip with non-identity processing plays out of a cache keyed on the OLD
    // audio, so it has to be invalidated explicitly (the same pass
    // audio_loadRegionAudio runs after a remap).
    for (const Clip* c : g_timeline->getAllClips()) {
        if (!c || c->regionId != regionId) continue;
        mix.invalidateClipCache(c->id, "sandbox_swapIn");
    }
    return true;
}

// Write `buf` (at `rate`) to `outFile` as a 24-bit WAV. 24 bits, not the 16 the
// region exporter uses: a swap replaces the audio the project plays from here
// on, so it is the end of the edit chain for that region and must not quietly
// add a quantisation step the sandbox render did not have.
bool writeSandboxWav(const juce::File& outFile,
                     const xleth::sandbox::SandboxBuffer& buf, double rate)
{
    if (buf.getNumSamples() <= 0 || buf.getNumChannels() <= 0 || rate <= 0.0) return false;
    outFile.getParentDirectory().createDirectory();
    if (outFile.existsAsFile()) outFile.deleteFile();

    auto outStream = outFile.createOutputStream();
    if (!outStream || !outStream->openedOk()) return false;

    juce::WavAudioFormat wavFmt;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wavFmt.createWriterFor(outStream.release(), rate,
                               static_cast<unsigned int>(buf.getNumChannels()), 24, {}, 0));
    if (!writer) return false;
    writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
    writer.reset();   // flush + close
    return outFile.existsAsFile() && outFile.getSize() > 0;
}

} // namespace

// sandbox_swapIn(layerId: number, trackId: number, regionId: number, opts?: object)
//   → { success, sampleId, previousSampleId, swappedPath, numChannels, numSamples,
//       sampleRate, instancesUpdated: { samplers, clips } }
//   → { success:false, reason }
//
// Replaces the sample bound to {trackId, regionId} with layer `layerId`'s
// CURRENT published render. Undoable: SwapSandboxSampleCommand — undo restores
// the exact previous binding, redo re-points at the same asset without
// re-rendering or writing a second file.
//
// ── {trackId, regionId} vs. what actually gets replaced ──────────────────────
// Read SwapSandboxSampleCommand's header comment before touching this: the
// audio binding is REGION-scoped (MixEngine::regionToSampleMap_), while
// {trackId, regionId} keys only the Sampler INSTANCE (MixEngine::samplers_).
// So this necessarily updates every placed instance of the region — every
// pattern-track sampler on every track, every clip, and the preview sampler —
// which IS the requirement ("ALL placed instances update"), not a side effect.
// `trackId` is accepted because that is how a caller points at the binding, and
// is validated so a swap addressed at a track that does not exist is refused
// rather than silently applied project-wide; pass -1 to address the region
// directly with no track check. `instancesUpdated` reports how many samplers
// and clips the swap actually moved, so the caller can state what happened
// instead of guessing.
//
// opts: { name?: string, slotIndex?: number }
//   slotIndex must be 0 (or absent). Slots 1..7 do not share this binding —
//   each owns an independent file under the project's slots/ dir and its own
//   {regionId, slot} SampleBank registration — so swapping "the region's
//   sample" would be the wrong write for them. Refused explicitly rather than
//   silently redirected to slot 0.
//
// Requires a project directory: the swap is materialised as a WAV under
// swapped/ and recorded on the region as swappedAudioPath, which is the ONLY
// thing that makes it survive a reload (project_load re-decodes from there).
// A swap that lived only in SampleBank would evaporate on the next open.
JsonApi::Value Sandbox_SwapIn(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!sandboxReady()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env,
            "sandbox_swapIn(layerId: number, trackId: number, regionId: number, opts?: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (!audioEngine || !g_projectManager)
        return sandboxFail(env, "audio engine not available");

    const int layerId  = info[0].As<JsonApi::Number>().Int32Value();
    const int trackId  = info[1].As<JsonApi::Number>().Int32Value();
    const int regionId = info[2].As<JsonApi::Number>().Int32Value();

    std::string requestedName;
    int slotIndex = 0;
    if (info.Length() >= 4 && info[3].IsObject()) {
        JsonApi::Object o = info[3].As<JsonApi::Object>();
        if (o.Has("name") && o.Get("name").IsString())
            requestedName = o.Get("name").As<JsonApi::String>().Utf8Value();
        if (o.Has("slotIndex") && o.Get("slotIndex").IsNumber())
            slotIndex = o.Get("slotIndex").As<JsonApi::Number>().Int32Value();
    }
    if (slotIndex != 0)
        return sandboxFail(env, "only slot 0 (the region's own audio) can be swapped");

    // ── Pre-validation, so the command is guaranteed accepted when built ─────
    // (the sandbox section's standing dangling-cmdPtr rule). The one condition
    // that CANNOT be proven in advance is the WAV write / decode itself, which
    // is why the new sample id is read back through the closures' own shared
    // state rather than off the Command pointer — same shape as
    // Sandbox_BakeComposite.
    const xleth::sandbox::SandboxLayer* layer = g_sandboxCore->findLayer(layerId);
    if (!layer) return sandboxFail(env, "layer not found");

    xleth::sandbox::SandboxBufferPtr rendered = g_sandboxRenderer->publishedOutput(layerId);
    if (!rendered) return sandboxFail(env, "layer not rendered yet");
    if (rendered->getNumSamples() <= 0) return sandboxFail(env, "layer rendered to zero length");

    const double bufferRate = layer->bufferSampleRate;
    if (!(bufferRate > 0.0)) return sandboxFail(env, "layer has no known sample rate");

    if (!g_projectManager->hasProjectDir())
        return sandboxFail(env, "no project directory — save the project first");

    if (g_timeline->getRegion(regionId) == nullptr)
        return sandboxFail(env, "region not found");

    if (trackId >= 0 && g_timeline->getTrack(trackId) == nullptr)
        return sandboxFail(env, "track not found");

    const SandboxRegionBinding before = captureRegionBinding(regionId);
    if (before.sampleId < 0)
        return sandboxFail(env, "region has no audio bound yet — load it before swapping");

    // How many placed instances this will move. Counted BEFORE the swap so the
    // number describes the binding the caller addressed, and reported back so
    // "all placed instances update" is observable rather than asserted.
    int samplerInstances = 0;
    for (const PatternBlock* b : g_timeline->getAllPatternBlocks()) {
        if (!b) continue;
        const Pattern* p = g_timeline->getPattern(b->patternId);
        if (!p || p->regionId != regionId) continue;
        ++samplerInstances;
    }
    int clipInstances = 0;
    for (const Clip* c : g_timeline->getAllClips())
        if (c && c->regionId == regionId) ++clipInstances;

    const std::string label = requestedName.empty() ? layer->name : requestedName;

    // Destination path — namespaced by region AND a session serial so a second
    // swap never overwrites the file an earlier swap's undo has to restore.
    const std::string destName =
        "sandbox_r" + std::to_string(regionId) +
        "_" + std::to_string(g_sandboxSwapSerial++) + ".wav";
    const std::string destPath = g_projectManager->getSwappedDir() + "/" + destName;

    struct SwapState {
        SandboxRegionBinding after;
        std::string          error;
    };
    auto state = std::make_shared<SwapState>();

    xleth::sandbox::SwapSandboxSampleCommand::SwapFn swapFn =
        [rendered, bufferRate, destPath, regionId, state]() -> int {
            auto outFile = juce::File(juce::String(destPath));
            if (!writeSandboxWav(outFile, *rendered, bufferRate)) {
                state->error = "could not write the swapped WAV";
                return -1;
            }
            const auto probed = probeAudioInfo(destPath);
            const double endT = probed.duration > 0.0 ? probed.duration : 3600.0;
            const double engineRate = audioEngine->getSampleRate();
            const int sid = sampleBank->loadSampleFromSource(destPath, 0.0, endT, engineRate);
            if (sid < 0) {
                state->error = "could not decode the swapped WAV";
                return -1;
            }
            triggerMipmapGeneration(sid, destPath, /*saveXlpeak=*/true);

            state->after.sampleId                = sid;
            state->after.hasSwappedAudio         = true;
            state->after.swappedAudioPath        = destPath;
            state->after.swappedAudioDurationSec = probed.duration > 0.0 ? probed.duration : 0.0;

            if (!applyRegionBinding(regionId, state->after)) {
                state->error = "region disappeared mid-swap";
                return -1;
            }
            return sid;
        };
    xleth::sandbox::SwapSandboxSampleCommand::RevertFn revertFn =
        [before, regionId]() -> bool { return applyRegionBinding(regionId, before); };
    xleth::sandbox::SwapSandboxSampleCommand::ApplyFn applyFn =
        [state, regionId](int) -> bool { return applyRegionBinding(regionId, state->after); };

    BridgeCallLog log("sandbox.swapIn");
    g_undoManager->execute(
        std::make_unique<xleth::sandbox::SwapSandboxSampleCommand>(
            label, trackId, regionId, std::move(swapFn), std::move(revertFn), std::move(applyFn)),
        *g_timeline);

    if (state->after.sampleId < 0) {
        log.done("failed");
        return sandboxFail(env, state->error.empty() ? "swap failed" : state->error.c_str());
    }
    log.done(std::to_string(state->after.sampleId));

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success",          JsonApi::Boolean::New(env, true));
    out.Set("sampleId",         JsonApi::Number::New(env, state->after.sampleId));
    out.Set("previousSampleId", JsonApi::Number::New(env, before.sampleId));
    out.Set("swappedPath",      JsonApi::String::New(env, state->after.swappedAudioPath));
    out.Set("numChannels",      JsonApi::Number::New(env, rendered->getNumChannels()));
    out.Set("numSamples",       JsonApi::Number::New(env, rendered->getNumSamples()));
    out.Set("sampleRate",       JsonApi::Number::New(env, bufferRate));
    JsonApi::Object inst = JsonApi::Object::New(env);
    inst.Set("samplers", JsonApi::Number::New(env, samplerInstances));
    inst.Set("clips",    JsonApi::Number::New(env, clipInstances));
    out.Set("instancesUpdated", inst);
    return out;
}

// sandbox_getWorkspace() → string (SandboxCore::toJson(), JSON-encoded)
// The read-back the SB-2 bridge never had. Three callers need it and none of
// them can reconstruct it: the renderer store after a project load (its layer
// list was built by echoing its own mutations, which a load bypasses entirely),
// the renderer store after a sandbox undo/redo (same reason), and the smoke
// test's round-trip proof. Returned as a JSON STRING, matching
// automation_getPlanDiagnostics rather than hand-marshalling a nested object.
JsonApi::Value Sandbox_GetWorkspace(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_sandboxCore)
        return JsonApi::String::New(env, "{}");
    return JsonApi::String::New(env, g_sandboxCore->toJson().dump());
}

// sandbox_undo() / sandbox_redo()
//   → { success, applied, domain, description, workspace[, reason] }
//
// The Sandbox does NOT own a second undo stack. Every sandbox mutation — stack
// edits, layer add/remove, mix params, composite bake, swap-in — already goes
// through the one shared UndoManager, and a private stack would let the two
// disagree about what "the last edit" was. What was missing is that the shared
// stack is also the Timeline's: pressing Undo in the Sandbox panel with a clip
// move on top would silently move the clip.
//
// So these check Command::domain() first and refuse when the next entry is not
// a sandbox edit, reporting `applied:false` plus the description of whatever IS
// on top — data, not a throw, so the panel can say "next undo is a timeline
// edit" instead of doing something the user did not ask for. `workspace` comes
// back on every call because the renderer's layer list is a mirror it built by
// echoing its own mutations; an undo has to re-seed it, not patch it.
namespace {
JsonApi::Value sandboxUndoRedo(const JsonApi::CallbackInfo& info, bool isUndo)
{
    JsonApi::Env env = info.Env();
    if (!sandboxReady() || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const std::string domain = isUndo ? g_undoManager->getUndoDomain()
                                      : g_undoManager->getRedoDomain();
    const std::string desc   = isUndo ? g_undoManager->getUndoDescription()
                                      : g_undoManager->getRedoDescription();

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success",     JsonApi::Boolean::New(env, true));
    out.Set("description", JsonApi::String::New(env, desc));

    bool applied = false;
    if (domain.empty()) {
        out.Set("reason", JsonApi::String::New(env, isUndo ? "nothing to undo" : "nothing to redo"));
    } else if (domain != "sandbox") {
        out.Set("reason", JsonApi::String::New(env,
            std::string(isUndo ? "next undo" : "next redo") + " is a " + domain + " edit"));
    } else {
        BridgeCallLog log(isUndo ? "sandbox.undo" : "sandbox.redo");
        applied = isUndo ? g_undoManager->undo(*g_timeline)
                         : g_undoManager->redo(*g_timeline);
        log.done(desc);
    }

    out.Set("applied",   JsonApi::Boolean::New(env, applied));
    out.Set("domain",    JsonApi::String::New(env, domain));
    out.Set("workspace", JsonApi::String::New(env, g_sandboxCore->toJson().dump()));
    return out;
}
} // namespace

JsonApi::Value Sandbox_Undo(const JsonApi::CallbackInfo& info) { return sandboxUndoRedo(info, true); }
JsonApi::Value Sandbox_Redo(const JsonApi::CallbackInfo& info) { return sandboxUndoRedo(info, false); }

// sandbox_getHistory() → { canUndo, canRedo, undoDomain, redoDomain,
//                          undoDescription, redoDescription,
//                          sandboxUndoCount, undoCount, redoCount,
//                          undo: [{description, domain}], redo: [...] }
// Both arrays are OLDEST → NEWEST, so the LAST element is the next one to be
// undone (resp. redone) — the same order the stacks are in. `sandboxUndoCount`
// is what the panel's "Undo depth" readout wants: how many of the entries are
// the Sandbox's own, not how deep the shared stack happens to be.
JsonApi::Value Sandbox_GetHistory(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    auto toArray = [&](const std::vector<UndoManager::HistoryEntry>& src) {
        JsonApi::Array arr = JsonApi::Array::New(env, src.size());
        for (size_t i = 0; i < src.size(); ++i) {
            JsonApi::Object e = JsonApi::Object::New(env);
            e.Set("description", JsonApi::String::New(env, src[i].description));
            e.Set("domain",      JsonApi::String::New(env, src[i].domain));
            arr.Set(static_cast<uint32_t>(i), e);
        }
        return arr;
    };

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("canUndo",          JsonApi::Boolean::New(env, g_undoManager->canUndo()));
    out.Set("canRedo",          JsonApi::Boolean::New(env, g_undoManager->canRedo()));
    out.Set("undoDomain",       JsonApi::String::New(env, g_undoManager->getUndoDomain()));
    out.Set("redoDomain",       JsonApi::String::New(env, g_undoManager->getRedoDomain()));
    out.Set("undoDescription",  JsonApi::String::New(env, g_undoManager->getUndoDescription()));
    out.Set("redoDescription",  JsonApi::String::New(env, g_undoManager->getRedoDescription()));
    out.Set("undoCount",        JsonApi::Number::New(env, g_undoManager->getUndoCount()));
    out.Set("redoCount",        JsonApi::Number::New(env, g_undoManager->getRedoCount()));
    out.Set("sandboxUndoCount", JsonApi::Number::New(env, g_undoManager->countByDomain("sandbox")));
    out.Set("undo",             toArray(g_undoManager->getUndoHistory()));
    out.Set("redo",             toArray(g_undoManager->getRedoHistory()));
    return out;
}
