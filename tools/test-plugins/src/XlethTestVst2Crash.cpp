// TEST FIXTURE — never shipped. See tools/test-plugins/CMakeLists.txt (P3).
// A VST2-shaped .dll whose entry point faults. It exports VSTPluginMain, so the
// engine's PE preflight passes it and the scanner loads it; the scanner must die
// alone and the engine must record the file as `crash` in plugin-scan-failures.json.
// No VST2 header is used: the entry point's signature does not matter to a fault.

#ifdef _WIN32
 #define XT_EXPORT __declspec(dllexport)
#else
 #define XT_EXPORT __attribute__((visibility("default")))
#endif

extern "C" XT_EXPORT void* VSTPluginMain(void* /*hostCallback*/)
{
    volatile int* p = nullptr;
    *p = 0x5C4A; // access violation
    return nullptr;
}
