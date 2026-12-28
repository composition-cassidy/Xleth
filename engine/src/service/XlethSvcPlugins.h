// XlethSvcPlugins.h — Plugin scan, library, editor window and missing/crashed plugin RPC handlers, declared for
// XlethEngineService::dispatch(). Defined in XlethSvcPlugins.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

JsonApi::Value Audio_ScanPlugins(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_CancelPluginScan(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetScanProgress(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetPluginSearchPaths(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_SetPluginSearchPaths(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_RetryFailedPlugins(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetFailedPlugins(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetPluginLibrary(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_SetMainWindowHandle(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_OpenPluginEditor(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_ClosePluginEditor(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_CloseAllPluginEditors(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_IsPluginEditorOpen(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetPluginEditorStatus(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetMissingPlugins(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_RetryMissingPlugin(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_RemoveAllMissing(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_ResetCrashedPlugin(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetLastLoadCrash(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_UnquarantinePlugin(const JsonApi::CallbackInfo& info);
