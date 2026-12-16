param(
    [switch]$Clean
)

$ErrorActionPreference = "Stop"
$RootWin = Split-Path -Parent $PSScriptRoot
$Drive = $RootWin.Substring(0, 1).ToLower()
$Rest = $RootWin.Substring(2).Replace('\', '/')
$RootWsl = "/mnt/$Drive$Rest"

if ($Clean) {
    wsl -d Ubuntu -- make -C "$RootWsl" clean
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

wsl -d Ubuntu -- make -C "$RootWsl" all
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "`nBuild succeeded:" -ForegroundColor Green
Get-ChildItem "$RootWin\build\*.iso" | Select-Object Name, Length, LastWriteTime
