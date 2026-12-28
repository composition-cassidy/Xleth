// XlethSvcTimeline.h — Tempo, loop region, stretch method, sampler status and undo RPC handlers, declared for
// XlethEngineService::dispatch(), and the helpers other service files call. Defined in
// XlethSvcTimeline.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

// Push the committed LoopRegion (ticks) into the live transport (samples). Must
// run after every loop mutation, undo/redo, project load, and BPM change so the
// audio-thread playback trap always matches the model. Message-thread only.
void syncTransportLoopFromTimeline();

JsonApi::Value Timeline_GetSlotBakeStatus(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetSamplerPlayPositions(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetBPM(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetGlobalStretchMethod(const JsonApi::CallbackInfo& info);
void Timeline_SetGlobalStretchMethod(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetLoopRegion(const JsonApi::CallbackInfo& info);
void Timeline_SetLoopRegion(const JsonApi::CallbackInfo& info);
void Timeline_SetBPM(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetTempoLocked(const JsonApi::CallbackInfo& info);
void Timeline_SetTempoLocked(const JsonApi::CallbackInfo& info);
JsonApi::Value Undo_Undo(const JsonApi::CallbackInfo& info);
JsonApi::Value Undo_Redo(const JsonApi::CallbackInfo& info);
JsonApi::Value Undo_BeginGroup(const JsonApi::CallbackInfo& info);
JsonApi::Value Undo_SetGesture(const JsonApi::CallbackInfo& info);
JsonApi::Value Undo_EndGroup(const JsonApi::CallbackInfo& info);
JsonApi::Value Undo_CanUndo(const JsonApi::CallbackInfo& info);
JsonApi::Value Undo_CanRedo(const JsonApi::CallbackInfo& info);
JsonApi::Value Undo_GetUndoDescription(const JsonApi::CallbackInfo& info);
JsonApi::Value Undo_GetRedoDescription(const JsonApi::CallbackInfo& info);
