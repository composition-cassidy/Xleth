add_compile_definitions(XLETH_QT_DIR="${PROJECT_SOURCE_DIR}")
foreach(name test_units test_app)
    qt_add_executable(${name} ${name}.cpp)
    target_link_libraries(${name} PRIVATE xleth-qt-lib xleth-qt-libplugin Qt6::Test)
endforeach()
add_test(NAME units COMMAND test_units)   # the rest needs a project copy and a screen: run.ps1
