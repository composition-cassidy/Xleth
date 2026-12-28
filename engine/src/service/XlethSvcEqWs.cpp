// XlethSvcEqWs.cpp — EQ, Filter, Apex, Waveshaper, SmartBalance and effect-latency RPC handlers and the helpers only they use.

#include "audio/SmartBalanceEffect.h"
#include "audio/XlethApexEffect.h"
#include "audio/XlethEQEffect.h"
#include "audio/XlethFilterEffect.h"
#include "audio/XlethWaveshaperEffect.h"

#include <algorithm>
#include <cmath>

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcHelpers.h"
#include "service/XlethSvcEffects.h"
#include "service/XlethSvcEqWs.h"

using namespace xleth::svc;

// ── EQ-specific host bridge functions ─────────────────────────────────────────────

// Helper: retrieve the EQ effect from a track chain by trackId + nodeId.
static XlethParametricEQ* getEQ(JsonApi::Env env, int trackId, int nodeId)
{
    auto* base = (trackId < 0)
        ? audioEngine->getMixEngine().getMasterEffectPtr(nodeId)
        : audioEngine->getMixEngine().getEffectPtr(trackId, nodeId);
    if (!base) return nullptr;
    return dynamic_cast<XlethParametricEQ*>(base);
}

// audio_eqAddBand(trackId, nodeId) → number (band index or -1)
JsonApi::Value Audio_EQ_AddBand(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_eqAddBand(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.eqAddBand");

    auto* eq = getEQ(env, trackId, nodeId);
    if (!eq) return JsonApi::Number::New(env, -1);
    int band = -1;
    applyEffectStateEdit(trackId, nodeId, true, [&] { band = eq->addBand(); return band >= 0; });
    return JsonApi::Number::New(env, band);
}

// audio_eqRemoveBand(trackId, nodeId, bandIndex) → boolean
JsonApi::Value Audio_EQ_RemoveBand(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_eqRemoveBand(trackId: number, nodeId: number, bandIndex: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId   = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId    = info[1].As<JsonApi::Number>().Int32Value();
    const int bandIndex = info[2].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.eqRemoveBand");

    auto* eq = getEQ(env, trackId, nodeId);
    if (!eq) return JsonApi::Boolean::New(env, false);
    return JsonApi::Boolean::New(env, applyEffectStateEdit(trackId, nodeId, true,
        [&] { return eq->removeBand(bandIndex); }));
}

// audio_eqSetBandParam(trackId, nodeId, bandIndex, paramName, value) → boolean
JsonApi::Value Audio_EQ_SetBandParam(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 5 || !info[0].IsNumber() || !info[1].IsNumber()
        || !info[2].IsNumber() || !info[3].IsString() || !info[4].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_eqSetBandParam(trackId, nodeId, bandIndex, paramName, value)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId        = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId         = info[1].As<JsonApi::Number>().Int32Value();
    const int bandIndex      = info[2].As<JsonApi::Number>().Int32Value();
    const std::string pName  = info[3].As<JsonApi::String>().Utf8Value();
    const float value        = info[4].As<JsonApi::Number>().FloatValue();
    BridgeCallLog log("audio.eqSetBandParam");

    auto* eq = getEQ(env, trackId, nodeId);
    if (!eq) return JsonApi::Boolean::New(env, false);
    return JsonApi::Boolean::New(env, applyEffectStateEdit(trackId, nodeId, true,
        [&] { return eq->setBandParam(bandIndex, pName, value); }));
}

// audio_eqGetResponseCurve(trackId, nodeId) → Float32Array (5 x 512 floats, dB)
// One trace per routing group, ChannelMode order: Stereo, Left, Right, Mid, Side.
JsonApi::Value Audio_EQ_GetResponseCurve(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_eqGetResponseCurve(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();

    constexpr size_t kTotal = static_cast<size_t>(XlethParametricEQ::kNumChannelModes)
                            * XlethParametricEQ::kResponseSize;

    auto* eq = getEQ(env, trackId, nodeId);
    if (!eq) {
        auto ab = JsonApi::ArrayBuffer::New(env, sizeof(float) * kTotal);
        std::memset(ab.Data(), 0, ab.ByteLength());
        return JsonApi::Float32Array::New(env, kTotal, ab, 0);
    }
    auto ab = JsonApi::ArrayBuffer::New(env, sizeof(float) * kTotal);
    eq->getChannelResponseCurves(static_cast<float*>(ab.Data()), XlethParametricEQ::kResponseSize);
    return JsonApi::Float32Array::New(env, kTotal, ab, 0);
}

// audio_eqGetSpectrumData(trackId, nodeId) → { post: Float32Array, pre: Float32Array | null }
JsonApi::Value Audio_EQ_GetSpectrumData(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_eqGetSpectrumData(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();

    constexpr int bins = XlethParametricEQ::kSpecBins;

    JsonApi::Object result = JsonApi::Object::New(env);

    auto* eq = getEQ(env, trackId, nodeId);
    if (!eq) {
        auto postAb = JsonApi::ArrayBuffer::New(env, sizeof(float) * bins);
        std::memset(postAb.Data(), 0, postAb.ByteLength());
        result.Set("post", JsonApi::Float32Array::New(env, bins, postAb, 0));
        result.Set("pre", env.Null());
        return result;
    }

    // Post-EQ spectrum (always present)
    auto postAb = JsonApi::ArrayBuffer::New(env, sizeof(float) * bins);
    eq->getPostSpectrum(static_cast<float*>(postAb.Data()), bins);
    result.Set("post", JsonApi::Float32Array::New(env, bins, postAb, 0));

    // Pre-EQ spectrum (only if toggled on)
    if (eq->isPreSpectrumEnabled()) {
        auto preAb = JsonApi::ArrayBuffer::New(env, sizeof(float) * bins);
        eq->getPreSpectrum(static_cast<float*>(preAb.Data()), bins);
        result.Set("pre", JsonApi::Float32Array::New(env, bins, preAb, 0));
    } else {
        result.Set("pre", env.Null());
    }

    return result;
}

// audio_eqSetPreSpectrum(trackId, nodeId, enabled) → boolean
JsonApi::Value Audio_EQ_SetPreSpectrum(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_eqSetPreSpectrum(trackId: number, nodeId: number, enabled: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId  = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId   = info[1].As<JsonApi::Number>().Int32Value();
    const bool enabled = info[2].As<JsonApi::Number>().Int32Value() != 0;

    auto* eq = getEQ(env, trackId, nodeId);
    if (!eq) return JsonApi::Boolean::New(env, false);
    eq->setPreSpectrumEnabled(enabled);
    return JsonApi::Boolean::New(env, true);
}

// audio_eqGetBands(trackId, nodeId) → JSON string [{index, freq, gain, q, type, enabled}, ...]
JsonApi::Value Audio_EQ_GetBands(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_eqGetBands(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();

    auto* eq = getEQ(env, trackId, nodeId);
    if (!eq) return JsonApi::String::New(env, "[]");
    return JsonApi::String::New(env, eq->getBandsAsJSON());
}

// audio_eqGetBandGR(trackId, nodeId) → Float32Array[16] (per-band GR in dB)
JsonApi::Value Audio_EQ_GetBandGR(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_eqGetBandGR(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();

    constexpr int kMax = XlethParametricEQ::kMaxBands;
    auto ab = JsonApi::ArrayBuffer::New(env, sizeof(float) * kMax);
    auto* data = static_cast<float*>(ab.Data());

    auto* eq = getEQ(env, trackId, nodeId);
    if (eq) {
        for (int i = 0; i < kMax; ++i)
            data[i] = eq->getBandGR(i);
    } else {
        std::memset(data, 0, sizeof(float) * kMax);
    }
    return JsonApi::Float32Array::New(env, kMax, ab, 0);
}

// audio_eqSetGlobalParam(trackId, nodeId, paramName, value) → boolean
JsonApi::Value Audio_EQ_SetGlobalParam(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 4 || !info[0].IsNumber() || !info[1].IsNumber()
        || !info[2].IsString() || !info[3].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_eqSetGlobalParam(trackId, nodeId, paramName, value)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId       = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId        = info[1].As<JsonApi::Number>().Int32Value();
    const std::string pName = info[2].As<JsonApi::String>().Utf8Value();
    const float value       = info[3].As<JsonApi::Number>().FloatValue();

    auto* eq = getEQ(env, trackId, nodeId);
    if (!eq) return JsonApi::Boolean::New(env, false);
    return JsonApi::Boolean::New(env, applyEffectStateEdit(trackId, nodeId, true,
        [&] { return eq->setParameterValue(pName, value); }));
}

// audio_eqGetGlobalParams(trackId, nodeId) → JSON string {linphase, oversample}
JsonApi::Value Audio_EQ_GetGlobalParams(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_eqGetGlobalParams(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();

    auto* eq = getEQ(env, trackId, nodeId);
    if (!eq) return JsonApi::String::New(env, R"({"linphase":false,"oversample":0})");
    return JsonApi::String::New(env, eq->getGlobalParamsAsJSON());
}

// audio_eqGetSampleRate(trackId, nodeId) → number (sample rate in Hz)
JsonApi::Value Audio_EQ_GetSampleRate(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_eqGetSampleRate(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();

    auto* eq = getEQ(env, trackId, nodeId);
    if (!eq) return JsonApi::Number::New(env, 44100.0);
    return JsonApi::Number::New(env, eq->getSampleRate());
}

// ── Xleth Filter host bridge functions ────────────────────────────────────────
//
// Every per-slot scalar (cutoff, q, gain, morph, drive, mix, slope, type, ...)
// is an ordinary APVTS parameter and travels over the generic
// audio_getEffectParameters / audio_setEffectParameter pair. What needs a door
// of its own is the variable slot COUNT and the computed response curve.

// Helper: retrieve the filter effect from a track chain by trackId + nodeId.
static XlethFilterEffect* getFilter(JsonApi::Env /*env*/, int trackId, int nodeId)
{
    auto* base = (trackId < 0)
        ? audioEngine->getMixEngine().getMasterEffectPtr(nodeId)
        : audioEngine->getMixEngine().getEffectPtr(trackId, nodeId);
    if (!base) return nullptr;
    return dynamic_cast<XlethFilterEffect*>(base);
}

// audio_filterAddSlot(trackId, nodeId) → number (slot index or -1)
JsonApi::Value Audio_Filter_AddSlot(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_filterAddSlot(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.filterAddSlot");

    auto* filt = getFilter(env, trackId, nodeId);
    if (!filt) return JsonApi::Number::New(env, -1);
    int slot = -1;
    applyEffectStateEdit(trackId, nodeId, true, [&] { slot = filt->addSlot(); return slot >= 0; });
    return JsonApi::Number::New(env, slot);
}

// audio_filterRemoveSlot(trackId, nodeId, slotIndex) → boolean
JsonApi::Value Audio_Filter_RemoveSlot(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_filterRemoveSlot(trackId: number, nodeId: number, slotIndex: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId   = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId    = info[1].As<JsonApi::Number>().Int32Value();
    const int slotIndex = info[2].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.filterRemoveSlot");

    auto* filt = getFilter(env, trackId, nodeId);
    if (!filt) return JsonApi::Boolean::New(env, false);
    return JsonApi::Boolean::New(env, applyEffectStateEdit(trackId, nodeId, true,
        [&] { return filt->removeSlot(slotIndex); }));
}

// audio_filterSetSlotParam(trackId, nodeId, slotIndex, paramName, value) → boolean
JsonApi::Value Audio_Filter_SetSlotParam(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 5 || !info[0].IsNumber() || !info[1].IsNumber()
        || !info[2].IsNumber() || !info[3].IsString() || !info[4].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_filterSetSlotParam(trackId, nodeId, slotIndex, paramName, value)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId       = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId        = info[1].As<JsonApi::Number>().Int32Value();
    const int slotIndex     = info[2].As<JsonApi::Number>().Int32Value();
    const std::string pName = info[3].As<JsonApi::String>().Utf8Value();
    const float value       = info[4].As<JsonApi::Number>().FloatValue();
    BridgeCallLog log("audio.filterSetSlotParam");

    auto* filt = getFilter(env, trackId, nodeId);
    if (!filt) return JsonApi::Boolean::New(env, false);
    const bool ok = applyEffectStateEdit(trackId, nodeId, true,
        [&] { return filt->setSlotParam(slotIndex, pName, value); });

    // Enabling/disabling a per-slot Envelope, or toggling its slide-note opt-in,
    // changes which tracks need a note/clip gate timeline built (and how), so the
    // engine-side envelope snapshot must be rebuilt. (The ADSR/destination/depth
    // values do NOT affect gates and need no rebuild.) The current UI writes lane
    // params ("m{lane}_kind", "m{lane}_slides") rather than the legacy fixed
    // "env_on" / "env_slides", so both naming schemes are checked here.
    const auto endsWithSuffix = [](const std::string& s, const char* suffix) {
        const size_t len = std::strlen(suffix);
        return s.size() >= len && s.compare(s.size() - len, len, suffix) == 0;
    };
    const bool affectsEnvelopeGates =
        pName == "env_on" || pName == "env_slides"
        || endsWithSuffix(pName, "_kind") || endsWithSuffix(pName, "_slides");
    if (ok && affectsEnvelopeGates && audioEngine)
        audioEngine->getMixEngine().refreshEnvelopeDefinitions();

    return JsonApi::Boolean::New(env, ok);
}

// audio_filterGetSlots(trackId, nodeId) → JSON string
//   [{index, enabled, type, cutoff, q, gain, morph, slope, drive, mix, ...}, ...]
JsonApi::Value Audio_Filter_GetSlots(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_filterGetSlots(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();

    auto* filt = getFilter(env, trackId, nodeId);
    if (!filt) return JsonApi::String::New(env, "[]");
    return JsonApi::String::New(env, filt->getSlotsAsJSON());
}

// audio_filterGetResponseCurve(trackId, nodeId) → Float32Array (512 floats, dB)
JsonApi::Value Audio_Filter_GetResponseCurve(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_filterGetResponseCurve(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();

    constexpr int kSize = XlethFilterEffect::kResponseSize;
    auto ab = JsonApi::ArrayBuffer::New(env, sizeof(float) * kSize);

    auto* filt = getFilter(env, trackId, nodeId);
    if (!filt) {
        std::memset(ab.Data(), 0, ab.ByteLength());
        return JsonApi::Float32Array::New(env, kSize, ab, 0);
    }
    filt->getResponseCurve(static_cast<float*>(ab.Data()), kSize);
    return JsonApi::Float32Array::New(env, kSize, ab, 0);
}

// audio_filterGetLiveState(trackId, nodeId) → Float32Array
//
// The panel's animation frame, in one call: per-slot EFFECTIVE knob positions
// (what the modulators have composed this instant), every modulator lane's
// current source value, and the response curve drawn from those same effective
// values. See XlethFilterEffect::getLiveState for the exact layout — the reader
// is ui/src/stores/filterStore.js decodeLiveState().
//
// This is polled at frame rate while the panel is open and at least one
// modulator lane is live, so it does the whole job in one round trip instead of
// three; a missing effect returns a zeroed payload (format 0) rather than
// throwing, because a chain can be torn down between two animation frames.
JsonApi::Value Audio_Filter_GetLiveState(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_filterGetLiveState(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();

    constexpr int kSize = XlethFilterEffect::kLiveStateFloats;
    auto ab = JsonApi::ArrayBuffer::New(env, sizeof(float) * kSize);
    std::memset(ab.Data(), 0, ab.ByteLength());

    auto* filt = getFilter(env, trackId, nodeId);
    if (filt) filt->getLiveState(static_cast<float*>(ab.Data()), kSize);
    return JsonApi::Float32Array::New(env, kSize, ab, 0);
}

// ── APEX-specific host bridge functions ───────────────────────────────────────
//
// APEX's scalar parameters (LOW CUT, splits, slopes, LOOKAHEAD, BAND MIX, and
// the eleven per-band knobs for each of LOW/MID/HIGH/MASTER) need NOTHING here
// — they are ordinary APVTS parameters and already travel over the generic
// audio_getEffectParameters / audio_setEffectParameter pair, which is also
// what makes them latency-aware (MixEngine::setEffectParameter snapshots
// getLatencySamples() around the write and re-plans PDC when LOOKAHEAD or a
// saturation THRESH moves it).
//
// What DOES need a door is the dynamics curve: a variable-length node list plus
// a per-segment tension list per band, which cannot travel through a scalar
// parameter API. These four functions are that door — the same
// subclass-specific pattern the EQ and Waveshaper already use.
//
// Curve state is NOT a separate persistence channel: setBandCurve writes into
// an APEX_CURVES child of the APVTS ValueTree, and XlethEffectBase serialises
// apvts_.copyState() verbatim, so curves ride the existing per-node base64
// "state" field that AudioGraph::toJSON already writes into project.json.
// Undo works the renderer-side way every other effect parameter does: capture
// via apexGetBandCurve before the gesture, replay via apexSetBandCurve on undo.
// getBandCurveJSON's output is a valid setBandCurveJSON input verbatim, which
// is what makes that capture/replay pair exact.

// Helper: retrieve the APEX effect from a track chain by trackId + nodeId.
// trackId < 0 selects the master chain, matching the EQ/meter convention.
static XlethApexEffect* getApex(int trackId, int nodeId)
{
    auto* base = (trackId < 0)
        ? audioEngine->getMixEngine().getMasterEffectPtr(nodeId)
        : audioEngine->getMixEngine().getEffectPtr(trackId, nodeId);
    if (!base) return nullptr;
    return dynamic_cast<XlethApexEffect*>(base);
}

// audio_apexGetCurves(trackId, nodeId) → JSON string
//   {"bands":[{"band":0,"nodes":[{"in":…,"out":…},…],"tensions":[…]},…]}
// Returns "{}" when the node is not an APEX instance, so a caller that guessed
// wrong gets a parseable empty answer rather than an exception.
JsonApi::Value Audio_Apex_GetCurves(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_apexGetCurves(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.apexGetCurves");

    auto* apex = getApex(trackId, nodeId);
    if (!apex) return JsonApi::String::New(env, "{}");
    return JsonApi::String::New(env, apex->getAllCurvesJSON());
}

// audio_apexGetBandCurve(trackId, nodeId, band) → JSON string
//   {"band":0,"nodes":[{"in":…,"out":…},…],"tensions":[…]}
// band: 0=LOW, 1=MID, 2=HIGH, 3=MASTER.
JsonApi::Value Audio_Apex_GetBandCurve(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env,
            "audio_apexGetBandCurve(trackId: number, nodeId: number, band: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();
    const int band    = info[2].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.apexGetBandCurve");

    auto* apex = getApex(trackId, nodeId);
    if (!apex) return JsonApi::String::New(env, "{}");
    return JsonApi::String::New(env, apex->getBandCurveJSON(band));
}

// audio_apexSetBandCurve(trackId, nodeId, band, curveJson) → boolean
//
// curveJson: {"nodes":[{"in":…,"out":…},…],"tensions":[…]}. The engine
// sanitises before it accepts: nodes are clamped to the -24…+12 dB box, sorted
// by IN, de-duplicated, capped at 32, and a band left with fewer than two
// nodes falls back to unity. So a malformed curve degrades to a valid one; it
// never corrupts the LUT the audio thread is reading.
JsonApi::Value Audio_Apex_SetBandCurve(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 4 || !info[0].IsNumber() || !info[1].IsNumber()
        || !info[2].IsNumber() || !info[3].IsString()) {
        JsonApi::TypeError::New(env,
            "audio_apexSetBandCurve(trackId: number, nodeId: number, band: number, curveJson: string)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId       = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId        = info[1].As<JsonApi::Number>().Int32Value();
    const int band          = info[2].As<JsonApi::Number>().Int32Value();
    const std::string curve = info[3].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("audio.apexSetBandCurve");

    auto* apex = getApex(trackId, nodeId);
    if (!apex) return JsonApi::Boolean::New(env, false);
    return JsonApi::Boolean::New(env, applyEffectStateEdit(trackId, nodeId, true,
        [&] { return apex->setBandCurveJSON(band, curve); }));
}

// audio_apexResetBandCurve(trackId, nodeId, band) → boolean
JsonApi::Value Audio_Apex_ResetBandCurve(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env,
            "audio_apexResetBandCurve(trackId: number, nodeId: number, band: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();
    const int band    = info[2].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.apexResetBandCurve");

    auto* apex = getApex(trackId, nodeId);
    if (!apex) return JsonApi::Boolean::New(env, false);
    return JsonApi::Boolean::New(env, applyEffectStateEdit(trackId, nodeId, true,
        [&] { return apex->resetBandCurve(band); }));
}

// audio_getEffectLatency(trackId, nodeId) →
//   { ok, pluginId, latencySamples, latencyMs, sampleRate,
//     lookaheadSamples, saturationLatencySamples }
//
// Generic across every stock effect — latency is an AudioProcessor property,
// not an APEX one — so any future latency-introducing effect gets a UI readout
// for free. The last two fields are APEX-specific and are 0 for everything
// else; they let the editor show WHY the number is what it is (LOOKAHEAD vs
// the fixed 47-sample oversampler round trip).
//
// This is the reported, PDC-compensated latency: AudioGraph::computePDC()
// already sums getLatencySamples() in topological order and inserts
// DelayCompensationProcessor on the shorter wires, and
// MixEngine::setEffectParameter re-plans whenever a parameter write changes
// it. So the number here is the monitoring delay this effect CONTRIBUTES, not
// an uncompensated timing error — parallel paths stay aligned; what the user
// hears later is only the whole graph's output latency.
//
// Returns { ok: false } with zeroed fields when the node does not exist,
// rather than throwing, so a UI polling a node that was just deleted does not
// need a try/catch.
JsonApi::Value Audio_GetEffectLatency(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_getEffectLatency(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();

    auto& mix = audioEngine->getMixEngine();
    auto* base = (trackId < 0) ? mix.getMasterEffectPtr(nodeId)
                               : mix.getEffectPtr(trackId, nodeId);

    const double sampleRate = mix.getPreparedSampleRate() > 0.0
                            ? mix.getPreparedSampleRate() : 44100.0;

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("sampleRate", JsonApi::Number::New(env, sampleRate));

    if (!base)
    {
        result.Set("ok",                       JsonApi::Boolean::New(env, false));
        result.Set("pluginId",                 JsonApi::String::New(env, ""));
        result.Set("latencySamples",           JsonApi::Number::New(env, 0));
        result.Set("latencyMs",                JsonApi::Number::New(env, 0.0));
        result.Set("lookaheadSamples",         JsonApi::Number::New(env, 0));
        result.Set("saturationLatencySamples", JsonApi::Number::New(env, 0));
        return result;
    }

    const int latencySamples = base->getLatencySamples();
    int lookaheadSamples     = 0;
    int satLatencySamples    = 0;
    if (auto* apex = dynamic_cast<XlethApexEffect*>(base))
    {
        lookaheadSamples  = apex->getLookaheadSamples();
        satLatencySamples = apex->getSaturationLatencySamples();
    }

    result.Set("ok",             JsonApi::Boolean::New(env, true));
    result.Set("pluginId",       JsonApi::String::New(env, base->getPluginId()));
    result.Set("latencySamples", JsonApi::Number::New(env, latencySamples));
    result.Set("latencyMs",      JsonApi::Number::New(env,
        sampleRate > 0.0 ? (1000.0 * static_cast<double>(latencySamples) / sampleRate) : 0.0));
    result.Set("lookaheadSamples",         JsonApi::Number::New(env, lookaheadSamples));
    result.Set("saturationLatencySamples", JsonApi::Number::New(env, satLatencySamples));
    return result;
}

// ── Waveshaper-specific host bridge functions ─────────────────────────────────────

// Helper: retrieve the Waveshaper effect from a track chain by trackId + nodeId.
static XlethWaveshaperEffect* getWS(JsonApi::Env env, int trackId, int nodeId)
{
    auto* base = (trackId < 0)
        ? audioEngine->getMixEngine().getMasterEffectPtr(nodeId)
        : audioEngine->getMixEngine().getEffectPtr(trackId, nodeId);
    if (!base) return nullptr;
    return dynamic_cast<XlethWaveshaperEffect*>(base);
}

// audio_wsGetCurvePoints(trackId, nodeId) → JSON string [[x,y], ...]
JsonApi::Value Audio_WS_GetCurvePoints(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_wsGetCurvePoints(trackId, nodeId)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.wsGetCurvePoints");

    auto* ws = getWS(env, trackId, nodeId);
    if (!ws) return JsonApi::String::New(env, "[]");

    auto pts = ws->getControlPoints();
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& [x, y] : pts)
        arr.push_back({x, y});
    return JsonApi::String::New(env, arr.dump());
}

// audio_wsSetCurvePoints(trackId, nodeId, pointsJSON) → boolean
JsonApi::Value Audio_WS_SetCurvePoints(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsString()) {
        JsonApi::TypeError::New(env, "audio_wsSetCurvePoints(trackId, nodeId, pointsJSON)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();
    const std::string json = info[2].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("audio.wsSetCurvePoints");

    auto* ws = getWS(env, trackId, nodeId);
    if (!ws) return JsonApi::Boolean::New(env, false);

    try {
        auto parsed = nlohmann::json::parse(json);
        if (!parsed.is_array()) return JsonApi::Boolean::New(env, false);

        std::vector<std::pair<float,float>> pts;
        for (const auto& p : parsed) {
            if (!p.is_array() || p.size() < 2) continue;
            pts.push_back({p[0].get<float>(), p[1].get<float>()});
        }
        return JsonApi::Boolean::New(env, applyEffectStateEdit(trackId, nodeId, true,
            [&] { return ws->setControlPoints(pts); }));
    } catch (...) {
        return JsonApi::Boolean::New(env, false);
    }
}

// audio_wsSetPreset(trackId, nodeId, presetIndex) → boolean
JsonApi::Value Audio_WS_SetPreset(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_wsSetPreset(trackId, nodeId, presetIndex)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId     = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId      = info[1].As<JsonApi::Number>().Int32Value();
    const int presetIndex = info[2].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.wsSetPreset");

    auto* ws = getWS(env, trackId, nodeId);
    if (!ws) return JsonApi::Boolean::New(env, false);

    applyEffectStateEdit(trackId, nodeId, true, [&] {
        ws->setPreset(presetIndex);
        // If switching to Custom (0), the audio thread sets lutDirty_ instead of
        // calling regenerateLUT(). Trigger the real regeneration here on the
        // message thread.
        if (presetIndex == 0)
            ws->checkAndRegenerateLUT();
        return true;
    });
    return JsonApi::Boolean::New(env, true);
}

// ── SmartBalance-specific host bridge functions ────────────────────────────────────

// Helper: retrieve SmartBalanceEffect from a track or master chain.
static SmartBalanceEffect* getSmartBalance(JsonApi::Env env, int trackId, int nodeId)
{
    auto* base = (trackId < 0)
        ? audioEngine->getMixEngine().getMasterEffectPtr(nodeId)
        : audioEngine->getMixEngine().getEffectPtr(trackId, nodeId);
    if (!base) return nullptr;
    return dynamic_cast<SmartBalanceEffect*>(base);
}

// audio_smartBalanceGetDebug(trackId, nodeId)
// → { level: [f x4], ref: [f x4], presence: [f x4], transient: [b x4], program: f, makeup: f }
//   level     each band's short-term level, dB
//   ref       Relative: each band's balanced reference level, dB (-100 = none yet)
//   presence  0..1, how much each band may be lifted (0 = not really there)
//   transient Preserve is holding the band
//   program   the balanced-reference anchor, dB; makeup the loudness match, dB
// Polled at ~30 fps from React — only atomic reads, no locks.
JsonApi::Value Audio_SmartBalance_GetDebug(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_smartBalanceGetDebug(trackId: number, nodeId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const int nodeId  = info[1].As<JsonApi::Number>().Int32Value();

    auto* sb = getSmartBalance(env, trackId, nodeId);
    if (!sb) return env.Null();

    JsonApi::Array level     = JsonApi::Array::New(env, 4);
    JsonApi::Array ref       = JsonApi::Array::New(env, 4);
    JsonApi::Array presence  = JsonApi::Array::New(env, 4);
    JsonApi::Array transient = JsonApi::Array::New(env, 4);

    for (uint32_t b = 0; b < 4; ++b)
    {
        level.Set(b,     JsonApi::Number::New(env, sb->debugLevel_[b].load(std::memory_order_relaxed)));
        ref.Set(b,       JsonApi::Number::New(env, sb->debugRef_[b].load(std::memory_order_relaxed)));
        presence.Set(b,  JsonApi::Number::New(env, sb->debugPresence_[b].load(std::memory_order_relaxed)));
        transient.Set(b, JsonApi::Boolean::New(env, sb->debugTransient_[b].load(std::memory_order_relaxed) > 0.5f));
    }

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("level",     level);
    result.Set("ref",       ref);
    result.Set("presence",  presence);
    result.Set("transient", transient);
    result.Set("program",   JsonApi::Number::New(env, sb->debugProgram_.load(std::memory_order_relaxed)));
    result.Set("makeup",    JsonApi::Number::New(env, sb->debugMakeup_.load(std::memory_order_relaxed)));
    return result;
}
