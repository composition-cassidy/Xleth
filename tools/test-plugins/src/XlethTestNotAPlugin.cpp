// TEST FIXTURE — never shipped. See tools/test-plugins/CMakeLists.txt (P3).
// An ordinary x64 DLL in a VST2 folder: it exports a function, but neither
// VSTPluginMain nor main. The engine's PE preflight must record it as
// `no-entry-point`, and the scanner must never be spawned for it.

#ifdef _WIN32
 #define XT_EXPORT __declspec(dllexport)
#else
 #define XT_EXPORT __attribute__((visibility("default")))
#endif

extern "C" XT_EXPORT int XlethNotAPluginHelper()
{
    return 42;
}
