// XlethSvcEffects.h — Effect chain, chain preset, graph effect and effect meter RPC handlers, declared for
// XlethEngineService::dispatch(). Defined in XlethSvcEffects.cpp.

#pragma once

#include "XlethServiceJsonApi.h"
#include "service/XlethSvcGlobals.h"
#include "commands/LiveEditCommand.h"

#include <memory>
#include <string>

std::string effectLabel(const char* verb, const std::string& name, int trackId);

// Any edit of one effect's own settings (a parameter, a filter slot, a curve). `edit`
// makes it and returns whether the engine took it. The effect is found again by its
// permanent instance id: node ids change when a chain is rebuilt.
template <class Edit>
bool applyEffectStateEdit(int trackId, int nodeId, bool undoable, Edit&& edit)
{
    using namespace xleth::svc;
    auto& mix = audioEngine->getMixEngine();
    const std::string id = undoable && g_undoManager ? mix.getEffectInstanceIdForNode(trackId, nodeId)
                                                     : std::string{};
    const std::string key = "fx:" + std::to_string(trackId) + ":" + id;
    if (id.empty() || g_undoManager->continuesLiveEdit(key)) return edit();

    auto read = [&mix, trackId, id]() -> juce::MemoryBlock {
        juce::MemoryBlock state;
        mix.getEffectState(trackId, mix.getEffectNodeIdForInstance(trackId, id), state);
        return state;
    };
    const juce::MemoryBlock before = read();
    if (!edit()) return false;
    if (before.getSize() > 0 && read() != before)
        g_undoManager->recordApplied(std::make_unique<LiveEditCommand<juce::MemoryBlock>>(
            effectLabel("Edit", mix.getEffectName(trackId, nodeId), trackId), before, read,
            [&mix, trackId, id](const juce::MemoryBlock& state) {
                mix.restoreEffectState(trackId, mix.getEffectNodeIdForInstance(trackId, id), state);
            }), key);
    return true;
}

JsonApi::Value Audio_AddEffect(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_RemoveEffect(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_MoveEffect(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_SetEffectBypass(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetEffectChain(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetEffectParameters(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_SetEffectParameter(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetEffectMeter(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_SetEffectVisualizationEnabled(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_DrainEffectVizFrames(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_AddMasterEffect(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_RemoveMasterEffect(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_MoveMasterEffect(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_SetMasterEffectBypass(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetMasterEffectChain(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetEffectChainSnapshot(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetMasterEffectChainSnapshot(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_ApplyEffectChainPreset(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_ApplyMasterEffectChainPreset(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_AddGraphEffectNode(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_RemoveGraphEffectNode(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetGraphEffectEngineNodeId(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetGraphEffectParameters(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_GetGraphEffectParameterValue(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_SetGraphEffectParameterNormalized(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_HydrateGraphEffectNodes(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_SyncLinearGraphTopology(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_SyncGraphTopology(const JsonApi::CallbackInfo& info);
JsonApi::Value Audio_AdoptGraphEffectNodes(const JsonApi::CallbackInfo& info);
