# FindFFMPEG for non-vcpkg builds (Linux): same variables vcpkg's module sets,
# resolved through pkg-config.
find_package(PkgConfig REQUIRED)
pkg_check_modules(FFMPEG_PC IMPORTED_TARGET libavformat libavcodec libswscale libswresample libavutil)

set(FFMPEG_INCLUDE_DIRS ${FFMPEG_PC_INCLUDE_DIRS})
set(FFMPEG_LIBRARY_DIRS ${FFMPEG_PC_LIBRARY_DIRS})
set(FFMPEG_LIBRARIES    ${FFMPEG_PC_LINK_LIBRARIES})

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(FFMPEG REQUIRED_VARS FFMPEG_LIBRARIES)
