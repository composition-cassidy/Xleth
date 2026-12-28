// XlethSvcVisualFx.h — Track picture setting, visual effect chain, Master FX and motion blur RPC handlers, declared for
// XlethEngineService::dispatch(). Defined in
// XlethSvcVisualFx.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

JsonApi::Value Timeline_GetMotionBlur(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetMasterFx(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetMasterFx(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetMotionBlur(const JsonApi::CallbackInfo& info);
void Timeline_SetVideoFlipConfig(const JsonApi::CallbackInfo& info);
void Timeline_SetVideoHoldLastFrame(const JsonApi::CallbackInfo& info);
void Timeline_SetVideoHoldBehavior(const JsonApi::CallbackInfo& info);
void Timeline_SetVideoHoldLastFrameThreshold(const JsonApi::CallbackInfo& info);
void Timeline_SetTrackCornerRadius(const JsonApi::CallbackInfo& info);
void Timeline_SetTrackBounceSettings(const JsonApi::CallbackInfo& info);
void Timeline_SetTrackZoomPanRotSettings(const JsonApi::CallbackInfo& info);
void Timeline_SetTrackZprTracks(const JsonApi::CallbackInfo& info);
void Timeline_SetTrackPingPongSettings(const JsonApi::CallbackInfo& info);
void Timeline_SetTrackNoteFade(const JsonApi::CallbackInfo& info);
void Timeline_SetTrackSlideNoteEffect(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_AddVisualEffect(const JsonApi::CallbackInfo& info);
void Timeline_RemoveVisualEffect(const JsonApi::CallbackInfo& info);
void Timeline_ReorderVisualEffect(const JsonApi::CallbackInfo& info);
void Timeline_SetTrackVisualEffectChainOrder(const JsonApi::CallbackInfo& info);
void Timeline_SetVisualEffectParam(const JsonApi::CallbackInfo& info);
void Timeline_SetVisualEffectBypassed(const JsonApi::CallbackInfo& info);
void Timeline_SetVisualEffectChainPreviewMuted(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetVisualEffectChain(const JsonApi::CallbackInfo& info);
