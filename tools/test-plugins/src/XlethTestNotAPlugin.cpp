// TEST FIXTURE — never shipped. See tools/test-plugins/CMakeLists.txt (P3).
// An ordinary x64 DLL in a VST2 folder: it exports a function, but neither
// VSTPluginMain nor main. The engine's PE preflight must record it as
// `no-entry-point`, and the scanner must never be spawned for it.

extern "C" __declspec(dllexport) int XlethNotAPluginHelper()
{
    return 42;
}
