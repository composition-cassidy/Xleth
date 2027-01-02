// XlethSvcTransport.cpp — Play, stop, pause, tempo, seek and transport state RPC handlers.

#include "AudioEngine.h"
#include "Transport.h"
#include "audio/GuardedPluginWrapper.h"
#include "audio/MixEngine.h"
#include "model/Timeline.h"
#include "render/RenderClock.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <mutex>

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcPoster.h"
#include "service/XlethSvcVideoThread.h"
#include "service/XlethSvcTransport.h"

using namespace xleth::svc;

// ─────────────────────────────────────────────────────────────────────────────
// Transport
// ─────────────────────────────────────────────────────────────────────────────

// Ask the video thread for one stopped frame at `sample`. Later redraws while
// stopped use the same position, until Play. Returns the request's number.
uint64_t requestStoppedPreview(int64_t sample)
{
    const uint64_t seq = g_latestStoppedPreviewSeq.fetch_add(1, std::memory_order_acq_rel) + 1;
    g_pendingStoppedPreviewSample.store(sample, std::memory_order_release);
    g_pendingStoppedPreviewSeq.store(seq, std::memory_order_release);
    g_previewDirty.store(true, std::memory_order_release);
    return seq;
}

void Play(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    std::cout << "[Bridge] → transport.play\n" << std::flush;

    // Ensure every {trackId, regionId} sampler pair referenced by a
    // PatternBlock is loaded before audio starts. Defensive — rebuildAllSamplers
    // already fires on mutation / load / undo, but this catches edge cases
    // (blocks added before audio engine was initialised, region→sample
    // mapping updated post-creation, etc.). Main-thread only — never
    // allocates on the audio thread.
    audioEngine->getMixEngine().rebuildAllSamplers();
    rebuildVideoEventsFromClips();
    // This IS the rebuild the video thread would otherwise do for a pending
    // request, so retire the flag instead of leaving a redundant pass queued.
    g_videoEventsDirty.store(false, std::memory_order_release);

    // ── Poster prepass gate (Option B) ───────────────────────────────────────
    // If poster preview is on, make sure the one-poster-per-source cache is warm
    // before the VIDEO starts. Warm-on-toggle/load usually finished this already,
    // so the common case is a no-op and video starts instantly. If a fresh source
    // was imported (or warming is still in flight), hold the video compositor —
    // audio still plays — until the prepass drains. The UI shows a "Loading sample
    // previews" overlay and can skip to live (PosterPrepass_Skip). buildPosterPrepass
    // is only (re)armed when no run is active, so an in-flight run's counters and
    // gate are never clobbered here.
    if (g_previewPosterMode) {
        if (!g_posterPrepassActive.load(std::memory_order_relaxed))
            buildPosterPrepass();
        // Decide the hold UNDER g_posterPrepassMtx so the drain thread (which
        // flips active→false and clears the hold under the same lock) can't
        // complete the run in the gap between this check and the store — which
        // would otherwise leave the video held forever.
        std::lock_guard<std::mutex> pk(g_posterPrepassMtx);
        if (g_posterPrepassActive.load(std::memory_order_relaxed) &&
            g_posterPrepassCompleted < g_posterPrepassTotal)
            g_previewPauseForPosterLoad.store(true);
    }

    // The playhead moves on from the last stopped frame: a redraw after Pause
    // must use the paused position, not that one.
    g_pendingStoppedPreviewSeq.store(0, std::memory_order_release);

    audioEngine->playTimeline();
}

void Stop(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    std::cout << "[Bridge] → transport.stop\n" << std::flush;
    audioEngine->getTransport().stop();
    // Main-thread safety net: kill all sampler voices immediately so no
    // sustained note rings past the stop click.
    audioEngine->getMixEngine().silenceAllSamplers();
    // Drop any poster-load video hold — nothing is playing now, so the stopped
    // preview should show normally. The prepass keeps building in the background
    // (active flag untouched); the next Play re-evaluates whether to hold again.
    g_previewPauseForPosterLoad.store(false);
    // Show the start, where the playhead now is, without echoes or a held
    // animation from where playback ended.
    g_echoSeekEpoch.fetch_add(1, std::memory_order_release);
    g_previewAnimResetOnStop.store(true, std::memory_order_release);
    requestStoppedPreview(0);
}

void Pause(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    std::cout << "[Bridge] → transport.pause\n" << std::flush;
    audioEngine->getTransport().pause();
    // Main-thread safety net: kill all sampler voices on pause too.
    audioEngine->getMixEngine().silenceAllSamplers();
    // Drop any poster-load video hold on pause too (see Stop). Prepass keeps
    // building; the next Play re-evaluates the hold.
    g_previewPauseForPosterLoad.store(false);
}

// Legacy setBPM — sets transport BPM directly (no undo, for startup/audio-event use).
// Use timeline_setBPM for undo-tracked mutations from the UI.
void SetBPM(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "setBPM(bpm: number)").ThrowAsJavaScriptException();
        return;
    }
    double bpm = info[0].As<JsonApi::Number>().DoubleValue();
    audioEngine->getTransport().setBPM(bpm);
    // Keep timeline in sync if available
    if (g_timeline) g_timeline->setBPM(bpm);
    // Clip source anchors and vibrato phase are tempo-dependent.
    g_videoEventsDirty.store(true, std::memory_order_release);
}

JsonApi::Value GetTransportState(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return JsonApi::Object::New(env);
    }

    Transport& t = audioEngine->getTransport();
    const double sampleRate = t.getSampleRate();
    const double bpm = t.getBPM();
    const int64_t rawPositionSamples = t.getPositionSamples();
    const int64_t presentationPositionSamples =
        audioEngine->getLivePresentationPositionSamples();
    const double presentationSeconds = sampleRate > 0.0
        ? static_cast<double>(presentationPositionSamples) / sampleRate
        : 0.0;
    const double presentationBeats = (sampleRate > 0.0 && bpm > 0.0)
        ? (static_cast<double>(presentationPositionSamples) * bpm) / (60.0 * sampleRate)
        : 0.0;
    const auto presentationDiag =
        audioEngine->getLivePresentationLatencyDiagnostics();

    JsonApi::Object obj = JsonApi::Object::New(env);
    obj.Set("positionMs",    JsonApi::Number::New(env, presentationSeconds * 1000.0));
    obj.Set("positionBeats", JsonApi::Number::New(env, presentationBeats));
    obj.Set("positionBars",  JsonApi::Number::New(env, static_cast<int>(std::floor(presentationBeats / 4.0)) + 1));
    obj.Set("positionSamples", JsonApi::Number::New(env, static_cast<double>(presentationPositionSamples)));
    obj.Set("rawPositionMs", JsonApi::Number::New(env, t.getPositionSeconds() * 1000.0));
    obj.Set("rawPositionBeats", JsonApi::Number::New(env, t.getPositionBeats()));
    obj.Set("rawPositionBars", JsonApi::Number::New(env, t.getPositionBars()));
    obj.Set("rawPositionSamples", JsonApi::Number::New(env, static_cast<double>(rawPositionSamples)));
    obj.Set("sampleRate", JsonApi::Number::New(env, sampleRate));
    obj.Set("livePresentationLatencySamples",
            JsonApi::Number::New(env, static_cast<double>(presentationDiag.totalPresentationLatencySamples)));
    obj.Set("livePresentationMaxTrackLatencySamples",
            JsonApi::Number::New(env, static_cast<double>(presentationDiag.maxTrackLatencySamples)));
    obj.Set("livePresentationMasterLatencySamples",
            JsonApi::Number::New(env, static_cast<double>(presentationDiag.masterLatencySamples)));
    obj.Set("livePresentationDeviceOutputLatencySamples",
            JsonApi::Number::New(env, static_cast<double>(presentationDiag.deviceOutputLatencySamples)));
    obj.Set("isPlaying",     JsonApi::Boolean::New(env, t.isPlaying()));
    obj.Set("bpm",           JsonApi::Number::New(env, bpm));
    // Loop trap diagnostics — loopEnabled mirrors the model; loopArmed is the
    // live audio-thread latch (true while the trap is actively wrapping).
    obj.Set("loopEnabled",   JsonApi::Boolean::New(env, t.isLoopEnabled()));
    obj.Set("loopArmed",     JsonApi::Boolean::New(env, t.isLoopArmed()));
    obj.Set("pluginCrashCount",
            JsonApi::Number::New(env, static_cast<double>(GuardedPluginWrapper::crashCount())));
    return obj;
}

// transport_seek(beatPos) — seek to a beat position. While stopped, the preview
// draws the new position by itself.
void Transport_Seek(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "transport_seek(beatPos: number)").ThrowAsJavaScriptException();
        return;
    }
    double beatPos = info[0].As<JsonApi::Number>().DoubleValue();
    if (!std::isfinite(beatPos)) {
        JsonApi::RangeError::New(env, "beatPos must be finite").ThrowAsJavaScriptException();
        return;
    }
    std::cout << "[Bridge] → transport.seek beatPos=" << beatPos << "\n" << std::flush;
    audioEngine->seekTimelineToBeat(beatPos);
    // Visual Echo: the timeline just jumped, so every buffered echo frame is now
    // history of a position the playhead is no longer at. Bumping the epoch makes
    // the video thread flush the rings before its next composite; the trail then
    // grows back in from the new position over the next N*D frames, exactly as it
    // does at the start of playback.
    g_echoSeekEpoch.fetch_add(1, std::memory_order_release);

    Transport& t = audioEngine->getTransport();
    if (t.isPlaying()) return;
    const int64_t sample = std::max<int64_t>(0, RenderClock::beatToSample(
        beatPos, static_cast<int>(std::llround(t.getSampleRate())), t.getBPM()));
    // A UI may have asked for this picture already, just before it seeked.
    if (g_pendingStoppedPreviewSeq.load(std::memory_order_acquire) == 0
        || g_pendingStoppedPreviewSample.load(std::memory_order_acquire) != sample)
        requestStoppedPreview(sample);
}
