// XlethSvcPerf.h — Realtime diagnostics, performance telemetry and capture-report RPC handlers, declared for
// XlethEngineService::dispatch(). Defined in XlethSvcPerf.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

// Also called by Shutdown() in XlethEngineService.cpp.
void stopAudioPerformanceCaptureDrainThread();

JsonApi::Value Audio_SetRealtimeDiagnosticsEnabled(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetRealtimeDiagnostics(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetAudioPerformanceTelemetry(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_StartAudioPerformanceCapture(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_StopAudioPerformanceCapture(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_ExportAudioPerformanceCaptureReport(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_CaptureAudioPerformanceReport(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_SetTestDeviceOutputLatencySamplesForDiagnostics(const JsonApi::CallbackInfo& info);
