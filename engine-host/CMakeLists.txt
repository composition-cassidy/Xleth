# ── xleth-engine ──────────────────────────────────────────────────────────────
# The engine as its own program, without Node. The UI talks to it over a named
# pipe (src/EngineHostMain.cpp). Off by default: Electron starts it only with
# XLETH_ENGINE_HOST=native.
#
# Included from bridge/CMakeLists.txt after engine/, so it links the very same
# service library as xleth_native.node and lands beside it, the scanner and the
# editor host, where the engine looks for them.

add_executable(xleth-engine
    src/EngineHostMain.cpp
    src/EnginePipe.cpp
    src/xleth-engine.rc
    src/xleth-engine.manifest
)

target_include_directories(xleth-engine PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../engine/include
)

target_link_libraries(xleth-engine PRIVATE
    XlethEngineService
    XlethEngineCore
    XlethEngineHeaders
)

# node.exe gives its main thread 8 MB; the default is 1 MB, and plugins and large
# projects run on that thread.
target_link_options(xleth-engine PRIVATE /STACK:8388608)

add_dependencies(xleth-engine xleth-editor-host xleth-plugin-scanner)

set_target_properties(xleth-engine PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/Release"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG   "${CMAKE_BINARY_DIR}/Debug"
    RUNTIME_OUTPUT_DIRECTORY         "${CMAKE_BINARY_DIR}"
)
