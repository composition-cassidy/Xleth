@echo off
rem The Qt app on another PC. Made by qt\tests\laptop-copy.ps1. Needs the BFB 4 and BFB 5 folders next to this folder.
cd /d "%~dp0"
echo Close XLETH first. Everything here works on copies in C:\xleth-bench\work.
echo.
echo 1  Open BFB 4 in the Qt app and try it by hand (a fresh copy every time)
echo 2  Measure the preview against the installed XLETH (about 8 minutes, hands off the mouse and keyboard)
echo 3  The same as on a first open, while preview videos are being made (about 6 minutes)
echo 4  Look at all controls in every state and theme (the gallery)
echo 5  Measure 200 knobs while one turns (20 seconds, hands off the mouse and keyboard)
choice /c 12345 /n /m "Press 1 to 5: "
if errorlevel 5 goto knobs
if errorlevel 4 (start "" app\xleth-qt-gallery.exe& exit /b)
set busy=
set results=results\%COMPUTERNAME%
if errorlevel 3 (set busy=-Busy& set results=results\%COMPUTERNAME% first open& goto measure)
if errorlevel 2 goto measure
powershell -NoProfile -ExecutionPolicy Bypass -File tests\copy-project.ps1 "BFB 4" "%~dp0.."
if errorlevel 1 (echo Something went wrong, see the message above. & pause & exit /b 1)
start "" app\xleth-qt.exe "C:\xleth-bench\work\BFB 4"
exit /b
:measure
powershell -NoProfile -ExecutionPolicy Bypass -File tests\measure\measure.ps1 -App "%~dp0app" -ProjectsFrom "%~dp0.." -Results "%~dp0%results%" %busy%
if errorlevel 1 (echo Something went wrong, see the message above. & pause & exit /b 1)
type "%results%\summary.md"
pause
exit /b
:knobs
if not exist "results\%COMPUTERNAME%" mkdir "results\%COMPUTERNAME%"
start "" /wait app\xleth-qt-gallery.exe --measure "results\%COMPUTERNAME%\200 knobs.txt"
if errorlevel 1 (echo Something went wrong. & pause & exit /b 1)
type "results\%COMPUTERNAME%\200 knobs.txt"
pause
