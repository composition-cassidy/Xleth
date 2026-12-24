// TEST FIXTURE — never shipped. See tools/test-plugins/CMakeLists.txt.
// A VST3-shaped module whose factory entry point faults. Loading it in
// xleth-plugin-scanner must kill only the scanner, and the engine must record
// the bundle as `crash` in plugin-scan-failures.json.

#ifdef _WIN32
 #define XT_EXPORT __declspec(dllexport)
#else
 #define XT_EXPORT __attribute__((visibility("default")))
#endif

#ifndef _WIN32   // required of every VST3 on Linux
extern "C" XT_EXPORT bool ModuleEntry(void*) { return true; }
extern "C" XT_EXPORT bool ModuleExit() { return true; }
#endif

extern "C" XT_EXPORT void* GetPluginFactory()
{
    volatile int* p = nullptr;
    *p = 0x5C4A; // access violation
    return nullptr;
}
