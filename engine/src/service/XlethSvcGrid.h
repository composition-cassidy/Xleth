// XlethSvcGrid.h — Grid layout, grid snapshot, cue and preview frame rate RPC handlers, declared for
// XlethEngineService::dispatch(). Defined in
// XlethSvcGrid.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

JsonApi::Value Timeline_CreateSnapshot(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_DuplicateSnapshot(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_DeleteSnapshot(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_RenameSnapshot(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetActiveSnapshot(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_ListSnapshots(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_AddCue(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_MoveCue(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_RemoveCue(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_ListCues(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetCueTransition(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetCueLandings(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_ReflowCueLandings(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetDefaultSnapshot(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetGridLayout(const JsonApi::CallbackInfo& info);
void Timeline_SetGridLayout(const JsonApi::CallbackInfo& info);
void Timeline_AssignTrackToGrid(const JsonApi::CallbackInfo& info);
void Timeline_AssignTrackToGridWithZOrder(const JsonApi::CallbackInfo& info);
void Timeline_RemoveTrackFromGrid(const JsonApi::CallbackInfo& info);
void Timeline_SetFullscreenLayers(const JsonApi::CallbackInfo& info);
void Timeline_SetPlacementZOrder(const JsonApi::CallbackInfo& info);
void Timeline_SetPreviewFps(const JsonApi::CallbackInfo& info);
