// xleth-engine.exe: the engine without Node. It runs the same XlethEngineService
// as bridge/src/XlethAddon.cpp and talks to one UI process over a named pipe.
//
//   request  {"id":7,"m":"timeline_getClips","a":[...]}
//   reply    {"id":7,"r":...}  |  {"id":7,"e":"message"}  |  {"id":7,"e":"...","unknown":true}
//   ready    {"ev":"ready","v":1}
//   event    {"ev":"transport","n":12,"d":{...}}, answered with {"ack":12}
//
// "x":true on a reply or event means it holds WireFormat.h markers. The UI starts
// this process with a new pipe name and a one-time token in the environment, and its
// first message is {"token":"...","v":1}. ENGINE_API.md is the full description.
//
// Threads: main() owns the engine. It alone calls initialize, every command and
// the 10 ms upkeep. The reader thread only fills the inbox and passes on "ack"s.
// stdout and stderr stay free for the engine's own log lines.

#include "EnginePipe.h"
#include "WireFormat.h"

#include "XlethEngineService.h"
#include "audio/clap/ClapMainThread.h"

#include <algorithm>
#include <chrono>
#include <clocale>
#include <cstdio>
#include <exception>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace
{
constexpr int kProtocolVersion = 1;
constexpr unsigned kConnectMs = 30'000;    // no UI by then: it died while starting us
constexpr unsigned kHandshakeMs = 5'000;
constexpr unsigned kStuckMs = 5'000;       // a call still running this long after the UI went
constexpr auto kTick = std::chrono::milliseconds(10);

enum ExitCode { kOk = 0, kBadLaunch = 2, kNoPipe = 3, kNoClient = 4, kStuck = 5 };

// Skips static destructors and DLL detach: plugins and drivers are still loaded,
// and killWorker() ends the Node host the same way.
[[noreturn]] void endProcess(int code)
{
    std::fflush(nullptr);
    ::TerminateProcess(::GetCurrentProcess(), static_cast<UINT>(code));
    std::abort();
}

std::wstring takeEnvironment(const wchar_t* name)
{
    wchar_t value[512] = {};
    const DWORD length = ::GetEnvironmentVariableW(name, value, 512);
    ::SetEnvironmentVariableW(name, nullptr);   // plugins and child processes do not need it
    return length > 0 && length < 512 ? std::wstring(value, length) : std::wstring();
}

// Names the Node addon exports for older callers.
const std::string& serviceName(const std::string& method)
{
    static const std::unordered_map<std::string, std::string> aliases {
        { "transport_getState",                  "getTransportState" },
        { "sync_getStats",                       "getSyncStats" },
        { "getAudioPerformanceTelemetry",        "audio_getAudioPerformanceTelemetry" },
        { "startAudioPerformanceCapture",        "audio_startAudioPerformanceCapture" },
        { "stopAudioPerformanceCapture",         "audio_stopAudioPerformanceCapture" },
        { "exportAudioPerformanceCaptureReport", "audio_exportAudioPerformanceCaptureReport" },
        { "captureAudioPerformanceReport",       "audio_captureAudioPerformanceReport" },
    };
    const auto hit = aliases.find(method);
    return hit == aliases.end() ? method : hit->second;
}

struct Request
{
    nlohmann::json message;
    std::string binary;
    // Waveform reads arrive in bursts, so they run after everything else that is
    // already waiting (ui/worker-dispatch-priority.js does this for the Node host).
    bool isWaveform() const { return message.value("m", std::string{}).starts_with("waveform_"); }
};

struct Inbox
{
    std::mutex mutex;
    std::vector<Request> requests;
    bool closed = false;
    HANDLE changed = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
};

void readRequests(EnginePipe& pipe, Inbox& inbox)
{
    for (EnginePipe::Message in; pipe.read(in, INFINITE); in = {})
    {
        Request request{ nlohmann::json::parse(in.json, nullptr, false), std::move(in.binary) };
        if (request.message.is_object() && request.message.contains("ack"))
        {
            const auto& number = request.message["ack"];
            if (number.is_number_unsigned())
                XlethEngineService::getInstance().acknowledgeEvent(number.get<std::uint64_t>());
            continue;
        }
        if (!request.message.is_object() || !request.message.contains("id"))
        {
            std::fprintf(stderr, "[EngineHost] unreadable request, closing\n");
            break;
        }
        {
            std::lock_guard<std::mutex> lock(inbox.mutex);
            inbox.requests.push_back(std::move(request));
        }
        ::SetEvent(inbox.changed);
    }

    std::fprintf(stderr, "[EngineHost] the connection to the UI ended\n");

    // The UI has gone. Let the calls it already sent finish (one may be a save), but
    // never outlive the UI because a plugin is stuck.
    {
        std::lock_guard<std::mutex> lock(inbox.mutex);
        inbox.closed = true;
    }
    ::SetEvent(inbox.changed);
    ::Sleep(kStuckMs);
    std::fprintf(stderr, "[EngineHost] still busy %u ms after the UI went away, ending\n", kStuckMs);
    endProcess(kStuck);
}

void answer(EnginePipe& pipe, Request& request)
{
    auto reply = nlohmann::json::object({ {"id", request.message["id"]} });
    std::string binary;
    try
    {
        const auto method = request.message.at("m").get<std::string>();
        // It would keep writing frames to the caller's memory after this reply.
        if (method == "initFrameOutput")
            throw std::runtime_error("initFrameOutput needs the caller's own memory, use initVideoSharedMemory");
        auto args = nlohmann::json::array();
        if (request.message.contains("a")) args = std::move(request.message["a"]);
        wire::unpack(args, request.binary);
        // host_echo is for the tests: what a value looks like after both trips.
        auto result = method == "host_echo"
            ? std::move(args)
            : XlethEngineService::getInstance().dispatch(serviceName(method), args);
        if (wire::pack(result, binary)) reply["x"] = true;
        reply["r"] = std::move(result);
    }
    catch (const std::exception& error)
    {
        binary.clear();
        const std::string text = error.what();
        reply = { {"id", request.message["id"]}, {"e", text} };
        if (text.starts_with("Unknown engine command: ")) reply["unknown"] = true;
    }
    auto json = reply.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    if (json.size() + binary.size() > EnginePipe::kMaxMessageBytes)
    {
        json = nlohmann::json{ {"id", request.message["id"]}, {"e", "the reply is too large to send"} }.dump();
        binary.clear();
    }
    pipe.send(json, binary);
}

void sendEvent(EnginePipe& pipe, const std::string& name, std::uint64_t number, nlohmann::json data)
{
    std::string binary;
    auto message = nlohmann::json::object({ {"ev", name}, {"n", number} });
    if (wire::pack(data, binary)) message["x"] = true;
    message["d"] = std::move(data);
    pipe.send(message.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace), binary);
}

bool acceptUi(EnginePipe& pipe, const std::wstring& token)
{
    const auto deadline = ::GetTickCount64() + kConnectMs;
    for (auto now = ::GetTickCount64(); now < deadline; now = ::GetTickCount64())
    {
        if (!pipe.accept(static_cast<unsigned>(deadline - now))) return false;
        EnginePipe::Message hello;
        if (pipe.read(hello, kHandshakeMs))
        {
            const auto message = nlohmann::json::parse(hello.json, nullptr, false);
            const auto given = message.is_object() ? message.value("token", std::string{}) : std::string{};
            if (std::wstring(given.begin(), given.end()) == token && message.value("v", 0) == kProtocolVersion)
                return true;
            std::fprintf(stderr, "[EngineHost] refused a client: wrong token or version\n");
        }
        pipe.disconnect();
    }
    return false;
}
} // namespace

int main()
{
    // What node.exe and the addon's Init set up. No crash or missing-DLL box may
    // sit in front of the UI: a plugin's copy protection raised one while loading
    // and the engine stayed blocked behind it.
    ::SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    // Every path in the engine is UTF-8.
    std::setlocale(LC_CTYPE, ".UTF-8");

    const std::wstring name = takeEnvironment(L"XLETH_ENGINE_PIPE");
    const std::wstring token = takeEnvironment(L"XLETH_ENGINE_TOKEN");
    if (name.empty() || token.empty())
    {
        std::fprintf(stderr, "xleth-engine.exe is part of XLETH and is started by it.\n");
        return kBadLaunch;
    }

    EnginePipe pipe;
    std::string error;
    if (!pipe.create(name, error))
    {
        std::fprintf(stderr, "[EngineHost] %s\n", error.c_str());
        return kNoPipe;
    }
    if (!acceptUi(pipe, token))
    {
        std::fprintf(stderr, "[EngineHost] no UI connected\n");
        return kNoClient;
    }

    // Nothing here pumps Windows messages, exactly as in the Node host: JUCE's
    // timers and callAsync stay asleep (docs/ENGINE_HOST_PLAN.md, "Message loop").
    xleth::clap::useExternalMainThreadPump();

    XlethEngineService::getInstance().setEventSink(
        [&pipe](const std::string& event, std::uint64_t number, const nlohmann::json& data)
        { sendEvent(pipe, event, number, data); });

    Inbox inbox;
    std::thread([&] { readRequests(pipe, inbox); }).detach();   // ends with the process
    pipe.send(nlohmann::json{ {"ev", "ready"}, {"v", kProtocolVersion} }.dump(), {});

    using Clock = std::chrono::steady_clock;
    auto nextTick = Clock::now() + kTick;
    for (;;)
    {
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(nextTick - Clock::now()).count();
        ::WaitForSingleObject(inbox.changed, left > 0 ? static_cast<DWORD>(left) : 0);

        std::vector<Request> batch;
        bool closed = false;
        {
            std::lock_guard<std::mutex> lock(inbox.mutex);
            batch.swap(inbox.requests);
            closed = inbox.closed;
        }
        std::stable_partition(batch.begin(), batch.end(), [](const Request& r) { return !r.isWaveform(); });
        for (auto& request : batch) answer(pipe, request);
        if (closed) endProcess(kOk);

        if (Clock::now() >= nextTick)
        {
            xleth::clap::pumpMainThread();
            XlethEngineService::getInstance().tick();
            nextTick = Clock::now() + kTick;
        }
    }
}
