param(
    [ValidateSet("e1000", "e1000e", "rtl8139")]
    [string]$Nic = "e1000e",
    [int]$TimeoutSec = 65,
    [int]$Port = 12346,
    [string]$OutDir = ""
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

if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $OutDir = "$RootWin\build\test_$Nic"
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$OsaLog = "$OutDir\osa_serial.log"
$OsbLog = "$OutDir\osb_serial.log"
$OsaPpm = "$OutDir\osa_screen.ppm"
$OsbPpm = "$OutDir\osb_screen.ppm"
Remove-Item -Force -ErrorAction SilentlyContinue $OsaLog, $OsbLog, $OsaPpm, $OsbPpm

function Send-MonitorCmd([int]$MonPort, [string]$Cmd) {
    try {
        if ($UseWsl) {
            wsl -d Ubuntu -- python3 -c "import socket,time; s=socket.create_connection(('127.0.0.1',$MonPort),3); s.sendall(b'$Cmd\n'); time.sleep(0.3); s.close()"
        } else {
            $client = New-Object System.Net.Sockets.TcpClient("127.0.0.1", $MonPort)
            $stream = $client.GetStream()
            $writer = New-Object System.IO.StreamWriter($stream)
            $writer.AutoFlush = $true
            $writer.WriteLine($Cmd)
            Start-Sleep -Milliseconds 300
            $writer.Close()
            $client.Close()
        }
    } catch {
        Write-Warning "Monitor command '$Cmd' on port $MonPort failed: $_"
    }
}

$OsaPidFile = "/tmp/osa_qemu_$Port.pid"
$OsbPidFile = "/tmp/osb_qemu_$Port.pid"

$pA = $null
$pB = $null
try {
    $MachineArgs = @()
    if ($Nic -eq "e1000e") {
        $MachineArgs = @("-M", "q35")
    }

    $OsaIsoArg = if ($UseWsl) { Convert-ToWslPath $OsaIso } else { $OsaIso }
    $OsbIsoArg = if ($UseWsl) { Convert-ToWslPath $OsbIso } else { $OsbIso }
    $OsaLogArg = if ($UseWsl) { Convert-ToWslPath $OsaLog } else { $OsaLog }
    $OsbLogArg = if ($UseWsl) { Convert-ToWslPath $OsbLog } else { $OsbLog }
    $OsaPpmArg = if ($UseWsl) { Convert-ToWslPath $OsaPpm } else { $OsaPpm }
    $OsbPpmArg = if ($UseWsl) { Convert-ToWslPath $OsbPpm } else { $OsbPpm }

    $OsaArgs = $MachineArgs + @(
        "-m", "128M",
        "-cdrom", $OsaIsoArg,
        "-boot", "d",
        "-display", "none",
        "-device", "$Nic,netdev=net0,mac=52:54:00:11:11:01",
        "-netdev", "socket,id=net0,listen=127.0.0.1:$Port",
        "-serial", "file:$OsaLogArg",
        "-monitor", "tcp:127.0.0.1:4441,server,nowait"
    )
    $OsbArgs = $MachineArgs + @(
        "-m", "128M",
        "-cdrom", $OsbIsoArg,
        "-boot", "d",
        "-display", "none",
        "-device", "$Nic,netdev=net0,mac=52:54:00:22:22:02",
        "-netdev", "socket,id=net0,connect=127.0.0.1:$Port",
        "-serial", "file:$OsbLogArg",
        "-monitor", "tcp:127.0.0.1:4442,server,nowait"
    )

    if ($UseWsl) {
        $OsaArgs += @("-pidfile", $OsaPidFile)
        $OsbArgs += @("-pidfile", $OsbPidFile)
        $pA = Start-Process -FilePath "wsl.exe" -ArgumentList (@("-d", "Ubuntu", "--", "qemu-system-i386") + $OsaArgs) -PassThru -WindowStyle Hidden
        Start-Sleep -Milliseconds 1000
        $pB = Start-Process -FilePath "wsl.exe" -ArgumentList (@("-d", "Ubuntu", "--", "qemu-system-i386") + $OsbArgs) -PassThru -WindowStyle Hidden
    } else {
        $pA = Start-Process -FilePath $WinQemu -ArgumentList $OsaArgs -PassThru -WindowStyle Hidden
        Start-Sleep -Milliseconds 600
        $pB = Start-Process -FilePath $WinQemu -ArgumentList $OsbArgs -PassThru -WindowStyle Hidden
    }

    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $osaPanicked = $false
    $postPanicWaitStart = $null

    while ($sw.Elapsed.TotalSeconds -lt $TimeoutSec) {
        Start-Sleep -Milliseconds 500
        if (Test-Path $OsaLog) {
            $txt = Get-Content $OsaLog -Raw -ErrorAction SilentlyContinue
            if ($txt -match "KERNEL PANIC") {
                if (-not $osaPanicked) {
                    $osaPanicked = $true
                    $postPanicWaitStart = $sw.Elapsed.TotalSeconds
                    Write-Host ("[{0:N1}s] Detected OSA KERNEL PANIC! Waiting 2.5s to verify OSB keeps running..." -f $sw.Elapsed.TotalSeconds)
                } elseif (($sw.Elapsed.TotalSeconds - $postPanicWaitStart) -ge 2.5) {
                    break
                }
            }
        }
    }

    Send-MonitorCmd -MonPort 4441 -Cmd "screendump $OsaPpmArg"
    Send-MonitorCmd -MonPort 4442 -Cmd "screendump $OsbPpmArg"
    Start-Sleep -Milliseconds 300
}
finally {
    if ($UseWsl) {
        wsl -d Ubuntu -- python3 -c "import os,signal,pathlib`nfor p in ('$OsaPidFile','$OsbPidFile'):`n try: os.kill(int(pathlib.Path(p).read_text().strip()), signal.SIGKILL)`n except Exception: pass`n try: pathlib.Path(p).unlink()`n except Exception: pass" 2>$null
    }
    if ($pA -and -not $pA.HasExited) { Stop-Process -Id $pA.Id -Force -ErrorAction SilentlyContinue }
    if ($pB -and -not $pB.HasExited) { Stop-Process -Id $pB.Id -Force -ErrorAction SilentlyContinue }
}

Write-Host "`n=== OSA SERIAL ($Nic) ===" -ForegroundColor Cyan
if (Test-Path $OsaLog) { Get-Content $OsaLog | Select-Object -Last 25 }
Write-Host "`n=== OSB SERIAL ($Nic) ===" -ForegroundColor Green
if (Test-Path $OsbLog) { Get-Content $OsbLog | Select-Object -Last 25 }
