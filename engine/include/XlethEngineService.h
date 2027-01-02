#pragma once

#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <functional>
#include <string>

// Process-wide orchestration facade shared by native hosts. The implementation
// deliberately keeps command handlers translation-unit local: they own several
// long-lived worker threads and pointer graphs whose addresses must remain stable.
// Public callers see one structured dispatch boundary and no host-runtime types.
class XlethEngineService
{
public:
    static XlethEngineService& getInstance();

    nlohmann::json dispatch(const std::string& method,
                            const nlohmann::json& args);

    // The engine's own upkeep: audio-device recovery, finished PREP bakes, freed
    // samplers and sample tables, lost clip renders. The host calls this about
    // every 10 ms ON THE THREAD THAT CALLS dispatch(); each job keeps its own
    // slower rate. Does nothing before initialize and after shutdown.
    void tick();

    // ── Events (ENGINE_API.md) ────────────────────────────────────────────────
    // Receives one event for the UI: its name, its number and its value. Called on
    // whichever thread the event happened, one at a time; it must not wait for the
    // UI and must not call back into the service. Set it once, before initialize.
    using EventSink = std::function<void(const std::string& name, std::uint64_t number,
                                         const nlohmann::json& data)>;
    void setEventSink(EventSink sink);
    // The UI has dealt with event `number`, so the next value of the same event may
    // be sent. From any thread, also while dispatch() is busy.
    void acknowledgeEvent(std::uint64_t number);

    // ── Audio-health diagnostic trace sink (read-only instrumentation) ────────
    // Thread-safe. Writes the bracket-tagged line to stderr (so it lands in the
    // host's engine log) and, when the XLETH_AUDIO_TRACE env var is set, also
    // appends it to a trace file. If XLETH_AUDIO_TRACE=="1" the file defaults to
    // <temp>/xleth-audio-trace.log; otherwise its value is used as the path.
    // Used by the engine's 1s health sampler so the whole per-second trace
    // lands in one file.
    static void audioTrace(const std::string& line);
    static bool audioTraceEnabled();

private:
    XlethEngineService() = default;
    ~XlethEngineService() = default;

    XlethEngineService(const XlethEngineService&) = delete;
    XlethEngineService& operator=(const XlethEngineService&) = delete;
};
