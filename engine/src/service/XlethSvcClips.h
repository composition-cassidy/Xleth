// XlethSvcClips.h — Clip RPC handlers and live clip control edits, declared for
// XlethEngineService::dispatch(), and the helpers other service files call. Defined in
// XlethSvcClips.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

namespace xleth::svc { struct ClipControlEditSession; }   // defined in XlethSvcGlobals.h

void publishLiveTimelineEdit(int onlyClipId = -1);
void restoreClipControlEditSession(const xleth::svc::ClipControlEditSession& edit);
void restoreAndClearClipControlEdit();

JsonApi::Value Timeline_GetClips(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetClipsOnTrack(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetClipsInRange(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_AddClip(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_AddClipsBatch(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_PasteClipsBatch(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_MoveClipsBatch(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_RemoveClipsBatch(const JsonApi::CallbackInfo& info);
void Timeline_RemoveClip(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_BeginClipControlEdit(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_PreviewClipControlEdit(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_CancelClipControlEdit(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_CommitClipControlEdit(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetClipParams(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetClipModulation(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetClipModulationBatch(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_MoveClip(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_ResizeClip(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_ResizeClipLeft(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_StretchClip(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_StretchClipLeft(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_PitchShiftClip(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_ReverseClip(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SpliceClipsAtPlayhead(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_QuantizeClipsBatch(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_AutoTrimClip(const JsonApi::CallbackInfo& info);
