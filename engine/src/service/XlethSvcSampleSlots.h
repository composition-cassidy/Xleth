// XlethSvcSampleSlots.h — Sample slot (layer) RPC handlers, declared for
// XlethEngineService::dispatch(). Defined in XlethSvcSampleSlots.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

JsonApi::Value Timeline_AddSampleSlot(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_RemoveSampleSlot(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetSlotAudio(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_DuplicateSampleSlot(const JsonApi::CallbackInfo& info);
