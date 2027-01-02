// XlethSvcEvents.cpp — see XlethSvcEvents.h.

#include "AudioEngine.h"
#include "audio/GuardedPluginWrapper.h"
#include "audio/MixEngine.h"
#include "audio/PluginLoadBreadcrumb.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

// Must follow the engine and Windows headers above.
#include "XlethEngineService.h"
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcExport.h"
#include "service/XlethSvcProxy.h"
#include "service/XlethSvcTransport.h"
#include "service/XlethSvcEvents.h"

// The project's unsaved state, defined in XlethEngineService.cpp.
JsonApi::Value Project_IsDirty(const JsonApi::CallbackInfo& info);

using namespace xleth::svc;
using nlohmann::json;

namespace xleth::events {
namespace {

struct Event
{
    std::string   name;
    json          latest;
    bool          known      = false;
    bool          due        = false;   // `latest` has not been sent
    std::uint64_t unanswered = 0;       // number of the one the UI has not acknowledged
};

struct Hub
{
    std::mutex                    mutex;
    std::map<std::string, Event>  events;   // by name; errors by name and code
    std::set<std::string>         subscribed;
    XlethEngineService::EventSink sink;
    // The main thread. Windows cancels a thread's unfinished pipe writes when the
    // thread ends, which would cut a message in half, so the preview and proxy
    // threads leave theirs for the next tick.
    std::thread::id               sender;
    std::uint64_t                 lastNumber = 0;

    void send(Event& e)
    {
        if (!e.due || e.unanswered != 0 || !sink || !subscribed.count(e.name)) return;
        e.due = false;
        e.unanswered = ++lastNumber;
        sink(e.name, e.unanswered, e.latest);
    }
};

// Never destroyed: the preview and proxy threads may outlive static destructors.
Hub& hub() { static Hub& h = *new Hub; return h; }

void set(const std::string& key, const std::string& name, json data)
{
    Hub& h = hub();
    std::lock_guard<std::mutex> lock(h.mutex);
    Event& e = h.events[key];
    if (e.known && e.latest == data) return;
    e.name   = name;
    e.latest = std::move(data);
    e.known  = e.due = true;
    if (std::this_thread::get_id() == h.sender) h.send(e);
}

json noArguments() { return json::array(); }

// Engine state that changes on other threads (the audio callback included), so the
// main thread looks for changes at the rate a UI would otherwise poll. Not built at
// all while nobody has subscribed.
struct Watched
{
    const char*               name;
    std::chrono::milliseconds every;
    json                    (*read)();
    std::chrono::steady_clock::time_point next{};
};

Watched g_watched[] = {
    { "transport", std::chrono::milliseconds(30), [] {
        json state = GetTransportState(JsonApi::CallbackInfo(noArguments())).raw();
        // When the position was true. Left out while stopped: nothing changes then.
        if (state.at("isPlaying").get<bool>())
            state["timeNs"] = std::chrono::steady_clock::now().time_since_epoch().count();
        return state;
    } },
    { "export:progress", std::chrono::milliseconds(100), [] {
        return json(Audio_ExportGetProgress(JsonApi::CallbackInfo(noArguments())).raw());
    } },
    { "video-export:progress", std::chrono::milliseconds(100), [] {
        return json(Video_ExportGetProgress(JsonApi::CallbackInfo(noArguments())).raw());
    } },
    { "proxy:progress", std::chrono::milliseconds(250), [] {
        return json(Proxy_GetStatus(JsonApi::CallbackInfo(noArguments())).raw());
    } },
    { "clips:rendering", std::chrono::milliseconds(100), [] {
        auto ids = audioEngine->getMixEngine().getWorldActiveJobIds();
        std::sort(ids.begin(), ids.end());
        return json{ {"clipIds", ids} };
    } },
    { "project:dirty", std::chrono::milliseconds(100), [] {
        return json{ {"dirty", Project_IsDirty(JsonApi::CallbackInfo(noArguments())).raw()} };
    } },
    { "plugin:editors", std::chrono::milliseconds(100), [] {
        auto editors = json::array();
        for (const auto& e : audioEngine->getMixEngine().getPluginEditorStates()) {
            json one{ {"trackId", e.trackId}, {"nodeId", e.nodeId}, {"status", e.status} };
            if (!e.error.empty()) one["error"] = e.error;
            editors.push_back(std::move(one));
        }
        return json{ {"editors", std::move(editors)} };
    } },
};

// Sent when they happen.
constexpr const char* kUnwatched[] = { "plugin:loading", "preview:memory", "engine:error" };

bool exists(const std::string& name)
{
    for (const auto& w : g_watched) if (name == w.name) return true;
    for (const char* n : kUnwatched) if (name == n) return true;
    return false;
}

// Runs just before the plugin's own code does, so if that code takes the engine
// down, the UI has already been told which plugin it was.
void onPluginLoad(const juce::var& crumb)
{
    json data{ {"loading", crumb.isObject()} };
    if (crumb.isObject())
        for (const char* key : { "name", "vendor", "format", "phase", "context" })
            data[key] = crumb.getProperty(key, "").toString().toStdString();
    publish("plugin:loading", std::move(data));
}

} // namespace

bool wanted(const std::string& name)
{
    Hub& h = hub();
    std::lock_guard<std::mutex> lock(h.mutex);
    return h.sink && h.subscribed.count(name) > 0;
}

void publish(const std::string& name, json data) { set(name, name, std::move(data)); }

void restart(const std::string& name)
{
    Hub& h = hub();
    std::lock_guard<std::mutex> lock(h.mutex);
    const auto it = h.events.find(name);
    if (it != h.events.end()) it->second.known = it->second.due = false;
}

void reportError(const std::string& code, const std::string& message)
{
    const std::string key = "engine:error " + code;
    int count = 1;
    {
        Hub& h = hub();
        std::lock_guard<std::mutex> lock(h.mutex);
        const auto it = h.events.find(key);
        if (it != h.events.end()) count += it->second.latest.value("count", 0);
    }
    set(key, "engine:error", { {"code", code}, {"message", message}, {"count", count} });
}

} // namespace xleth::events

using namespace xleth::events;

void XlethEngineService::setEventSink(EventSink sink)
{
    PluginLoadBreadcrumb::observer = &onPluginLoad;
    std::lock_guard<std::mutex> lock(hub().mutex);
    hub().sink = std::move(sink);
    hub().sender = std::this_thread::get_id();
}

void XlethEngineService::acknowledgeEvent(std::uint64_t number)
{
    Hub& h = hub();
    std::lock_guard<std::mutex> lock(h.mutex);
    for (auto& [key, e] : h.events) {
        if (number == 0 || e.unanswered != number) continue;
        e.unanswered = 0;
        h.send(e);
        return;
    }
}

// events_subscribe(names: string[]) → string[]. Replaces the whole list. Each new
// name is answered with its current value.
JsonApi::Value Events_Subscribe(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    std::set<std::string> names;
    const json given = info.Length() > 0 ? info[0].raw() : json();
    if (!given.is_array()) {
        JsonApi::TypeError::New(env, "events_subscribe(names: string[])").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    for (const auto& name : given) {
        if (!name.is_string() || !exists(name.get<std::string>())) {
            JsonApi::TypeError::New(env, "events_subscribe: no such event " + name.dump()).ThrowAsJavaScriptException();
            return env.Undefined();
        }
        names.insert(name.get<std::string>());
    }

    Hub& h = hub();
    std::lock_guard<std::mutex> lock(h.mutex);
    names.swap(h.subscribed);   // `names` is now the previous list
    for (auto& w : g_watched) {
        // Nobody kept it up to date while it was not subscribed: read it afresh.
        const auto it = h.events.find(w.name);
        if (it != h.events.end() && !names.count(w.name)) it->second.known = it->second.due = false;
    }
    for (auto& [key, e] : h.events) {
        if (e.known && !names.count(e.name)) e.due = true;
        h.send(e);
    }
    return JsonApi::Value(json(h.subscribed));
}

void publishEngineState()
{
    const auto now = std::chrono::steady_clock::now();
    for (auto& w : g_watched) {
        if (now < w.next || !wanted(w.name)) continue;
        w.next = now + w.every;
        publish(w.name, w.read());
    }

    // Faults seen on threads that may not report them.
    static std::uint32_t crashesSeen = 0;
    const std::uint32_t crashes = GuardedPluginWrapper::crashCount();
    if (crashes != crashesSeen) {
        crashesSeen = crashes;
        reportError("plugin-crashed", "A plugin crashed and was switched off.");
    }
    static std::int32_t deviceRemovedSeen = 0;
    const std::int32_t removed = g_previewDiag.lastDeviceRemovedReason.load(std::memory_order_relaxed);
    if (removed != deviceRemovedSeen) {
        deviceRemovedSeen = removed;
        char text[96];
        std::snprintf(text, sizeof text, "The graphics card stopped responding (0x%08X). The preview cannot draw.",
                      static_cast<unsigned>(removed));
        if (removed != 0) reportError("preview", text);
    }

    Hub& h = hub();
    std::lock_guard<std::mutex> lock(h.mutex);
    for (auto& [key, e] : h.events) h.send(e);   // what other threads left
}
