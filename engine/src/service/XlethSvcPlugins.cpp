// XlethSvcPlugins.cpp — Plugin scan, library, editor window and missing/crashed plugin RPC handlers and the helpers only they use.

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

#include "audio/PluginRegistry.h"

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcHelpers.h"
#include "service/XlethSvcModelJson.h"
#include "service/XlethSvcPlugins.h"

using namespace xleth::svc;

// ── Plugin scan pipeline (P1, docs/PLUGIN_HOSTING_LOG.md) ────────────────────
// All manifest-dispatched (ui/rpc-manifest.js). Search paths are engine-owned
// (%APPDATA%\Xleth\plugin-settings.json); the scan never takes paths.

static juce::File pluginScannerExe()
{
    return getThisModuleDir().getChildFile("xleth-plugin-scanner.exe");
}

static JsonApi::Object pluginOk(JsonApi::Env env, const juce::String& error)
{
    auto obj = JsonApi::Object::New(env);
    obj.Set("ok", JsonApi::Boolean::New(env, error.isEmpty()));
    if (error.isNotEmpty())
        obj.Set("error", JsonApi::String::New(env, error.toStdString()));
    return obj;
}

// audio_scanPlugins(opts?: { mode?: 'incremental'|'full', retryFailed?: bool })
//   → { ok: bool, error?: 'scan-in-progress'|'scanner-missing'|'bad-mode' }
// Starts an async scan of the persisted search paths. Default mode: incremental.
JsonApi::Value Audio_ScanPlugins(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    PluginRegistry::ScanOptions opts;
    if (info.Length() >= 1 && info[0].IsObject()) {
        const auto o = info[0].As<JsonApi::Object>();
        const auto mode = o.Get("mode");
        if (mode.IsString()) {
            const auto m = mode.As<JsonApi::String>().Utf8Value();
            if (m == "full")             opts.mode = PluginRegistry::ScanMode::Full;
            else if (m == "incremental") opts.mode = PluginRegistry::ScanMode::Incremental;
            else                         return pluginOk(env, "bad-mode");
        }
        const auto retry = o.Get("retryFailed");
        if (retry.IsBoolean())
            opts.retryFailed = retry.As<JsonApi::Boolean>().Value();
    }

    auto& registry = audioEngine->getMixEngine().getPluginRegistry();
    return pluginOk(env, registry.scanPlugins(pluginScannerExe(), opts));
}

// audio_cancelPluginScan() → { ok: true, wasScanning: bool }
// The partial results are merged into the previous list (never a wipe).
JsonApi::Value Audio_CancelPluginScan(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    auto& registry = audioEngine->getMixEngine().getPluginRegistry();
    const bool was = registry.isScanning();
    registry.cancelScan();
    auto obj = pluginOk(env, {});
    obj.Set("wasScanning", JsonApi::Boolean::New(env, was));
    return obj;
}

// audio_getScanProgress() → { scanning, done, scanned (= done, legacy), total,
//   current, skippedUnchanged, skippedFailed, failedNew, failedCount,
//   cancelled, mode }
JsonApi::Value Audio_GetScanProgress(const JsonApi::CallbackInfo& info)
{
    IPC_TIME_START;
    IPC_GAP_CHECK("audio_getScanProgress");
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const auto p = audioEngine->getMixEngine().getPluginRegistry().getScanProgress();
    auto obj = JsonApi::Object::New(env);
    obj.Set("scanning",         JsonApi::Boolean::New(env, p.scanning));
    obj.Set("done",             JsonApi::Number::New(env,  p.done));
    obj.Set("scanned",          JsonApi::Number::New(env,  p.done));
    obj.Set("total",            JsonApi::Number::New(env,  p.total));
    obj.Set("current",          JsonApi::String::New(env,  p.current.toStdString()));
    obj.Set("skippedUnchanged", JsonApi::Number::New(env,  p.skippedUnchanged));
    obj.Set("skippedFailed",    JsonApi::Number::New(env,  p.skippedFailed));
    obj.Set("failedNew",        JsonApi::Number::New(env,  p.failedNew));
    obj.Set("failedCount",      JsonApi::Number::New(env,  p.failedCount));
    obj.Set("cancelled",        JsonApi::Boolean::New(env, p.cancelled));
    obj.Set("mode",             JsonApi::String::New(env,  p.mode.toStdString()));
    IPC_TIME_END("audio_getScanProgress");
    return obj;
}

// audio_getPluginSearchPaths()
//   → { [format]: { defaults: string[], user: string[], useDefaults: bool } }
JsonApi::Value Audio_GetPluginSearchPaths(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const auto& registry = audioEngine->getMixEngine().getPluginRegistry();
    auto toArray = [&](const juce::StringArray& a) {
        auto arr = JsonApi::Array::New(env, (size_t)a.size());
        for (int i = 0; i < a.size(); ++i)
            arr.Set((uint32_t)i, JsonApi::String::New(env, a[i].toStdString()));
        return arr;
    };
    auto out = JsonApi::Object::New(env);
    for (const auto& fmt : registry.getFormatNames()) {
        const auto fp = registry.getSearchPaths(fmt);
        auto f = JsonApi::Object::New(env);
        f.Set("defaults",    toArray(registry.getDefaultSearchPaths(fmt)));
        f.Set("user",        toArray(fp.user));
        f.Set("useDefaults", JsonApi::Boolean::New(env, fp.useDefaults));
        out.Set(fmt.toStdString(), f);
    }
    return out;
}

// audio_setPluginSearchPaths(format: string, user: string[], useDefaults: bool)
//   → { ok, error?: 'scan-in-progress'|'unknown-format'|'bad-args'|'write-failed' }
JsonApi::Value Audio_SetPluginSearchPaths(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsString() || !info[1].IsArray())
        return pluginOk(env, "bad-args");

    const juce::String format(info[0].As<JsonApi::String>().Utf8Value());
    juce::StringArray user;
    const auto arr = info[1].As<JsonApi::Array>();
    for (uint32_t i = 0; i < arr.Length(); ++i)
        if (arr.Get(i).IsString())
            user.add(juce::String(arr.Get(i).As<JsonApi::String>().Utf8Value()));
    const bool useDefaults = info.Length() >= 3 && info[2].IsBoolean()
                               ? info[2].As<JsonApi::Boolean>().Value() : true;

    auto& registry = audioEngine->getMixEngine().getPluginRegistry();
    return pluginOk(env, registry.setSearchPaths(format, user, useDefaults));
}

// audio_retryFailedPlugins(paths: string[] | 'all')
//   → { ok, removed: number, error?: 'scan-in-progress'|'scanner-missing'|'nothing-to-retry'|'bad-args' }
// Removes those failure entries and runs an incremental scan limited to them.
JsonApi::Value Audio_RetryFailedPlugins(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    bool all = false;
    juce::StringArray paths;
    if (info.Length() >= 1 && info[0].IsString()
        && info[0].As<JsonApi::String>().Utf8Value() == "all") {
        all = true;
    } else if (info.Length() >= 1 && info[0].IsArray()) {
        const auto arr = info[0].As<JsonApi::Array>();
        for (uint32_t i = 0; i < arr.Length(); ++i)
            if (arr.Get(i).IsString())
                paths.add(juce::String(arr.Get(i).As<JsonApi::String>().Utf8Value()));
    } else {
        return pluginOk(env, "bad-args");
    }

    int removed = 0;
    auto& registry = audioEngine->getMixEngine().getPluginRegistry();
    auto obj = pluginOk(env, registry.retryFailed(pluginScannerExe(), paths, all, removed));
    obj.Set("removed", JsonApi::Number::New(env, removed));
    return obj;
}

// The JSON-string plugin-list RPC was removed in P5 (docs/PLUGIN_HOSTING_LOG.md):
// audio_getPluginLibrary is the plugin list, and nothing called the old one.

// audio_getFailedPlugins() → JSON string: the PERSISTED failure list
// (%APPDATA%\Xleth\plugin-scan-failures.json), each entry
// { filePath (legacy, = path), path, format, reason, fileTime, firstSeen,
//   lastAttempt, attempts }.
JsonApi::Value Audio_GetFailedPlugins(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const juce::String json =
        audioEngine->getMixEngine().getPluginRegistry().getFailuresAsJSON();
    return JsonApi::String::New(env, json.toStdString());
}

// audio_getPluginLibrary() → {
//   entries: [{ stableId, legacyId, format, name, vendor, version, rawCategory,
//               isInstrument, numInputs, numOutputs, fileOrIdentifier, fileTime }],
//   failures:    [{ format, path, reason, fileTime, firstSeen, lastAttempt, attempts }],
//   quarantined: [{ format, uniqueId, deprecatedUid, name, vendor, fileOrIdentifier,
//                   phase, context, crashedAt, crashes }] }
// P4 (docs/PLUGIN_HOSTING_LOG.md). A real object (structured clone across the
// worker's 'advanced' IPC), not a JSON string. stableId is
// "<format>:<uniqueIdHex>:<deprecatedUidHex>" (path-free); legacyId is
// createIdentifierString() (path-hashed). rawCategory is PluginDescription::
// category untouched — the renderer's taxonomy interprets it. fileTime is ms
// since epoch. Family grouping and user metadata live in the renderer / main.
JsonApi::Value Audio_GetPluginLibrary(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const auto& registry = audioEngine->getMixEngine().getPluginRegistry();

    nlohmann::json entries = nlohmann::json::array();
    const auto snapshot = registry.getKnownPluginsSnapshot();
    for (const auto& d : snapshot->getTypes())
    {
        entries.push_back({
            {"stableId",         PluginRegistry::stableIdFor(d).toStdString()},
            {"legacyId",         d.createIdentifierString().toStdString()},
            {"format",           d.pluginFormatName.toStdString()},
            {"name",             d.name.toStdString()},
            {"vendor",           d.manufacturerName.toStdString()},
            {"version",          d.version.toStdString()},
            {"rawCategory",      d.category.toStdString()},
            {"isInstrument",     d.isInstrument},
            {"numInputs",        d.numInputChannels},
            {"numOutputs",       d.numOutputChannels},
            {"fileOrIdentifier", d.fileOrIdentifier.toStdString()},
            {"fileTime",         (int64_t)d.lastFileModTime.toMilliseconds()},
        });
    }

    nlohmann::json failures = nlohmann::json::array();
    for (const auto& f : registry.getFailures())
    {
        failures.push_back({
            {"format",      f.format.toStdString()},
            {"path",        f.path.toStdString()},
            {"reason",      f.reason.toStdString()},
            {"fileTime",    (int64_t)f.fileTime},
            {"firstSeen",   f.firstSeen.toStdString()},
            {"lastAttempt", f.lastAttempt.toStdString()},
            {"attempts",    f.attempts},
        });
    }

    nlohmann::json quarantined = nlohmann::json::array();
    for (const auto& q : registry.getQuarantine())
    {
        quarantined.push_back({
            {"format",           q.format.toStdString()},
            {"uniqueId",         q.uniqueId.toStdString()},
            {"deprecatedUid",    q.deprecatedUid.toStdString()},
            {"name",             q.name.toStdString()},
            {"vendor",           q.vendor.toStdString()},
            {"fileOrIdentifier", q.fileOrIdentifier.toStdString()},
            {"phase",            q.phase.toStdString()},
            {"context",          q.context.toStdString()},
            {"crashedAt",        q.crashedAt.toStdString()},
            {"crashes",          q.crashes},
        });
    }

    nlohmann::json out = {
        {"entries",     std::move(entries)},
        {"failures",    std::move(failures)},
        {"quarantined", std::move(quarantined)},
    };
    return jsonToValue(env, out);
}

// audio_setMainWindowHandle(hwndHex: string) → void
// Called once from main.js after the BrowserWindow is created.
JsonApi::Value Audio_SetMainWindowHandle(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (info.Length() < 1 || !info[0].IsString())
    {
        JsonApi::TypeError::New(env, "audio_setMainWindowHandle(hwndHex: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const std::string hexStr = info[0].As<JsonApi::String>().Utf8Value();
    uintptr_t hwnd = 0;
    try { hwnd = (uintptr_t)std::stoull(hexStr, nullptr, 16); } catch (...) {}

#ifdef _WIN32
    g_mainXlethHwnd.store(hwnd);
#endif

    std::fprintf(stderr, "[HWND] Main window handle: 0x%llX\n",
                 (unsigned long long)hwnd);

    if (audioEngine && hwnd != 0)
        audioEngine->getMixEngine().setMainWindowHandle(hwnd);

    return env.Undefined();
}

// ── Plugin editor windows ─────────────────────────────────────────────────────

// audio_openPluginEditor(trackId, nodeId) → { hasEditor: boolean }
// For a third-party plugin hasEditor=true means the editor host was launched
// (or is already opening/open); follow audio_getPluginEditorStatus to "open".
// trackId = -1 for master chain.
// hasEditor = true if the editor window was opened (or was already open),
//             false if the plugin has no GUI.
// On failure an additive `error` names why; 'no-editor' (P6) = the plugin
// has no editor at all (CLAP until P7), so no editor host was spawned.
JsonApi::Value Audio_OpenPluginEditor(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_openPluginEditor(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.openPluginEditor");

    const bool opened = audioEngine->getMixEngine().openPluginEditor(trackId, nodeId);

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("hasEditor", JsonApi::Boolean::New(env, opened));
    // P2: additive error code on failure — 'protocol-mismatch' means a stale
    // xleth-editor-host.exe next to a fresh .node (rebuild: bridge-clean).
    if (!opened) {
        const std::string err = audioEngine->getMixEngine().getLastEditorOpenError();
        if (!err.empty())
            result.Set("error", JsonApi::String::New(env, err));
    }
    log.done(std::to_string(trackId) + " node=" + std::to_string(nodeId)
             + " hasEditor=" + (opened ? "true" : "false"));
    return result;
}

// audio_closePluginEditor(trackId, nodeId) → boolean
JsonApi::Value Audio_ClosePluginEditor(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_closePluginEditor(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.closePluginEditor");

    const bool wasOpen = audioEngine->getMixEngine().isPluginEditorOpen(trackId, nodeId);
    audioEngine->getMixEngine().closePluginEditor(trackId, nodeId);
    log.done(std::to_string(trackId) + " node=" + std::to_string(nodeId));
    return JsonApi::Boolean::New(env, wasOpen);
}

// audio_closeAllPluginEditors() → void
JsonApi::Value Audio_CloseAllPluginEditors(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("audio.closeAllPluginEditors");
    audioEngine->getMixEngine().closeAllPluginEditors();
    log.done();
    return env.Undefined();
}

// audio_isPluginEditorOpen(trackId, nodeId) → boolean
JsonApi::Value Audio_IsPluginEditorOpen(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_isPluginEditorOpen(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();
    return JsonApi::Boolean::New(env,
        audioEngine->getMixEngine().isPluginEditorOpen(trackId, nodeId));
}

// audio_getPluginEditorStatus(trackId, nodeId)
//   → { status: 'opening'|'open'|'failed'|'closed', error?: string }
JsonApi::Value Audio_GetPluginEditorStatus(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_getPluginEditorStatus(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();
    std::string error;
    const std::string status =
        audioEngine->getMixEngine().getPluginEditorStatus(trackId, nodeId, error);

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("status", JsonApi::String::New(env, status));
    if (!error.empty())
        result.Set("error", JsonApi::String::New(env, error));
    return result;
}

// ── Missing-plugin helpers ────────────────────────────────────────────────────

// audio_getMissingPlugins() → JSON string
// Returns array of { trackId, nodeId, pluginId, pluginName, pluginVendor, filePath }.
// trackId == -1 means master chain.
// Enrichment (pluginName/pluginVendor/filePath) is done in MixEngine::getMissingPluginsJSON().
JsonApi::Value Audio_GetMissingPlugins(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("audio.getMissingPlugins");
    const std::string json = audioEngine->getMixEngine().getMissingPluginsJSON();
    log.done();
    return JsonApi::String::New(env, json);
}

// audio_retryMissingPlugin(trackId: number, nodeId: number) → { success: boolean }
JsonApi::Value Audio_RetryMissingPlugin(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_retryMissingPlugin(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.retryMissingPlugin");

    const bool ok = audioEngine->getMixEngine().tryResolvePlugin(trackId, nodeId);

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("success", JsonApi::Boolean::New(env, ok));
    log.done("trackId=" + std::to_string(trackId) + " nodeId=" + std::to_string(nodeId)
             + " success=" + (ok ? "true" : "false"));
    return result;
}

// audio_removeAllMissing() → void
JsonApi::Value Audio_RemoveAllMissing(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    BridgeCallLog log("audio.removeAllMissing");
    const int removed = audioEngine->getMixEngine().removeAllMissingPlugins();
    if (removed > 0 && g_undoManager) g_undoManager->markDirty();
    log.done();
    return env.Undefined();
}

// audio_resetCrashedPlugin(trackId, nodeId) → boolean
// Attempts to recover a VST node that crashed inside processBlock.
// Returns true if the plugin is healthy again, false if it still faults.
JsonApi::Value Audio_ResetCrashedPlugin(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_resetCrashedPlugin(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.resetCrashedPlugin");

    // Close any open editor first — if the plugin crashed, the editor may hold
    // dangling pointers into crashed state.  Reopening happens lazily on demand.
    audioEngine->getMixEngine().closePluginEditor(trackId, nodeId);

    const bool ok = audioEngine->getMixEngine().resetCrashedPlugin(trackId, nodeId);
    log.done("trackId=" + std::to_string(trackId) + " nodeId=" + std::to_string(nodeId)
             + " success=" + (ok ? "true" : "false"));
    return JsonApi::Boolean::New(env, ok);
}

// ── Load-crash breadcrumb + quarantine (P2, docs/PLUGIN_HOSTING_LOG.md) ──────
// Both manifest-dispatched (ui/rpc-manifest.js).

// audio_getLastLoadCrash() → { version, pid, format, name, vendor,
//   fileOrIdentifier, uniqueId, deprecatedUid, phase, context, ts,
//   quarantined: true } | null
// The breadcrumb of the third-party load that killed the previous engine,
// recovered (and quarantined) at engine start. Consuming it clears it, so the
// UI shows one notice per crash.
JsonApi::Value Audio_GetLastLoadCrash(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    auto& registry = audioEngine->getMixEngine().getPluginRegistry();
    const auto crash = registry.takeLastLoadCrash();
    if (!crash.isObject())
        return env.Null();
    const auto parsed = nlohmann::json::parse(juce::JSON::toString(crash).toStdString(),
                                              nullptr, /*allow_exceptions=*/false);
    if (parsed.is_discarded() || !parsed.is_object())
        return env.Null();
    std::fprintf(stderr, "[PluginHost] load-crash notice consumed: \"%s\" (%s)\n",
                 parsed.value("name", std::string()).c_str(),
                 parsed.value("phase", std::string()).c_str());
    return jsonToValue(env, parsed);
}

// audio_unquarantinePlugin(format: string, uniqueId: string|number,
//                          deprecatedUid: string|number)
//   → { ok: true, removed: boolean, resolved: number, failed: number }
//   | { ok: false, error: 'bad-args' }
// uniqueId/deprecatedUid: lower-case hex strings as reported by
// audio_getMissingPlugins / audio_getLastLoadCrash (a number is converted).
// Removes the quarantine entry, then retries every placeholder of that plugin
// through the existing tryResolvePlugin path (breadcrumb context
// "resolveMissing" — a repeat crash re-quarantines it).
JsonApi::Value Audio_UnquarantinePlugin(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    auto uidArg = [&](size_t i, juce::String& out) -> bool {
        if (info.Length() <= i) return false;
        if (info[i].IsString()) {
            out = PluginRegistry::normaliseUidHex(juce::String(info[i].As<JsonApi::String>().Utf8Value()));
            return out.isNotEmpty();
        }
        if (info[i].IsNumber()) {
            out = juce::String::toHexString(info[i].As<JsonApi::Number>().Int32Value()).toLowerCase();
            return true;
        }
        return false;
    };
    juce::String uid, depUid;
    if (info.Length() < 3 || !info[0].IsString() || !uidArg(1, uid) || !uidArg(2, depUid))
        return pluginOk(env, "bad-args");
    const juce::String format(info[0].As<JsonApi::String>().Utf8Value());
    BridgeCallLog log("audio.unquarantinePlugin");

    auto& mix      = audioEngine->getMixEngine();
    auto& registry = mix.getPluginRegistry();
    const bool removed = registry.unquarantine(format, uid, depUid);

    int resolved = 0, failed = 0;
    const auto missing = nlohmann::json::parse(mix.getMissingPluginsJSON(), nullptr, false);
    if (missing.is_array()) {
        for (const auto& m : missing) {
            if (m.value("pluginFormat", std::string()) != format.toStdString()) continue;
            if (PluginRegistry::normaliseUidHex(juce::String(m.value("uniqueId", std::string()))) != uid) continue;
            if (PluginRegistry::normaliseUidHex(juce::String(m.value("deprecatedUid", std::string()))) != depUid) continue;
            const int trackId = m.value("trackId", -2);
            const int nodeId  = m.value("nodeId", -1);
            if (trackId < -1 || nodeId < 0) continue;
            if (mix.tryResolvePlugin(trackId, nodeId)) ++resolved; else ++failed;
        }
    }

    auto obj = pluginOk(env, {});
    obj.Set("removed",  JsonApi::Boolean::New(env, removed));
    obj.Set("resolved", JsonApi::Number::New(env, resolved));
    obj.Set("failed",   JsonApi::Number::New(env, failed));
    log.done((format + " " + uid + "/" + depUid).toStdString()
             + " removed=" + (removed ? "true" : "false")
             + " resolved=" + std::to_string(resolved) + " failed=" + std::to_string(failed));
    return obj;
}
