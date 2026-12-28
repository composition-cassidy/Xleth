// XlethSvcRegionMedia.h — Region audio and video load, export, swap and revert RPC handlers, declared for
// XlethEngineService::dispatch(). Defined in XlethSvcRegionMedia.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

void Audio_MapRegionToSample(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_LoadSourceRegion(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_ExportRegion(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_SwapRegionAudio(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_RevertRegionAudio(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_LoadRegionAudio(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_ProbeAudioDuration(const JsonApi::CallbackInfo& info);
JsonApi::Value Video_ExportRegion(const JsonApi::CallbackInfo& info);
JsonApi::Value Video_SwapRegionVideo(const JsonApi::CallbackInfo& info);
JsonApi::Value Video_RevertRegionVideo(const JsonApi::CallbackInfo& info);
