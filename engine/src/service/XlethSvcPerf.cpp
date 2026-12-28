// XlethSvcPerf.cpp — Realtime diagnostics, performance telemetry and capture-report RPC handlers and the helpers only they use.

#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcHelpers.h"
#include "service/XlethSvcModelJson.h"
#include "service/XlethSvcPerf.h"

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

#include "audio/AudioPerformanceTelemetry.h"
#include "XlethDebug.h"


#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

using namespace xleth::svc;

// audio_setRealtimeDiagnosticsEnabled(enabled) -> boolean
JsonApi::Value Audio_SetRealtimeDiagnosticsEnabled(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsBoolean()) {
        JsonApi::TypeError::New(env, "audio_setRealtimeDiagnosticsEnabled(enabled: boolean)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    audioEngine->getMixEngine().setRealtimeDiagnosticsEnabled(
        info[0].As<JsonApi::Boolean>().Value());
    return JsonApi::Boolean::New(env, true);
}

// audio_getRealtimeDiagnostics() -> JSON string
JsonApi::Value Audio_GetRealtimeDiagnostics(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    return JsonApi::String::New(
        env,
        audioEngine->getMixEngine().getRealtimeDiagnosticsJSON());
}

namespace {

const char* AudioTelemetryKindName(xleth::audio::AudioTelemetrySampleKind kind) noexcept
{
    switch (kind)
    {
        case xleth::audio::AudioTelemetrySampleKind::AudioCallback: return "audioCallback";
        case xleth::audio::AudioTelemetrySampleKind::MixBlock: return "mixEngine";
        case xleth::audio::AudioTelemetrySampleKind::TrackRender: return "trackRender";
        case xleth::audio::AudioTelemetrySampleKind::TrackChain: return "trackChain";
        case xleth::audio::AudioTelemetrySampleKind::MasterChain: return "masterChain";
        case xleth::audio::AudioTelemetrySampleKind::Effect: return "effect";
        case xleth::audio::AudioTelemetrySampleKind::EffectSection: return "effectSection";
        case xleth::audio::AudioTelemetrySampleKind::PdcDelay: return "pdcDelay";
        case xleth::audio::AudioTelemetrySampleKind::OutputPost: return "outputPost";
        default: return "unknown";
    }
}

JsonApi::Object MakeMetricObject(JsonApi::Env env,
                              uint64_t count,
                              double averageMs,
                              double p50Ms,
                              double p95Ms,
                              double p99Ms,
                              double maxMs)
{
    JsonApi::Object metric = JsonApi::Object::New(env);
    metric.Set("count", JsonApi::Number::New(env, static_cast<double>(count)));
    metric.Set("averageUs", JsonApi::Number::New(env, averageMs * 1000.0));
    metric.Set("p50Us", JsonApi::Number::New(env, p50Ms * 1000.0));
    metric.Set("p95Us", JsonApi::Number::New(env, p95Ms * 1000.0));
    metric.Set("p99Us", JsonApi::Number::New(env, p99Ms * 1000.0));
    metric.Set("maxUs", JsonApi::Number::New(env, maxMs * 1000.0));
    metric.Set("averageMs", JsonApi::Number::New(env, averageMs));
    metric.Set("p50Ms", JsonApi::Number::New(env, p50Ms));
    metric.Set("p95Ms", JsonApi::Number::New(env, p95Ms));
    metric.Set("p99Ms", JsonApi::Number::New(env, p99Ms));
    metric.Set("maxMs", JsonApi::Number::New(env, maxMs));
    return metric;
}

JsonApi::Object MakeWorstScopeObject(
    JsonApi::Env env,
    const xleth::audio::AudioTelemetryWorstScope& scope)
{
    JsonApi::Object item = JsonApi::Object::New(env);
    item.Set("kind", JsonApi::String::New(env, AudioTelemetryKindName(scope.kind)));
    item.Set("kindId", JsonApi::Number::New(env, static_cast<int>(scope.kind)));
    item.Set("effectType", JsonApi::Number::New(env, scope.effectType));
    item.Set("effectTypeName", JsonApi::String::New(
        env,
        xleth::audio::AudioPerformanceTelemetry::effectTypeName(scope.effectType)));
    item.Set("flags", JsonApi::Number::New(env, scope.flags));
    item.Set("trackId", JsonApi::Number::New(env, scope.trackId));
    item.Set("slotOrNodeId", JsonApi::Number::New(env, scope.slotOrNodeId));
    item.Set("timing", MakeMetricObject(
        env,
        scope.timing.count,
        scope.timing.averageUs / 1000.0,
        static_cast<double>(scope.timing.p50Us) / 1000.0,
        static_cast<double>(scope.timing.p95Us) / 1000.0,
        static_cast<double>(scope.timing.p99Us) / 1000.0,
        static_cast<double>(scope.timing.maxUs) / 1000.0));
    item.Set("count", JsonApi::Number::New(env, static_cast<double>(scope.timing.count)));
    item.Set("p99Us", JsonApi::Number::New(env, scope.timing.p99Us));
    item.Set("maxUs", JsonApi::Number::New(env, scope.timing.maxUs));
    return item;
}

JsonApi::Array MakeWorstScopeArray(
    JsonApi::Env env,
    const std::vector<xleth::audio::AudioTelemetryWorstScope>& scopes)
{
    JsonApi::Array arr = JsonApi::Array::New(env, scopes.size());
    for (size_t i = 0; i < scopes.size(); ++i)
        arr.Set(static_cast<uint32_t>(i), MakeWorstScopeObject(env, scopes[i]));
    return arr;
}

JsonApi::Array MakeStringArray(JsonApi::Env env, const std::vector<std::string>& values)
{
    JsonApi::Array arr = JsonApi::Array::New(env, values.size());
    for (size_t i = 0; i < values.size(); ++i)
        arr.Set(static_cast<uint32_t>(i), JsonApi::String::New(env, values[i]));
    return arr;
}

std::string isoUtcNow()
{
    const auto now = std::chrono::system_clock::now();
    const auto t = std::chrono::system_clock::to_time_t(now);
    std::tm tm {};
#ifdef _WIN32
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tm, "%Y-%m-%dT%H:%M:%SZ");
    return oss.str();
}

std::string filenameTimestamp()
{
    std::string value = isoUtcNow();
    for (char& c : value)
        if (c == ':' || c == 'T' || c == 'Z')
            c = (c == 'T') ? '-' : '_';
    while (!value.empty() && value.back() == '_')
        value.pop_back();
    return value;
}

std::string sanitizeReportLabel(std::string label)
{
    std::string out;
    out.reserve(std::min<std::size_t>(label.size(), 48));
    for (char c : label)
    {
        const unsigned char uc = static_cast<unsigned char>(c);
        if ((uc >= 'a' && uc <= 'z') || (uc >= 'A' && uc <= 'Z')
            || (uc >= '0' && uc <= '9') || c == '-' || c == '_')
        {
            out.push_back(c);
        }
        else if (c == ' ' || c == '.')
        {
            out.push_back('-');
        }
        if (out.size() >= 48)
            break;
    }
    while (!out.empty() && out.back() == '-')
        out.pop_back();
    return out;
}

double numberOption(const JsonApi::Object& options,
                    const char* key,
                    double fallback)
{
    if (!options.Has(key))
        return fallback;
    JsonApi::Value value = options.Get(key);
    return value.IsNumber() ? value.As<JsonApi::Number>().DoubleValue() : fallback;
}

bool boolOption(const JsonApi::Object& options,
                const char* key,
                bool fallback)
{
    if (!options.Has(key))
        return fallback;
    JsonApi::Value value = options.Get(key);
    return value.IsBoolean() ? value.As<JsonApi::Boolean>().Value() : fallback;
}

std::string stringOption(const JsonApi::Object& options,
                         const char* key,
                         const std::string& fallback = {})
{
    if (!options.Has(key))
        return fallback;
    JsonApi::Value value = options.Get(key);
    return value.IsString() ? value.As<JsonApi::String>().Utf8Value() : fallback;
}

AudioPerformanceCaptureOptions parseAudioPerformanceCaptureOptions(
    const JsonApi::CallbackInfo& info)
{
    AudioPerformanceCaptureOptions options;
    if (info.Length() > 0 && info[0].IsObject())
    {
        JsonApi::Object obj = info[0].As<JsonApi::Object>();
        options.durationSeconds =
            static_cast<int>(std::round(numberOption(obj, "seconds", 10.0)));
        if (obj.Has("durationSeconds"))
            options.durationSeconds =
                static_cast<int>(std::round(numberOption(obj, "durationSeconds", 10.0)));
        options.outputDir = stringOption(obj, "outputDir");
        options.includeJson = boolOption(obj, "includeJson", true);
        options.includeMarkdown = boolOption(obj, "includeMarkdown", true);
        options.strict = boolOption(obj, "strict", false);
        options.label = stringOption(obj, "label");
        if (options.label.empty())
            options.label = stringOption(obj, "name");
    }

    if (options.durationSeconds < 3 || options.durationSeconds > 60)
        throw std::invalid_argument("audio performance capture duration must be between 3 and 60 seconds");
    if (!options.includeJson && !options.includeMarkdown)
        options.includeJson = true;
    options.label = sanitizeReportLabel(options.label);
    return options;
}

uint64_t counterDelta(uint64_t endValue, uint64_t startValue) noexcept
{
    return endValue >= startValue ? endValue - startValue : 0;
}

nlohmann::json metricJson(uint64_t count,
                          double averageMs,
                          double p50Ms,
                          double p95Ms,
                          double p99Ms,
                          double maxMs)
{
    return {
        {"count", count},
        {"averageUs", averageMs * 1000.0},
        {"p50Us", p50Ms * 1000.0},
        {"p95Us", p95Ms * 1000.0},
        {"p99Us", p99Ms * 1000.0},
        {"maxUs", maxMs * 1000.0},
        {"averageMs", averageMs},
        {"p50Ms", p50Ms},
        {"p95Ms", p95Ms},
        {"p99Ms", p99Ms},
        {"maxMs", maxMs},
    };
}

nlohmann::json worstScopeJson(
    const std::vector<xleth::audio::AudioTelemetryWorstScope>& scopes)
{
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& scope : scopes)
    {
        arr.push_back({
            {"kind", AudioTelemetryKindName(scope.kind)},
            {"effectTypeName",
             xleth::audio::AudioPerformanceTelemetry::effectTypeName(scope.effectType)},
            {"flags", scope.flags},
            {"trackId", scope.trackId},
            {"slotOrNodeId", scope.slotOrNodeId},
            {"count", scope.timing.count},
            {"p99Us", scope.timing.p99Us},
            {"maxUs", scope.timing.maxUs},
            {"timing", {
                {"count", scope.timing.count},
                {"averageUs", scope.timing.averageUs},
                {"p50Us", scope.timing.p50Us},
                {"p95Us", scope.timing.p95Us},
                {"p99Us", scope.timing.p99Us},
                {"maxUs", scope.timing.maxUs},
            }},
        });
    }
    return arr;
}

bool containsResonanceSuppressor(
    const std::vector<xleth::audio::AudioTelemetryWorstScope>& scopes)
{
    for (const auto& scope : scopes)
        if (scope.effectType == xleth::audio::kAudioTelemetryEffectResonanceSuppressor)
            return true;
    return false;
}

int countEffectNodes(const nlohmann::json& chain)
{
    if (chain.is_array())
        return static_cast<int>(chain.size());
    if (chain.contains("nodes") && chain["nodes"].is_array())
    {
        int count = 0;
        for (const auto& node : chain["nodes"])
        {
            const std::string role = node.value("role", std::string{});
            const std::string pluginId = node.value("pluginId", std::string{});
            if (!pluginId.empty() || role == "effect")
                ++count;
        }
        return count;
    }
    return 0;
}

nlohmann::json safeProjectMetadata()
{
    nlohmann::json meta;
    meta["projectName"] =
        g_projectManager ? sanitizeReportLabel(g_projectManager->getProjectName()) : "";
    meta["trackCount"] = 0;
    meta["effectCount"] = 0;
    meta["sourceCount"] = 0;
    meta["regionCount"] = 0;
    meta["clipCount"] = 0;
    meta["mediaCount"] = 0;
    meta["projectDurationSeconds"] = 0.0;

    if (!g_timeline)
        return meta;

    const auto tracks = g_timeline->getAllTracks();
    meta["trackCount"] = tracks.size();
    meta["sourceCount"] = g_timeline->getAllSources().size();
    meta["regionCount"] = g_timeline->getAllRegions().size();
    meta["clipCount"] = g_timeline->getAllClips().size();
    meta["mediaCount"] = meta["sourceCount"];

    double maxBeats = 0.0;
    for (const auto* clip : g_timeline->getAllClips())
        if (clip)
            maxBeats = std::max(maxBeats,
                                (clip->position + clip->duration).toBeats());
    for (const auto* block : g_timeline->getAllPatternBlocks())
        if (block)
            maxBeats = std::max(maxBeats,
                                (block->position + block->duration).toBeats());
    const double bpm = g_timeline->getBPM();
    meta["projectDurationSeconds"] = bpm > 0.0 ? maxBeats * 60.0 / bpm : 0.0;

    if (audioEngine)
    {
        auto& mix = audioEngine->getMixEngine();
        int effectCount = countEffectNodes(mix.getMasterEffectChainJSON());
        for (const auto* track : tracks)
            if (track)
                effectCount += countEffectNodes(mix.getEffectChainJSON(track->id));
        meta["effectCount"] = effectCount;
    }
    return meta;
}

std::string diagnosisLabel(const MixEngine::RealtimeDiagnosticsSnapshot& capture,
                           uint64_t callbackOverruns,
                           uint64_t mixOverruns,
                           uint64_t droppedSamples,
                           uint64_t lockMisses,
                           uint64_t staleReuse)
{
    const double deadlineUs = capture.lastDeadlineMs * 1000.0;
    if (capture.blockCount == 0 && capture.audioCallbackCount == 0)
        return "Inconclusive";
    if (callbackOverruns > 0 || mixOverruns > 0
        || (deadlineUs > 0.0
            && (capture.p99AudioCallbackMs * 1000.0 >= deadlineUs
                || capture.p99ProcessBlockMs * 1000.0 >= deadlineUs
                || capture.maxAudioCallbackMs * 1000.0 >= deadlineUs
                || capture.maxProcessBlockMs * 1000.0 >= deadlineUs)))
        return "Overrunning";
    if ((deadlineUs > 0.0
         && (capture.p99AudioCallbackMs * 1000.0 >= deadlineUs * 0.70
             || capture.p99ProcessBlockMs * 1000.0 >= deadlineUs * 0.70))
        || droppedSamples > 0 || lockMisses > 0 || staleReuse > 0
        || capture.realtimeRsHqRiskLevel == "warning")
        return "Warning";
    return "Healthy";
}

std::vector<std::string> recommendedActionsForReport(
    const MixEngine::RealtimeDiagnosticsSnapshot& capture,
    const std::string& diagnosis)
{
    std::vector<std::string> actions = capture.recommendedAction;
    auto append = [&](const std::string& value) {
        if (std::find(actions.begin(), actions.end(), value) == actions.end())
            actions.push_back(value);
    };

    if (diagnosis == "Overrunning" || diagnosis == "Warning")
        append("increaseBufferSize");
    if (capture.activeResonanceSuppressorHighQualityInstanceCount > 0)
    {
        append("reduceHqInstances");
        append("useNormalQualityForRealtime");
        append("useHqForExport");
    }
    if (actions.empty())
        actions.push_back("noImmediateAction");
    return actions;
}

uint64_t expectedApproxCallbacks(double elapsedSeconds,
                                 double sampleRate,
                                 int blockSize) noexcept
{
    if (elapsedSeconds <= 0.0 || sampleRate <= 0.0 || blockSize <= 0
        || !std::isfinite(elapsedSeconds) || !std::isfinite(sampleRate))
    {
        return 0;
    }
    const double expected = (elapsedSeconds * sampleRate)
                          / static_cast<double>(blockSize);
    return expected <= 0.0 || !std::isfinite(expected)
        ? 0ull
        : static_cast<uint64_t>(std::llround(expected));
}

void startAudioPerformanceCaptureDrainThread()
{
    g_audioPerformanceCaptureDrainStop.store(false, std::memory_order_release);
    g_audioPerformanceCaptureDrainThread = std::thread([] {
        while (!g_audioPerformanceCaptureDrainStop.load(std::memory_order_acquire))
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            if (g_audioPerformanceCaptureDrainStop.load(std::memory_order_acquire))
                break;
            if (audioEngine)
                audioEngine->getMixEngine().drainRealtimeDiagnosticsCaptureAccumulation();
        }
    });
}

} // namespace

void stopAudioPerformanceCaptureDrainThread()
{
    g_audioPerformanceCaptureDrainStop.store(true, std::memory_order_release);
    if (g_audioPerformanceCaptureDrainThread.joinable())
        g_audioPerformanceCaptureDrainThread.join();
}

namespace {

nlohmann::json buildAudioPerformanceCaptureReport(
    const AudioPerformanceCaptureState& state)
{
    uint64_t accumulatedTimingSampleCount = 0;
    uint64_t accumulatorOverflowDrops = 0;
    const auto capture =
        audioEngine->getMixEngine().finishRealtimeDiagnosticsCaptureAccumulation(
            &accumulatedTimingSampleCount,
            &accumulatorOverflowDrops);
    const auto totalEnd = audioEngine->getMixEngine().getRealtimeDiagnosticsSnapshot();
    const auto presentationDiag =
        audioEngine->getLivePresentationLatencyDiagnostics();
    Transport& transport = audioEngine->getTransport();

    const int64_t endRawPositionSamples = transport.getPositionSamples();
    const int64_t endPresentationPositionSamples =
        audioEngine->getLivePresentationPositionSamples();
    const bool endPlaying = transport.isPlaying();
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - state.startedAt).count();
    const double elapsedSeconds =
        std::max(0.0, static_cast<double>(elapsedMs) / 1000.0);
    const double reportSampleRate = capture.lastSampleRate > 0.0
        ? capture.lastSampleRate
        : audioEngine->getSampleRate();
    const int reportBlockSize = capture.lastBlockSize > 0
        ? capture.lastBlockSize
        : audioEngine->getBufferSize();
    const uint64_t expectedCallbackCount =
        expectedApproxCallbacks(elapsedSeconds, reportSampleRate, reportBlockSize);
    const uint64_t callbackSampleCount = capture.audioCallbackCount;
    const uint64_t mixEngineSampleCount = capture.blockCount;
    const uint64_t effectSampleCount =
        capture.pluginCallCount + capture.resonanceSuppressorWolaCallCount;
    const double callbackCoverage =
        xleth::audio::AudioPerformanceTelemetry::coveragePercent(
            callbackSampleCount, expectedCallbackCount);
    const double mixEngineCoverage =
        xleth::audio::AudioPerformanceTelemetry::coveragePercent(
            mixEngineSampleCount, expectedCallbackCount);
    const char* coverageQuality =
        xleth::audio::AudioPerformanceTelemetry::classifyCoverageQuality(
            callbackSampleCount, mixEngineSampleCount, expectedCallbackCount);

    const uint64_t callbackOverruns =
        counterDelta(totalEnd.audioCallbackOverrunCount,
                     state.startSnapshot.audioCallbackOverrunCount);
    const uint64_t mixOverruns =
        counterDelta(totalEnd.overrunBlockCount,
                     state.startSnapshot.overrunBlockCount);
    const uint64_t droppedSamples =
        counterDelta(totalEnd.droppedTelemetrySamples,
                     state.startSnapshot.droppedTelemetrySamples);
    const uint64_t lockMisses =
        counterDelta(totalEnd.chainLockMissCount,
                     state.startSnapshot.chainLockMissCount);
    const uint64_t staleReuse =
        counterDelta(totalEnd.staleSnapshotReuseCount,
                     state.startSnapshot.staleSnapshotReuseCount);
    const std::string diagnosis =
        diagnosisLabel(capture, callbackOverruns, mixOverruns,
                       droppedSamples, lockMisses, staleReuse);
    const auto recommendedActions =
        recommendedActionsForReport(capture, diagnosis);
    const bool rsInWorstEffects =
        containsResonanceSuppressor(capture.worstEffectsByMax)
        || containsResonanceSuppressor(capture.worstEffectsByP99);

    nlohmann::json report;
    report["schemaVersion"] = "xleth.audioPerformanceCapture.v1";
    report["capturedAt"] = state.capturedAtIso;
    report["build"] = {
#ifdef XLETH_DEBUG
        {"configuration", "Debug"},
#else
        {"configuration", "Release"},
#endif
    };
    report["project"] = safeProjectMetadata();
    report["sampleRate"] = capture.lastSampleRate > 0.0
        ? capture.lastSampleRate
        : audioEngine->getSampleRate();
    report["blockSize"] = capture.lastBlockSize > 0
        ? capture.lastBlockSize
        : audioEngine->getBufferSize();
    report["captureDurationSeconds"] = elapsedSeconds;
    report["requestedDurationSeconds"] = state.options.durationSeconds;
    report["renderedBlockCount"] = capture.blockCount;
    report["capturedCallbackCount"] = capture.audioCallbackCount;
    report["cpuHealth"] = diagnosis;
    report["telemetryCoverageQuality"] = coverageQuality;
    report["expectedApproxCallbackCount"] = expectedCallbackCount;
    report["callbackSampleCount"] = callbackSampleCount;
    report["mixEngineSampleCount"] = mixEngineSampleCount;
    report["effectSampleCount"] = effectSampleCount;
    report["callbackCoveragePercent"] = callbackCoverage;
    report["mixEngineCoveragePercent"] = mixEngineCoverage;
    report["effectCoveragePercent"] = nullptr;
    report["accumulatedTimingSampleCount"] = accumulatedTimingSampleCount;
    report["telemetryCaptureAccumulatorOverflowDrops"] = accumulatorOverflowDrops;
    report["callbackDeadlineUs"] = capture.lastDeadlineMs * 1000.0;
    report["callback"] = metricJson(
        capture.audioCallbackCount,
        capture.avgAudioCallbackMs,
        capture.p50AudioCallbackMs,
        capture.p95AudioCallbackMs,
        capture.p99AudioCallbackMs,
        capture.maxAudioCallbackMs);
    report["mixEngine"] = metricJson(
        capture.blockCount,
        capture.avgProcessBlockMs,
        capture.p50ProcessBlockMs,
        capture.p95ProcessBlockMs,
        capture.p99ProcessBlockMs,
        capture.maxProcessBlockMs);
    report["callbackP50Us"] = capture.p50AudioCallbackMs * 1000.0;
    report["callbackP95Us"] = capture.p95AudioCallbackMs * 1000.0;
    report["callbackP99Us"] = capture.p99AudioCallbackMs * 1000.0;
    report["callbackMaxUs"] = capture.maxAudioCallbackMs * 1000.0;
    report["mixEngineP50Us"] = capture.p50ProcessBlockMs * 1000.0;
    report["mixEngineP95Us"] = capture.p95ProcessBlockMs * 1000.0;
    report["mixEngineP99Us"] = capture.p99ProcessBlockMs * 1000.0;
    report["mixEngineMaxUs"] = capture.maxProcessBlockMs * 1000.0;
    report["worstChainsByP99"] = worstScopeJson(capture.worstChainsByP99);
    report["worstChainsByMax"] = worstScopeJson(capture.worstChainsByMax);
    report["worstEffectsByP99"] = worstScopeJson(capture.worstEffectsByP99);
    report["worstEffectsByMax"] = worstScopeJson(capture.worstEffectsByMax);
    report["resonanceSuppressorHighQuality"] = {
        {"activeInstanceCount", capture.activeResonanceSuppressorHighQualityInstanceCount},
        {"wolaP99Us", capture.p99ResonanceSuppressorWolaMs * 1000.0},
        {"wolaMaxUs", capture.maxResonanceSuppressorWolaMs * 1000.0},
        {"wolaCallCount", capture.resonanceSuppressorWolaCallCount},
        {"riskLevel", capture.realtimeRsHqRiskLevel},
        {"riskReasons", capture.realtimeRsHqRiskReasons},
        {"recommendedAction", recommendedActions},
        {"appearsInWorstEffects", rsInWorstEffects},
    };
    report["activeResonanceSuppressorHighQualityInstanceCount"] =
        capture.activeResonanceSuppressorHighQualityInstanceCount;
    report["realtimeRsHqRiskLevel"] = capture.realtimeRsHqRiskLevel;
    report["realtimeRsHqRiskReasons"] = capture.realtimeRsHqRiskReasons;
    report["recommendedAction"] = recommendedActions;
    report["callbackOverrunCount"] = callbackOverruns;
    report["mixEngineOverrunCount"] = mixOverruns;
    report["droppedTelemetrySamples"] = droppedSamples;
    report["droppedTelemetrySamplesDuringCapture"] = droppedSamples;
    report["droppedTelemetryByScope"] = {
        {"ringOverflow", droppedSamples},
        {"captureAccumulatorOverflow", accumulatorOverflowDrops},
        {"deliberateVerboseScopeSamplingSkips", 0},
    };
    report["verboseEffectSampling"] = {
        {"downsampled", false},
        {"skippedSamples", 0},
        {"notes", "Verbose effect scopes were not downsampled; coverage was improved by periodic off-thread draining."},
    };
    report["lockMisses"] = lockMisses;
    report["chainLockMissCount"] = lockMisses;
    report["staleChainReuse"] = staleReuse;
    report["staleSnapshotReuseCount"] = staleReuse;
    report["guardedPluginSkippedOrCrashedCount"] =
        counterDelta(totalEnd.guardedPluginCrashedSkippedCount,
                     state.startSnapshot.guardedPluginCrashedSkippedCount);
    report["guardedPluginCrashedSkippedCount"] =
        report["guardedPluginSkippedOrCrashedCount"];
    report["latencyEpochChanges"] =
        counterDelta(totalEnd.latencyEpochChangeCount,
                     state.startSnapshot.latencyEpochChangeCount);
    report["compensationTargetChanges"] =
        counterDelta(totalEnd.pdcRetargetCount,
                     state.startSnapshot.pdcRetargetCount);
    report["pdcDelayProcessCount"] =
        counterDelta(totalEnd.pdcDelayProcessCount,
                     state.startSnapshot.pdcDelayProcessCount);
    report["maxAudibleTrackLatencySamples"] =
        presentationDiag.maxTrackLatencySamples;
    report["masterInsertLatencySamples"] =
        presentationDiag.masterLatencySamples;
    report["deviceOutputLatencySamples"] =
        presentationDiag.deviceOutputLatencySamples;
    report["audioDeviceOutputLatencySamples"] =
        presentationDiag.deviceOutputLatencySamples;
    report["livePresentationLatencySamples"] =
        presentationDiag.totalPresentationLatencySamples;
    report["positionSamples"] = {
        {"rawStart", state.startRawPositionSamples},
        {"rawEnd", endRawPositionSamples},
        {"presentationStart", state.startPresentationPositionSamples},
        {"presentationEnd", endPresentationPositionSamples},
    };
    report["rawPositionSamplesAtCaptureStart"] = state.startRawPositionSamples;
    report["rawPositionSamplesAtCaptureEnd"] = endRawPositionSamples;
    report["presentationPositionSamplesAtCaptureStart"] =
        state.startPresentationPositionSamples;
    report["presentationPositionSamplesAtCaptureEnd"] =
        endPresentationPositionSamples;
    report["transport"] = {
        {"startPlaying", state.startPlaying},
        {"endPlaying", endPlaying},
        {"bpm", transport.getBPM()},
    };
    report["diagnosis"] = {
        {"status", diagnosis},
        {"cpuHealth", diagnosis},
        {"telemetryCoverageQuality", coverageQuality},
        {"summary", capture.diagnosis},
        {"cpuDeadlinePressure",
         diagnosis == "Overrunning"
             ? "callback or MixEngine met/exceeded the callback deadline"
             : "no callback or MixEngine deadline overrun observed"},
        {"pdcPresentationLatency",
         "reported separately as compensated timing, not CPU deadline pressure"},
        {"lockStaleState",
         (lockMisses > 0 || staleReuse > 0)
             ? "lock misses or stale chain reuse observed"
             : "no lock misses or stale chain reuse observed"},
        {"telemetryPressure",
         droppedSamples > 0
             ? "telemetry samples were dropped"
             : "no dropped telemetry samples observed"},
    };
    report["strictMode"] = state.options.strict;
    report["strictFailed"] = state.options.strict && diagnosis == "Overrunning";
    report["timingSequence"] = {
        {"startExclusive", state.minTimingSequence},
        {"end", totalEnd.timingSequence},
    };
    report["privacy"] =
        "Report intentionally omits raw media paths, project directories, usernames, and full project JSON.";
    return report;
}

std::string joinStrings(const nlohmann::json& values)
{
    if (!values.is_array() || values.empty())
        return "None";
    std::ostringstream oss;
    for (std::size_t i = 0; i < values.size(); ++i)
    {
        if (i > 0)
            oss << ", ";
        oss << values[i].get<std::string>();
    }
    return oss.str();
}

std::string makeAudioPerformanceMarkdown(const nlohmann::json& report)
{
    const auto& rs = report["resonanceSuppressorHighQuality"];
    const auto& diag = report["diagnosis"];
    std::ostringstream md;
    md << "# Xleth Audio Performance Capture\n\n";
    md << "## Summary\n";
    md << "- Captured at: " << report.value("capturedAt", "") << "\n";
    md << "- Diagnosis: " << diag.value("status", "Inconclusive") << "\n";
    md << "- Duration: " << report.value("captureDurationSeconds", 0.0)
       << " s, blocks: " << report.value("renderedBlockCount", 0ull) << "\n";
    md << "- Sample rate: " << report.value("sampleRate", 0.0)
       << " Hz, block size: " << report.value("blockSize", 0) << "\n\n";

    md << "## Realtime CPU\n";
    md << "- CPU health: " << report.value("cpuHealth", diag.value("status", "Inconclusive")) << "\n";
    md << "- Callback deadline: " << report.value("callbackDeadlineUs", 0.0) << " us\n";
    md << "- Callback p50/p95/p99/max: "
       << report.value("callbackP50Us", 0.0) << " / "
       << report.value("callbackP95Us", 0.0) << " / "
       << report.value("callbackP99Us", 0.0) << " / "
       << report.value("callbackMaxUs", 0.0) << " us\n";
    md << "- MixEngine p50/p95/p99/max: "
       << report.value("mixEngineP50Us", 0.0) << " / "
       << report.value("mixEngineP95Us", 0.0) << " / "
       << report.value("mixEngineP99Us", 0.0) << " / "
       << report.value("mixEngineMaxUs", 0.0) << " us\n";
    md << "- Callback overruns: " << report.value("callbackOverrunCount", 0ull)
       << ", MixEngine overruns: " << report.value("mixEngineOverrunCount", 0ull) << "\n";
    md << "- Lock misses: " << report.value("lockMisses", 0ull)
       << ", stale chain reuse: " << report.value("staleChainReuse", 0ull)
       << ", dropped telemetry samples: " << report.value("droppedTelemetrySamples", 0ull)
       << "\n\n";

    md << "## Telemetry Coverage\n";
    md << "- Coverage quality: " << report.value("telemetryCoverageQuality", "inconclusive") << "\n";
    md << "- Expected callback count: "
       << report.value("expectedApproxCallbackCount", 0ull) << "\n";
    md << "- Callback samples: " << report.value("callbackSampleCount", 0ull)
       << " (" << report.value("callbackCoveragePercent", 0.0) << "%)\n";
    md << "- MixEngine samples: " << report.value("mixEngineSampleCount", 0ull)
       << " (" << report.value("mixEngineCoveragePercent", 0.0) << "%)\n";
    md << "- Effect samples: " << report.value("effectSampleCount", 0ull) << "\n";
    md << "- Dropped during capture: "
       << report.value("droppedTelemetrySamplesDuringCapture", 0ull) << "\n";
    md << "- Capture accumulator overflow drops: "
       << report.value("telemetryCaptureAccumulatorOverflowDrops", 0ull) << "\n";
    md << "- Verbose effect sampling: "
       << (report["verboseEffectSampling"].value("downsampled", false)
               ? "downsampled"
               : "not downsampled")
       << "\n\n";

    md << "## Latency / PDC\n";
    md << "- Max audible track latency: "
       << report.value("maxAudibleTrackLatencySamples", 0ll) << " samples\n";
    md << "- Master insert latency: "
       << report.value("masterInsertLatencySamples", 0ll) << " samples\n";
    md << "- Device output latency: "
       << report.value("deviceOutputLatencySamples", 0ll) << " samples\n";
    md << "- Live presentation latency: "
       << report.value("livePresentationLatencySamples", 0ll) << " samples\n";
    md << "- Latency epoch changes: " << report.value("latencyEpochChanges", 0ull)
       << ", compensation target changes: "
       << report.value("compensationTargetChanges", 0ull) << "\n";
    md << "- Interpretation: PDC and presentation latency are expected compensated timing and are separate from CPU deadline pressure.\n\n";

    md << "## RS HQ\n";
    if (rs.value("activeInstanceCount", 0) > 0)
    {
        md << "- Active RS HQ instances: " << rs.value("activeInstanceCount", 0) << "\n";
        md << "- WOLA p99/max: " << rs.value("wolaP99Us", 0.0)
           << " / " << rs.value("wolaMaxUs", 0.0) << " us\n";
        md << "- Risk: " << rs.value("riskLevel", "healthy") << "\n";
        md << "- Reasons: " << joinStrings(rs["riskReasons"]) << "\n";
        md << "- Recommended action: " << joinStrings(rs["recommendedAction"]) << "\n";
        md << "- Appears in worst effects: "
           << (rs.value("appearsInWorstEffects", false) ? "yes" : "no") << "\n\n";
    }
    else
    {
        md << "- RS HQ was not active in this capture.\n\n";
    }

    md << "## Worst Effects\n";
    for (const auto& item : report["worstEffectsByP99"])
    {
        md << "- " << item.value("effectTypeName", "unknown")
           << " track " << item.value("trackId", -1)
           << " node " << item.value("slotOrNodeId", -1)
           << ": p99 " << item.value("p99Us", 0u)
           << " us, max " << item.value("maxUs", 0u) << " us\n";
    }
    if (report["worstEffectsByP99"].empty())
        md << "- None captured.\n";
    md << "\n";

    md << "## Diagnosis\n";
    md << "- Status: " << diag.value("status", "Inconclusive") << "\n";
    md << "- CPU deadline pressure: " << diag.value("cpuDeadlinePressure", "") << "\n";
    md << "- PDC / presentation latency: " << diag.value("pdcPresentationLatency", "") << "\n";
    md << "- Lock / stale-state: " << diag.value("lockStaleState", "") << "\n";
    md << "- Telemetry pressure: " << diag.value("telemetryPressure", "") << "\n\n";

    md << "Privacy: " << report.value("privacy", "") << "\n";
    return md.str();
}

std::filesystem::path defaultAudioPerformanceReportDir()
{
    if (g_projectManager && g_projectManager->hasProjectDir())
        return std::filesystem::path(g_projectManager->getProjectDir())
            / "diagnostics" / "audio-performance";
    return std::filesystem::current_path() / "diagnostics" / "audio-performance";
}

std::pair<std::string, std::string> writeAudioPerformanceReportFiles(
    const nlohmann::json& report,
    const AudioPerformanceCaptureOptions& options)
{
    const std::filesystem::path dir = options.outputDir.empty()
        ? defaultAudioPerformanceReportDir()
        : std::filesystem::path(options.outputDir);
    std::filesystem::create_directories(dir);

    const std::string labelSuffix = options.label.empty()
        ? std::string{}
        : "-" + options.label;
    const std::string base =
        "xleth-audio-performance-" + filenameTimestamp() + labelSuffix;
    std::string jsonPath;
    std::string markdownPath;

    if (options.includeJson)
    {
        const auto path = dir / (base + ".json");
        std::ofstream out(path, std::ios::binary);
        out << report.dump(2);
        jsonPath = path.string();
    }
    if (options.includeMarkdown)
    {
        const auto path = dir / (base + ".md");
        std::ofstream out(path, std::ios::binary);
        out << makeAudioPerformanceMarkdown(report);
        markdownPath = path.string();
    }
    return {jsonPath, markdownPath};
}

JsonApi::Object makeCaptureResultObject(JsonApi::Env env,
                                     const nlohmann::json& report,
                                     const std::string& jsonPath,
                                     const std::string& markdownPath)
{
    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("ok", JsonApi::Boolean::New(env, true));
    out.Set("schemaVersion",
            JsonApi::String::New(env, report.value("schemaVersion", "")));
    out.Set("status", JsonApi::String::New(env, "exported"));
    out.Set("jsonPath", JsonApi::String::New(env, jsonPath));
    out.Set("markdownPath", JsonApi::String::New(env, markdownPath));
    out.Set("paths", jsonToValue(env, nlohmann::json::array({jsonPath, markdownPath})));
    out.Set("report", jsonToValue(env, report));
    return out;
}

void beginAudioPerformanceCapture(const AudioPerformanceCaptureOptions& options)
{
    if (!isInitialised())
        throw std::runtime_error("Engine not initialised.");

    std::lock_guard<std::mutex> lock(g_audioPerformanceCaptureMutex);
    if (g_audioPerformanceCapture.active)
        throw std::runtime_error("audio performance capture already in progress");

    auto& mix = audioEngine->getMixEngine();
    AudioPerformanceCaptureState state;
    state.active = true;
    state.options = options;
    state.capturedAtIso = isoUtcNow();
    state.startedAt = std::chrono::steady_clock::now();
    state.previousDiagnosticsEnabled = mix.isRealtimeDiagnosticsEnabled();
    if (!state.previousDiagnosticsEnabled)
        mix.setRealtimeDiagnosticsEnabled(true);
    state.startSnapshot = mix.getRealtimeDiagnosticsSnapshot();
    state.minTimingSequence = state.startSnapshot.timingSequence + 1u;
    mix.beginRealtimeDiagnosticsCaptureAccumulation(state.minTimingSequence);
    Transport& transport = audioEngine->getTransport();
    state.startRawPositionSamples = transport.getPositionSamples();
    state.startPresentationPositionSamples =
        audioEngine->getLivePresentationPositionSamples();
    state.startPlaying = transport.isPlaying();

    g_audioPerformanceCapture = std::move(state);
    startAudioPerformanceCaptureDrainThread();
}

nlohmann::json finishAudioPerformanceCapture()
{
    AudioPerformanceCaptureState state;
    {
        std::lock_guard<std::mutex> lock(g_audioPerformanceCaptureMutex);
        if (!g_audioPerformanceCapture.active)
            throw std::runtime_error("no audio performance capture in progress");
        g_audioPerformanceCapture.active = false;
    }

    stopAudioPerformanceCaptureDrainThread();
    if (audioEngine)
        audioEngine->getMixEngine().drainRealtimeDiagnosticsCaptureAccumulation();

    {
        std::lock_guard<std::mutex> lock(g_audioPerformanceCaptureMutex);
        state = g_audioPerformanceCapture;
    }

    nlohmann::json report = buildAudioPerformanceCaptureReport(state);
    if (!state.previousDiagnosticsEnabled)
        audioEngine->getMixEngine().setRealtimeDiagnosticsEnabled(false);

    {
        std::lock_guard<std::mutex> lock(g_audioPerformanceCaptureMutex);
        g_lastAudioPerformanceCaptureReport = report;
        g_lastAudioPerformanceCaptureJsonPath.clear();
        g_lastAudioPerformanceCaptureMarkdownPath.clear();
    }
    return report;
}

} // namespace

// getAudioPerformanceTelemetry() -> plain object
JsonApi::Value Audio_GetAudioPerformanceTelemetry(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return JsonApi::Object::New(env);
    }

    const auto snapshot = audioEngine->getAudioPerformanceTelemetrySnapshot();
    const auto presentationDiag =
        audioEngine->getLivePresentationLatencyDiagnostics();
    Transport& transport = audioEngine->getTransport();

    const double sampleRate = snapshot.lastSampleRate > 0.0
        ? snapshot.lastSampleRate
        : audioEngine->getSampleRate();
    const int blockSize = snapshot.lastBlockSize > 0
        ? snapshot.lastBlockSize
        : audioEngine->getBufferSize();
    const double callbackDeadlineUs = snapshot.lastDeadlineMs * 1000.0;
    const int64_t rawPositionSamples = transport.getPositionSamples();
    const int64_t presentationPositionSamples =
        audioEngine->getLivePresentationPositionSamples();

    JsonApi::Object obj = JsonApi::Object::New(env);
    obj.Set("enabled", JsonApi::Boolean::New(env, snapshot.enabled));
    obj.Set("sampleRate", JsonApi::Number::New(env, sampleRate));
    obj.Set("blockSize", JsonApi::Number::New(env, blockSize));
    obj.Set("callbackDeadlineUs", JsonApi::Number::New(env, callbackDeadlineUs));

    obj.Set("callback", MakeMetricObject(
        env,
        snapshot.audioCallbackCount,
        snapshot.avgAudioCallbackMs,
        snapshot.p50AudioCallbackMs,
        snapshot.p95AudioCallbackMs,
        snapshot.p99AudioCallbackMs,
        snapshot.maxAudioCallbackMs));
    obj.Set("mixEngine", MakeMetricObject(
        env,
        snapshot.blockCount,
        snapshot.avgProcessBlockMs,
        snapshot.p50ProcessBlockMs,
        snapshot.p95ProcessBlockMs,
        snapshot.p99ProcessBlockMs,
        snapshot.maxProcessBlockMs));

    obj.Set("callbackP50Us", JsonApi::Number::New(env, snapshot.p50AudioCallbackMs * 1000.0));
    obj.Set("callbackP95Us", JsonApi::Number::New(env, snapshot.p95AudioCallbackMs * 1000.0));
    obj.Set("callbackP99Us", JsonApi::Number::New(env, snapshot.p99AudioCallbackMs * 1000.0));
    obj.Set("callbackMaxUs", JsonApi::Number::New(env, snapshot.maxAudioCallbackMs * 1000.0));
    obj.Set("mixEngineP50Us", JsonApi::Number::New(env, snapshot.p50ProcessBlockMs * 1000.0));
    obj.Set("mixEngineP95Us", JsonApi::Number::New(env, snapshot.p95ProcessBlockMs * 1000.0));
    obj.Set("mixEngineP99Us", JsonApi::Number::New(env, snapshot.p99ProcessBlockMs * 1000.0));
    obj.Set("mixEngineMaxUs", JsonApi::Number::New(env, snapshot.maxProcessBlockMs * 1000.0));

    obj.Set("callbackOverrunCount",
            JsonApi::Number::New(env, static_cast<double>(snapshot.audioCallbackOverrunCount)));
    obj.Set("mixEngineOverrunCount",
            JsonApi::Number::New(env, static_cast<double>(snapshot.overrunBlockCount)));
    obj.Set("overBudgetBlockCount",
            JsonApi::Number::New(env, static_cast<double>(snapshot.overBudgetBlockCount)));
    obj.Set("droppedTelemetrySamples",
            JsonApi::Number::New(env, static_cast<double>(snapshot.droppedTelemetrySamples)));
    obj.Set("lockMissCount",
            JsonApi::Number::New(env, static_cast<double>(snapshot.chainLockMissCount)));
    obj.Set("chainLockMissCount",
            JsonApi::Number::New(env, static_cast<double>(snapshot.chainLockMissCount)));
    obj.Set("masterChainSkippedCount",
            JsonApi::Number::New(env, static_cast<double>(snapshot.masterChainSkippedCount)));
    obj.Set("trackChainSkippedCount",
            JsonApi::Number::New(env, static_cast<double>(snapshot.trackChainSkippedCount)));
    obj.Set("staleSnapshotReuseCount",
            JsonApi::Number::New(env, static_cast<double>(snapshot.staleSnapshotReuseCount)));
    obj.Set("guardedPluginCrashedSkippedCount",
            JsonApi::Number::New(env, static_cast<double>(snapshot.guardedPluginCrashedSkippedCount)));
    obj.Set("latencyEpochChanges",
            JsonApi::Number::New(env, static_cast<double>(snapshot.latencyEpochChangeCount)));
    obj.Set("compensationTargetChanges",
            JsonApi::Number::New(env, static_cast<double>(snapshot.pdcRetargetCount)));
    obj.Set("pdcDelayProcessCount",
            JsonApi::Number::New(env, static_cast<double>(snapshot.pdcDelayProcessCount)));
    obj.Set("nanInfBlockCount",
            JsonApi::Number::New(env, static_cast<double>(snapshot.nanInfBlockCount)));

    obj.Set("worstChainsByMax", MakeWorstScopeArray(env, snapshot.worstChainsByMax));
    obj.Set("worstChainsByP99", MakeWorstScopeArray(env, snapshot.worstChainsByP99));
    obj.Set("worstEffectsByMax", MakeWorstScopeArray(env, snapshot.worstEffectsByMax));
    obj.Set("worstEffectsByP99", MakeWorstScopeArray(env, snapshot.worstEffectsByP99));

    JsonApi::Object resonance = JsonApi::Object::New(env);
    resonance.Set("wolaCallCount",
                  JsonApi::Number::New(env, static_cast<double>(snapshot.resonanceSuppressorWolaCallCount)));
    resonance.Set("averageWolaUs",
                  JsonApi::Number::New(env, snapshot.avgResonanceSuppressorWolaMs * 1000.0));
    resonance.Set("maxWolaUs",
                  JsonApi::Number::New(env, snapshot.maxResonanceSuppressorWolaMs * 1000.0));
    resonance.Set("averageWolaMs",
                  JsonApi::Number::New(env, snapshot.avgResonanceSuppressorWolaMs));
    resonance.Set("p99WolaUs",
                  JsonApi::Number::New(env, snapshot.p99ResonanceSuppressorWolaMs * 1000.0));
    resonance.Set("p99WolaMs",
                  JsonApi::Number::New(env, snapshot.p99ResonanceSuppressorWolaMs));
    resonance.Set("maxWolaMs",
                  JsonApi::Number::New(env, snapshot.maxResonanceSuppressorWolaMs));
    resonance.Set("audioThreadReprepareCount",
                  JsonApi::Number::New(env, static_cast<double>(snapshot.resonanceSuppressorAudioThreadReprepareCount)));
    resonance.Set("deferredReprepareCount",
                  JsonApi::Number::New(env, static_cast<double>(snapshot.resonanceSuppressorDeferredReprepareCount)));
    resonance.Set("realtimeSafe",
                  JsonApi::Boolean::New(env, snapshot.highQualityResonanceSuppressorRealtimeSafe));
    resonance.Set("activeInstanceCount",
                  JsonApi::Number::New(env, static_cast<double>(
                      snapshot.activeResonanceSuppressorHighQualityInstanceCount)));
    resonance.Set("riskLevel",
                  JsonApi::String::New(env, snapshot.realtimeRsHqRiskLevel));
    resonance.Set("riskReasons",
                  MakeStringArray(env, snapshot.realtimeRsHqRiskReasons));
    resonance.Set("recommendedAction",
                  MakeStringArray(env, snapshot.recommendedAction));
    obj.Set("resonanceSuppressorHighQuality", resonance);
    obj.Set("resonanceSuppressorWolaCallCount",
            JsonApi::Number::New(env, static_cast<double>(snapshot.resonanceSuppressorWolaCallCount)));
    obj.Set("maxResonanceSuppressorWolaUs",
            JsonApi::Number::New(env, snapshot.maxResonanceSuppressorWolaMs * 1000.0));
    obj.Set("p99ResonanceSuppressorWolaUs",
            JsonApi::Number::New(env, snapshot.p99ResonanceSuppressorWolaMs * 1000.0));
    obj.Set("activeResonanceSuppressorHighQualityInstanceCount",
            JsonApi::Number::New(env, static_cast<double>(
                snapshot.activeResonanceSuppressorHighQualityInstanceCount)));
    obj.Set("realtimeRsHqRiskLevel",
            JsonApi::String::New(env, snapshot.realtimeRsHqRiskLevel));
    obj.Set("realtimeRsHqRiskReasons",
            MakeStringArray(env, snapshot.realtimeRsHqRiskReasons));
    obj.Set("recommendedAction",
            MakeStringArray(env, snapshot.recommendedAction));

    obj.Set("maxAudibleTrackLatencySamples",
            JsonApi::Number::New(env, static_cast<double>(presentationDiag.maxTrackLatencySamples)));
    obj.Set("masterInsertLatencySamples",
            JsonApi::Number::New(env, static_cast<double>(presentationDiag.masterLatencySamples)));
    obj.Set("audioDeviceOutputLatencySamples",
            JsonApi::Number::New(env, static_cast<double>(presentationDiag.deviceOutputLatencySamples)));
    obj.Set("livePresentationLatencySamples",
            JsonApi::Number::New(env, static_cast<double>(presentationDiag.totalPresentationLatencySamples)));
    obj.Set("rawPositionSamples",
            JsonApi::Number::New(env, static_cast<double>(rawPositionSamples)));
    obj.Set("presentationPositionSamples",
            JsonApi::Number::New(env, static_cast<double>(presentationPositionSamples)));
    obj.Set("diagnosis", JsonApi::String::New(env, snapshot.diagnosis));
    obj.Set("timingSequence",
            JsonApi::Number::New(env, static_cast<double>(snapshot.timingSequence)));

    return obj;
}

// startAudioPerformanceCapture(options) -> { status, durationSeconds, startedAt }
JsonApi::Value Audio_StartAudioPerformanceCapture(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    try
    {
        auto options = parseAudioPerformanceCaptureOptions(info);
        beginAudioPerformanceCapture(options);

        std::lock_guard<std::mutex> lock(g_audioPerformanceCaptureMutex);
        JsonApi::Object out = JsonApi::Object::New(env);
        out.Set("ok", JsonApi::Boolean::New(env, true));
        out.Set("status", JsonApi::String::New(env, "capturing"));
        out.Set("durationSeconds", JsonApi::Number::New(env, options.durationSeconds));
        out.Set("startedAt", JsonApi::String::New(env, g_audioPerformanceCapture.capturedAtIso));
        out.Set("startTimingSequence",
                JsonApi::Number::New(env,
                                  static_cast<double>(
                                      g_audioPerformanceCapture.minTimingSequence)));
        return out;
    }
    catch (const std::exception& e)
    {
        JsonApi::Error::New(env, e.what()).ThrowAsJavaScriptException();
        return JsonApi::Object::New(env);
    }
}

// stopAudioPerformanceCapture() -> report object
JsonApi::Value Audio_StopAudioPerformanceCapture(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    try
    {
        const auto report = finishAudioPerformanceCapture();
        return jsonToValue(env, report);
    }
    catch (const std::exception& e)
    {
        JsonApi::Error::New(env, e.what()).ThrowAsJavaScriptException();
        return JsonApi::Object::New(env);
    }
}

// exportAudioPerformanceCaptureReport(options) -> { jsonPath, markdownPath, report }
JsonApi::Value Audio_ExportAudioPerformanceCaptureReport(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    try
    {
        auto options = parseAudioPerformanceCaptureOptions(info);
        nlohmann::json report;
        {
            std::lock_guard<std::mutex> lock(g_audioPerformanceCaptureMutex);
            if (g_lastAudioPerformanceCaptureReport.is_null()
                || g_lastAudioPerformanceCaptureReport.empty())
            {
                throw std::runtime_error("no completed audio performance capture to export");
            }
            report = g_lastAudioPerformanceCaptureReport;
        }

        auto [jsonPath, markdownPath] =
            writeAudioPerformanceReportFiles(report, options);
        {
            std::lock_guard<std::mutex> lock(g_audioPerformanceCaptureMutex);
            g_lastAudioPerformanceCaptureJsonPath = jsonPath;
            g_lastAudioPerformanceCaptureMarkdownPath = markdownPath;
        }
        return makeCaptureResultObject(env, report, jsonPath, markdownPath);
    }
    catch (const std::exception& e)
    {
        JsonApi::Error::New(env, e.what()).ThrowAsJavaScriptException();
        return JsonApi::Object::New(env);
    }
}

// captureAudioPerformanceReport(options) -> { jsonPath, markdownPath, report }
JsonApi::Value Audio_CaptureAudioPerformanceReport(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    try
    {
        auto options = parseAudioPerformanceCaptureOptions(info);
        beginAudioPerformanceCapture(options);
        std::this_thread::sleep_for(std::chrono::seconds(options.durationSeconds));
        const auto report = finishAudioPerformanceCapture();
        auto [jsonPath, markdownPath] =
            writeAudioPerformanceReportFiles(report, options);
        {
            std::lock_guard<std::mutex> lock(g_audioPerformanceCaptureMutex);
            g_lastAudioPerformanceCaptureJsonPath = jsonPath;
            g_lastAudioPerformanceCaptureMarkdownPath = markdownPath;
        }
        return makeCaptureResultObject(env, report, jsonPath, markdownPath);
    }
    catch (const std::exception& e)
    {
        try
        {
            stopAudioPerformanceCaptureDrainThread();
            std::lock_guard<std::mutex> lock(g_audioPerformanceCaptureMutex);
            g_audioPerformanceCapture.active = false;
        }
        catch (...) {}
        JsonApi::Error::New(env, e.what()).ThrowAsJavaScriptException();
        return JsonApi::Object::New(env);
    }
}

// audio_setTestDeviceOutputLatencySamplesForDiagnostics(samples) -> boolean
// Test-only bridge for AudioEngine's diagnostic override. Pass -1 to return
// to the live audio-device latency.
JsonApi::Value Audio_SetTestDeviceOutputLatencySamplesForDiagnostics(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return JsonApi::Boolean::New(env, false);
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_setTestDeviceOutputLatencySamplesForDiagnostics(samples: number)")
            .ThrowAsJavaScriptException();
        return JsonApi::Boolean::New(env, false);
    }

    const int64_t samples =
        static_cast<int64_t>(info[0].As<JsonApi::Number>().DoubleValue());
    audioEngine->setTestDeviceOutputLatencySamplesForDiagnostics(samples);
    return JsonApi::Boolean::New(env, true);
}
