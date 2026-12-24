// TEST FIXTURE — never shipped. See tools/test-plugins/CMakeLists.txt.
// A VST3-shaped module whose factory entry point never returns. The engine's
// 10 s per-file wait must expire, record the bundle as `timeout`, and drop the
// scanner (which then exits itself once the pipe closes).

#ifdef _WIN32
 #define XT_EXPORT __declspec(dllexport)
#else
 #define XT_EXPORT __attribute__((visibility("default")))
#endif

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

#ifndef _WIN32   // required of every VST3 on Linux
extern "C" XT_EXPORT bool ModuleEntry(void*) { return true; }
extern "C" XT_EXPORT bool ModuleExit() { return true; }
#endif

extern "C" XT_EXPORT void* GetPluginFactory()
{
    for (;;)
#ifdef _WIN32
        ::Sleep(INFINITE);
#else
        ::pause();
#endif
}
