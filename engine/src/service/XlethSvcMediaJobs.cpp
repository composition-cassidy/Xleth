// XlethSvcMediaJobs.cpp — background media reads for the app. See MediaJobs.h.

#include "MediaJobs.h"
#include "service/XlethSvcMediaJobs.h"

namespace {
// Freed by stopMediaJobs() only: a static destructor would run after Windows has
// already ended its threads.
xleth::MediaJobs* g_mediaJobs = nullptr;
}

void stopMediaJobs()
{
    delete g_mediaJobs;
    g_mediaJobs = nullptr;
}

// media_start({ id, kind, path, timeoutMs, ... })
JsonApi::Value Media_Start(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env, "media_start(request: object)").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (!g_mediaJobs) g_mediaJobs = new xleth::MediaJobs();
    g_mediaJobs->start(info[0].raw());
    return env.Undefined();
}

// media_takeFinished() → [{ id, ok, error?, ... }]
JsonApi::Value Media_TakeFinished(const JsonApi::CallbackInfo&)
{
    return JsonApi::Value(g_mediaJobs ? g_mediaJobs->takeFinished() : nlohmann::json::array());
}
