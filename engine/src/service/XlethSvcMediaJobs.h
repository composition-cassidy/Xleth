// XlethSvcMediaJobs.h — background media reads for the app (MediaJobs.h), declared
// for XlethEngineService::dispatch(). Defined in XlethSvcMediaJobs.cpp.

#pragma once

#include "XlethServiceJsonApi.h"

void stopMediaJobs();

JsonApi::Value Media_Start(const JsonApi::CallbackInfo& info);
JsonApi::Value Media_TakeFinished(const JsonApi::CallbackInfo& info);
