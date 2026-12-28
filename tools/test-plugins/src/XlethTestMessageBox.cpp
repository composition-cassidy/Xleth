// TEST FIXTURE — never shipped. Built by engine/CMakeLists.txt for
// test_plugin_scan_teardown, not by tools/test-plugins/CMakeLists.txt.
// A VST2-shaped .dll whose entry point opens message boxes and never returns, like
// Addictive Drums 2 when its content drive is missing. Two boxes:
//   XlethTestPlainBox    an ordinary one, on a second thread
//   XlethTestServiceBox  MB_SERVICE_NOTIFICATION, drawn by Windows, not by this process
// The calling thread never handles window messages again. Appends its process id to
// the file named by XLETH_TEST_PID_FILE first, so the test knows which scanner to watch.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>

static const wchar_t* const kText = L"XLETH's scanner test opened this. It closes by itself.";

static DWORD WINAPI plainBox(void*)
{
    ::MessageBoxW(nullptr, kText, L"XlethTestPlainBox", MB_OK);
    return 0;
}

extern "C" __declspec(dllexport) void* VSTPluginMain(void* /*hostCallback*/)
{
    ::CreateThread(nullptr, 0, plainBox, nullptr, 0, nullptr);
    if (const wchar_t* path = _wgetenv(L"XLETH_TEST_PID_FILE"))
    {
        if (FILE* f = _wfopen(path, L"a"))
        {
            std::fprintf(f, "%lu\n", ::GetCurrentProcessId());
            std::fclose(f);
        }
    }
    ::MessageBoxW(nullptr, kText, L"XlethTestServiceBox", MB_OK | MB_SERVICE_NOTIFICATION);
    for (;;)
        ::Sleep(INFINITE);
}
