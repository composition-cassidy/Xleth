// XlethSvcPreview.h — Preview frame output, sync stats and preview performance setting RPC handlers, declared for
// XlethEngineService::dispatch(). Defined in XlethSvcPreview.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

JsonApi::Value InitFrameOutput(const JsonApi::CallbackInfo& info);
JsonApi::Value InitVideoSharedMemory(const JsonApi::CallbackInfo& info);
JsonApi::Value Preview_OpenMemory(const JsonApi::CallbackInfo& info);
JsonApi::Value GetFrameBuffer(const JsonApi::CallbackInfo& info);
JsonApi::Value GetCurrentFrameRGBA(const JsonApi::CallbackInfo& info);
JsonApi::Value GetCurrentFrame(const JsonApi::CallbackInfo& info);
void SetVideoResolution(const JsonApi::CallbackInfo& info);
JsonApi::Value GetSyncStats(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetPreviewResolutionScale(const JsonApi::CallbackInfo& info);
void Timeline_SetPreviewResolutionScale(const JsonApi::CallbackInfo& info);
void Timeline_SetPreviewResolutionAutoMode(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetPreviewEffectsBypass(const JsonApi::CallbackInfo& info);
void Timeline_SetPreviewEffectsBypass(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetPreviewPosterMode(const JsonApi::CallbackInfo& info);
void Timeline_SetPreviewPosterMode(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetPreviewProxyHeight(const JsonApi::CallbackInfo& info);
void Timeline_SetPreviewProxyHeight(const JsonApi::CallbackInfo& info);
