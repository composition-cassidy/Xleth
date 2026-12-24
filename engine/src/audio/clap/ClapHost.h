#pragma once

// ─── ClapHost (P6) ───────────────────────────────────────────────────────────
// One clap_host_t plus the host-extension vtables, per plugin instance.
//
// Threading (CLAP's annotations are hard rules):
//   - is_main_thread  = juce::MessageManager::existsAndIsCurrentThread().
//   - is_audio_thread = a thread_local flag, set by ScopedAudioThread for the
//     duration of ClapPluginInstance::processBlock (whatever thread runs it,
//     including offline/export rendering) and for the few calls the main
//     thread makes while it holds the instance's audio role (teardown
//     stop_processing, an idle params.flush). CLAP allows the host to mark any
//     OS thread as the audio thread as long as only one is at a time.
//   - Every host callback a plugin may make from any thread ([thread-safe]:
//     request_restart, request_process, request_callback, request_flush, log)
//     only stores an atomic flag or writes a preallocated ring. The main-thread
//     tick (ClapMainThread.h) services the flags. No allocation, lock, logging
//     or callAsync happens on the audio thread.
//   - [main-thread] host callbacks (params.rescan, timer registration,
//     audio-ports.rescan) run inline: they are by definition on the main thread.

#include "audio/clap/ClapMainThread.h"

#include <clap/clap.h>

#include <juce_core/juce_core.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace xleth::clap {

// ── Thread identity ─────────────────────────────────────────────────────────
bool isMainThread() noexcept;
bool isAudioThread() noexcept;

// Marks the current OS thread as the CLAP audio thread for its lifetime.
class ScopedAudioThread
{
public:
    ScopedAudioThread() noexcept;
    ~ScopedAudioThread() noexcept;
    ScopedAudioThread(const ScopedAudioThread&) = delete;
    ScopedAudioThread& operator=(const ScopedAudioThread&) = delete;

private:
    bool previous_;
};

// ── Thread-rule checks ──────────────────────────────────────────────────────
// Host-side violations of a [main-thread] / [audio-thread] annotation. Counted
// in every build (process-wide, so a Release run can be checked); jassert in
// Debug. Logged once per site unless on the audio thread.
std::uint64_t threadViolationCount() noexcept;
void noteThreadViolation(const char* what, bool wantedMainThread) noexcept;

#define XLETH_CLAP_EXPECT_MAIN(what)                                          \
    do { if (! ::xleth::clap::isMainThread()) {                               \
        jassertfalse; ::xleth::clap::noteThreadViolation(what, true); } } while (0)
#define XLETH_CLAP_EXPECT_AUDIO(what)                                         \
    do { if (! ::xleth::clap::isAudioThread()) {                              \
        jassertfalse; ::xleth::clap::noteThreadViolation(what, false); } } while (0)

// printf-style logging through the sink. Never call on the audio thread.
void hostLog(const char* fmt, ...);

// ── Delegate (the JUCE instance) ────────────────────────────────────────────
// Every method is called on the main thread from the host's tick or from a
// [main-thread] host callback, and only after the instance attached itself.
// The windowing API plugin editors are embedded with on this system. JUCE's Linux
// windows are X11 (XWayland under Wayland), so X11 is what a plugin is offered.
#ifdef _WIN32
inline constexpr const char* kGuiWindowApi = CLAP_WINDOW_API_WIN32;
#else
inline constexpr const char* kGuiWindowApi = CLAP_WINDOW_API_X11;
#endif

class ClapHostDelegate
{
public:
    virtual ~ClapHostDelegate() = default;
    virtual void clapRescanParams(clap_param_rescan_flags flags) = 0;
    virtual void clapServiceMainThread(bool restartRequested, bool flushRequested) = 0;
};

// ── GUI (P7) ────────────────────────────────────────────────────────────────
// clap_host_gui_t calls are [thread-safe]: the host side only records them.
// The open ClapEditor (editor host process only) takes them on its main-thread
// tick. The one synchronous path is request_resize ON the main thread: CLAP says
// its return value must then mean "applied", so the handler resizes inline.
class ClapGuiHandler
{
public:
    virtual ~ClapGuiHandler() = default;
    // Main thread, inside host_gui.request_resize. Physical pixels (win32).
    virtual bool clapGuiResizeNow(std::uint32_t width, std::uint32_t height) = 0;
};

struct ClapGuiRequests
{
    bool          resize = false;
    std::uint32_t width = 0, height = 0;    // physical pixels, valid if resize
    bool          hintsChanged = false;
    bool          show = false, hide = false;
    bool          closed = false, closedDestroyed = false;
    bool any() const noexcept { return resize || hintsChanged || show || hide || closed; }
};

// ── ClapHost ────────────────────────────────────────────────────────────────
class ClapHost final : private MainThreadClient
{
public:
    // Main thread. `pluginName` is used for the [ClapPlugin:<name>] prefix.
    explicit ClapHost(const juce::String& pluginName);
    // Main thread, and only after plugin->destroy() (the clap_host_t must stay
    // valid until then).
    ~ClapHost() override;

    const clap_host_t* clapHost() const noexcept { return &host_; }
    const juce::String& getPluginName() const noexcept { return pluginName_; }

    // Main thread. Called right after create_plugin / after a successful
    // plugin->init(), and before plugin->destroy() respectively.
    void attachPlugin(const clap_plugin_t* plugin) noexcept;
    void markPluginInitialised();
    void detachPlugin() noexcept;

    void setDelegate(ClapHostDelegate* delegate) noexcept;

    // Set by the instance around plugin->activate(): latency.changed is only
    // legal while being activated.
    void setBeingActivated(bool b) noexcept { beingActivated_.store(b, std::memory_order_release); }
    bool takeLatencyChanged() noexcept { return latencyChanged_.exchange(false, std::memory_order_acq_rel); }

    // Audio thread: tail.changed was called; re-read the tail.
    bool takeTailChanged() noexcept { return tailChanged_.exchange(false, std::memory_order_acq_rel); }

    // Request flags a delegate may also raise itself (e.g. latency changed
    // outside activate → restart).
    void requestRestart() noexcept { restartRequested_.store(true, std::memory_order_release); }

    std::uint64_t getDroppedLogCount() const noexcept { return droppedLogs_.load(std::memory_order_relaxed); }

    // ── GUI (P7) ──
    // Main thread. The open editor attaches itself; nullptr when it closes.
    // Pending requests are discarded on attach and detach.
    void setGuiHandler(ClapGuiHandler* handler) noexcept;
    // Main thread: everything the plugin asked for since the last call.
    ClapGuiRequests takeGuiRequests() noexcept;
    // True once the plugin has called params.request_flush (any thread).
    bool hasEverRequestedFlush() const noexcept { return everRequestedFlush_.load(std::memory_order_acquire); }

private:
    void onMainThreadTick() override;
    void drainLogRing();
    void fireDueTimers();
    void writeLog(clap_log_severity severity, const char* msg);

    // ── clap_host_t callbacks ──
    static ClapHost* from(const clap_host_t* h) noexcept;
    static const void* CLAP_ABI cbGetExtension(const clap_host_t*, const char* id);
    static void CLAP_ABI cbRequestRestart(const clap_host_t*);
    static void CLAP_ABI cbRequestProcess(const clap_host_t*);
    static void CLAP_ABI cbRequestCallback(const clap_host_t*);
    // thread-check
    static bool CLAP_ABI cbIsMainThread(const clap_host_t*);
    static bool CLAP_ABI cbIsAudioThread(const clap_host_t*);
    // log
    static void CLAP_ABI cbLog(const clap_host_t*, clap_log_severity, const char*);
    // params
    static void CLAP_ABI cbParamsRescan(const clap_host_t*, clap_param_rescan_flags);
    static void CLAP_ABI cbParamsClear(const clap_host_t*, clap_id, clap_param_clear_flags);
    static void CLAP_ABI cbParamsRequestFlush(const clap_host_t*);
    // state
    static void CLAP_ABI cbStateMarkDirty(const clap_host_t*);
    // latency
    static void CLAP_ABI cbLatencyChanged(const clap_host_t*);
    // tail
    static void CLAP_ABI cbTailChanged(const clap_host_t*);
    // audio-ports
    static bool CLAP_ABI cbAudioPortsIsRescanFlagSupported(const clap_host_t*, uint32_t);
    static void CLAP_ABI cbAudioPortsRescan(const clap_host_t*, uint32_t);
    // timer-support
    static bool CLAP_ABI cbRegisterTimer(const clap_host_t*, uint32_t, clap_id*);
    static bool CLAP_ABI cbUnregisterTimer(const clap_host_t*, clap_id);
#ifndef _WIN32
    static bool CLAP_ABI cbRegisterFd(const clap_host_t*, int, clap_posix_fd_flags_t);
    static bool CLAP_ABI cbModifyFd(const clap_host_t*, int, clap_posix_fd_flags_t);
    static bool CLAP_ABI cbUnregisterFd(const clap_host_t*, int);
    void firePendingFds();
#endif
    // gui (P7)
    static void CLAP_ABI cbGuiResizeHintsChanged(const clap_host_t*);
    static bool CLAP_ABI cbGuiRequestResize(const clap_host_t*, uint32_t, uint32_t);
    static bool CLAP_ABI cbGuiRequestShow(const clap_host_t*);
    static bool CLAP_ABI cbGuiRequestHide(const clap_host_t*);
    static void CLAP_ABI cbGuiClosed(const clap_host_t*, bool);

    clap_host_t  host_{};
    juce::String pluginName_;
    std::string  pluginNameUtf8_;

    const clap_plugin_t*               plugin_      = nullptr;  // main thread
    const clap_plugin_timer_support_t* timerExt_    = nullptr;  // main thread
    bool                               initialised_ = false;    // main thread
    ClapHostDelegate*                  delegate_    = nullptr;  // main thread

    std::atomic<bool> restartRequested_{false};
    std::atomic<bool> callbackRequested_{false};
    std::atomic<bool> flushRequested_{false};
    std::atomic<bool> latencyChanged_{false};
    std::atomic<bool> tailChanged_{false};
    std::atomic<bool> beingActivated_{false};
    std::atomic<bool> everRequestedFlush_{false};

    // GUI (P7). The handler pointer is written on the main thread; other
    // threads only test it for null (to answer "acknowledged").
    std::atomic<ClapGuiHandler*> guiHandler_{nullptr};
    std::atomic<std::uint64_t>   guiResizeSize_{0};     // (width << 32) | height
    std::atomic<bool>            guiResizePending_{false};
    std::atomic<bool>            guiHintsChanged_{false};
    std::atomic<bool>            guiShow_{false}, guiHide_{false};
    std::atomic<bool>            guiClosed_{false}, guiClosedDestroyed_{false};

    bool loggedStructuralPortsRescan_ = false;   // main thread
    bool loggedLatencyOutsideActivate_ = false;  // main thread

    // ── Audio-thread log ring (SPSC: the audio role is exclusive per instance) ──
    struct LogSlot { clap_log_severity severity; char text[248]; };
    static constexpr std::uint32_t kLogSlots = 32;
    LogSlot                    logSlots_[kLogSlots]{};
    std::atomic<std::uint32_t> logHead_{0};   // written by the producer
    std::atomic<std::uint32_t> logTail_{0};   // written by the main thread
    std::atomic<std::uint64_t> droppedLogs_{0};

    // ── Timers (main thread) ──
    struct TimerEntry { clap_id id; std::uint32_t periodMs; double nextDueMs; };
    std::vector<TimerEntry> timers_;
#ifndef _WIN32
    // posix-fd-support: how Linux plugin GUIs receive their X11 events. Main thread.
    const clap_plugin_posix_fd_support_t* fdExt_ = nullptr;
    struct FdEntry { int fd; clap_posix_fd_flags_t flags; };
    std::vector<FdEntry> fds_;
#endif
    clap_id nextTimerId_ = 1;
};

} // namespace xleth::clap
