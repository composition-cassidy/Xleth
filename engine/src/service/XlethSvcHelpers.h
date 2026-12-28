// XlethSvcHelpers.h — helpers that more than one feature file calls.
//
// INTERNAL header (engine/src/service/, not engine/include/). The definitions stay
// in XlethEngineService.cpp; they are declared here so a feature file can call
// them. Add an entry when a feature that moves out needs it.

#pragma once

#include <string>
#include <juce_core/juce_core.h>
#include <functional>
#include "XlethServiceJsonApi.h"
#include <nlohmann/json.hpp>

struct SampleRegion;
struct SamplerSettings;

namespace xleth::svc {

struct ProbedAudioInfo { int sampleRate; double duration; };
struct RegionAudioOrigin;   // defined in XlethSvcGlobals.h

} // namespace xleth::svc

xleth::svc::ProbedAudioInfo probeAudioInfo(const std::string& filePath);

void refreshSamplerForRegion(int regionId);

void triggerMipmapGeneration(int sampleBankId, const std::string& sourcePath, bool saveXlpeak);

// Output canvas size, defined in XlethEngineService.cpp.
extern const int CANVAS_W;
extern const int CANVAS_H;

void rebuildAllSamplers();

void syncMixerTrackSlots(bool snapVolumeSmoothers = false);

JsonApi::Value jsonToValue(JsonApi::Env env, const nlohmann::json& value);

std::string mixOwnerName(int trackId);

void recordMixValue(const std::string& key, const std::string& label, float before,
                    std::function<float()> read, std::function<void(const float&)> write);

JsonApi::Value opaqueJsonToValue(JsonApi::Env env, const nlohmann::json& value);

nlohmann::json valueToJson(const JsonApi::Value& value);

juce::File getThisModuleDir();

void refreshAllClipCaches();

void refreshStaleSamplers();

bool regionAudioOriginFor(const SampleRegion& region, double sampleRate, xleth::svc::RegionAudioOrigin& out);

void invalidateRegionProxy(int regionId);

void maybeEnqueueRegionProxy(int regionId, int trackId,
                             bool forceRetranscode = false,
                             bool allowMigration   = false);

SamplerSettings samplerSettingsFromRegion(const SampleRegion& r);

uint64_t requestStoppedPreview(int64_t sample);
