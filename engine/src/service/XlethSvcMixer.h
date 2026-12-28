// XlethSvcMixer.h — Audio device, meter, loudness, mixer fader and metronome RPC handlers, declared for
// XlethEngineService::dispatch(). Defined in XlethSvcMixer.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

JsonApi::Value Audio_GetOutputDevices(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetCurrentOutputDevice(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_SetOutputDevice(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_RescanDevices(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetSupportedSampleRates(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetDeviceInfo(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_SetBufferSize(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_SetSampleRate(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetMasterPeak(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_ResetMasterClip(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetMasterLoudness(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_SetMasterLoudnessEnabled(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_ResetMasterLoudness(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetTrackPeak(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetAllPeaks(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_SetTrackVolume(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_SetTrackPan(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_SetTrackSpread(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_SetMasterVolume(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetMasterVolume(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_SetMetronome(const JsonApi::CallbackInfo& info);
