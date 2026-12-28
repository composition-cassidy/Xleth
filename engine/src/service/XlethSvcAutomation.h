// XlethSvcAutomation.h — Automation clip RPC handlers, declared for
// XlethEngineService::dispatch(). Defined in XlethSvcAutomation.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

JsonApi::Value Automation_GetLanes(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_GetClips(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_GetEnvelopes(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_AddLane(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_RemoveLane(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_AddEnvelope(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_AddClip(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_AddClipsBatch(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_RemoveClip(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_MoveClip(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_ResizeClip(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_ResizeClipLeft(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_MakeClipUnique(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_AddPoint(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_RemovePoint(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_MovePoint(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_SetPointCurve(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_SetEnvelopePoints(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_GetClipsForEffectInstance(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_RemoveForEffectInstance(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_GetBaseValue(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_SetBaseValue(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_EvaluateAtTick(const JsonApi::CallbackInfo& info);
JsonApi::Value Automation_GetPlanDiagnostics(const JsonApi::CallbackInfo& info);
void Automation_RefreshPlan(const JsonApi::CallbackInfo& info);
