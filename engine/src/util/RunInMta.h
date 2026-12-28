#pragma once

#if defined(_WIN32) || defined(_WIN64)
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>
  #include <objbase.h>   // CoInitializeEx — Media Foundation needs an MTA thread
  #pragma comment(lib, "ole32.lib")
  #include <thread>
#endif

// ── COM apartment for Media Foundation ────────────────────────────────────────
// FFmpeg's h264_mf refuses to open on a thread whose COM apartment is STA
// ("COM must not be in STA mode"), and its cleanup then drops that thread's own
// COM initialisation. Engine threads differ: the JUCE message / N-API thread is
// STA, pool and render threads usually have no apartment yet.
// runInMta(fn) runs fn on the calling thread after joining the MTA; if that
// thread is already STA (CoInitializeEx → RPC_E_CHANGED_MODE) it runs fn on a
// short-lived helper thread that is MTA, and waits for it. Every successful
// CoInitializeEx is balanced by CoUninitialize.
template <typename Fn>
auto runInMta(Fn&& fn) -> decltype(fn())
{
#if defined(_WIN32) || defined(_WIN64)
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (hr == RPC_E_CHANGED_MODE) {
        decltype(fn()) result{};
        std::thread helper([&] {
            const HRESULT h2 = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            result = fn();
            if (SUCCEEDED(h2)) CoUninitialize();
        });
        helper.join();
        return result;
    }
    auto result = fn();
    if (SUCCEEDED(hr)) CoUninitialize();
    return result;
#else
    return fn();
#endif
}
