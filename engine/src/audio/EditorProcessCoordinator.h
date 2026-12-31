#pragma once

// EditorProcessCoordinator — coordinator side of the out-of-process VST editor IPC.
//
// Spawns xleth-editor-host.exe as a JUCE ChildProcessWorker, sends it an INIT
// message with the full PluginDescription and state, and handles VERS / REDY /
// CLSD / ERR_.
//
// EDIT-03 additions: bidirectional parameter sync.
//   worker plugin → PARM/STAT → editor process's plugin instance
//   editor knob → PARM       → worker plugin instance
//
// Loop prevention: each side suppresses the echo of changes it just applied via
// a mutex-protected suppressedParams_ set. See suppressNextChange() / ParamSyncListener.
//
// Threading model:
//   handleMessageFromWorker / handleConnectionLost: ChildProcess poll thread
//   PARM / STAT applies: direct on poll thread (no callAsync — see .cpp for rationale)
//   REDY / CLSD / ERR_ callbacks (onReady_ / onClosed_): run directly on the poll
//     thread — the worker process never pumps the JUCE message queue
//   ParamSyncListener::audioProcessorParameterChanged: may fire from any thread;
//     dispatches IPC sends via callAsync (RT-safe) — separate from inbound apply path

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>

class GuardedPluginWrapper;

// UID token used to match this coordinator with the editor-host worker.
// MUST match kEditorHostUID in EditorHostMain.cpp.
static constexpr const char* kEditorHostUID = "XlethEditorHost";

// INIT protocol version (P2). MUST match kEditorProtocolVersion in
// EditorHostMain.cpp. Bump on any INIT payload change.
static constexpr int kEditorProtocolVersion = 4;   // 4: PARM / STAT say whether the user made the change

// ─── Close-path profiling ─────────────────────────────────────────────────────
// g_closeProfile_t0 is set the instant CLSD/ERR_ arrives from the editor-host.
// All [CloseProfile] stages in any TU are relative to this timestamp.
// g_closeProfileActive is set true on CLSD and cleared on the next openPluginEditor
// call so the "new_open_arrived" stage is only logged after a real close.

extern std::chrono::high_resolution_clock::time_point g_closeProfile_t0;
extern bool                                            g_closeProfileActive;

#define CPLOG(stage) \
    do { \
        double _cpm = std::chrono::duration<double, std::milli>( \
            std::chrono::high_resolution_clock::now() - g_closeProfile_t0).count(); \
        std::fprintf(stderr, "[CloseProfile] stage=%s elapsed_ms=%.3f\n", (stage), _cpm); \
        std::fflush(stderr); \
    } while (0)

// ─── Message protocol (all tags are 4 chars) ──────────────────────────────────
//
// Coordinator → Worker:
//   INIT (protocol v2, P2) — one "key=value" per line, `desc` LAST (its value
//   runs to the end of the message):
//     INIT\nprotocolVersion=2\nsampleRate=<double>\nblockSize=<int>
//         \nparentHwnd=<hex or empty>\nstate=<base64 or empty>
//         \ndesc=<PluginDescription::createXml(), single line>
//   (v1 was INIT\n<pluginPath>\n<stateBase64>\n<parentHwndHex>. A v1 host reads
//   "protocolVersion=2" as a plugin path and fails fast with ERR_.)
//   CLOS      (no payload)
//   PARM\n<paramIndex>\n<normalizedValue>
//   STAT\n<stateBase64>
//   STRM\n<shmName>\n<sampleRate>\n<blockSize>
//   STOP      (no payload)   — stop audio streaming, release editor-side plugin
//
// Worker → Coordinator:
//   VERS\n<protocolVersion>   (v2+: sent as soon as a valid INIT is accepted)
//   REDY\n<W>x<H>
//   CLSD      (editor closed by user)
//   ERR_\n<message>          ("protocol-mismatch": INIT version missing/different)
//   PARM\n<paramIndex>\n<normalizedValue>\n<1 = made by the user, 0 = by the plugin>
//   STAT\n<stateBase64>\n<1 | 0, as above>
//
// Version guard: an ERR_ before any VERS, or ERR_ "protocol-mismatch", means the
// exe and the engine disagree on INIT — a stale xleth-editor-host.exe next to a
// fresh .node (or the reverse). isProtocolMismatch() reports it.

class EditorProcessCoordinator : public juce::ChildProcessCoordinator
{
public:
    // workerPlugin: the plugin instance running in the AudioGraph. Pass nullptr
    // in test mode (EDIT-02/03 test) — param sync is silently skipped.
    explicit EditorProcessCoordinator(juce::AudioPluginInstance* workerPlugin = nullptr,
                                      GuardedPluginWrapper* workerWrapper = nullptr);
    ~EditorProcessCoordinator() override;

    // ── Lifecycle ─────────────────────────────────────────────────────────────

    // Launches xleth-editor-host.exe and sends the INIT (v2) message.
    //   editorHostExe  : path to xleth-editor-host.exe
    //   desc           : the EXACT description of the hosted plugin (multi-class
    //                    VST3 bundles / shells: the right class, not descriptions[0])
    //   sampleRate/blockSize : the engine's current values
    //   stateBase64    : base64-encoded plugin state (empty = no state restore)
    //   parentHwndHex  : uppercase hex HWND of the main Xleth window; empty = no parenting
    bool start(const juce::File&              editorHostExe,
               const juce::PluginDescription& desc,
               double                         sampleRate,
               int                            blockSize,
               const juce::String&            stateBase64,
               const juce::String&            parentHwndHex = juce::String());

    // Builds the INIT v2 payload (public for tests).
    static juce::String buildInitMessage(const juce::PluginDescription& desc,
                                         double sampleRate, int blockSize,
                                         const juce::String& stateBase64,
                                         const juce::String& parentHwndHex);

    // Sends CLOS. Non-blocking — worker sends CLSD back → onClosed_ fires.
    void close();

    // ── Plugin wiring ─────────────────────────────────────────────────────────

    // Attach (or replace) the worker plugin for param sync.
    // Must be called on the message thread. Safe to call with nullptr to detach.
    void setWorkerPlugin(juce::AudioPluginInstance* plugin);

    // ── Outbound param sync ───────────────────────────────────────────────────

    // Push a single param change from the worker to the editor process.
    // Called by ParamSyncListener when the worker's plugin emits a param change
    // that originated locally (not from an incoming PARM echo).
    // Safe to call from any thread (sends on calling thread; pipe is thread-safe).
    void sendParamChange(int paramIndex, float normalizedValue);

    // Push full plugin state from the worker to the editor (e.g. preset load).
    void sendStateChange(const juce::MemoryBlock& stateBlock);

    // ── Audio stream control ─────────────────────────────────────────────────
    // Tells the editor-host to open the named shared-memory ring and start a
    // pump thread feeding its plugin instance. Call AFTER the worker-side
    // GuardedPluginWrapper::enableAudioStream (the ring must already exist).
    void sendStreamStart(const std::string& shmName,
                         int                sampleRate,
                         int                blockSize);

    // Tells the editor-host to stop the pump thread and releaseResources on
    // its plugin. Send BEFORE disabling the worker-side stream.
    void sendStreamStop();

    // ── State queries ─────────────────────────────────────────────────────────

    bool        isEditorReady()   const { return editorReady_.load();  }
    bool        isEditorClosed()  const { return editorClosed_.load(); }
    // The user closed the window; the host keeps the plugin loaded (HIDN) so
    // show() brings it back without a cold load.
    bool        isEditorHidden()  const { return editorHidden_.load(); }
    void        show();
    void        bringToFront();   // already open: raise its window (FRNT)
    // Main thread. After this no queued STAT apply touches the worker plugin
    // (call before the plugin can go away; the destructor calls it too).
    void        stopApplying();
    std::string getErrorMessage() const { return errorMessage_;        }
    // True when the editor host rejected (or could not parse) our INIT version.
    bool        isProtocolMismatch() const { return protocolMismatch_.load(); }

    // ── Callbacks (set before calling start()) ───────────────────────────────
    std::function<void(int w, int h)> onReady_;
    std::function<void()>             onClosed_;
    std::function<void()>             onHidden_;
    std::function<void(std::uint64_t latencyPublishCountBefore)> onWorkerPluginMutated_;
    // The user changed something in the plugin's window. Called after the change is
    // applied, on the IPC poll thread (a parameter) or the main thread (a state).
    std::function<void()>             onUserEdit_;

private:
    // ── IPC overrides ─────────────────────────────────────────────────────────
    void handleMessageFromWorker(const juce::MemoryBlock&) override;
    void handleConnectionLost()                            override;

    // ── Param sync listener (nested — defined in .cpp) ────────────────────────
    class ParamSyncListener;
    std::unique_ptr<ParamSyncListener> paramListener_;

    // ── State ─────────────────────────────────────────────────────────────────
    juce::AudioPluginInstance* workerPlugin_ {nullptr};
    GuardedPluginWrapper*      workerWrapper_ {nullptr};

    int         editorWidth_   {0};
    int         editorHeight_  {0};
    std::string errorMessage_;

    std::atomic<bool> editorReady_  {false};
    std::atomic<bool> editorClosed_ {false};
    std::atomic<bool> editorHidden_ {false};
    std::atomic<bool> protocolAcked_    {false};   // VERS received
    std::atomic<bool> protocolMismatch_ {false};

    // Set at the top of start() so handleMessageFromWorker can report elapsed
    // time from INIT-sent to REDY-received in [OpenProfile] lines.
    std::chrono::high_resolution_clock::time_point openStart_;

    // Serialises PARM/STAT applies (poll thread) against plugin pointer mutations
    // and destructor teardown (main thread). Must be recursive_mutex: setValueNotifyingHost
    // fires listeners synchronously, and a listener (including ParamSyncListener itself)
    // may re-enter an apply path on the same thread.
    std::recursive_mutex applyMutex_;

    // STAT is applied on the main thread (see the STAT handler). The queued task
    // outlives nothing: it checks this flag under the lock first.
    struct Life { std::mutex m; bool alive = true; };
    std::shared_ptr<Life> life_ = std::make_shared<Life>();
    void applyStateFromEditor(const juce::MemoryBlock& state, bool byUser);

    // ── Worker → editor PARM sender (P7) ─────────────────────────────────────
    // The worker plugin's listener fires on whatever thread changed the value
    // (RPC, envelope/LFO applier, the CLAP main tick, a VST3 audio callback).
    // It used to hand the send to MessageManager::callAsync, which never runs
    // in the engine worker (libuv does not pump JUCE's queue), so automation
    // never reached the editor. Values are now coalesced per parameter index
    // (latest wins) and sent from this thread.
    void queueParamToEditor(int paramIndex, float normalizedValue);
    void paramSenderLoop();
    std::mutex              outMutex_;
    std::condition_variable outCv_;
    std::map<int, float>    outPending_;
    bool                    outStop_ {false};
    std::thread             outThread_;

    // Serialises this coordinator's own IPC writes (sender thread vs the
    // message thread's INIT/CLOS/STRM/STOP/STAT): JUCE's pipe write only takes
    // a read lock, so two writers could interleave one message's bytes.
    bool sendSerialised(const juce::MemoryBlock& mb);
    std::mutex              sendMutex_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(EditorProcessCoordinator)
};
