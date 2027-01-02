// XlethSvcEvents.h — what the engine tells its UI unasked. ENGINE_API.md lists the
// events and what each one carries.
//
// Each event is a state, not a log: only its latest value matters. The next value is
// sent once the UI has acknowledged the previous one, so a UI that falls behind gets
// the newest value and never a queue of old ones, and nothing here waits for it.
//
// Callable from any thread EXCEPT the audio callback: it takes a lock and allocates.

#pragma once

#include "XlethServiceJsonApi.h"

#include <nlohmann/json.hpp>

#include <string>

namespace xleth::events {

// True when the UI asked for this event. Ask before building an expensive value.
bool wanted(const std::string& name);

// Does nothing when `data` equals the value published last.
void publish(const std::string& name, nlohmann::json data);

// Forgets the last value, so the next one is sent even if it is equal, and nothing
// older can arrive after this. For a job that starts over, such as an export.
void restart(const std::string& name);

// "engine:error". `code` is one of a fixed few; the latest message of each is kept.
void reportError(const std::string& code, const std::string& message);

} // namespace xleth::events

JsonApi::Value Events_Subscribe(const JsonApi::CallbackInfo& info);

// From tick(): reads the state behind the subscribed events and publishes changes.
void publishEngineState();
