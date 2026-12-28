// XlethSvcTransport.h — Play, stop, pause, tempo, seek and transport state RPC handlers, declared for
// XlethEngineService::dispatch(). Defined in XlethSvcTransport.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

#include <cstdint>

// Also called by XlethSvcSource.cpp.
uint64_t requestStoppedPreview(int64_t sample);

void Play(const JsonApi::CallbackInfo& info);
void Stop(const JsonApi::CallbackInfo& info);
void Pause(const JsonApi::CallbackInfo& info);
void SetBPM(const JsonApi::CallbackInfo& info);
JsonApi::Value GetTransportState(const JsonApi::CallbackInfo& info);
void Transport_Seek(const JsonApi::CallbackInfo& info);
