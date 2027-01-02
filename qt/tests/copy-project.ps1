# Makes the working copy that tests and measurements use, and marks it as one. Everything here may be changed or deleted.
# The laptop test projects have paths that point to C:\xleth-bench\work, so the copies have to be there.
param([string]$Name, [string]$From = "$env:USERPROFILE\Desktop\XLETH Laptop Test", [string]$To = 'C:\xleth-bench\work', [switch]$WithoutProxies)
$ErrorActionPreference = 'Stop'
if (-not (Test-Path "$From\$Name\project.json")) { throw "$Name is missing in $From" }
for ($left = 30; $WithoutProxies -and (Test-Path "$To\$Name\proxies"); $left--) {   # the virus scanner can hold on to new files for a moment
    try { Remove-Item "$To\$Name\proxies" -Recurse -Force } catch { if ($left -le 0) { throw }; Start-Sleep 1 }
}
robocopy "$From\$Name" "$To\$Name" /E /NFL /NDL /NJH /NJS /NP | Out-Null
if ($LASTEXITCODE -ge 8) { throw "Copy failed for $Name" }
Set-Content "$To\$Name\XLETH-TEST-COPY" 'A copy for tests. Tests refuse to touch a project without this file.'
$global:LASTEXITCODE = 0
"$To\$Name"
