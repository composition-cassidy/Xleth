// XlethSvcGpuDiag.h — GPU, diagnostics, hardware-encoder and preview-visibility RPC handlers, declared for
// XlethEngineService::dispatch(). Defined in XlethSvcGpuDiag.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

JsonApi::Value Gpu_GetAvailableGpus(const JsonApi::CallbackInfo& info);
JsonApi::Value Diag_GetSamplerState(const JsonApi::CallbackInfo& info);
JsonApi::Value Diag_GetBankStats(const JsonApi::CallbackInfo& info);
void Diag_StallAudioDevice(const JsonApi::CallbackInfo& info);
JsonApi::Value Diag_GetVisualPreviewDiagnostic(const JsonApi::CallbackInfo& info);
JsonApi::Value Gpu_SetAdapter(const JsonApi::CallbackInfo& info);
JsonApi::Value HwEnc_GetAvailableEncoders(const JsonApi::CallbackInfo& info);
JsonApi::Value HwEnc_GetDefaultEncoder(const JsonApi::CallbackInfo& info);
JsonApi::Value HwEnc_Refresh(const JsonApi::CallbackInfo& info);
JsonApi::Value Preview_SetEnabled(const JsonApi::CallbackInfo& info);
