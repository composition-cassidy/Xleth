add_compile_definitions(XLETH_QT_DIR="${PROJECT_SOURCE_DIR}")
foreach(name test_units test_theme test_controls test_app)
    qt_add_executable(${name} ${name}.cpp)
    target_link_libraries(${name} PRIVATE xleth-qt-lib xleth-qt-libplugin Qt6::Test)
endforeach()
add_test(NAME units COMMAND test_units)
add_test(NAME theme COMMAND test_theme)
add_test(NAME controls COMMAND test_controls)   # the rest needs a project copy and a screen: run.ps1

# The preview against the Electron app: measure/measure.ps1
qt_add_executable(xleth-qt-measure WIN32 measure/measure.cpp)
target_link_libraries(xleth-qt-measure PRIVATE xleth-qt-lib xleth-qt-libplugin)
add_executable(ruler measure/ruler.cpp)  # not part of the app: watches the screen from outside, so both apps get the same ruler
target_include_directories(ruler PRIVATE ${REPO}/engine/src/video)
target_compile_definitions(ruler PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(ruler PRIVATE d3d11 dxgi winmm)
