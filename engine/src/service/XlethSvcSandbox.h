// XlethSvcSandbox.h — Sample Sandbox RPC handlers, declared for
// XlethEngineService::dispatch(). Defined in XlethSvcSandbox.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

JsonApi::Value Sandbox_Open(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_DuplicateLayer(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_Close(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_StackAdd(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_StackRemove(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_StackReorder(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_StackSetParam(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_StackSetBypassed(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_Render(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_GetRenderedBuffer(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_GetSpectrogram(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_GetPitchTrack(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_Bake(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_CopySelection(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_SetLayerMix(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_SetLayerMuted(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_SetLayerSoloed(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_RenderComposite(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_BakeComposite(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_ExtractSelection(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_SwapIn(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_GetWorkspace(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_Undo(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_Redo(const JsonApi::CallbackInfo& info);
JsonApi::Value Sandbox_GetHistory(const JsonApi::CallbackInfo& info);
