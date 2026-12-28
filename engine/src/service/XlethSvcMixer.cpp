// XlethSvcMixer.cpp — Audio device, meter, loudness, mixer fader and metronome RPC handlers and the helpers only they use.

#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcHelpers.h"
#include "service/XlethSvcTracks.h"
#include "service/XlethSvcMixer.h"

#include <algorithm>
#include <cmath>

using namespace xleth::svc;

// audio_getOutputDevices() → string[]
JsonApi::Value Audio_GetOutputDevices(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!audioEngine) return env.Null();
    auto names = audioEngine->getOutputDevices();
    auto arr = JsonApi::Array::New(env, names.size());
    for (size_t i = 0; i < names.size(); ++i)
        arr.Set((uint32_t)i, JsonApi::String::New(env, names[i]));
    return arr;
}

// audio_getCurrentOutputDevice() → string
JsonApi::Value Audio_GetCurrentOutputDevice(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!audioEngine) return env.Null();
    return JsonApi::String::New(env, audioEngine->getCurrentOutputDevice());
}

// audio_setOutputDevice(name) → { ok: bool, error: string }
JsonApi::Value Audio_SetOutputDevice(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (info.Length() < 1 || !info[0].IsString()) {
        JsonApi::TypeError::New(env, "audio_setOutputDevice(name: string)").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (!audioEngine) return env.Null();
    auto err = audioEngine->setOutputDevice(info[0].As<JsonApi::String>().Utf8Value());
    auto obj = JsonApi::Object::New(env);
    obj.Set("ok",    JsonApi::Boolean::New(env, err.empty()));
    obj.Set("error", JsonApi::String::New(env, err));
    return obj;
}

// audio_rescanDevices() → string[] (same shape as audio_getOutputDevices, so
// the UI reuses its existing device-list handling with no new parsing)
JsonApi::Value Audio_RescanDevices(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!audioEngine) return env.Null();
    BridgeCallLog log("audio.rescanDevices");
    auto names = audioEngine->rescanDevices();
    auto arr = JsonApi::Array::New(env, names.size());
    for (size_t i = 0; i < names.size(); ++i)
        arr.Set((uint32_t)i, JsonApi::String::New(env, names[i]));
    log.done(std::to_string(names.size()) + " devices");
    return arr;
}

// audio_getSupportedSampleRates() → number[]
JsonApi::Value Audio_GetSupportedSampleRates(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!audioEngine) return env.Null();
    auto rates = audioEngine->getSupportedSampleRates();
    auto arr = JsonApi::Array::New(env, rates.size());
    for (size_t i = 0; i < rates.size(); ++i)
        arr.Set((uint32_t)i, JsonApi::Number::New(env, rates[i]));
    return arr;
}

// audio_getDeviceInfo() → { sampleRate, bufferSize, latencyMs, outputDevice,
//                            driver, devicePeriodMs, deadlineMs, deadlineSource,
//                            bufferSizes, defaultBufferSize }
// latencyMs is the driver-reported output latency, single-counted (it already
// includes the buffer).
// One round trip for the audio-settings UI to read after mount and after
// every setBufferSize/setSampleRate/setOutputDevice call. bufferSizes is the
// current device's own getAvailableBufferSizes() list, falling back to the
// fixed 128/256/512/1024/2048 ladder when the device reports none.
JsonApi::Value Audio_GetDeviceInfo(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!audioEngine) return env.Null();
    auto obj = JsonApi::Object::New(env);
    obj.Set("sampleRate",   JsonApi::Number::New(env, audioEngine->getSampleRate()));
    obj.Set("bufferSize",   JsonApi::Number::New(env, audioEngine->getBufferSize()));
    obj.Set("latencyMs",    JsonApi::Number::New(env, audioEngine->getLatencyMs()));
    obj.Set("outputDevice", JsonApi::String::New(env, audioEngine->getCurrentOutputDevice()));
    // Device-layer truth: the driver actually open (JUCE device-type name, never
    // a made-up label), the callback period the device really runs at, and the
    // deadline the realtime telemetry judges callbacks against + its source.
    obj.Set("driver",           JsonApi::String::New(env, audioEngine->getCurrentDriverName()));
    obj.Set("devicePeriodMs",   JsonApi::Number::New(env, audioEngine->getDevicePeriodMs()));
    obj.Set("deadlineMs",       JsonApi::Number::New(env, audioEngine->getRealtimeDeadlineMs()));
    obj.Set("deadlineSource",   JsonApi::String::New(env,
        audioEngine->getRealtimeDeadlineSource() == AudioEngine::DeadlineSource::DevicePeriod
            ? "devicePeriod" : "bufferSize"));

    static const int kFallbackBufferSizes[] = { 128, 256, 512, 1024, 2048 };
    auto bufferSizes = audioEngine->getAvailableBufferSizes();
    if (bufferSizes.empty())
        bufferSizes.assign(std::begin(kFallbackBufferSizes), std::end(kFallbackBufferSizes));
    auto bufferSizesArr = JsonApi::Array::New(env, bufferSizes.size());
    for (size_t i = 0; i < bufferSizes.size(); ++i)
        bufferSizesArr.Set((uint32_t)i, JsonApi::Number::New(env, bufferSizes[i]));
    obj.Set("bufferSizes",       bufferSizesArr);
    obj.Set("defaultBufferSize", JsonApi::Number::New(env, audioEngine->getDefaultBufferSize()));

    return obj;
}

// audio_setBufferSize(bufferSize) → { ok: bool, error: string }
JsonApi::Value Audio_SetBufferSize(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_setBufferSize(bufferSize: number)").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (!audioEngine) return env.Null();
    auto err = audioEngine->setBufferSize(info[0].As<JsonApi::Number>().Int32Value());
    auto obj = JsonApi::Object::New(env);
    obj.Set("ok",    JsonApi::Boolean::New(env, err.empty()));
    obj.Set("error", JsonApi::String::New(env, err));
    return obj;
}

// audio_setSampleRate(sampleRate) → { ok: bool, error: string }
JsonApi::Value Audio_SetSampleRate(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_setSampleRate(sampleRate: number)").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (!audioEngine) return env.Null();
    auto err = audioEngine->setSampleRate(info[0].As<JsonApi::Number>().DoubleValue());
    auto obj = JsonApi::Object::New(env);
    obj.Set("ok",    JsonApi::Boolean::New(env, err.empty()));
    obj.Set("error", JsonApi::String::New(env, err));
    return obj;
}

// audio_getMasterPeak() → { peakL, peakR }
JsonApi::Value Audio_GetMasterPeak(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("peakL", JsonApi::Number::New(env, audioEngine->getMixEngine().getMasterPeakL()));
    o.Set("peakR", JsonApi::Number::New(env, audioEngine->getMixEngine().getMasterPeakR()));
    // Since audio_resetMasterClip: samples the output clamp cut flat, and their highest level.
    o.Set("clippedSamples", JsonApi::Number::New(env, static_cast<double>(audioEngine->getMixEngine().getMasterClippedSamples())));
    o.Set("clipPeak", JsonApi::Number::New(env, audioEngine->getMixEngine().getMasterClipPeak()));
    return o;
}

// audio_resetMasterClip() → true. Clears the clipped-sample count and its peak.
JsonApi::Value Audio_ResetMasterClip(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    audioEngine->getMixEngine().resetMasterClip();
    return JsonApi::Boolean::New(env, true);
}

// audio_getMasterLoudness() → { enabled, momentary, shortTerm, integrated,
//                               momentaryMax, shortTermMax, lra, truePeakDbtp }
// Every LUFS/dBTP field can be LoudnessAnalyzer::kNoMeasurement (-200.0), which
// means "nothing measured yet" — a finite sentinel precisely so it survives JSON;
// the UI renders it as an em dash.
JsonApi::Value Audio_GetMasterLoudness(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const auto s = audioEngine->getMixEngine().getMasterLoudness();
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("enabled",      JsonApi::Boolean::New(env, s.enabled));
    o.Set("momentary",    JsonApi::Number::New(env, s.momentary));
    o.Set("shortTerm",    JsonApi::Number::New(env, s.shortTerm));
    o.Set("integrated",   JsonApi::Number::New(env, s.integrated));
    o.Set("momentaryMax", JsonApi::Number::New(env, s.momentaryMax));
    o.Set("shortTermMax", JsonApi::Number::New(env, s.shortTermMax));
    o.Set("lra",          JsonApi::Number::New(env, s.lra));
    o.Set("truePeakDbtp", JsonApi::Number::New(env, s.truePeakDbtp));
    o.Set("samplePeakDbfs", JsonApi::Number::New(env, s.samplePeakDbfs));
    return o;
}

// audio_setMasterLoudnessEnabled(enabled) → boolean (the state now in effect)
JsonApi::Value Audio_SetMasterLoudnessEnabled(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsBoolean()) {
        JsonApi::TypeError::New(env, "audio_setMasterLoudnessEnabled(enabled: boolean)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    auto& mix = audioEngine->getMixEngine();
    mix.setMasterLoudnessEnabled(info[0].As<JsonApi::Boolean>().Value());
    return JsonApi::Boolean::New(env, mix.isMasterLoudnessEnabled());
}

// audio_resetMasterLoudness() → boolean
JsonApi::Value Audio_ResetMasterLoudness(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    audioEngine->getMixEngine().resetMasterLoudness();
    return JsonApi::Boolean::New(env, true);
}

// audio_getTrackPeak(trackId) → { peakL, peakR }
JsonApi::Value Audio_GetTrackPeak(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_getTrackPeak(trackId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("peakL", JsonApi::Number::New(env, audioEngine->getMixEngine().getTrackPeakL(trackId)));
    o.Set("peakR", JsonApi::Number::New(env, audioEngine->getMixEngine().getTrackPeakR(trackId)));
    return o;
}

// audio_getAllPeaks() → { master: {peakL, peakR}, tracks: { [trackId]: {peakL, peakR} } }
// Single batched call for mixer UI — avoids N+1 IPC round-trips per poll cycle.
JsonApi::Value Audio_GetAllPeaks(const JsonApi::CallbackInfo& info)
{
    IPC_TIME_START;
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    auto& mix = audioEngine->getMixEngine();
    JsonApi::Object result = JsonApi::Object::New(env);

    // Master peaks
    JsonApi::Object master = JsonApi::Object::New(env);
    master.Set("peakL", JsonApi::Number::New(env, mix.getMasterPeakL()));
    master.Set("peakR", JsonApi::Number::New(env, mix.getMasterPeakR()));
    result.Set("master", master);

    // Per-track peaks — iterate active tracks from timeline
    auto allTracks = g_timeline->getAllTracks();
    JsonApi::Object tracks = JsonApi::Object::New(env);
    for (size_t i = 0; i < allTracks.size(); ++i) {
        const auto& t = *allTracks[i];
        JsonApi::Object tp = JsonApi::Object::New(env);
        tp.Set("peakL", JsonApi::Number::New(env, mix.getTrackPeakL(t.id)));
        tp.Set("peakR", JsonApi::Number::New(env, mix.getTrackPeakR(t.id)));
        tracks.Set(static_cast<uint32_t>(t.id), tp);
    }
    result.Set("tracks", tracks);
    IPC_TIME_END("audio_getAllPeaks");
    return result;
}

// ── Direct audio parameter setters ───────────────────────────────────────────

// audio_setTrackVolume(trackId, volume) → undefined
// Writes the atomic RT parameter and the model's TrackInfo in one call.
// No undo tracking — use for continuous fader moves and automation.

static void applyMixValue(const std::string& key, const std::string& label, float value,
                          std::function<float()> read, std::function<void(const float&)> write)
{
    const float before = read();
    write(value);
    recordMixValue(key, label, before, std::move(read), std::move(write));
}

// audio_setTrackVolume(trackId, volume) -> undefined
// Writes the atomic RT parameter and the model's TrackInfo in one call. One drag
// is one undo entry.
JsonApi::Value Audio_SetTrackVolume(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_setTrackVolume(trackId: number, volume: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int   trackId = info[0].As<JsonApi::Number>().Int32Value();
    const float vol     = info[1].As<JsonApi::Number>().FloatValue();
    BridgeCallLog log("audio.setTrackVolume");

    applyMixValue("vol:" + std::to_string(trackId), "Volume of " + mixOwnerName(trackId), vol,
        [trackId] {
            const TrackInfo* t = g_timeline->getTrack(trackId);
            return t ? t->volume : 0.0f;
        },
        [trackId](const float& v) {
            audioEngine->getMixEngine().setTrackVolume(trackId, v);
            if (auto* t = g_timeline->getTrackMutable(trackId))
                t->volume = v;
        });

    log.done(std::to_string(trackId) + "=" + std::to_string(vol));
    return env.Undefined();
}

// audio_setTrackPan(trackId, pan) → undefined
// pan clamped to [-1, +1] — out-of-range input would corrupt panning math.
JsonApi::Value Audio_SetTrackPan(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_setTrackPan(trackId: number, pan: number [-1..+1])")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int   trackId = info[0].As<JsonApi::Number>().Int32Value();
    const float pan     = std::clamp(info[1].As<JsonApi::Number>().FloatValue(), -1.0f, 1.0f);
    BridgeCallLog log("audio.setTrackPan");

    applyMixValue("pan:" + std::to_string(trackId), "Pan of " + mixOwnerName(trackId), pan,
        [trackId] {
            const TrackInfo* t = g_timeline->getTrack(trackId);
            return t ? t->pan : 0.0f;
        },
        [trackId](const float& v) {
            audioEngine->getMixEngine().setTrackPan(trackId, v);
            if (auto* t = g_timeline->getTrackMutable(trackId))
                t->pan = v;
        });

    log.done(std::to_string(trackId) + "=" + std::to_string(pan));
    return env.Undefined();
}

// audio_setTrackSpread(trackId, spread) → undefined
// spread: 0.0 = mono, 1.0 = original, 2.0 = exaggerated stereo.
JsonApi::Value Audio_SetTrackSpread(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_setTrackSpread(trackId: number, spread: number [0..2])")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int   trackId = info[0].As<JsonApi::Number>().Int32Value();
    const float spread  = info[1].As<JsonApi::Number>().FloatValue();
    BridgeCallLog log("audio.setTrackSpread");

    applyMixValue("width:" + std::to_string(trackId), "Width of " + mixOwnerName(trackId), spread,
        [trackId] {
            const TrackInfo* t = g_timeline->getTrack(trackId);
            return t ? t->stereoSpread : 0.0f;
        },
        [trackId](const float& v) {
            audioEngine->getMixEngine().setTrackSpread(trackId, v);
            if (auto* t = g_timeline->getTrackMutable(trackId))
                t->stereoSpread = v;
        });

    log.done(std::to_string(trackId) + "=" + std::to_string(spread));
    return env.Undefined();
}

// audio_setMasterVolume(volume) → undefined
// volume: 0..1+ linear gain applied post-effect-chain on the master bus.
JsonApi::Value Audio_SetMasterVolume(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_setMasterVolume(volume: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const float vol = info[0].As<JsonApi::Number>().FloatValue();
    auto& mix = audioEngine->getMixEngine();
    applyMixValue("vol:master", "Volume of Master", vol,
                  [&mix] { return mix.getMasterVolume(); },
                  [&mix](const float& v) { mix.setMasterVolume(v); });
    return env.Undefined();
}

// audio_getMasterVolume() → number
// Lets the renderer's mixer read the master fader back after a project load
// restores it (master volume is engine-side state with no Timeline field).
JsonApi::Value Audio_GetMasterVolume(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) return JsonApi::Number::New(env, 1.0);
    return JsonApi::Number::New(env, audioEngine->getMixEngine().getMasterVolume());
}

// Metronome state as a plain object — shared by the get/set handlers.
static JsonApi::Value metronomeStateObject(JsonApi::Env env)
{
    const auto& m = audioEngine->getMetronome();
    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("enabled", JsonApi::Boolean::New(env, m.isEnabled()));
    out.Set("volume",  JsonApi::Number::New(env, m.getVolume()));
    out.Set("sound",   JsonApi::Number::New(env, m.getSound()));
    return out;
}

// audio_setMetronome({ enabled?, volume?, sound? }) → { enabled, volume, sound }
// Click track played after the mix (never exported). Every field is optional;
// absent fields keep their current value. volume 0..1; sound 0=bump 1=hat 2=rim.
// The first beat of each bar is accented +3 semitones (resampled in the engine).
JsonApi::Value Audio_SetMetronome(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env, "audio_setMetronome({ enabled?, volume?, sound? })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    JsonApi::Object o = info[0].As<JsonApi::Object>();
    auto& m = audioEngine->getMetronome();
    if (o.Has("enabled") && o.Get("enabled").IsBoolean())
        m.setEnabled(o.Get("enabled").As<JsonApi::Boolean>().Value());
    if (o.Has("volume") && o.Get("volume").IsNumber())
        m.setVolume(o.Get("volume").As<JsonApi::Number>().FloatValue());
    if (o.Has("sound") && o.Get("sound").IsNumber())
        m.setSound(static_cast<int>(o.Get("sound").As<JsonApi::Number>().Int32Value()));
    return metronomeStateObject(env);
}
