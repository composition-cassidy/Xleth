// XlethSvcExport.h — Audio and video export, progress, cancel and duration RPC handlers, declared for
// XlethEngineService::dispatch(). Defined in XlethSvcExport.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

// From tick(), on the main thread.
void finishExports();

// From the start of an export until live audio is back after it.
bool exportBusy();

JsonApi::Value Audio_ExportStart(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_ExportGetProgress(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_ExportCancel(const JsonApi::CallbackInfo& info);
JsonApi::Value Video_ExportStart(const JsonApi::CallbackInfo& info);
JsonApi::Value Video_ExportGetProgress(const JsonApi::CallbackInfo& info);
JsonApi::Value Video_ExportCancel(const JsonApi::CallbackInfo& info);
JsonApi::Value Video_ComputeDurationSeconds(const JsonApi::CallbackInfo& info);
