// test_plugin_scan_teardown — no scanner process may outlive its scan.
//
// Usage: test_plugin_scan_teardown <xleth-plugin-scanner.exe> <XlethTestMessageBox.dll> [--full]
//
// The fixture opens message boxes and never returns from the scanner's main thread.
//   timeout    the 10 s limit expires            → that scanner is gone
//   cancel     cancelled while the box is open   → that scanner is gone, no failure recorded
//   app close  the engine process is ended       → that scanner is gone
//   --full     also lets the 60 s slow retry run out: one `timeout` failure record
// No real plugin, audio device or user data folder is used.

#include "audio/PluginRegistry.h"

#ifndef NOMINMAX
 #define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
 #define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdio>
#include <functional>
#include <vector>

static int g_failures = 0;

static void check(bool ok, const char* what)
{
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    std::fflush(stdout);
    if (!ok) ++g_failures;
}

static bool waitFor(int ms, const std::function<bool()>& done)
{
    const auto end = ::GetTickCount64() + (ULONGLONG)ms;
    while (!done())
    {
        if (::GetTickCount64() > end) return false;
        ::Sleep(20);
    }
    return true;
}

// Handles to every scanner that reached the fixture. A handle (not a bare id)
// cannot end up pointing at an unrelated process.
struct Scanners
{
    juce::File          pidFile;
    std::vector<HANDLE> handles;

    bool waitForCount(size_t n, int ms)
    {
        return waitFor(ms, [&] {
            juce::StringArray pids;
            pids.addLines(pidFile.loadFileAsString());
            pids.removeEmptyStrings();
            while (handles.size() < (size_t)pids.size())
                handles.push_back(::OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE,
                                                (DWORD)pids[(int)handles.size()].getLargeIntValue()));
            return handles.size() >= n;
        });
    }
    // A null handle means the process was already gone when we looked.
    bool gone(size_t i, int ms) const
    {
        return handles[i] == nullptr || ::WaitForSingleObject(handles[i], (DWORD)ms) == WAIT_OBJECT_0;
    }
    ~Scanners()
    {
        for (auto h : handles)
            if (h != nullptr) { ::TerminateProcess(h, 9); ::CloseHandle(h); }
    }
};

static bool boxOpen()
{
    return ::FindWindowW(nullptr, L"XlethTestPlainBox") != nullptr
        || ::FindWindowW(nullptr, L"XlethTestServiceBox") != nullptr;
}

static juce::String startScan(PluginRegistry& reg, const juce::File& scanner, const juce::File& plugin)
{
    for (const auto& f : reg.getFormatNames())
        reg.setSearchPaths(f, f == "VST" ? juce::StringArray(plugin.getParentDirectory().getFullPathName())
                                         : juce::StringArray(), false);
    return reg.scanPlugins(scanner, {});
}

int main(int argc, char* argv[])
{
    if (argc < 3) { std::fprintf(stderr, "usage: see the top of the source file\n"); return 2; }
    const juce::File scanner { juce::String(argv[1]) }, plugin { juce::String(argv[2]) };
    const juce::String mode(argc > 3 ? argv[3] : "");

    // Stand-in for the engine process: scan until the parent ends this process.
    if (mode == "--engine")
    {
        PluginRegistry reg { juce::File { juce::String(argv[4]) } };
        startScan(reg, scanner, plugin);
        ::Sleep(INFINITE);
    }

    const auto dir = juce::File::createTempFile("xleth-scan-teardown");
    dir.createDirectory();
    Scanners s { dir.getChildFile("pids.txt"), {} };
    ::SetEnvironmentVariableW(L"XLETH_TEST_PID_FILE", s.pidFile.getFullPathName().toWideCharPointer());

    {
        PluginRegistry reg(dir.getChildFile("data"));
        check(startScan(reg, scanner, plugin).isEmpty(), "scan started");
        if (!s.waitForCount(1, 9000)) { check(false, "the fixture ran in the scanner"); return 1; }
        check(!s.gone(0, 0), "scanner 1 is alive inside the plugin");
        std::printf("      box on screen: %s\n", waitFor(2000, boxOpen) ? "yes" : "no (no desktop?)");

        // The slow retry starts scanner 2, so by then the 10 s limit has expired.
        check(s.waitForCount(2, 30000), "timed out and retried in a second scanner");
        check(s.gone(0, 3000), "TIMEOUT: scanner 1 is gone");

        if (mode == "--full")
        {
            check(waitFor(90000, [&] { return !reg.isScanning(); }), "slow retry ran out");
            check(s.handles.size() >= 2 && s.gone(1, 3000), "SCAN END: scanner 2 is gone");
            const auto f = reg.getFailures();
            check(f.size() == 1 && f[0].reason == "timeout" && f[0].attempts == 1, "one timeout recorded");
        }
        else
        {
            const auto t0 = ::GetTickCount64();
            reg.cancelScan();
            check(waitFor(65000, [&] { return !reg.isScanning(); }), "cancelled scan ended");
            std::printf("      cancel took %llu ms\n", ::GetTickCount64() - t0);
            check(s.handles.size() >= 2 && s.gone(1, 3000), "CANCEL: scanner 2 is gone");
            check(reg.getScanProgress().cancelled && reg.getFailures().empty(), "cancel recorded no failure");
        }
    }

    {
        const size_t before = s.handles.size();
        juce::String cmd;
        cmd << "\"" << juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName()
            << "\" \"" << scanner.getFullPathName() << "\" \"" << plugin.getFullPathName()
            << "\" --engine \"" << dir.getChildFile("data2").getFullPathName() << "\"";
        STARTUPINFOW si {};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi {};
        std::wstring buf(cmd.toWideCharPointer());
        if (!::CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
        {
            check(false, "engine stand-in started");
            return 1;
        }
        const bool reached = s.waitForCount(before + 1, 9000);
        ::TerminateProcess(pi.hProcess, 1);   // what the app does on close, and what a crash looks like
        ::WaitForSingleObject(pi.hProcess, 5000);
        ::CloseHandle(pi.hThread);
        ::CloseHandle(pi.hProcess);
        check(reached && s.gone(before, 3000), "APP CLOSE: scanner is gone");
    }

    check(waitFor(3000, [] { return !boxOpen(); }), "no message box left on screen");

    for (size_t i = 0; i < s.handles.size(); ++i) s.gone(i, 3000);
    dir.deleteRecursively();
    std::printf(g_failures == 0 ? "ALL TESTS PASSED\n" : "%d CHECK(S) FAILED\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
