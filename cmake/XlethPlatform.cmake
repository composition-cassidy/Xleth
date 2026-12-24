# Platform glue shared by every target. Included by engine/, scanner/, editor-host/ and
# bridge/: compile options and CMAKE_ variables belong to one directory each.
#
# Linux renders through DXVK's native build: libdxvk_d3d11 / libdxvk_dxgi implement
# the real D3D11 API on Vulkan, so GridCompositor and its precompiled DXBC shaders
# are the same code on both systems. The targets below take the names of the Windows
# import libraries, so the target_link_libraries lists need no platform branches.
include_guard(DIRECTORY)

# Windows gives a program 1 MB of main-thread stack; the engine tests ask for more.
# Linux gives 8 MB (ulimit -s) and does not take it from the link line.
function(xleth_set_stack_size target bytes)
    if(MSVC)
        target_link_options(${target} PRIVATE /STACK:${bytes})
    endif()
endfunction()

if(WIN32)
    function(xleth_share_juce_objects)
    endfunction()
    return()
endif()

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "XLETH builds on Windows and Linux only")
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}")
if(NOT TARGET d3d11)
find_package(PkgConfig REQUIRED)
pkg_check_modules(DXVK_D3D11 REQUIRED IMPORTED_TARGET GLOBAL dxvk-d3d11)
pkg_check_modules(DXVK_DXGI  REQUIRED IMPORTED_TARGET GLOBAL dxvk-dxgi)
pkg_check_modules(UTF8PROC   REQUIRED IMPORTED_TARGET GLOBAL libutf8proc)
pkg_check_modules(XLETH_X11  REQUIRED IMPORTED_TARGET GLOBAL x11)

set(XLETH_COMPAT_INCLUDE_DIR "${CMAKE_CURRENT_LIST_DIR}/../engine/src/platform/linux/compat")

add_library(d3d11 INTERFACE)
target_link_libraries(d3d11 INTERFACE PkgConfig::DXVK_D3D11)
target_include_directories(d3d11 INTERFACE "${XLETH_COMPAT_INCLUDE_DIR}")
add_library(dxgi INTERFACE)
target_link_libraries(dxgi INTERFACE PkgConfig::DXVK_DXGI)
add_library(winmm INTERFACE)   # timeBeginPeriod users only; nothing to link here
endif()

# JACK next to ALSA (libjack is loaded at run time, only its headers are needed).
add_compile_definitions(JUCE_JACK=1)

# No C++20 modules here: skip the per-file dependency scan (it doubles the steps).
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# Static libraries end up inside xleth_native.node.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# Keep the library paths of the build environment (nix store) in the binaries.
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH ON)

# Hardening: hosted projects, media and plugins are untrusted input.
add_compile_options(
    -fstack-protector-strong
    $<$<CONFIG:Release,RelWithDebInfo>:-U_FORTIFY_SOURCE>
    $<$<CONFIG:Release,RelWithDebInfo>:-D_FORTIFY_SOURCE=2>)
add_link_options(-Wl,-z,relro,-z,now -Wl,-z,noexecstack)

# A JUCE module is an INTERFACE target that compiles its sources into every program
# linking it: about 90 test programs would each rebuild all of JUCE. The programs in
# this directory that link XlethEngineCore take those objects from its archive
# instead. Call at the end of engine/CMakeLists.txt.
function(xleth_share_juce_objects)
    foreach(module juce_core juce_events juce_data_structures juce_graphics juce_gui_basics
                   juce_gui_extra juce_audio_basics juce_audio_devices juce_audio_formats
                   juce_audio_processors juce_dsp)
        get_target_property(sources ${module} INTERFACE_SOURCES)
        set(conditional)
        foreach(source IN LISTS sources)
            list(APPEND conditional "$<$<NOT:$<BOOL:$<TARGET_PROPERTY:XLETH_SHARED_JUCE>>>:${source}>")
        endforeach()
        set_target_properties(${module} PROPERTIES INTERFACE_SOURCES "${conditional}")
    endforeach()

    get_directory_property(targets BUILDSYSTEM_TARGETS)
    foreach(target IN LISTS targets)
        get_target_property(type ${target} TYPE)
        get_target_property(libs ${target} LINK_LIBRARIES)
        if(type STREQUAL "EXECUTABLE" AND "XlethEngineCore" IN_LIST libs)
            set_target_properties(${target} PROPERTIES XLETH_SHARED_JUCE ON)
        endif()
    endforeach()
endfunction()
