#pragma once

// ─── CLAP main-thread service tick (P6) ──────────────────────────────────────
// JUCE-free header so the bridge (bridge/src/XlethAddon.cpp) can include it.
//
// Why this exists: CLAP sends the host work that must run on the main thread
// later (request_callback, request_restart, params.request_flush, timer-support
// timers, plugin->host parameter notifications drained from the audio thread).
// The natural JUCE tool is MessageManager::callAsync / juce::Timer, but the
// engine worker never pumps JUCE's message queue: libuv does not dispatch
// Win32 messages, so callAsync lambdas queue forever there (see the PARM
// comment in engine/src/audio/EditorProcessCoordinator.cpp). The scanner and
// the editor host DO run a JUCE message loop.
//
// So every CLAP request becomes an atomic flag on its instance, and one
// main-thread tick services all registered clients:
//   - default driver: one juce::Timer (10 ms) on the JUCE message thread, used
//     by the scanner and the editor host;
//   - engine worker: the addon calls useExternalMainThreadPump() once at load
//     and then pumpMainThread() from a libuv timer on the Node main thread
//     (which IS the JUCE message thread there). No JUCE queue is touched, so
//     the engine's other dormant callAsync/Timer users do not wake up.
//
// Nothing here is ever called from the audio thread.

#include <functional>

namespace xleth::clap {

class MainThreadClient
{
public:
    virtual ~MainThreadClient() = default;
    // Main thread only. Called once per tick (~10 ms).
    virtual void onMainThreadTick() = 0;
};

// Main thread only.
void registerMainThreadClient(MainThreadClient* client);
void unregisterMainThreadClient(MainThreadClient* client);

// Engine worker: switch the built-in juce::Timer driver off for good; the
// caller promises to call pumpMainThread() periodically on the main thread.
void useExternalMainThreadPump();
bool isUsingExternalMainThreadPump();

// Main thread only. Services every registered client, then any module release
// that was deferred because its last owner died off the main thread.
void pumpMainThread();

// Any thread. Runs `task` on the main thread at the next tick. For work that
// JUCE only allows there and that would otherwise wait for a message loop the
// engine worker never runs (VST3 setStateInformation takes a MessageManagerLock).
void postToMainThread(std::function<void()> task);

// Log sink for every [ClapHost] / [ClapPlugin:<name>] line (non-audio threads
// only). Default: stderr. The scanner routes it to scanner-log.txt and the
// editor host to editor-host.log.
using LogSink = void (*)(const char* line);
void setLogSink(LogSink sink);
void logLine(const char* line);

} // namespace xleth::clap
