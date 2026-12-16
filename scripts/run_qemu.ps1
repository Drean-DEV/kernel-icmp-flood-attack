param(
    [ValidateSet("e1000", "e1000e", "rtl8139")]
    [string]$Nic = "e1000e",
    [int]$Port = 12345
)

$ErrorActionPreference = "Stop"
$RootWin = Split-Path -Parent $PSScriptRoot
$WinQemu = "C:\Program Files\qemu\qemu-system-i386.exe"
$UseWsl = -not (Test-Path $WinQemu)
if ($UseWsl) {
    $Cmd = Get-Command qemu-system-i386 -ErrorAction SilentlyContinue
    if ($Cmd) {
        $WinQemu = $Cmd.Source
        $UseWsl = $false
    }
}

function Convert-ToWslPath([string]$WinPath) {
    $Drive = $WinPath.Substring(0, 1).ToLower()
    $Rest = $WinPath.Substring(2).Replace('\', '/')
    return "/mnt/$Drive$Rest"
}

$OsaIso = "$RootWin\build\osa.iso"
$OsbIso = "$RootWin\build\osb.iso"
if (-not (Test-Path $OsaIso) -or -not (Test-Path $OsbIso)) {
    throw "ISOs not found. Run .\scripts\build.ps1 first."
}

$MachineArgs = @()
if ($Nic -eq "e1000e") {
    $MachineArgs = @("-M", "q35")
}

$OsaIsoArg = if ($UseWsl) { Convert-ToWslPath $OsaIso } else { $OsaIso }
$OsbIsoArg = if ($UseWsl) { Convert-ToWslPath $OsbIso } else { $OsbIso }
$OsaLogWin = "$RootWin\build\osa_serial.log"
$OsbLogWin = "$RootWin\build\osb_serial.log"
$OsaErrWin = "$RootWin\build\osa_qemu_err.log"
$OsbErrWin = "$RootWin\build\osb_qemu_err.log"
Remove-Item -Force -ErrorAction SilentlyContinue $OsaErrWin, $OsbErrWin
$OsaLogArg = if ($UseWsl) { Convert-ToWslPath $OsaLogWin } else { $OsaLogWin }
$OsbLogArg = if ($UseWsl) { Convert-ToWslPath $OsbLogWin } else { $OsbLogWin }

$DisplayArgs = if ($UseWsl) { @("-display", "gtk") } else { @() }

$OsaArgs = $MachineArgs + $DisplayArgs + @(
    "-m", "256M",
    "-cdrom", $OsaIsoArg,
    "-boot", "d",
    "-device", "$Nic,netdev=net0,mac=52:54:00:11:11:01",
    "-netdev", "socket,id=net0,listen=127.0.0.1:$Port",
    "-serial", "file:$OsaLogArg",
    "-name", "OSA_Monolithic_192.168.0.1"
)

$OsbArgs = $MachineArgs + $DisplayArgs + @(
    "-m", "256M",
    "-cdrom", $OsbIsoArg,
    "-boot", "d",
    "-device", "$Nic,netdev=net0,mac=52:54:00:22:22:02",
    "-netdev", "socket,id=net0,connect=127.0.0.1:$Port",
    "-serial", "file:$OsbLogArg",
    "-name", "OSB_Microkernel_192.168.0.2"
)

Write-Host "Starting OSA (Monolithic) and OSB (Microkernel) with NIC=$Nic on 127.0.0.1:$Port (WSL=$UseWsl)..."
Write-Host "Serial logs: $OsaLogWin | $OsbLogWin"
if ($UseWsl) {
    $pA = Start-Process -FilePath "wsl.exe" -ArgumentList (@("-d", "Ubuntu", "--", "qemu-system-i386") + $OsaArgs) -PassThru -WindowStyle Hidden -RedirectStandardError $OsaErrWin
    Start-Sleep -Milliseconds 800
    $pB = Start-Process -FilePath "wsl.exe" -ArgumentList (@("-d", "Ubuntu", "--", "qemu-system-i386") + $OsbArgs) -PassThru -WindowStyle Hidden -RedirectStandardError $OsbErrWin
} else {
    $pA = Start-Process -FilePath $WinQemu -ArgumentList $OsaArgs -PassThru -RedirectStandardError $OsaErrWin
    Start-Sleep -Milliseconds 600
    $pB = Start-Process -FilePath $WinQemu -ArgumentList $OsbArgs -PassThru -RedirectStandardError $OsbErrWin
}

Start-Sleep -Milliseconds 1500
if ($pA.HasExited -or $pB.HasExited) {
    if ($pA.HasExited -and (Test-Path $OsaErrWin)) {
        Write-Warning ("OSA exited early (code {0}):`n{1}" -f $pA.ExitCode, (Get-Content $OsaErrWin -Raw))
    }
    if ($pB.HasExited -and (Test-Path $OsbErrWin)) {
        Write-Warning ("OSB exited early (code {0}):`n{1}" -f $pB.ExitCode, (Get-Content $OsbErrWin -Raw))
    }
}

Write-Host "OSA PID=$($pA.Id), OSB PID=$($pB.Id). Close both QEMU windows to exit."
Wait-Process -Id $pA.Id, $pB.Id -ErrorAction SilentlyContinue
