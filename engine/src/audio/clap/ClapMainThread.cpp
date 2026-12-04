#include "audio/clap/ClapMainThread.h"
#include "audio/clap/ClapModule.h"

#include <juce_events/juce_events.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <vector>

namespace xleth::clap {

namespace {

// Main thread only (asserted at every entry point).
std::vector<MainThreadClient*> g_clients;
bool g_iterating    = false;
bool g_needsCompact = false;

std::atomic<bool>    g_externalPump{false};

std::mutex                         g_tasksMutex;
std::vector<std::function<void()>> g_tasks;
std::atomic<LogSink> g_logSink{nullptr};

// Built-in driver for processes that run a JUCE message loop. Heap-allocated
// and deleted when the last client leaves, never a static object: a static
// juce::Timer destructor would run after JUCE has shut down.
class TimerDriver final : public juce::Timer
{
public:
    void timerCallback() override { pumpMainThread(); }
};
TimerDriver* g_driver = nullptr;

void updateDriver()
{
    const bool want = !g_clients.empty() && !g_externalPump.load(std::memory_order_acquire);
    if (want && g_driver == nullptr)
    {
        g_driver = new TimerDriver();
        g_driver->startTimer(10);
    }
    else if (!want && g_driver != nullptr)
    {
        g_driver->stopTimer();
        delete g_driver;
        g_driver = nullptr;
    }
}

bool onMessageThread()
{
    return juce::MessageManager::existsAndIsCurrentThread();
}

} // namespace

void registerMainThreadClient(MainThreadClient* client)
{
    jassert(onMessageThread());
    if (client == nullptr)
        return;
    if (std::find(g_clients.begin(), g_clients.end(), client) == g_clients.end())
        g_clients.push_back(client);
    updateDriver();
}

void unregisterMainThreadClient(MainThreadClient* client)
{
    jassert(onMessageThread());
    auto it = std::find(g_clients.begin(), g_clients.end(), client);
    if (it == g_clients.end())
        return;
    if (g_iterating)
    {
        *it = nullptr;          // compacted after the current tick
        g_needsCompact = true;
    }
    else
    {
        g_clients.erase(it);
    }
    updateDriver();
}

void useExternalMainThreadPump()
{
    g_externalPump.store(true, std::memory_order_release);
    if (onMessageThread())
        updateDriver();
}

bool isUsingExternalMainThreadPump()
{
    return g_externalPump.load(std::memory_order_acquire);
}

void postToMainThread(std::function<void()> task)
{
    if (!g_externalPump.load(std::memory_order_acquire))
    {
        juce::MessageManager::callAsync(std::move(task));   // this process runs a JUCE loop
        return;
    }
    std::lock_guard<std::mutex> lock(g_tasksMutex);
    g_tasks.push_back(std::move(task));
}

void pumpMainThread()
{
    if (!onMessageThread())
    {
        jassertfalse;
        return;
    }
    {
        std::vector<std::function<void()>> tasks;
        {
            std::lock_guard<std::mutex> lock(g_tasksMutex);
            tasks.swap(g_tasks);
        }
        for (auto& t : tasks) t();
    }
    if (g_iterating)
        return;   // re-entrant pump (a client spun a nested loop) - skip

    g_iterating = true;
    // Index loop: a client may register another client during its tick.
    for (std::size_t i = 0; i < g_clients.size(); ++i)
        if (auto* c = g_clients[i])
            c->onMainThreadTick();
    g_iterating = false;

    if (g_needsCompact)
    {
        g_clients.erase(std::remove(g_clients.begin(), g_clients.end(), nullptr), g_clients.end());
        g_needsCompact = false;
        updateDriver();
    }

    ClapModule::drainDeferredReleases();
}

void setLogSink(LogSink sink)
{
    g_logSink.store(sink, std::memory_order_release);
}

void logLine(const char* line)
{
    if (auto sink = g_logSink.load(std::memory_order_acquire))
    {
        sink(line);
        return;
    }
    std::fprintf(stderr, "%s\n", line);
    std::fflush(stderr);
}

} // namespace xleth::clap
