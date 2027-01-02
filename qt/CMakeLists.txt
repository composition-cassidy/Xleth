# The Qt app (../QT_APP.md). A project of its own: neither ../CMakeLists.txt nor ../build.bat knows about it.
cmake_minimum_required(VERSION 3.21)
project(xleth_qt LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(QT_NO_PRIVATE_MODULE_WARNING ON)
find_package(Qt6 6.12 REQUIRED COMPONENTS Quick QuickControls2 QuickDialogs2 QuickPrivate GuiPrivate Network Svg ShaderTools Test)
qt_standard_project_setup(REQUIRES 6.12)
add_compile_options(/W4 /utf-8 /permissive-)
add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
get_filename_component(REPO .. ABSOLUTE)

# Everything but main(), so that the tests drive the same code and the same window.
qt_add_library(xleth-qt-lib STATIC)
qt_add_qml_module(xleth-qt-lib URI Xleth OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/Xleth
    SOURCES src/App.cpp src/App.h src/Preview.cpp src/Preview.h src/Project.cpp src/Project.h src/Theme.cpp src/Theme.h
            src/Engine.cpp src/Engine.h src/Frames.cpp src/Frames.h src/Keys.cpp src/Keys.h src/ProjectFile.cpp src/ProjectFile.h
            src/Settings.cpp src/Settings.h src/ThemeFile.cpp src/ThemeFile.h
            src/controls/Button.cpp src/controls/Button.h src/controls/Control.cpp src/controls/Control.h src/controls/TextField.cpp src/controls/TextField.h
            src/controls/Value.cpp src/controls/Value.h src/controls/ValueControl.cpp src/controls/ValueControl.h
    QML_FILES ui/Main.qml ui/EmptyArea.qml)
target_include_directories(xleth-qt-lib PUBLIC src src/controls ${REPO}/engine/src)
target_link_libraries(xleth-qt-lib PUBLIC Qt6::Quick Qt6::QuickControls2 Qt6::QuickDialogs2 Qt6::QuickPrivate Qt6::GuiPrivate Qt6::Network Qt6::Svg)
target_compile_definitions(xleth-qt-lib PUBLIC XLETH_DEV_ENGINE="${REPO}/bridge/build/Release/xleth-engine.exe")
qt_add_shaders(xleth-qt-lib shaders PREFIX / BASE src GLSL "300es,150" HLSL 50 MSL 12 FILES src/preview.vert src/preview.frag)
set(ASSETS src/theme/tokens.json src/theme/icons.json ${REPO}/ui/assets/icon.ico)
set_source_files_properties(src/theme/tokens.json PROPERTIES QT_RESOURCE_ALIAS theme/tokens.json)
set_source_files_properties(src/theme/icons.json PROPERTIES QT_RESOURCE_ALIAS theme/icons.json)
set_source_files_properties(${REPO}/ui/assets/icon.ico PROPERTIES QT_RESOURCE_ALIAS icon.ico)
foreach(theme xleth-default xleth-light xleth-warm xleth-cool xleth-high-contrast)
    list(APPEND ASSETS ${REPO}/ui/src/theming/shipped/${theme}.json)
    set_source_files_properties(${REPO}/ui/src/theming/shipped/${theme}.json PROPERTIES QT_RESOURCE_ALIAS theme/${theme}.json)
endforeach()
foreach(weight Regular Medium SemiBold)
    list(APPEND ASSETS ${REPO}/ui/assets/fonts/Barlow/Barlow-${weight}.ttf)
    set_source_files_properties(${REPO}/ui/assets/fonts/Barlow/Barlow-${weight}.ttf PROPERTIES QT_RESOURCE_ALIAS fonts/Barlow-${weight}.ttf)
endforeach()
qt_add_resources(xleth-qt-lib assets PREFIX / FILES ${ASSETS})

qt_add_executable(xleth-qt WIN32 src/main.cpp src/xleth-qt.rc)
target_link_libraries(xleth-qt PRIVATE xleth-qt-lib xleth-qt-libplugin)

enable_testing()
add_subdirectory(tests)
add_subdirectory(gallery)
