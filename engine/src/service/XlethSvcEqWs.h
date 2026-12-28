// XlethSvcEqWs.h — EQ, Filter, Apex, Waveshaper, SmartBalance and effect-latency RPC handlers, declared for
// XlethEngineService::dispatch(). Defined in XlethSvcEqWs.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

JsonApi::Value Audio_EQ_AddBand(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_EQ_RemoveBand(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_EQ_SetBandParam(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_EQ_GetResponseCurve(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_EQ_GetSpectrumData(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_EQ_SetPreSpectrum(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_EQ_GetBands(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_EQ_GetBandGR(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_EQ_SetGlobalParam(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_EQ_GetGlobalParams(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_EQ_GetSampleRate(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_Filter_AddSlot(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_Filter_RemoveSlot(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_Filter_SetSlotParam(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_Filter_GetSlots(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_Filter_GetResponseCurve(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_Filter_GetLiveState(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_Apex_GetCurves(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_Apex_GetBandCurve(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_Apex_SetBandCurve(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_Apex_ResetBandCurve(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetEffectLatency(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_WS_GetCurvePoints(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_WS_SetCurvePoints(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_WS_SetPreset(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_SmartBalance_GetDebug(const JsonApi::CallbackInfo& info);
