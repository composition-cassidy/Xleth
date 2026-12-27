// XlethSvcWaveform.h — Waveform peak RPC handlers, declared for
// XlethEngineService::dispatch(). Defined in XlethSvcWaveform.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

JsonApi::Value Waveform_GetRegionPeaks(const JsonApi::CallbackInfo& info);
JsonApi::Value Waveform_GetRawSamples(const JsonApi::CallbackInfo& info);
JsonApi::Value Waveform_GetClipPeaks(const JsonApi::CallbackInfo& info);
JsonApi::Value Waveform_GetFilePeaks(const JsonApi::CallbackInfo& info);
