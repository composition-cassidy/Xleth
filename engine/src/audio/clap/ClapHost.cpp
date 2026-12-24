#include "audio/clap/ClapHost.h"

#include <juce_events/juce_events.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>

#ifndef _WIN32
 #include <poll.h>
#endif

namespace xleth::clap {

// ── Thread identity ─────────────────────────────────────────────────────────

namespace {
thread_local bool t_isClapAudioThread = false;

std::atomic<std::uint64_t> g_threadViolations{0};
std::mutex                 g_violationLogMutex;   // never taken on the audio thread
std::set<const void*>      g_violationSitesLogged;

const char* severityName(clap_log_severity s)
{
    switch (s)
    {
        case CLAP_LOG_DEBUG:               return "debug";
        case CLAP_LOG_INFO:                return "info";
        case CLAP_LOG_WARNING:             return "warning";
        case CLAP_LOG_ERROR:               return "error";
        case CLAP_LOG_FATAL:               return "fatal";
        case CLAP_LOG_HOST_MISBEHAVING:    return "host-misbehaving";
        case CLAP_LOG_PLUGIN_MISBEHAVING:  return "plugin-misbehaving";
        default:                           return "log";
    }
}
} // namespace

bool isMainThread() noexcept
{
    return juce::MessageManager::existsAndIsCurrentThread();
}

bool isAudioThread() noexcept
{
    return t_isClapAudioThread;
}

ScopedAudioThread::ScopedAudioThread() noexcept : previous_(t_isClapAudioThread)
{
    t_isClapAudioThread = true;
}

ScopedAudioThread::~ScopedAudioThread() noexcept
{
    t_isClapAudioThread = previous_;
}

std::uint64_t threadViolationCount() noexcept
{
    return g_threadViolations.load(std::memory_order_relaxed);
}

void noteThreadViolation(const char* what, bool wantedMainThread) noexcept
{
    g_threadViolations.fetch_add(1, std::memory_order_relaxed);
    if (t_isClapAudioThread)
        return;   // no logging on the audio path; the counter is the evidence
    {
        std::lock_guard<std::mutex> lock(g_violationLogMutex);
        if (!g_violationSitesLogged.insert(what).second)
            return;
    }
    hostLog("[ClapHost] THREAD-CHECK VIOLATION: %s expects the %s thread",
            what, wantedMainThread ? "main" : "audio");
}

void hostLog(const char* fmt, ...)
{
    if (t_isClapAudioThread)
        return;
    char buf[1536];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    logLine(buf);
}

// ── ClapHost ────────────────────────────────────────────────────────────────

ClapHost::ClapHost(const juce::String& pluginName)
    : pluginName_(pluginName), pluginNameUtf8_(pluginName.toStdString())
{
    host_.clap_version     = CLAP_VERSION;
    host_.host_data        = this;
    host_.name             = "XLETH";
    host_.vendor           = "XLETH";
    host_.url              = "";
    host_.version          = "1.0.0";
    host_.get_extension    = &ClapHost::cbGetExtension;
    host_.request_restart  = &ClapHost::cbRequestRestart;
    host_.request_process  = &ClapHost::cbRequestProcess;
    host_.request_callback = &ClapHost::cbRequestCallback;

    XLETH_CLAP_EXPECT_MAIN("ClapHost::ClapHost");
    registerMainThreadClient(this);
}

ClapHost::~ClapHost()
{
    XLETH_CLAP_EXPECT_MAIN("ClapHost::~ClapHost");
    unregisterMainThreadClient(this);
    drainLogRing();
    if (droppedLogs_.load(std::memory_order_relaxed) > 0)
        hostLog("[ClapPlugin:%s] %llu audio-thread log line(s) dropped (ring full)",
                pluginNameUtf8_.c_str(),
                (unsigned long long)droppedLogs_.load(std::memory_order_relaxed));
}

void ClapHost::attachPlugin(const clap_plugin_t* plugin) noexcept
{
    plugin_ = plugin;
}

void ClapHost::markPluginInitialised()
{
    XLETH_CLAP_EXPECT_MAIN("ClapHost::markPluginInitialised");
    initialised_ = true;
    if (plugin_ != nullptr && plugin_->get_extension != nullptr)
        timerExt_ = static_cast<const clap_plugin_timer_support_t*>(
            plugin_->get_extension(plugin_, CLAP_EXT_TIMER_SUPPORT));
#ifndef _WIN32
    if (plugin_ != nullptr && plugin_->get_extension != nullptr)
        fdExt_ = static_cast<const clap_plugin_posix_fd_support_t*>(
            plugin_->get_extension(plugin_, CLAP_EXT_POSIX_FD_SUPPORT));
#endif
}

void ClapHost::detachPlugin() noexcept
{
    initialised_ = false;
    plugin_      = nullptr;
    timerExt_    = nullptr;
    timers_.clear();
#ifndef _WIN32
    fdExt_ = nullptr;
    fds_.clear();
#endif
}

void ClapHost::setDelegate(ClapHostDelegate* delegate) noexcept
{
    delegate_ = delegate;
}

ClapHost* ClapHost::from(const clap_host_t* h) noexcept
{
    return h != nullptr ? static_cast<ClapHost*>(h->host_data) : nullptr;
}

// ── Main-thread tick ────────────────────────────────────────────────────────

void ClapHost::onMainThreadTick()
{
    drainLogRing();

    if (plugin_ != nullptr && initialised_)
    {
        if (callbackRequested_.exchange(false, std::memory_order_acq_rel)
            && plugin_->on_main_thread != nullptr)
            plugin_->on_main_thread(plugin_);
        fireDueTimers();
#ifndef _WIN32
        firePendingFds();
#endif
    }

    if (delegate_ == nullptr)
        return;   // not attached yet (between init and the instance): flags stay set

    const bool restart = restartRequested_.exchange(false, std::memory_order_acq_rel);
    const bool flush   = flushRequested_.exchange(false, std::memory_order_acq_rel);
    delegate_->clapServiceMainThread(restart, flush);
}

void ClapHost::drainLogRing()
{
    auto tail = logTail_.load(std::memory_order_relaxed);
    const auto head = logHead_.load(std::memory_order_acquire);
    while (tail != head)
    {
        const auto& slot = logSlots_[tail % kLogSlots];
        writeLog(slot.severity, slot.text);
        ++tail;
    }
    logTail_.store(tail, std::memory_order_release);
}

void ClapHost::fireDueTimers()
{
    if (timerExt_ == nullptr || timerExt_->on_timer == nullptr || timers_.empty())
        return;

    const double now = juce::Time::getMillisecondCounterHiRes();
    std::vector<clap_id> due;
    for (const auto& t : timers_)
        if (now >= t.nextDueMs)
            due.push_back(t.id);

    for (const clap_id id : due)
    {
        auto it = std::find_if(timers_.begin(), timers_.end(),
                               [id](const TimerEntry& t) { return t.id == id; });
        if (it == timers_.end())
            continue;   // unregistered by an earlier on_timer in this tick
        it->nextDueMs = now + it->periodMs;
        timerExt_->on_timer(plugin_, id);
        if (plugin_ == nullptr || timerExt_ == nullptr)
            return;
    }
}

#ifndef _WIN32
// Polled from the ~10 ms main tick, which both processes run (the engine worker
// has no JUCE event loop to register with).
void ClapHost::firePendingFds()
{
    if (plugin_ == nullptr || fdExt_ == nullptr || fdExt_->on_fd == nullptr || fds_.empty())
        return;

    std::vector<pollfd> polled;
    polled.reserve(fds_.size());
    for (const auto& e : fds_)
    {
        short events = 0;
        if (e.flags & CLAP_POSIX_FD_READ)  events |= POLLIN;
        if (e.flags & CLAP_POSIX_FD_WRITE) events |= POLLOUT;
        polled.push_back({ e.fd, events, 0 });
    }
    if (::poll(polled.data(), static_cast<nfds_t>(polled.size()), 0) <= 0)
        return;

    for (const auto& p : polled)
    {
        clap_posix_fd_flags_t flags = 0;
        if (p.revents & POLLIN)                          flags |= CLAP_POSIX_FD_READ;
        if (p.revents & POLLOUT)                         flags |= CLAP_POSIX_FD_WRITE;
        if (p.revents & (POLLERR | POLLHUP | POLLNVAL))  flags |= CLAP_POSIX_FD_ERROR;
        if (flags == 0)
            continue;
        // An earlier on_fd in this tick may have unregistered it.
        if (std::none_of(fds_.begin(), fds_.end(), [&p](const FdEntry& e) { return e.fd == p.fd; }))
            continue;
        fdExt_->on_fd(plugin_, p.fd, flags);
        if (plugin_ == nullptr || fdExt_ == nullptr)
            return;
    }
}
#endif

void ClapHost::writeLog(clap_log_severity severity, const char* msg)
{
    hostLog("[ClapPlugin:%s] %s: %s", pluginNameUtf8_.c_str(), severityName(severity),
            msg != nullptr ? msg : "");
}

// ── clap_host_t ─────────────────────────────────────────────────────────────

const void* CLAP_ABI ClapHost::cbGetExtension(const clap_host_t* h, const char* id)
{
    static const clap_host_thread_check_t kThreadCheck {
        &ClapHost::cbIsMainThread, &ClapHost::cbIsAudioThread };
    static const clap_host_log_t kLog { &ClapHost::cbLog };
    static const clap_host_params_t kParams {
        &ClapHost::cbParamsRescan, &ClapHost::cbParamsClear, &ClapHost::cbParamsRequestFlush };
    static const clap_host_state_t kState { &ClapHost::cbStateMarkDirty };
    static const clap_host_latency_t kLatency { &ClapHost::cbLatencyChanged };
    static const clap_host_tail_t kTail { &ClapHost::cbTailChanged };
    static const clap_host_audio_ports_t kAudioPorts {
        &ClapHost::cbAudioPortsIsRescanFlagSupported, &ClapHost::cbAudioPortsRescan };
    static const clap_host_timer_support_t kTimers {
        &ClapHost::cbRegisterTimer, &ClapHost::cbUnregisterTimer };
#ifndef _WIN32
    static const clap_host_posix_fd_support_t kFds {
        &ClapHost::cbRegisterFd, &ClapHost::cbModifyFd, &ClapHost::cbUnregisterFd };
#endif
    static const clap_host_gui_t kGui {
        &ClapHost::cbGuiResizeHintsChanged, &ClapHost::cbGuiRequestResize, &ClapHost::cbGuiRequestShow,
        &ClapHost::cbGuiRequestHide, &ClapHost::cbGuiClosed };

    if (from(h) == nullptr || id == nullptr)
        return nullptr;
    if (std::strcmp(id, CLAP_EXT_THREAD_CHECK) == 0)  return &kThreadCheck;
    if (std::strcmp(id, CLAP_EXT_LOG) == 0)           return &kLog;
    if (std::strcmp(id, CLAP_EXT_PARAMS) == 0)        return &kParams;
    if (std::strcmp(id, CLAP_EXT_STATE) == 0)         return &kState;
    if (std::strcmp(id, CLAP_EXT_LATENCY) == 0)       return &kLatency;
    if (std::strcmp(id, CLAP_EXT_TAIL) == 0)          return &kTail;
    if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0)   return &kAudioPorts;
    if (std::strcmp(id, CLAP_EXT_TIMER_SUPPORT) == 0) return &kTimers;
#ifndef _WIN32
    if (std::strcmp(id, CLAP_EXT_POSIX_FD_SUPPORT) == 0) return &kFds;
#endif
    // gui (P7): always offered - plugins query host extensions in init(), long
    // before an editor exists. Without an open editor the calls answer false.
    if (std::strcmp(id, CLAP_EXT_GUI) == 0)           return &kGui;
    // Deliberately absent: thread-pool (optional), posix-fd-support on
    // Windows, note-ports / voice-info / remote-controls /
    // preset-load / param-indication (effects only, out of scope).
    return nullptr;
}

void CLAP_ABI ClapHost::cbRequestRestart(const clap_host_t* h)
{
    if (auto* self = from(h))
        self->restartRequested_.store(true, std::memory_order_release);
}

void CLAP_ABI ClapHost::cbRequestProcess(const clap_host_t*)
{
    // No-op: an inserted plugin is always processed (it may sleep, see
    // ClapPluginInstance::processBlock, and wakes on input or events).
}

void CLAP_ABI ClapHost::cbRequestCallback(const clap_host_t* h)
{
    if (auto* self = from(h))
        self->callbackRequested_.store(true, std::memory_order_release);
}

bool CLAP_ABI ClapHost::cbIsMainThread(const clap_host_t*)  { return isMainThread(); }
bool CLAP_ABI ClapHost::cbIsAudioThread(const clap_host_t*) { return isAudioThread(); }

void CLAP_ABI ClapHost::cbLog(const clap_host_t* h, clap_log_severity severity, const char* msg)
{
    auto* self = from(h);
    if (self == nullptr)
        return;

    if (!t_isClapAudioThread)
    {
        self->writeLog(severity, msg);
        return;
    }

    // Audio thread: copy into the preallocated ring; the main tick prints it.
    const auto head = self->logHead_.load(std::memory_order_relaxed);
    const auto tail = self->logTail_.load(std::memory_order_acquire);
    if (head - tail >= kLogSlots)
    {
        self->droppedLogs_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    auto& slot = self->logSlots_[head % kLogSlots];
    slot.severity = severity;
    std::size_t n = 0;
    if (msg != nullptr)
        while (n + 1 < sizeof(slot.text) && msg[n] != '\0') { slot.text[n] = msg[n]; ++n; }
    slot.text[n] = '\0';
    self->logHead_.store(head + 1, std::memory_order_release);
}

void CLAP_ABI ClapHost::cbParamsRescan(const clap_host_t* h, clap_param_rescan_flags flags)
{
    auto* self = from(h);
    if (self == nullptr)
        return;
    if (!isMainThread())
    {
        hostLog("[ClapPlugin:%s] plugin-misbehaving: params.rescan called off the main thread - ignored",
                self->pluginNameUtf8_.c_str());
        return;
    }
    // During plugin->init() there is no delegate yet: the instance reads every
    // parameter right after init, so nothing is lost.
    if (self->delegate_ != nullptr)
        self->delegate_->clapRescanParams(flags);
}

void CLAP_ABI ClapHost::cbParamsClear(const clap_host_t*, clap_id, clap_param_clear_flags)
{
    // Nothing to clear: XLETH keeps no per-parameter automation for hosted
    // CLAP parameters outside the plugin's own state.
}

void CLAP_ABI ClapHost::cbParamsRequestFlush(const clap_host_t* h)
{
    if (auto* self = from(h))
    {
        self->everRequestedFlush_.store(true, std::memory_order_release);
        self->flushRequested_.store(true, std::memory_order_release);
    }
}

void CLAP_ABI ClapHost::cbStateMarkDirty(const clap_host_t*)
{
    // The project saves every plugin's state on every save; no dirty tracking.
}

void CLAP_ABI ClapHost::cbLatencyChanged(const clap_host_t* h)
{
    auto* self = from(h);
    if (self == nullptr)
        return;
    self->latencyChanged_.store(true, std::memory_order_release);
    if (self->beingActivated_.load(std::memory_order_acquire))
        return;   // legal: the instance re-reads latency right after activate()

    // latency.h: "The latency is only allowed to change during plugin->activate.
    // If the plugin is activated, call host->request_restart()". The plugin did
    // not, so schedule the restart for it; the new value is read on activate.
    self->restartRequested_.store(true, std::memory_order_release);
    if (!t_isClapAudioThread && isMainThread() && !self->loggedLatencyOutsideActivate_)
    {
        self->loggedLatencyOutsideActivate_ = true;
        hostLog("[ClapPlugin:%s] plugin-misbehaving: latency.changed outside activate - restart scheduled",
                self->pluginNameUtf8_.c_str());
    }
}

void CLAP_ABI ClapHost::cbTailChanged(const clap_host_t* h)
{
    if (auto* self = from(h))
        self->tailChanged_.store(true, std::memory_order_release);
}

bool CLAP_ABI ClapHost::cbAudioPortsIsRescanFlagSupported(const clap_host_t*, uint32_t flag)
{
    // JUCE cannot hot-swap an AudioProcessor's bus list; only names are live.
    return flag == CLAP_AUDIO_PORTS_RESCAN_NAMES;
}

void CLAP_ABI ClapHost::cbAudioPortsRescan(const clap_host_t* h, uint32_t flags)
{
    auto* self = from(h);
    if (self == nullptr || (flags & ~static_cast<uint32_t>(CLAP_AUDIO_PORTS_RESCAN_NAMES)) == 0)
        return;
    if (isMainThread() && !self->loggedStructuralPortsRescan_)
    {
        self->loggedStructuralPortsRescan_ = true;
        hostLog("[ClapHost] %s: structural audio-ports rescan (flags 0x%x) ignored - ports are fixed at insert",
                self->pluginNameUtf8_.c_str(), (unsigned)flags);
    }
}

bool CLAP_ABI ClapHost::cbRegisterTimer(const clap_host_t* h, uint32_t periodMs, clap_id* timerId)
{
    auto* self = from(h);
    if (self == nullptr || timerId == nullptr)
        return false;
    if (!isMainThread())
    {
        hostLog("[ClapPlugin:%s] plugin-misbehaving: register_timer off the main thread - refused",
                self->pluginNameUtf8_.c_str());
        return false;
    }
    // The tick runs every ~10 ms: shorter periods are clamped (timer-support.h:
    // "The host may adjust the period if it is under a certain threshold").
    const std::uint32_t period = std::max<std::uint32_t>(periodMs, 10u);
    const clap_id id = self->nextTimerId_++;
    self->timers_.push_back({ id, period, juce::Time::getMillisecondCounterHiRes() + period });
    *timerId = id;
    return true;
}

bool CLAP_ABI ClapHost::cbUnregisterTimer(const clap_host_t* h, clap_id timerId)
{
    auto* self = from(h);
    if (self == nullptr || !isMainThread())
        return false;
    auto it = std::find_if(self->timers_.begin(), self->timers_.end(),
                           [timerId](const TimerEntry& t) { return t.id == timerId; });
    if (it == self->timers_.end())
        return false;
    self->timers_.erase(it);
    return true;
}

#ifndef _WIN32
bool CLAP_ABI ClapHost::cbRegisterFd(const clap_host_t* h, int fd, clap_posix_fd_flags_t flags)
{
    auto* self = from(h);
    if (self == nullptr || fd < 0 || !isMainThread())
        return false;
    for (const auto& e : self->fds_)
        if (e.fd == fd)
            return false;   // already registered: modify_fd is the call for that
    self->fds_.push_back({ fd, flags });
    return true;
}

bool CLAP_ABI ClapHost::cbModifyFd(const clap_host_t* h, int fd, clap_posix_fd_flags_t flags)
{
    auto* self = from(h);
    if (self == nullptr || !isMainThread())
        return false;
    for (auto& e : self->fds_)
        if (e.fd == fd)
        {
            e.flags = flags;
            return true;
        }
    return false;
}

bool CLAP_ABI ClapHost::cbUnregisterFd(const clap_host_t* h, int fd)
{
    auto* self = from(h);
    if (self == nullptr || !isMainThread())
        return false;
    return std::erase_if(self->fds_, [fd](const FdEntry& e) { return e.fd == fd; }) > 0;
}
#endif

// ── gui (P7) ────────────────────────────────────────────────────────────────

void ClapHost::setGuiHandler(ClapGuiHandler* handler) noexcept
{
    XLETH_CLAP_EXPECT_MAIN("ClapHost::setGuiHandler");
    guiHandler_.store(handler, std::memory_order_release);
    (void) takeGuiRequests();   // nothing carries over between editors
}

ClapGuiRequests ClapHost::takeGuiRequests() noexcept
{
    ClapGuiRequests r;
    if (guiResizePending_.exchange(false, std::memory_order_acq_rel))
    {
        const auto packed = guiResizeSize_.load(std::memory_order_acquire);
        r.resize = true;
        r.width  = static_cast<std::uint32_t>(packed >> 32);
        r.height = static_cast<std::uint32_t>(packed & 0xffffffffu);
    }
    r.hintsChanged = guiHintsChanged_.exchange(false, std::memory_order_acq_rel);
    r.show         = guiShow_.exchange(false, std::memory_order_acq_rel);
    r.hide         = guiHide_.exchange(false, std::memory_order_acq_rel);
    r.closed       = guiClosed_.exchange(false, std::memory_order_acq_rel);
    r.closedDestroyed = guiClosedDestroyed_.exchange(false, std::memory_order_acq_rel);
    return r;
}

void CLAP_ABI ClapHost::cbGuiResizeHintsChanged(const clap_host_t* h)
{
    if (auto* self = from(h))
        self->guiHintsChanged_.store(true, std::memory_order_release);
}

bool CLAP_ABI ClapHost::cbGuiRequestResize(const clap_host_t* h, uint32_t width, uint32_t height)
{
    auto* self = from(h);
    if (self == nullptr || width == 0 || height == 0)
        return false;

    // On the main thread the answer must mean "applied": resize now.
    if (!t_isClapAudioThread && isMainThread())
    {
        auto* handler = self->guiHandler_.load(std::memory_order_acquire);
        return handler != nullptr && handler->clapGuiResizeNow(width, height);
    }

    // Any other thread: acknowledge, apply on the next main-thread tick
    // (gui.h: "a return value simply means that the host acknowledged the
    // request and will process it asynchronously"). Last request wins.
    if (self->guiHandler_.load(std::memory_order_acquire) == nullptr)
        return false;
    self->guiResizeSize_.store((static_cast<std::uint64_t>(width) << 32) | height, std::memory_order_release);
    self->guiResizePending_.store(true, std::memory_order_release);
    return true;
}

bool CLAP_ABI ClapHost::cbGuiRequestShow(const clap_host_t* h)
{
    auto* self = from(h);
    if (self == nullptr || self->guiHandler_.load(std::memory_order_acquire) == nullptr)
        return false;
    self->guiHide_.store(false, std::memory_order_release);
    self->guiShow_.store(true, std::memory_order_release);
    return true;
}

bool CLAP_ABI ClapHost::cbGuiRequestHide(const clap_host_t* h)
{
    auto* self = from(h);
    if (self == nullptr || self->guiHandler_.load(std::memory_order_acquire) == nullptr)
        return false;
    self->guiShow_.store(false, std::memory_order_release);
    self->guiHide_.store(true, std::memory_order_release);
    return true;
}

void CLAP_ABI ClapHost::cbGuiClosed(const clap_host_t* h, bool wasDestroyed)
{
    auto* self = from(h);
    if (self == nullptr)
        return;
    if (wasDestroyed)
        self->guiClosedDestroyed_.store(true, std::memory_order_release);
    self->guiClosed_.store(true, std::memory_order_release);
}

} // namespace xleth::clap
