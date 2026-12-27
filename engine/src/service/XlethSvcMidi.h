// XlethSvcMidi.h — MIDI import RPC handlers, declared for
// XlethEngineService::dispatch(). Defined in XlethSvcMidi.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

JsonApi::Value Midi_ParseSummary(const JsonApi::CallbackInfo& info);
JsonApi::Value Midi_ImportFull(const JsonApi::CallbackInfo& info);
JsonApi::Value Midi_GetReimportTargets(const JsonApi::CallbackInfo& info);
void Midi_ExecuteImport(const JsonApi::CallbackInfo& info);
