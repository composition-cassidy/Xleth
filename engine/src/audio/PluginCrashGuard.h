#pragma once

// ─── PluginCrashGuard ───────────────────────────────────────────────────────
// Structured Exception Handling (SEH) wrapper for third-party VST plugin calls.
//
// Third-party VST3 plugins are untrusted native code: any callback (processBlock,
// createEditor, get/setStateInformation, even prepareToPlay) may raise an access
// violation, divide-by-zero, or other SEH exception.  On the audio thread, such
// a fault would normally take down the entire engine (and the Electron app).
//
// Usage:
//     if (!pluginGuardCall([&]{ plugin->processBlock(buffer, midi); }))
//         handleCrash();   // plugin faulted — contain and mark bypassed
//
// CRITICAL CONSTRAINT (MSVC):
//   C++ objects with non-trivial destructors cannot be constructed inside
//   __try blocks.  The template body only references `fn` (a reference — no
//   destruction), and invokes it.  The caller's lambda object lives in the
//   caller's scope, not inside __try, so its captures are not affected.
//   The return value is a primitive (bool) with trivial destruction.
//
// Linux: the same contract through POSIX signals. A fault raised by the plugin
// call arrives as a synchronous SIGSEGV/SIGBUS/SIGFPE/SIGILL on the calling
// thread; the handler jumps back to the innermost guard of that thread. As with
// SEH, the plugin's own frames are abandoned, not unwound. A fault outside a
// guard goes to whatever handler was there before (Node's, or the default).

#ifdef _MSC_VER
  // Prevent <windows.h> from polluting std::min / std::max, and skip the large
  // set of RPC/Winsock/etc. headers we do not use.  Both macros must be defined
  // before every <windows.h> include — we force them here so anyone who pulls
  // in this guard header transitively gets clean min/max.
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <windows.h>   // for EXCEPTION_EXECUTE_HANDLER
#else
  #include <csetjmp>
  #include <csignal>
  #include <cstddef>
  #include <iterator>
#endif

namespace xleth
{

#ifdef _MSC_VER

template <typename Func>
inline bool pluginGuardCall(Func&& fn) noexcept
{
    __try
    {
        fn();
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

#elif defined(__linux__)

namespace crashguard
{

struct Frame
{
    sigjmp_buf env;
    Frame*     previous = nullptr;
};

// initial-exec: the handler must reach this without a lazy TLS allocation.
inline thread_local Frame* t_current __attribute__((tls_model("initial-exec"))) = nullptr;

inline constexpr int kSignals[] = { SIGSEGV, SIGBUS, SIGFPE, SIGILL };
inline struct sigaction g_previous[std::size(kSignals)];

inline void onFault(int sig, siginfo_t* info, void* context)
{
    // si_code > 0: raised by the kernel for this instruction. A signal somebody
    // sent with kill() is not a plugin fault.
    if (Frame* frame = t_current; frame != nullptr && info->si_code > 0)
        siglongjmp(frame->env, 1);

    for (std::size_t i = 0; i < std::size(kSignals); ++i)
    {
        if (kSignals[i] != sig) continue;
        const struct sigaction& prev = g_previous[i];
        if ((prev.sa_flags & SA_SIGINFO) != 0) { prev.sa_sigaction(sig, info, context); return; }
        if (prev.sa_handler != SIG_DFL && prev.sa_handler != SIG_IGN) { prev.sa_handler(sig); return; }
    }
    // Default action: restore it and let the instruction fault again.
    ::signal(sig, SIG_DFL);
    if (info->si_code <= 0) ::raise(sig);
}

inline void install() noexcept
{
    static const bool installed = []
    {
        struct sigaction sa {};
        sa.sa_sigaction = &onFault;
        // SA_NODEFER: leaving through siglongjmp must not leave the signal
        // blocked, and saving the mask per call would cost a syscall per block.
        sa.sa_flags = SA_SIGINFO | SA_NODEFER | SA_ONSTACK;
        sigemptyset(&sa.sa_mask);
        for (std::size_t i = 0; i < std::size(kSignals); ++i)
            ::sigaction(kSignals[i], &sa, &g_previous[i]);
        return true;
    }();
    (void)installed;
}

} // namespace crashguard

template <typename Func>
__attribute__((noinline)) bool pluginGuardCall(Func&& fn) noexcept
{
    crashguard::install();
    crashguard::Frame frame;
    frame.previous = crashguard::t_current;
    if (sigsetjmp(frame.env, 0) != 0)
    {
        crashguard::t_current = frame.previous;
        return false;
    }
    crashguard::t_current = &frame;
    bool ok = true;
    try { fn(); }
    catch (...) { ok = false; }   // EXCEPTION_EXECUTE_HANDLER catches these too
    crashguard::t_current = frame.previous;
    return ok;
}

#else
  #error "pluginGuardCall has no crash containment on this platform"
#endif

} // namespace xleth
