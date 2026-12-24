# ── Scanner failure-path fixtures (TEST ONLY — never shipped) ─────────────────
# Two minimal VST3-shaped bundles for smoke-testing xleth-plugin-scanner's
# failure handling (docs/PLUGIN_HOSTING_LOG.md, P1):
#
#   XlethTestCrash.vst3   GetPluginFactory dereferences null → scanner dies → `crash`
#   XlethTestHang.vst3    GetPluginFactory sleeps forever    → 10 s wait   → `timeout`
#
# Neither has Contents\Resources\moduleinfo.json, so JUCE takes the slow path
# and actually loads the DLL. No JUCE / VST3 SDK dependency.
#
# P2 (host safety) adds:
#   XlethTestNoEntry.vst3        x64 DLL WITHOUT GetPluginFactory → PE preflight
#                                records `no-entry-point`, scanner never spawned
#   XlethTestCrashOnCreate.vst3  ships moduleinfo.json (scan = fast path, no DLL
#                                load); IPluginFactory::createInstance writes
#                                through null → crashes on INSERT, not on scan.
#                                XLETH_TEST_CRASH_HARD=1 → __fastfail instead
#                                (uncatchable: the engine process dies)
#
# Enabled from the root CMakeLists.txt with -DXLETH_BUILD_TEST_PLUGINS=ON (default
# OFF, not part of build.bat), or built standalone:
#   cmake -S tools/test-plugins -B build-test-plugins
#   cmake --build build-test-plugins --config Release
# Bundles land in <build dir>/test-plugins/ (override XLETH_TEST_PLUGINS_OUT).
#
# P3 (VST2) adds plain .dll files in <out>/vst2/ (a folder to add as a VST user path):
#   XlethTestVst2Crash.dll   exports VSTPluginMain, which writes through null → preflight
#                            passes, the scanner dies → `crash`
#   XlethTestNotAPlugin.dll  x64 DLL with no VSTPluginMain / main export → preflight
#                            records `no-entry-point`, scanner never spawned
#
# P6 (CLAP) adds .clap files in <out>/clap/ (a folder to add as a CLAP user path), built
# against the vendored headers in third_party/clap only:
#   XlethTestClapCrash.clap  clap_entry.init writes through null → preflight passes
#                            (x64, exports clap_entry), the scanner dies → `crash`
#   XlethTestClapGain.clap   the host's conformance target: stereo gain, params (+ a hidden
#                            "Latency" switch that calls request_restart), state, latency
#                            64/256, audio-ports, timer-support; checks CLAP thread rules

cmake_minimum_required(VERSION 3.20)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(XlethTestPlugins LANGUAGES CXX)
endif()

# On Linux: Contents/x86_64-linux/<name>.so bundles, .so for VST2, .clap for CLAP.
if(WIN32)
    set(_xt_arch_dir "x86_64-win")
    set(_xt_vst3_ext ".vst3")
    set(_xt_vst2_ext ".dll")
else()
    set(_xt_arch_dir "x86_64-linux")
    set(_xt_vst3_ext ".so")
    set(_xt_vst2_ext ".so")
endif()

set(XLETH_TEST_PLUGINS_OUT "${CMAKE_BINARY_DIR}/test-plugins"
    CACHE PATH "Where the fixture .vst3 bundles are written")

function(xleth_add_test_vst3 name source)
    add_library(${name} MODULE ${source})
    # Bundle layout: <name>.vst3/Contents/x86_64-win/<name>.vst3
    # `$<0:>` stops multi-config generators appending /Release.
    set(binDir "${XLETH_TEST_PLUGINS_OUT}/${name}.vst3/Contents/${_xt_arch_dir}$<0:>")
    set_target_properties(${name} PROPERTIES
        PREFIX ""
        SUFFIX "${_xt_vst3_ext}"
        LIBRARY_OUTPUT_DIRECTORY "${binDir}"
        RUNTIME_OUTPUT_DIRECTORY "${binDir}"
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    )
endfunction()

xleth_add_test_vst3(XlethTestCrash src/XlethTestCrash.cpp)
xleth_add_test_vst3(XlethTestHang  src/XlethTestHang.cpp)
xleth_add_test_vst3(XlethTestNoEntry       src/XlethTestNoEntry.cpp)
xleth_add_test_vst3(XlethTestCrashOnCreate src/XlethTestCrashOnCreate.cpp)

# moduleinfo.json makes JUCE describe the bundle without loading the DLL.
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/src/XlethTestCrashOnCreate.moduleinfo.json"
    "${XLETH_TEST_PLUGINS_OUT}/XlethTestCrashOnCreate.vst3/Contents/Resources/moduleinfo.json"
    COPYONLY)

# ── VST2 fixtures (P3): plain .dll, no bundle ────────────────────────────────
function(xleth_add_test_vst2_dll name source)
    add_library(${name} MODULE ${source})
    set(binDir "${XLETH_TEST_PLUGINS_OUT}/vst2$<0:>")
    set_target_properties(${name} PROPERTIES
        PREFIX ""
        SUFFIX "${_xt_vst2_ext}"
        LIBRARY_OUTPUT_DIRECTORY "${binDir}"
        RUNTIME_OUTPUT_DIRECTORY "${binDir}"
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    )
endfunction()

xleth_add_test_vst2_dll(XlethTestVst2Crash  src/XlethTestVst2Crash.cpp)
xleth_add_test_vst2_dll(XlethTestNotAPlugin src/XlethTestNotAPlugin.cpp)

# ── CLAP fixtures (P6): plain .clap DLLs, headers only ───────────────────────
function(xleth_add_test_clap name source)
    add_library(${name} MODULE ${source})
    target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/clap/include")
    set(binDir "${XLETH_TEST_PLUGINS_OUT}/clap$<0:>")
    set_target_properties(${name} PROPERTIES
        PREFIX ""
        SUFFIX ".clap"
        LIBRARY_OUTPUT_DIRECTORY "${binDir}"
        RUNTIME_OUTPUT_DIRECTORY "${binDir}"
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    )
endfunction()

xleth_add_test_clap(XlethTestClapCrash src/XlethTestClapCrash.cpp)
xleth_add_test_clap(XlethTestClapGain  src/XlethTestClapGain.cpp)
# P7: the GUI (ext/gui.h) draws with GDI.
if(WIN32)
    target_link_libraries(XlethTestClapGain PRIVATE user32 gdi32)
else()
    find_package(X11 REQUIRED)
    target_link_libraries(XlethTestClapGain PRIVATE X11::X11)   # X11 instead of GDI
endif()

# The engine's CLAP host test runs against the gain fixture (root build only).
if(TARGET test_clap_host)
    add_test(NAME test_clap_host COMMAND test_clap_host $<TARGET_FILE:XlethTestClapGain> 6)
endif()
