# All tests of the Qt app, at 100% and 150%. Opens a window and starts engines for about two minutes.
param([string]$Only, [string[]]$Scales = @('1', '1.5'))   # Only: names of app tests, if not all
$ErrorActionPreference = 'Stop'
if (Get-Process XLETH, xleth-engine -ErrorAction SilentlyContinue) { throw 'Close XLETH first.' }
$env:PATH = "C:\Qt\6.12.1\msvc2022_64\bin;$env:PATH"
$build = (Resolve-Path "$PSScriptRoot\..\build").Path
New-Item -ItemType Directory -Force "$build\results" | Out-Null
# Qt prints nothing where there is no console, so the results go to a file first.
function Invoke-Test([string]$exe, [string]$name, [string[]]$tests) {
    $file = "$build\results\$name.txt"
    $p = Start-Process "$build\$exe" (@('-o', "`"$file,txt`"") + @($tests | Where-Object { $_ })) -PassThru -WorkingDirectory $build
    $null = $p.Handle
    if (-not $p.WaitForExit(300000)) { Stop-Process -Id $p.Id; 'Stopped after 5 minutes.' | Add-Content $file }
    Get-Content $file | Where-Object { $_ -notmatch '^(PASS|\*|Config|QDEBUG)' } | Write-Host
    if ($p.ExitCode) { $script:failed = 1 }
}
$failed = 0
Invoke-Test 'test_units.exe' 'units' @()
Invoke-Test 'test_theme.exe' 'theme' @()
Invoke-Test 'test_controls.exe' 'controls' @()
foreach ($scale in $Scales) {
    Write-Host "== $([double]$scale * 100)% =="
    $env:XLETH_TEST_PROJECT = & "$PSScriptRoot\copy-project.ps1" 'BFB 4'
    $env:XLETH_TEST_OTHER = & "$PSScriptRoot\copy-project.ps1" 'VAT19'
    $env:QT_ENABLE_HIGHDPI_SCALING = '0'; $env:QT_SCALE_FACTOR = $scale
    Invoke-Test 'test_app.exe' "app at $([double]$scale * 100)%" @($Only -split ' ')
}
exit $failed
