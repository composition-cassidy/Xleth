// XlethSvcPatterns.h — Pattern, pattern block, note, pattern audition and sampler RPC handlers, declared for
// XlethEngineService::dispatch(). Defined in
// XlethSvcPatterns.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

void Timeline_SetPatternName(const JsonApi::CallbackInfo& info);
void Timeline_SetPatternRegion(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_AddPattern(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetPattern(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetPatternAudioInfo(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetAllPatterns(const JsonApi::CallbackInfo& info);
void Timeline_RemovePattern(const JsonApi::CallbackInfo& info);
void Timeline_UpdateSamplerSettings(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_SetSamplerModulation(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetSamplerModulation(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_AutoLoopForSelection(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_AddPatternBlock(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_AddPatternBlocksBatch(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_PastePatternBlocksBatch(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetPatternBlocks(const JsonApi::CallbackInfo& info);
void Timeline_RemovePatternBlock(const JsonApi::CallbackInfo& info);
void Timeline_MovePatternBlock(const JsonApi::CallbackInfo& info);
void Timeline_ResizePatternBlock(const JsonApi::CallbackInfo& info);
void Timeline_ResizePatternBlockLeft(const JsonApi::CallbackInfo& info);
void Timeline_SetPatternBlockLoop(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_TransposePatternBlocksBatch(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_AddNote(const JsonApi::CallbackInfo& info);
void Timeline_RemoveNote(const JsonApi::CallbackInfo& info);
void Timeline_MoveNote(const JsonApi::CallbackInfo& info);
void Timeline_MoveNotesBatch(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_AddNotesBatch(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_EditPatternNotes(const JsonApi::CallbackInfo& info);
JsonApi::Value Fsc_Parse(const JsonApi::CallbackInfo& info);
void Timeline_ResizeNotesBatch(const JsonApi::CallbackInfo& info);
void Timeline_ResizeNote(const JsonApi::CallbackInfo& info);
void Timeline_SetNoteVelocity(const JsonApi::CallbackInfo& info);
void Timeline_PreviewNote(const JsonApi::CallbackInfo& info);
JsonApi::Value Sampler_GetPreviewRouting(const JsonApi::CallbackInfo& info);
void Sampler_SetPreviewRouting(const JsonApi::CallbackInfo& info);
JsonApi::Value Sampler_GetPreviewRouteTrack(const JsonApi::CallbackInfo& info);
void Timeline_PreviewNoteOff(const JsonApi::CallbackInfo& info);
void Timeline_PreviewAllNotesOff(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_StartPatternAudition(const JsonApi::CallbackInfo& info);
void Timeline_StopPatternAudition(const JsonApi::CallbackInfo& info);
void Timeline_SetPatternAuditionLoop(const JsonApi::CallbackInfo& info);
JsonApi::Value Timeline_GetPatternAuditionState(const JsonApi::CallbackInfo& info);
void Timeline_ConvertToPatternTrack(const JsonApi::CallbackInfo& info);
void Timeline_ConvertToClipTrack(const JsonApi::CallbackInfo& info);
void Timeline_SetNoteSlide(const JsonApi::CallbackInfo& info);
