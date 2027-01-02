# Puts a copy of the built Qt app with its measuring tools into a folder that runs on another PC. For tests, not a release.
param([string]$To = "$env:USERPROFILE\Desktop\XLETH Laptop Test\qt-app")
$ErrorActionPreference = 'Stop'
$qt = (Resolve-Path "$PSScriptRoot\..").Path
$shipped = "$qt\..\dist\win-unpacked\resources\bridge"   # says which files the engine needs
if (-not (Test-Path "$shipped\xleth-engine.exe")) { throw 'Build the Electron package first: its bridge folder is the list of engine files.' }
New-Item -ItemType Directory -Force "$To\app\engine", "$To\tests\measure" | Out-Null
Copy-Item "$qt\build\xleth-qt.exe", "$qt\build\xleth-qt-gallery.exe", "$qt\build\xleth-qt-measure.exe", "$qt\build\ruler.exe" "$To\app"
foreach ($f in Get-ChildItem $shipped -File) {
    $built = "$qt\..\bridge\build\Release\$($f.Name)"
    Copy-Item $(if (Test-Path $built) { $built } else { $f.FullName }) "$To\app\engine"
}
Copy-Item "$shipped\msvcp140*.dll", "$shipped\vcruntime140*.dll" "$To\app"
& 'C:\Qt\6.12.1\msvc2022_64\bin\windeployqt.exe' --release --qmldir "$qt\ui" --qmldir "$qt\gallery" --no-translations --no-compiler-runtime --verbose 0 "$To\app\xleth-qt.exe" "$To\app\xleth-qt-gallery.exe"
if ($LASTEXITCODE) { throw 'windeployqt failed' }
Copy-Item "$PSScriptRoot\copy-project.ps1" "$To\tests"
Copy-Item "$PSScriptRoot\measure\measure.ps1", "$PSScriptRoot\measure\electron-page.js", "$PSScriptRoot\measure\electron-layout.json" "$To\tests\measure"
Copy-Item "$PSScriptRoot\measure\run.bat" $To
"Done: $To"
