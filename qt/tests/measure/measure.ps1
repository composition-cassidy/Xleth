# Plays the same projects in the Qt app and in the Electron app, and compares how evenly the pictures come.
# Close XLETH first and leave the PC alone while it runs (about 45 seconds per project, app and run).
param([string]$Exe,                     # XLETH.exe of the Electron app, if not the installed one
      [int]$Runs = 2, [string[]]$Projects = @('BFB 4', 'BFB 5'),
      [string]$ProjectsFrom = "$env:USERPROFILE\Desktop\XLETH Laptop Test",
      [string]$App = (Resolve-Path "$PSScriptRoot\..\..\build"),
      [string]$Results = "$App\results\preview",
      [int]$IdleFirst = 10,             # seconds without mouse or keyboard before each run
      [switch]$Busy)                    # as after opening a project for the first time: the engine builds its preview videos meanwhile
$ErrorActionPreference = 'Stop'
if (Get-Process XLETH, xleth-engine -ErrorAction SilentlyContinue) { throw 'Close XLETH first.' }
$env:PATH = "C:\Qt\6.12.1\msvc2022_64\bin;$env:PATH"   # for a build; a copy for another PC has Qt beside it
$work = 'C:\xleth-bench\work'   # where copy-project.ps1 puts the copies
$settings = "$env:APPDATA\xleth-ui"
if (-not $Exe) {
    $Exe = "$env:LOCALAPPDATA\Programs", $env:ProgramFiles | Where-Object { Test-Path $_ } |
        ForEach-Object { Get-ChildItem $_ -Filter XLETH.exe -Recurse -Depth 2 -ErrorAction SilentlyContinue } |
        Select-Object -First 1 -ExpandProperty FullName
}
$apps = @('qt')
if ($Exe -and (Test-Path (Join-Path (Split-Path $Exe) 'resources\bridge\xleth-engine.exe'))) { $apps += 'electron' }
else { Write-Warning 'No XLETH with xleth-engine.exe (1.4.0-dev or later) found, so only the Qt app is measured. Pass -Exe "C:\...\XLETH.exe" to compare.' }
New-Item -ItemType Directory -Force $Results | Out-Null
$Results = (Resolve-Path $Results).Path
function Reset-Project([string]$n) {
    Get-Process xleth-engine -ErrorAction SilentlyContinue | Wait-Process -Timeout 30   # the last one may still be closing its files
    $null = & "$PSScriptRoot\..\copy-project.ps1" $n $ProjectsFrom -WithoutProxies:$Busy
}
foreach ($n in $Projects) { Reset-Project $n }

Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices;
public static class Native {
    [StructLayout(LayoutKind.Sequential)] struct C { public uint cb, faults; public UIntPtr a, b, c, d, e, f, g, h, commit, privateSet; public ulong shared; }
    [DllImport("psapi.dll")] static extern bool GetProcessMemoryInfo(IntPtr p, ref C c, uint cb);
    // Task Manager's "Memory" is the private working set.
    public static double PrivateSetMB(IntPtr p) { var c = new C(); c.cb = (uint)Marshal.SizeOf(c); return GetProcessMemoryInfo(p, ref c, c.cb) ? c.privateSet.ToUInt64() / 1048576.0 : -1; }
    [StructLayout(LayoutKind.Sequential)] struct L { public uint cb, time; }
    [DllImport("user32.dll")] static extern bool GetLastInputInfo(ref L l);
    public static double IdleSeconds() { var l = new L(); l.cb = 8; GetLastInputInfo(ref l); return unchecked((uint)Environment.TickCount - l.time) / 1000.0; }
    [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int w, int t, uint flags);
    [DllImport("user32.dll")] static extern bool ShowWindow(IntPtr h, int how);
    [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
    public static void OnTop(IntPtr h) { SetWindowPos(h, new IntPtr(-1), 0, 0, 0, 0, 0x13); }  // not moved, sized or activated
    public static void Minimize(IntPtr h) { ShowWindow(h, 6); }
}
'@

# A covered window is not drawn, so nothing may be in front. When somebody uses the PC the window gets out of the way at once,
# finishes by itself (closing it while a plugin loads would get that plugin blocked), and that run is done again.
function Watch-User($p) {
    if ($script:touched) { return }
    $p.Refresh()
    if ($p.HasExited -or $p.MainWindowHandle -eq 0) { return }
    if ([Native]::IdleSeconds() -lt ((Get-Date) - $script:begun).TotalSeconds) { $script:touched = $true; [Native]::Minimize($p.MainWindowHandle) }
    else { [Native]::OnTop($p.MainWindowHandle) }
}
function Invoke-Undisturbed([string]$what, [scriptblock]$job) {
    while ($true) {
        if ([Native]::IdleSeconds() -lt $IdleFirst) { Write-Host "Waiting until the mouse and keyboard are left alone for $IdleFirst s..." }
        while ([Native]::IdleSeconds() -lt $IdleFirst) { Start-Sleep 1 }
        $null = [Native]::SetCursorPos(3, 900)   # a large pointer is part of the screen's picture, so keep it off the preview
        Write-Host $what
        $script:touched = $false; $script:begun = (Get-Date).AddSeconds(1)
        try { $r = & $job } catch { if (-not $script:touched) { throw } }
        if (-not $script:touched) { return $r }
        Write-Host '  The PC was used meanwhile. Doing this one again.'
    }
}
function Get-Memory([string]$ui) {
    $row = @{ ui = 0.0; uiCommit = 0.0; engine = 0.0; engineCommit = 0.0; processes = 0 }
    foreach ($p in Get-Process $ui, xleth-engine -ErrorAction SilentlyContinue) {
        $kind = if ($p.ProcessName -eq 'xleth-engine') { 'engine' } else { 'ui'; }
        if ($kind -eq 'ui') { $row.processes++ }
        try { $row[$kind] += [Native]::PrivateSetMB($p.Handle); $row["${kind}Commit"] += $p.PrivateMemorySize64 / 1MB } catch { }
    }
    [pscustomobject]$row
}
function Get-Median($values) { $v = @($values | Sort-Object); if ($v.Count) { [math]::Round($v[[int][math]::Floor($v.Count / 2)], 1) } }
function Get-MemorySummary($samples) {
    $o = [ordered]@{ samples = @($samples).Count }
    foreach ($k in 'ui', 'uiCommit', 'engine', 'engineCommit', 'processes') { $o[$k] = Get-Median @($samples | ForEach-Object $k) }
    $o
}

# ── Chrome DevTools connection, to run electron-page.js inside XLETH ──
function Connect-Page([int]$port) {
    $deadline = (Get-Date).AddSeconds(90)
    while ($true) {
        try { $page = @(Invoke-RestMethod "http://127.0.0.1:$port/json" -TimeoutSec 2) | ForEach-Object { $_ } | Where-Object { $_.type -eq 'page' -and $_.title -eq 'XLETH' } | Select-Object -First 1 } catch { $page = $null }
        if ($page) { break }
        if ((Get-Date) -gt $deadline) { throw 'XLETH did not open' }
        Start-Sleep -Milliseconds 300
    }
    $script:socket = New-Object Net.WebSockets.ClientWebSocket
    $script:socket.ConnectAsync([uri]$page.webSocketDebuggerUrl, [Threading.CancellationToken]::None).Wait()
    $script:sent = 0
}
function Invoke-Page([string]$method, $params = @{}, [scriptblock]$meanwhile) {
    $none = [Threading.CancellationToken]::None
    $script:sent++
    $bytes = [Text.Encoding]::UTF8.GetBytes((@{ id = $script:sent; method = $method; params = $params } | ConvertTo-Json -Compress -Depth 5))
    $script:socket.SendAsync([ArraySegment[byte]]::new($bytes), 'Text', $true, $none).Wait()
    $buffer = [byte[]]::new(65536)
    while ($true) {
        $text = New-Object IO.MemoryStream
        do {
            $task = $script:socket.ReceiveAsync([ArraySegment[byte]]::new($buffer), $none)
            while (-not $task.Wait(2000)) { if ($meanwhile) { & $meanwhile } }
            $text.Write($buffer, 0, $task.Result.Count)
        } until ($task.Result.EndOfMessage)
        $reply = [Text.Encoding]::UTF8.GetString($text.ToArray()) | ConvertFrom-Json
        if ($reply.id -eq $script:sent) { break }
    }
    if ($reply.error) { throw $reply.error.message }
    $reply.result
}
function Invoke-Js([string]$code, [scriptblock]$meanwhile) {
    $r = Invoke-Page 'Runtime.evaluate' @{ expression = $code; awaitPromise = $true; returnByValue = $true } $meanwhile
    if ($r.exceptionDetails) { throw "$code : $($r.exceptionDetails.exception.description)" }
    $r.result.value
}

# A settings folder of its own: the user's audio device and themes, this test's window layout, size 100%, full preview quality.
function New-Settings {
    $ui = "$env:TEMP\xleth-qt-measure\$([guid]::NewGuid())"   # a new one each time: Chromium holds on to the last one for a while
    New-Item -ItemType Directory -Force $ui | Out-Null
    Copy-Item "$PSScriptRoot\electron-layout.json" "$ui\layout.json"
    if (Test-Path "$settings\themes") { Copy-Item "$settings\themes" $ui -Recurse }
    $saved = if (Test-Path "$settings\xleth-settings.json") { Get-Content "$settings\xleth-settings.json" -Raw -Encoding UTF8 | ConvertFrom-Json } else { [pscustomobject]@{} }
    foreach ($kv in @{ uiScale = 100; previewResolutionScale = 1; previewResolutionAutoMode = $false }.GetEnumerator()) { $saved | Add-Member $kv.Key $kv.Value -Force }
    [IO.File]::WriteAllText("$ui\xleth-settings.json", ($saved | ConvertTo-Json -Depth 20))
    $ui
}

function Measure-Qt([string]$project, [string]$file) {
    $samples = @()
    $env:QT_ENABLE_HIGHDPI_SCALING = '0'   # 1:1 on a scaled screen, as --force-device-scale-factor=1 does for Electron
    try { $p = Start-Process "$App\xleth-qt-measure.exe" "`"$project`" `"$file`" `"$(New-Settings)\xleth-settings.json`"$(if ($Busy) { ' --busy' })" -PassThru -WorkingDirectory $App -RedirectStandardError "$file.err" } finally { Remove-Item Env:QT_ENABLE_HIGHDPI_SCALING }
    $null = $p.Handle
    while (-not $p.WaitForExit(1000)) { Watch-User $p; if (Get-Process ruler -ErrorAction SilentlyContinue) { $samples += Get-Memory 'xleth-qt-measure' } }
    if ($p.ExitCode) { throw "the Qt app failed: $(Get-Content "$file.err" -Raw)" }
    Remove-Item "$file.err"
    $r = Get-Content $file -Raw | ConvertFrom-Json
    $r | Add-Member memoryMB (Get-MemorySummary $samples)
    $r
}

function Measure-Electron([string]$project, [string]$file) {
    $ui = New-Settings
    $port = 9333
    $p = Start-Process $Exe "`"--xleth-reopen=$project`" `"--user-data-dir=$ui`" --remote-debugging-port=$port --force-device-scale-factor=1" -PassThru
    try {
        Connect-Page $port
        $null = Invoke-Page 'Emulation.setFocusEmulationEnabled' @{ enabled = $true }   # out of focus, XLETH stops its preview
        $null = Invoke-Page 'Page.bringToFront'
        $deadline = (Get-Date).AddSeconds(90)
        while (-not (Invoke-Js "!!([...document.querySelectorAll('canvas')].find(c => c.width === 960 && c.height === 540) && document.querySelector('.timeline-canvas-container') && window.xleth?.window)")) {
            if ((Get-Date) -gt $deadline) { throw 'XLETH did not open the project' }
            Watch-User $p
            Start-Sleep -Milliseconds 500
        }
        Start-Sleep 3
        Watch-User $p
        $null = Invoke-Js 'window.xleth.window.maximize()'
        Start-Sleep 2
        Watch-User $p
        $null = Invoke-Js (Get-Content "$PSScriptRoot\electron-page.js" -Raw -Encoding UTF8)
        $r = Invoke-Js "M.prepare($(if ($Busy) { 'true' } else { 'false' }))"  { Watch-User $p }
        if ($r.rect.w -ne 960 -or $r.rect.h -ne 540) { throw "XLETH's preview is $($r.rect.w)x$($r.rect.h), not 960x540" }
        $enginePid = (Get-Process xleth-engine).Id
        $sample = { Watch-User $p; $script:electronSamples += Get-Memory 'XLETH' }
        $script:electronSamples = @()
        foreach ($name in , 'play') {
            $seconds = Invoke-Js 'M.begin()' { Watch-User $p }
            $ruler = Start-Process "$App\ruler.exe" "$enginePid $($r.rect.x) $($r.rect.y) $($seconds + 2) `"$file.$name.ruler.json`"" -PassThru -WindowStyle Hidden
            $null = $ruler.Handle
            Start-Sleep 1   # the ruler starts before and stops after: taking hold of the screen can cost a frame or more
            $r | Add-Member $name (Invoke-Js 'M.record()' $sample)
            if (-not $ruler.WaitForExit(10000) -or $ruler.ExitCode) { Write-Warning "ruler failed on $name" }
            $null = Invoke-Js 'M.pause()'
        }
        $r | Add-Member memoryMB (Get-MemorySummary $script:electronSamples)
        $shot = Invoke-Page 'Page.captureScreenshot' @{ format = 'png' }
        [IO.File]::WriteAllBytes("$file.png", [Convert]::FromBase64String($shot.data))
        $r
    } finally {
        if ($script:socket) { $script:socket.Dispose(); $script:socket = $null }
        $null = $p.CloseMainWindow()
        if (-not $p.WaitForExit(20000)) { taskkill /t /f /pid $p.Id | Out-Null }
    }
}

$all = @()
foreach ($run in 1..$Runs) {
    foreach ($n in $Projects) {
        $order = if ($run % 2) { $apps } else { @($apps[($apps.Count - 1)..0]) }   # the second one profits from warm caches: take turns
        foreach ($a in $order) {
            $file = "$Results\$n $a run$run.json"
            $r = Invoke-Undisturbed "Run $run of ${Runs}: $n in $a" {
                if ($Busy) { Reset-Project $n }
                $r = if ($a -eq 'qt') { Measure-Qt "$work\$n" $file } else { Measure-Electron "$work\$n" $file }
                foreach ($name in , 'play') {
                    $screen = Get-Content "$file.$name.ruler.json" -Raw | ConvertFrom-Json
                    Remove-Item "$file.$name.ruler.json"
                    if ($screen.exact -lt 0.5 * $screen.screens) { throw "something covered the preview in $file ($($screen.lastUnmatched))" }
                    $r.$name | Add-Member screen $screen
                }
                $r
            }
            $r | ConvertTo-Json -Depth 8 | Set-Content $file -Encoding UTF8
            $all += [pscustomobject]@{ project = $n; app = $a; run = $run; r = $r }
        }
    }
}

Remove-Item "$env:TEMP\xleth-qt-measure" -Recurse -Force -ErrorAction SilentlyContinue

$lines = @("$env:COMPUTERNAME, $Runs runs, $(Get-Date -Format 'yyyy-MM-dd HH:mm'). Times in ms: middle run (every run).", '')
function Format-Runs($values) { $v = @($values); if ($v.Count -eq 0) { return '-' }; "$(Get-Median $v) ($(($v | ForEach-Object { $_ }) -join ', '))" }
foreach ($n in $Projects) {
    $lines += "## $n", '', "| | $($apps -join ' | ') |", "|---|$('---|' * $apps.Count)"
    $rows = [ordered]@{}; $pooled = [ordered]@{}
    foreach ($name in , 'play') {
        $rows["$name, preview gap seen by the app, worst 1%"] = { $args[0].$name.previewGapMs.p99 }.GetNewClosure()
        $rows["$name, preview gap on screen, worst 1%"] = { $args[0].$name.screen.shownGapMs.p99 }.GetNewClosure()
        $rows["$name, preview gap on screen, longest"] = { $args[0].$name.screen.shownGapMs.max }.GetNewClosure()
        $pooled["$name, preview gap on screen, worst 1% of all runs together"] = $name
        $rows["$name, UI frame gap, worst 1%"] = { $args[0].$name.uiGapMs.p99 }.GetNewClosure()
        $rows["$name, UI frame gap, longest"] = { $args[0].$name.uiGapMs.max }.GetNewClosure()
        $rows["$name, screen update gap, worst 1%"] = { $args[0].$name.screen.screenGapMs.p99 }.GetNewClosure()
        $rows["$name, finished picture to screen, middle"] = { $args[0].$name.screen.finishedToScreenMs.p50 }.GetNewClosure()
        $rows["$name, finished picture to screen, worst 1%"] = { $args[0].$name.screen.finishedToScreenMs.p99 }.GetNewClosure()
        $rows["$name, pictures never shown"] = { $args[0].$name.screen.dropped }.GetNewClosure()
        $rows["$name, screens not bit for bit"] = { $args[0].$name.screen.unmatched }.GetNewClosure()
        $rows["$name, screens checked"] = { $args[0].$name.screen.screens }.GetNewClosure()
    }
    foreach ($label in $pooled.Keys) {
        $cells = foreach ($a in $apps) {
            $gaps = @($all | Where-Object { $_.project -eq $n -and $_.app -eq $a } | ForEach-Object { $_.r.($pooled[$label]).screen.shownGaps } | Sort-Object)
            "$($gaps[[int][math]::Floor(0.99 * $gaps.Count)]) (of $($gaps.Count))"
        }
        $lines += "| $label | $($cells -join ' | ') |"
    }
    $rows['RAM of the UI, MB'] = { $args[0].memoryMB.ui }
    $rows['RAM of the engine, MB'] = { $args[0].memoryMB.engine }
    $rows['Commit of the UI, MB'] = { $args[0].memoryMB.uiCommit }
    $rows['Commit of the engine, MB'] = { $args[0].memoryMB.engineCommit }
    foreach ($label in $rows.Keys) {
        $cells = foreach ($a in $apps) { Format-Runs @($all | Where-Object { $_.project -eq $n -and $_.app -eq $a } | ForEach-Object { & $rows[$label] $_.r }) }
        $lines += "| $label | $($cells -join ' | ') |"
    }
    $lines += ''
}
$lines | Set-Content "$Results\summary.md" -Encoding UTF8
"Done: $Results\summary.md"
