// XlethSvcGrid.h — Video layout and preview frame rate RPC handlers, declared for
// XlethEngineService::dispatch(). Defined in XlethSvcGrid.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

JsonApi::Value Timeline_GetGridLayout(const JsonApi::CallbackInfo& info);
void Timeline_SetGridLayout(const JsonApi::CallbackInfo& info);
void Timeline_SetFullscreenLayers(const JsonApi::CallbackInfo& info);
void Timeline_SetPlacementZOrder(const JsonApi::CallbackInfo& info);
void Timeline_SetPreviewFps(const JsonApi::CallbackInfo& info);
