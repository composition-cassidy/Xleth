@echo off
rem Builds the Qt app into qt\build. "build.bat test" also runs the tests (close XLETH first).
setlocal
set QT=C:\Qt\6.12.1\msvc2022_64
set PATH=%QT%\bin;%PATH%
cd /d "%~dp0"
if not defined VCINSTALLDIR call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not exist build\build.ninja cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo "-DCMAKE_PREFIX_PATH=%QT%" || exit /b 1
cmake --build build || exit /b 1
if /i "%~1"=="test" powershell -NoProfile -ExecutionPolicy Bypass -File tests\run.ps1
exit /b %errorlevel%
