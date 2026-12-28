// XlethSvcProxy.h — Preview proxy status and codec RPC handlers, declared for
// XlethEngineService::dispatch(), and the proxy helpers other service files call.
// Defined in XlethSvcProxy.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

#include <string>
#include <vector>

struct SourceMedia;

int previewProxyHeightFor(const SourceMedia& src);
void demoteUnopenableProxies(const std::vector<std::string>& paths);
void retireSupersededProxy(const std::string& path);
void sweepRetiredProxies();

void invalidateRegionProxy(int regionId);

void maybeEnqueueRegionProxy(int regionId, int trackId,
                             bool forceRetranscode = false,
                             bool allowMigration   = false);

void enqueueAllRegionProxies(bool allowMigration = false);
void drainProxyResults();
bool genDisabled(int sourceId);
void noteGenFailure(int sourceId);
void noteGenSuccess(int sourceId);
void maybeEnqueueSourcePreviewProxy(int sourceId);
void drainSourcePreviewResults();

JsonApi::Value Proxy_GetStatus(const JsonApi::CallbackInfo& info);
JsonApi::Value Proxy_GetCodec(const JsonApi::CallbackInfo& info);
JsonApi::Value Proxy_SetCodec(const JsonApi::CallbackInfo& info);
