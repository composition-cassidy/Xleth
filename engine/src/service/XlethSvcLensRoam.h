// XlethSvcLensRoam.h — Lens, Roam, Parent, mask and Clone RPC handlers, and the Lens/Roam snapshot, declared for
// XlethEngineService::dispatch(), and the helpers other service files call. Defined in
// XlethSvcLensRoam.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

void publishLensRoamSnapshot(const char* reason);

JsonApi::Value Timeline_SetClipLens(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_ResetClipLens(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetTrackLens(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_ResetTrackLens(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetTrackRoam(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_ResetTrackRoam(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetLensRoam(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetNoteLensMode(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetNoteLensKeys(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetNotesLensKeys(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetHitPresets(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_RevertNotesToFollow(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetHitCurve(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_ApplyHitPreset(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetClipLensKeys(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetTrackRoamKeys(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetTrackSweepKeys(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetTrackFxKeys(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetTrackParent(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetTrackMasks(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_AddClone(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetCloneSettings(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_ReorderClones(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetNotesVoicePin(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetVoiceAssignment(const JsonApi::CallbackInfo& info);
