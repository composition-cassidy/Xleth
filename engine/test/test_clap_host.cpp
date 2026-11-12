// test_clap_host - CLAP host conformance + threaded soak (P6, docs/PLUGIN_HOSTING_LOG.md).
//
//   test_clap_host <path\to\XlethTestClapGain.clap> [seconds = 8]
//
// Hosts the gain fixture through xleth::clap::ClapPluginFormat exactly as the
// engine does (format manager → ClapPluginInstance), then for `seconds`:
//   - an "audio" thread calls processBlock every 10 ms (480 samples @ 48 kHz);
//   - two producer threads (automation applier, UI) hammer the Gain parameter
//     with setValueNotifyingHost + gestures - the multi-producer path;
//   - the main thread pumps the JUCE message loop (the CLAP tick driver),
//     flips the hidden Latency parameter (restart path) and checks latency.
// Then: gain accuracy, state save/load, idle flush, teardown with the callback
// idle (main-thread stop) and running (audio-thread stop).
//
// Zero tolerance: host thread-check violations (xleth::clap counter, and the
// fixture's own OS-thread checks), allocations on the CLAP audio thread
// (global operator new hook, the test_effect_audio_thread_reset pattern),
// plugin → host notifications delivered off the main thread.
// Run a Debug build to also have every jassert active.

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_events/juce_events.h>

#include "audio/clap/ClapHost.h"
#include "audio/clap/ClapMainThread.h"
#include "audio/clap/ClapPluginFormat.h"
#include "audio/clap/ClapPluginInstance.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <vector>

// ── Audio-thread allocation hook ────────────────────────────────────────────
static std::atomic<long long> g_audioAllocs{ 0 };
static void countAlloc() noexcept
{
    if (xleth::clap::isAudioThread())
        g_audioAllocs.fetch_add(1, std::memory_order_relaxed);
}
void* operator new(std::size_t n)                                   { countAlloc(); void* p = std::malloc(n ? n : 1); if (!p) std::abort(); return p; }
void* operator new[](std::size_t n)                                 { countAlloc(); void* p = std::malloc(n ? n : 1); if (!p) std::abort(); return p; }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept   { countAlloc(); return std::malloc(n ? n : 1); }
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept { countAlloc(); return std::malloc(n ? n : 1); }
void  operator delete(void* p) noexcept                             { std::free(p); }
void  operator delete[](void* p) noexcept                           { std::free(p); }
void  operator delete(void* p, std::size_t) noexcept                { std::free(p); }
void  operator delete[](void* p, std::size_t) noexcept              { std::free(p); }

// ── Log capture ─────────────────────────────────────────────────────────────
static std::mutex               g_logMutex;
static std::vector<std::string> g_log;
static void captureLog(const char* line)
{
    std::lock_guard<std::mutex> lock(g_logMutex);
    g_log.emplace_back(line);
    std::printf("    | %s\n", line);
    std::fflush(stdout);
}
static bool logContains(const char* needle)
{
    std::lock_guard<std::mutex> lock(g_logMutex);
    for (const auto& l : g_log)
        if (l.find(needle) != std::string::npos)
            return true;
    return false;
}

static int g_failures = 0;
#define CHECK(cond, ...)                                                          \
    do { const bool ok_ = (cond);                                                 \
         std::printf("%s ", ok_ ? "[PASS]" : "[FAIL]"); std::printf(__VA_ARGS__); \
         std::printf("\n"); std::fflush(stdout); if (!ok_) ++g_failures; } while (0)

static void pumpFor(int ms)
{
    const auto end = juce::Time::getMillisecondCounter() + (juce::uint32)ms;
    while ((int)(end - juce::Time::getMillisecondCounter()) > 0)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
}

template <typename Pred>
static bool pumpUntil(Pred pred, int timeoutMs)
{
    const auto end = juce::Time::getMillisecondCounter() + (juce::uint32)timeoutMs;
    while (!pred())
    {
        if ((int)(end - juce::Time::getMillisecondCounter()) <= 0)
            return false;
        juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
    }
    return true;
}

struct MainThreadListener final : juce::AudioProcessorParameter::Listener
{
    std::atomic<int> calls{ 0 }, offMain{ 0 };
    void parameterValueChanged(int, float) override
    {
        ++calls;
        if (!juce::MessageManager::existsAndIsCurrentThread())
            ++offMain;
    }
    void parameterGestureChanged(int, bool) override {}
};

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::printf("usage: test_clap_host <XlethTestClapGain.clap> [seconds]\n");
        return 2;
    }
    const juce::String path = juce::File(juce::String(juce::CharPointer_UTF8(argv[1]))).getFullPathName();
    const int seconds = argc > 2 ? std::max(2, std::atoi(argv[2])) : 8;
#if JUCE_DEBUG
    std::printf("test_clap_host: DEBUG build (jassert active), %d s soak\n", seconds);
#else
    std::printf("test_clap_host: Release build, %d s soak\n", seconds);
#endif

    juce::ScopedJuceInitialiser_GUI juceInit;
    xleth::clap::setLogSink(&captureLog);

    // ── 1. Scan ────────────────────────────────────────────────────────────
    juce::PluginDescription desc;
    {
        xleth::clap::ClapPluginFormat format;
        juce::OwnedArray<juce::PluginDescription> found;
        format.findAllTypesForFile(found, path);
        CHECK(found.size() == 1, "scan: one type in the file (got %d)", found.size());
        if (found.isEmpty())
            return 1;
        desc = *found[0];
    }
    const auto expectedUid = (int)xleth::clap::ClapPluginFormat::idHash("com.xleth.test.clap-gain");
    CHECK(desc.pluginFormatName == "CLAP", "scan: pluginFormatName \"%s\"", desc.pluginFormatName.toRawUTF8());
    CHECK(desc.uniqueId == expectedUid && desc.deprecatedUid == expectedUid,
          "scan: uniqueId = deprecatedUid = FNV-1a-32(id) = %08x", (unsigned)desc.uniqueId);
    CHECK(desc.category == "audio-effect|utility|stereo", "scan: category \"%s\"", desc.category.toRawUTF8());
    CHECK(!desc.isInstrument && desc.numInputChannels == 2 && desc.numOutputChannels == 2,
          "scan: effect, %d in / %d out", desc.numInputChannels, desc.numOutputChannels);
    CHECK(desc.fileOrIdentifier.equalsIgnoreCase(path), "scan: fileOrIdentifier is the .clap path");

    // ── 2. Instantiate through a format manager, as the engine does ───────
    juce::AudioPluginFormatManager manager;
    manager.addFormat(new xleth::clap::ClapPluginFormat());
    juce::String error;
    auto instance = manager.createPluginInstance(desc, 48000.0, 480, error);
    CHECK(instance != nullptr, "instantiate (%s)", error.toRawUTF8());
    if (instance == nullptr)
        return 1;
    auto* clap = dynamic_cast<xleth::clap::ClapPluginInstance*>(instance.get());
    CHECK(clap != nullptr, "instance is a ClapPluginInstance");
    // P7: the fixture has a win32 embedded GUI. The editor itself is exercised in
    // xleth-editor-host (docs/PLUGIN_HOSTING_LOG.md P7), not in this console test.
    CHECK(instance->hasEditor() && clap != nullptr
              && clap->getGuiMode() == xleth::clap::ClapPluginInstance::GuiMode::embedded,
          "P7: hasEditor, win32 embedded");

    auto& params = instance->getParameters();
    CHECK(params.size() == 3, "3 parameters (got %d)", params.size());
    if (params.size() != 3 || clap == nullptr)
        return 1;
    auto* gain    = dynamic_cast<xleth::clap::ClapParameter*>(params[0]);
    auto* latency = dynamic_cast<xleth::clap::ClapParameter*>(params[1]);
    auto* peak    = dynamic_cast<xleth::clap::ClapParameter*>(params[2]);
    CHECK(gain && gain->getParameterID() == "0" && gain->isAutomatable(), "Gain: id \"0\", automatable");
    CHECK(latency && latency->isHidden() && latency->isDiscrete() && latency->getNumSteps() == 2
              && !latency->isAutomatable(), "Latency: hidden, stepped (2 steps), not automatable");
    CHECK(peak && peak->isReadOnly() && !peak->isAutomatable(), "Peak: read-only, not automatable");
    CHECK(gain->getText(gain->toNormalised(-6.0), 32) == "-6.0 dB", "value_to_text on the main thread: \"%s\"",
          gain->getText(gain->toNormalised(-6.0), 32).toRawUTF8());

    MainThreadListener peakListener;
    peak->addListener(&peakListener);

    instance->setRateAndBufferSizeDetails(48000.0, 480);
    instance->prepareToPlay(48000.0, 480);
    CHECK(clap->isActive() && instance->getLatencySamples() == 64, "activate: latency %d (expect 64)",
          instance->getLatencySamples());

    // ── 3. Threads ─────────────────────────────────────────────────────────
    std::atomic<bool>  stopAll{ false }, audioPaused{ false }, stopProducers{ false };
    std::atomic<float> lastPeak{ 0.0f };
    std::atomic<long long> blocks{ 0 };
    std::thread audio([&]
    {
        juce::AudioBuffer<float> buffer(2, 480);
        juce::MidiBuffer midi;
        double phase = 0.0;
        auto next = std::chrono::steady_clock::now();
        while (!stopAll.load())
        {
            next += std::chrono::milliseconds(10);
            if (!audioPaused.load())
            {
                for (int i = 0; i < 480; ++i)
                {
                    const float s = 0.5f * (float)std::sin(phase);
                    phase += 2.0 * juce::MathConstants<double>::pi * 440.0 / 48000.0;
                    buffer.setSample(0, i, s);
                    buffer.setSample(1, i, s);
                }
                instance->processBlock(buffer, midi);
                lastPeak.store(buffer.getMagnitude(0, 0, 480));
                ++blocks;
            }
            std::this_thread::sleep_until(next);
        }
    });
    // Only one producer opens gestures: JUCE's own debug check rejects two
    // overlapping beginChangeGesture() calls on one parameter.
    auto producer = [&](int periodMs, double rate, bool gestures)
    {
        double t = 0.0;
        int n = 0;
        while (!stopProducers.load())
        {
            if (gestures && n % 50 == 0) gain->beginChangeGesture();
            gain->setValueNotifyingHost((float)(0.5 + 0.5 * std::sin(t)));
            if (gestures && n % 50 == 49) gain->endChangeGesture();
            t += rate;
            ++n;
            std::this_thread::sleep_for(std::chrono::milliseconds(periodMs));
        }
        if (gestures && n % 50 != 0) gain->endChangeGesture();
    };
    std::thread applier(producer, 3, 0.05, true);   // the envelope/LFO applier
    std::thread ui(producer, 7, 0.13, false);       // a UI knob

    // ── 4. Soak with latency restarts ──────────────────────────────────────
    const int phaseMs = seconds * 1000 / 3;
    pumpFor(phaseMs);
    latency->setValueNotifyingHost(1.0f);   // hidden switch → plugin asks for a restart
    CHECK(pumpUntil([&] { return instance->getLatencySamples() == 256; }, 3000),
          "restart: latency 64 -> %d while audio runs", instance->getLatencySamples());
    pumpFor(phaseMs);
    latency->setValueNotifyingHost(0.0f);
    CHECK(pumpUntil([&] { return instance->getLatencySamples() == 64; }, 3000),
          "restart: latency 256 -> %d", instance->getLatencySamples());
    pumpFor(phaseMs);
    stopProducers = true;
    applier.join();
    ui.join();

    // ── 5. Gain accuracy (block-accurate), plugin → host notifications ─────
    gain->setValueNotifyingHost(gain->toNormalised(-6.0));
    pumpFor(400);
    const float expect = 0.5f * std::pow(10.0f, -6.0f / 20.0f);
    CHECK(std::abs(lastPeak.load() - expect) < 0.005f, "gain -6 dB: output peak %.4f (expect %.4f)",
          lastPeak.load(), expect);
    CHECK(peakListener.calls.load() > 0 && peakListener.offMain.load() == 0,
          "Peak (plugin -> host) notified %d time(s), %d off the main thread",
          peakListener.calls.load(), peakListener.offMain.load());

    // ── 6. State ───────────────────────────────────────────────────────────
    juce::MemoryBlock saved;
    instance->getStateInformation(saved);
    CHECK(saved.getSize() == 20, "state.save: %d bytes", (int)saved.getSize());
    gain->setValueNotifyingHost(gain->toNormalised(6.0));
    pumpFor(300);
    instance->setStateInformation(saved.getData(), (int)saved.getSize());
    pumpFor(300);
    CHECK(std::abs(gain->getCurrentPlain() - (-6.0)) < 1e-4 && std::abs(lastPeak.load() - expect) < 0.005f,
          "state.load: Gain back to %.2f dB, output %.4f", gain->getCurrentPlain(), lastPeak.load());

    // Callback idle: a change must still reach the plugin before a save (idle flush).
    audioPaused = true;
    pumpFor(200);
    gain->setValueNotifyingHost(gain->toNormalised(-12.0));
    juce::MemoryBlock idleSave;
    instance->getStateInformation(idleSave);
    double savedDb = 0.0;
    if (idleSave.getSize() == 20)
        std::memcpy(&savedDb, static_cast<const char*>(idleSave.getData()) + 4, 8);
    // JUCE carries normalised values as float: -12 dB round-trips to within ~3e-6 dB.
    CHECK(std::abs(savedDb - (-12.0)) < 1e-4, "idle flush: saved Gain %.6f dB (expect -12)", savedDb);

    // ── 7. Teardown rules ──────────────────────────────────────────────────
    auto statsBefore = clap->getStats();
    instance->releaseResources();   // callback idle → main thread stops processing as the audio thread
    auto stats = clap->getStats();
    CHECK(stats.stopsOnMainThread > statsBefore.stopsOnMainThread,
          "teardown, callback idle: stop_processing on the main thread (%llu)",
          (unsigned long long)stats.stopsOnMainThread);

    instance->prepareToPlay(48000.0, 480);
    audioPaused = false;
    pumpFor(300);
    statsBefore = clap->getStats();
    instance->releaseResources();   // callback running → audio thread stops processing
    stats = clap->getStats();
    CHECK(stats.stopsOnAudioThread > statsBefore.stopsOnAudioThread,
          "teardown, callback running: stop_processing on the audio thread (%llu)",
          (unsigned long long)stats.stopsOnAudioThread);

    stopAll = true;
    audio.join();
    peak->removeListener(&peakListener);
    std::printf("stats: %lld blocks, %llu process calls, %llu restarts, %llu param events in, "
                "%llu notifications out, %llu idle flushes (%llu main, %llu audio role)\n",
                blocks.load(), (unsigned long long)stats.processCalls, (unsigned long long)stats.restarts,
                (unsigned long long)stats.paramEventsIn, (unsigned long long)stats.paramNotificationsOut,
                (unsigned long long)(stats.flushesMain + stats.flushesAudioRole),
                (unsigned long long)stats.flushesMain, (unsigned long long)stats.flushesAudioRole);
    instance.reset();
    pumpFor(50);

    CHECK(stats.restarts >= 2, "restart path ran %llu time(s)", (unsigned long long)stats.restarts);
    CHECK(logContains("thread-check violations: 0"), "fixture: 0 thread-annotation violations");
    CHECK(logContains("first process() (logged from the audio thread)"), "audio-thread log reached the main thread");
    CHECK(xleth::clap::threadViolationCount() == 0, "host thread-check violations: %llu",
          (unsigned long long)xleth::clap::threadViolationCount());
    CHECK(g_audioAllocs.load() == 0, "allocations on the CLAP audio thread: %lld", g_audioAllocs.load());

    std::printf(g_failures == 0 ? "ALL TESTS PASSED\n" : "%d CHECK(S) FAILED\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
