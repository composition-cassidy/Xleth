// TEST FIXTURE — never shipped. See tools/test-plugins/CMakeLists.txt.
// A well-formed x64 VST3-shaped bundle whose DLL has NO GetPluginFactory
// export. The engine's PE preflight (P2) must record it as `no-entry-point`
// without ever spawning the scanner for it.

#ifdef _WIN32
 #define XT_EXPORT __declspec(dllexport)
#else
 #define XT_EXPORT __attribute__((visibility("default")))
#endif

extern "C" XT_EXPORT int XlethTestNotTheFactory()
{
    return 0x5C4A;
}
