// XlethSvcRegions.h — Source, region and syllable RPC handlers, declared for
// XlethEngineService::dispatch(). Defined in
// XlethSvcRegions.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

JsonApi::Value Timeline_GetSources(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetRegions(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetRegionsByLabel(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetRegionAudioInfo(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_AddRegion(const JsonApi::CallbackInfo& info);
void Timeline_ModifyRegion(const JsonApi::CallbackInfo& info);
void Timeline_SetSyllables(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetSyllables(const JsonApi::CallbackInfo& info);
void Timeline_RemoveRegion(const JsonApi::CallbackInfo& info);
