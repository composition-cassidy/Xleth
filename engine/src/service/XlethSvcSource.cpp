// XlethSvcSource.cpp — Source preview (Sample Picker) and video frame RPC handlers and the helpers only they use.

#include "VideoDecoder.h"
#include "Transport.h"
#include "render/FrameCollector.h"
#include "render/RenderClock.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <mutex>
#include <string>
#include <vector>

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcHelpers.h"
#include "service/XlethSvcTransport.h"
#include "service/XlethSvcSource.h"

using namespace xleth::svc;

// ── Phase 1B — SourcePlayer (Sample Picker preview) ─────────────────────────

// source_loadSource(filePath) → { success, duration }
JsonApi::Value Source_LoadSource(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsString()) {
        JsonApi::TypeError::New(env, "source_loadSource(filePath: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    std::string path = info[0].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("source.loadSource");

    auto& sp = audioEngine->getSourcePlayer();
    const double sampleRate = audioEngine->getSampleRate();
    bool skipped = sp.isCurrentSource(path, sampleRate);
    bool ok = sp.loadSource(path, sampleRate);

    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("success",  JsonApi::Boolean::New(env, ok));
    o.Set("duration", JsonApi::Number::New(env, ok ? sp.getDuration() : 0.0));
    o.Set("skipped",  JsonApi::Boolean::New(env, skipped && ok));
    log.done(ok ? (skipped ? "skipped" : "ok") : "failed");
    return o;
}

// source_playSource(startTime)
void Source_PlaySource(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    double startTime = 0.0;
    if (info.Length() >= 1 && info[0].IsNumber())
        startTime = info[0].As<JsonApi::Number>().DoubleValue();
    audioEngine->getSourcePlayer().play(startTime);
}

// source_playRegionPreview(startTime, endTime)
JsonApi::Value Source_PlayRegionPreview(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "source_playRegionPreview(startTime: number, endTime: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const double startTime = info[0].As<JsonApi::Number>().DoubleValue();
    const double endTime = info[1].As<JsonApi::Number>().DoubleValue();
    if (!std::isfinite(startTime) || !std::isfinite(endTime)) {
        JsonApi::RangeError::New(env, "startTime and endTime must be finite")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    BridgeCallLog log("source.playRegionPreview");
    auto& sp = audioEngine->getSourcePlayer();
    const uint64_t seq = sp.playRegionPreview(startTime, endTime);

    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("started", JsonApi::Boolean::New(env, seq != 0));
    o.Set("seq", JsonApi::Number::New(env, static_cast<double>(seq)));
    o.Set("duration", JsonApi::Number::New(env, std::max(0.0, endTime - startTime)));
    if (seq == 0) {
        o.Set("reason", JsonApi::String::New(env, sp.isLoaded() ? "invalidRange" : "notLoaded"));
    }
    log.done(seq != 0 ? "ok" : "ignored");
    return o;
}

// source_pauseSource()
void Source_PauseSource(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    audioEngine->getSourcePlayer().pause();
}

// source_resumeSource()
void Source_ResumeSource(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    audioEngine->getSourcePlayer().resume();
}

// source_seekSource(timeSeconds)
void Source_SeekSource(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "source_seekSource(timeSeconds: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    audioEngine->getSourcePlayer().seek(info[0].As<JsonApi::Number>().DoubleValue());
}

// source_stopSource()
void Source_StopSource(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    audioEngine->getSourcePlayer().stop();
}

// source_getPosition() → number (seconds)
JsonApi::Value Source_GetPosition(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) return JsonApi::Number::New(env, 0.0);
    return JsonApi::Number::New(env, audioEngine->getSourcePlayer().getPosition());
}

// source_isPlaying() → boolean
JsonApi::Value Source_IsPlaying(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) return JsonApi::Boolean::New(env, false);
    return JsonApi::Boolean::New(env, audioEngine->getSourcePlayer().isPlaying());
}

// source_unloadSource()
void Source_UnloadSource(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    audioEngine->getSourcePlayer().unloadSource();
}

// ── Phase 1B — FrameServer (fast frame extraction for SamplePicker) ─────────

// video_openSource(sourceId) → { success, width, height, fps, duration }
JsonApi::Value Video_OpenSource(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_frameServer || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "video_openSource(sourceId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    int sourceId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("video.openSource");

    bool ok = g_frameServer->openSourceFromTimeline(sourceId, *g_timeline);

    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("success", JsonApi::Boolean::New(env, ok));
    if (ok) {
        auto si = g_frameServer->getSourceInfo(sourceId);
        o.Set("width",    JsonApi::Number::New(env, si.width));
        o.Set("height",   JsonApi::Number::New(env, si.height));
        o.Set("fps",      JsonApi::Number::New(env, si.fps));
        o.Set("duration", JsonApi::Number::New(env, si.duration));
    }
    log.done(ok ? "ok" : "failed");
    return o;
}

// video_closeSource(sourceId)
void Video_CloseSource(const JsonApi::CallbackInfo& info)
{
    if (!g_frameServer) return;
    if (info.Length() < 1 || !info[0].IsNumber()) return;
    int sourceId = info[0].As<JsonApi::Number>().Int32Value();
    g_frameServer->closeSource(sourceId);
}

// video_getFrame(sourceId, timeSeconds, [maxWidth], [maxHeight], [quality])
//   → Buffer (JPEG bytes) or null
JsonApi::Value Video_GetFrame(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_frameServer) return env.Null();

    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env,
            "video_getFrame(sourceId, timeSeconds, [maxWidth], [maxHeight], [quality])")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    int    sourceId = info[0].As<JsonApi::Number>().Int32Value();
    double time     = info[1].As<JsonApi::Number>().DoubleValue();
    int    maxW     = (info.Length() > 2 && info[2].IsNumber()) ? info[2].As<JsonApi::Number>().Int32Value() : 480;
    int    maxH     = (info.Length() > 3 && info[3].IsNumber()) ? info[3].As<JsonApi::Number>().Int32Value() : 270;
    int    quality  = (info.Length() > 4 && info[4].IsNumber()) ? info[4].As<JsonApi::Number>().Int32Value() : 75;

    std::vector<uint8_t> jpeg = g_frameServer->getFrameJPEG(sourceId, time, maxW, maxH, quality);

    if (jpeg.empty()) return env.Null();

    return JsonApi::Buffer<uint8_t>::Copy(env, jpeg.data(), jpeg.size());
}

// video_requestPreviewFrameAtTimelinePosition({ beat } | { ticks } | { seconds })
// Schedules one stopped-transport preview render at the requested project time.
JsonApi::Value Video_RequestPreviewFrameAtTimelinePosition(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !audioEngine || !g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env,
            "video_requestPreviewFrameAtTimelinePosition({ beat } | { ticks } | { seconds })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    JsonApi::Object pos = info[0].As<JsonApi::Object>();
    const bool hasBeat = pos.Has("beat") && pos.Get("beat").IsNumber();
    const bool hasTicks = pos.Has("ticks") && pos.Get("ticks").IsNumber();
    const bool hasSeconds = pos.Has("seconds") && pos.Get("seconds").IsNumber();
    const int shapeCount = (hasBeat ? 1 : 0) + (hasTicks ? 1 : 0) + (hasSeconds ? 1 : 0);
    if (shapeCount != 1) {
        JsonApi::TypeError::New(env,
            "preview position must contain exactly one numeric field: beat, ticks, or seconds")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    Transport& t = audioEngine->getTransport();
    const int sampleRate = static_cast<int>(std::llround(t.getSampleRate()));
    const double bpm = t.getBPM();
    if (sampleRate <= 0 || bpm <= 0.0) {
        JsonApi::RangeError::New(env, "invalid transport timing state").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    int64_t targetSample = 0;
    const char* inputKind = "unknown";
    if (hasBeat) {
        const double beat = pos.Get("beat").As<JsonApi::Number>().DoubleValue();
        if (!std::isfinite(beat)) {
            JsonApi::RangeError::New(env, "beat must be finite").ThrowAsJavaScriptException();
            return env.Undefined();
        }
        targetSample = RenderClock::beatToSample(beat, sampleRate, bpm);
        inputKind = "beat";
    } else if (hasTicks) {
        const double ticksValue = pos.Get("ticks").As<JsonApi::Number>().DoubleValue();
        if (!std::isfinite(ticksValue)) {
            JsonApi::RangeError::New(env, "ticks must be finite").ThrowAsJavaScriptException();
            return env.Undefined();
        }
        const int64_t ticks = static_cast<int64_t>(std::llround(std::max(0.0, ticksValue)));
        targetSample = RenderClock::ppqToSample(ticks, sampleRate, bpm);
        inputKind = "ticks";
    } else {
        const double seconds = pos.Get("seconds").As<JsonApi::Number>().DoubleValue();
        if (!std::isfinite(seconds)) {
            JsonApi::RangeError::New(env, "seconds must be finite").ThrowAsJavaScriptException();
            return env.Undefined();
        }
        targetSample = RenderClock::secondsToSample(std::max(0.0, seconds), sampleRate);
        inputKind = "seconds";
    }
    if (targetSample < 0) targetSample = 0;

    const bool isPlaying = t.isPlaying();
    uint64_t seq = g_latestStoppedPreviewSeq.load(std::memory_order_acquire);
    if (!isPlaying) seq = requestStoppedPreview(targetSample);

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("accepted", JsonApi::Boolean::New(env, !isPlaying));
    out.Set("isPlaying", JsonApi::Boolean::New(env, isPlaying));
    out.Set("seq", JsonApi::Number::New(env, static_cast<double>(seq)));
    out.Set("sample", JsonApi::Number::New(env, static_cast<double>(targetSample)));
    out.Set("inputKind", JsonApi::String::New(env, inputKind));
    out.Set("timingPath", JsonApi::String::New(env,
        hasSeconds ? "RenderClock::secondsToSample -> FrameCollector::collectRequests(projectStartSample)"
                   : "RenderClock::beatToSample/ppqToSample -> FrameCollector::collectRequests(projectStartSample)"));
    return out;
}
