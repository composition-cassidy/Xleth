// XlethSvcPoster.h — Poster warm-up RPC handlers, declared for
// XlethEngineService::dispatch(), and the poster helpers other service files call.
// Defined in XlethSvcPoster.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

#include <string>

bool posterFileExists(const std::string& path);
void maybeEnqueueSourcePoster(int sourceId);
void buildPosterPrepass();
void maybeEnqueueCellThumbnail(int sourceId, double sourceStartTime);
void drainSourcePosterResults();

JsonApi::Value PosterPrepass_GetStatus(const JsonApi::CallbackInfo& info);
JsonApi::Value PosterPrepass_Skip(const JsonApi::CallbackInfo& info);
