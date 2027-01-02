# Every control in every state and theme. For developers, never part of the app.
qt_add_executable(xleth-qt-gallery WIN32 main.cpp)
qt_add_qml_module(xleth-qt-gallery URI XlethGallery OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/XlethGallery
    SOURCES Gallery.cpp Gallery.h QML_FILES GalleryWindow.qml)
qt_add_resources(xleth-qt-gallery specimens PREFIX /gallery FILES specimens.json)
target_link_libraries(xleth-qt-gallery PRIVATE xleth-qt-lib xleth-qt-libplugin)
