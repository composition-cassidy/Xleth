// XlethSvcModelJson.h — Converters between the model types and the JSON the RPCs carry.
// Defined in XlethSvcModelJson.cpp.

#pragma once

#include "XlethServiceJsonApi.h"
#include "model/TimelineTypes.h"

#include <nlohmann/json.hpp>

#include <vector>

ClipModulation jsToClipModulation(const JsonApi::Object& o,
                                  const ClipModulation& base);
JsonApi::Object clipToJs(JsonApi::Env env, const Clip& c);
JsonApi::Array clipsByIdToJs(JsonApi::Env env, const std::vector<int>& ids);
JsonApi::Array intVectorToJs(JsonApi::Env env, const std::vector<int>& values);
JsonApi::Value opaqueJsonToValue(JsonApi::Env env, const nlohmann::json& value);
nlohmann::json valueToJson(const JsonApi::Value& value);
JsonApi::Array trackSendsToJs(JsonApi::Env env, const TrackInfo& t);
int reportedParentTrackId(const TrackInfo& t);
JsonApi::Object cloneToJs(JsonApi::Env env, const TrackInfo& t);
JsonApi::Object trackToJs(JsonApi::Env env, const TrackInfo& t);
JsonApi::Object patternNoteToJs(JsonApi::Env env, const PatternNote& n);
PatternNote jsToPatternNote(const JsonApi::Object& o);
JsonApi::Object patternToJs(JsonApi::Env env, const Pattern& p);
JsonApi::Object patternBlockToJs(JsonApi::Env env, const PatternBlock& b);
JsonApi::Array patternBlocksByIdToJs(JsonApi::Env env, const std::vector<int>& ids);
std::vector<PatternBlock> jsToPatternBlocks(const JsonApi::Array& arr);
JsonApi::Object syllableToJs(JsonApi::Env env, const SampleRegion::Syllable& s);
SampleRegion::Syllable jsToSyllable(const JsonApi::Object& o);
JsonApi::Object modConfigToJs(JsonApi::Env env, const xleth::sampmod::ModConfig& c);
int jsPatchModConfig(const JsonApi::Object& o, xleth::sampmod::ModConfig& c);
void jsPatchSlot(const JsonApi::Object& o, SampleSlot& s, bool identity = true);
JsonApi::Object regionToJs(JsonApi::Env env, const SampleRegion& r);
TrackInfo jsToTrack(const JsonApi::Object& o);
FullscreenLayer jsToFullscreenLayer(const JsonApi::Object& o);
bool jsFullscreenLayersHaveZOrder(const JsonApi::Array& arr);
JsonApi::Object gridLayoutToJs(JsonApi::Env env, const GridLayout& g);
GridLayout jsToGridLayout(const JsonApi::Object& o);
SampleRegion jsToRegion(const JsonApi::Object& o, const SampleRegion* base = nullptr);
Clip jsToClip(const JsonApi::Object& o);
JsonApi::Object trackLayoutToJs(JsonApi::Env env, const TrackLayout& layout);
bool jsToTrackLayout(const JsonApi::Value& value, TrackLayout& layout);
JsonApi::Value jsonToValue(JsonApi::Env env, const nlohmann::json& value);
