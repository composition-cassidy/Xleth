// XlethSvcSource.h — Source preview (Sample Picker) and video frame RPC handlers, declared for
// XlethEngineService::dispatch(). Defined in XlethSvcSource.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

JsonApi::Value Source_LoadSource(const JsonApi::CallbackInfo& info);
void Source_PlaySource(const JsonApi::CallbackInfo& info);
JsonApi::Value Source_PlayRegionPreview(const JsonApi::CallbackInfo& info);
void Source_PauseSource(const JsonApi::CallbackInfo& info);
void Source_ResumeSource(const JsonApi::CallbackInfo& info);
void Source_SeekSource(const JsonApi::CallbackInfo& info);
void Source_StopSource(const JsonApi::CallbackInfo& info);
JsonApi::Value Source_GetPosition(const JsonApi::CallbackInfo& info);
JsonApi::Value Source_IsPlaying(const JsonApi::CallbackInfo& info);
void Source_UnloadSource(const JsonApi::CallbackInfo& info);
JsonApi::Value Video_OpenSource(const JsonApi::CallbackInfo& info);
void Video_CloseSource(const JsonApi::CallbackInfo& info);
JsonApi::Value Video_GetFrame(const JsonApi::CallbackInfo& info);
JsonApi::Value Video_RequestPreviewFrameAtTimelinePosition(const JsonApi::CallbackInfo& info);
