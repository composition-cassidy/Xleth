// XlethSvcTracks.h — Track, track folder, routing, send and sidechain RPC handlers, declared for
// XlethEngineService::dispatch(), and the helpers other service files call. Defined in
// XlethSvcTracks.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

#include <functional>
#include <string>

std::string mixOwnerName(int trackId);
void recordMixValue(const std::string& key, const std::string& label, float before,
                    std::function<float()> read, std::function<void(const float&)> write);

JsonApi::Value Timeline_GetTracks(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetTrackLayout(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetTrackRoutes(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetTrackSendGain(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetTrackOutputRoute(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetRouting(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_AddSidechainRoute(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_RemoveSidechainRoute(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetSidechainRouteParams(const JsonApi::CallbackInfo& info);
void Timeline_SetTrackMuted(const JsonApi::CallbackInfo& info);
void Timeline_SetTrackVisualOnly(const JsonApi::CallbackInfo& info);
void Timeline_SetTrackVideoHidden(const JsonApi::CallbackInfo& info);
void Timeline_SetTrackSolo(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetTrackOrder(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetTrackLayout(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_CreateTrackFolder(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetTrackFolderName(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetTrackFolderCollapsed(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_RemoveTrackFolder(const JsonApi::CallbackInfo& info);
void Timeline_SetTrackName(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetTrackFxMode(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetTrackGraphState(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_AddTrack(const JsonApi::CallbackInfo& info);
void Timeline_RemoveTrack(const JsonApi::CallbackInfo& info);
void Timeline_SetTrackColor(const JsonApi::CallbackInfo& info);
