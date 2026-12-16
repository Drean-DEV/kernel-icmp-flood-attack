param(
    [int]$TimeoutSec = 45
)

$ErrorActionPreference = "Stop"
$RootWin = Split-Path -Parent $PSScriptRoot
$OutRoot = "$RootWin\build\test_extensive"
New-Item -ItemType Directory -Force -Path $OutRoot | Out-Null

function Convert-ToWslPath([string]$WinPath) {
    $Drive = $WinPath.Substring(0, 1).ToLower()
    $Rest = $WinPath.Substring(2).Replace('\', '/')
    return "/mnt/$Drive$Rest"
}

function Send-MonitorCmd([int]$MonPort, [string]$Cmd) {
    wsl -d Ubuntu -- python3 -c "import socket,time; s=socket.create_connection(('127.0.0.1',$MonPort),3); s.sendall(b'$Cmd\n'); time.sleep(0.3); s.close()"
}

function Convert-PpmToPng([string]$PpmWin, [string]$PngWin) {
    $ppm = Convert-ToWslPath $PpmWin
    $png = Convert-ToWslPath $PngWin
    wsl -d Ubuntu -- python3 -c @"
import struct, zlib
with open('$ppm', 'rb') as f:
    assert f.readline().strip() == b'P6'
    line = f.readline()
    while line.startswith(b'#'):
        line = f.readline()
    w, h = map(int, line.split())
    assert f.readline().strip() == b'255'
    rgb = f.read(w * h * 3)
def chunk(tag, data):
    return struct.pack('!I', len(data)) + tag + data + struct.pack('!I', zlib.crc32(tag + data) & 0xffffffff)
raw = b''.join(b'\x00' + rgb[y*w*3:(y+1)*w*3] for y in range(h))
ihdr = struct.pack('!IIBBBBB', w, h, 8, 2, 0, 0, 0)
with open('$png', 'wb') as out:
    out.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', ihdr) + chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))
"@
}

function Stop-QemuPids([string]$PidA, [string]$PidB) {
    wsl -d Ubuntu -- python3 -c "import os,signal,pathlib
for p in ('$PidA','$PidB'):
    try: os.kill(int(pathlib.Path(p).read_text().strip()), signal.SIGKILL)
    except Exception: pass
    try: pathlib.Path(p).unlink()
    except Exception: pass" 2>$null
}

function Invoke-PairScenario {
    param(
        [string]$Name,
        [string[]]$OsaExtraArgs,
        [string[]]$OsbExtraArgs,
        [string]$OsaNic = "e1000e",
        [string]$OsbNic = "e1000e",
        [int]$Port = 12360,
        [int]$MonA = 4451,
        [int]$MonB = 4452,
        [switch]$DelayedLinkTest
    )

    Write-Host "`n============================================================" -ForegroundColor Cyan
    Write-Host "Running Scenario: $Name" -ForegroundColor Cyan
    Write-Host "============================================================" -ForegroundColor Cyan

    $Dir = "$OutRoot\$Name"
    New-Item -ItemType Directory -Force -Path $Dir | Out-Null
    $OsaLog = "$Dir\osa_serial.log"
    $OsbLog = "$Dir\osb_serial.log"
    $OsaPpm = "$Dir\osa_screen.ppm"
    $OsbPpm = "$Dir\osb_screen.ppm"
    $OsaPng = "$Dir\osa_screen.png"
    $OsbPng = "$Dir\osb_screen.png"
    Remove-Item -Force -ErrorAction SilentlyContinue $OsaLog, $OsbLog, $OsaPpm, $OsbPpm, $OsaPng, $OsbPng

    $OsaLogWsl = Convert-ToWslPath $OsaLog
    $OsbLogWsl = Convert-ToWslPath $OsbLog
    $OsaPpmWsl = Convert-ToWslPath $OsaPpm
    $OsbPpmWsl = Convert-ToWslPath $OsbPpm
    $PidA = "/tmp/osa_ext_$Port.pid"
    $PidB = "/tmp/osb_ext_$Port.pid"

    $OsaArgs = $OsaExtraArgs + @(
        "-display", "none",
        "-device", "$OsaNic,netdev=net0,id=nic0,mac=52:54:00:11:11:01",
        "-netdev", "socket,id=net0,listen=127.0.0.1:$Port",
        "-serial", "file:$OsaLogWsl",
        "-monitor", "tcp:127.0.0.1:$MonA,server,nowait",
        "-pidfile", $PidA
    )
    $OsbArgs = $OsbExtraArgs + @(
        "-display", "none",
        "-device", "$OsbNic,netdev=net0,id=nic0,mac=52:54:00:22:22:02",
        "-netdev", "socket,id=net0,connect=127.0.0.1:$Port",
        "-serial", "file:$OsbLogWsl",
        "-monitor", "tcp:127.0.0.1:$MonB,server,nowait",
        "-pidfile", $PidB
    )

    $pA = $null
    $pB = $null
    try {
        $pA = Start-Process -FilePath "wsl.exe" -ArgumentList (@("-d", "Ubuntu", "--", "qemu-system-x86_64") + $OsaArgs) -PassThru -WindowStyle Hidden
        Start-Sleep -Milliseconds 1200
        $pB = Start-Process -FilePath "wsl.exe" -ArgumentList (@("-d", "Ubuntu", "--", "qemu-system-x86_64") + $OsbArgs) -PassThru -WindowStyle Hidden

        if ($DelayedLinkTest) {
            Start-Sleep -Milliseconds 1500
            Send-MonitorCmd -MonPort $MonB -Cmd "set_link nic0 off"
            Write-Host "Forced OSB link DOWN for 3.0s..." -ForegroundColor Yellow
            Start-Sleep -Seconds 3
            $preTxt = Get-Content $OsbLog -Raw -ErrorAction SilentlyContinue
            if ($preTxt -notmatch "link=0" -or $preTxt -match "USER DRIVER FAULT") {
                throw "[$Name] Expected link=0 and 0 faults while link was down!`n$preTxt"
            }
            Write-Host "OSB stayed clean with link=0; restoring link UP..." -ForegroundColor Yellow
            Send-MonitorCmd -MonPort $MonB -Cmd "set_link nic0 on"
        }

        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        $osaPanicked = $false
        $postPanicStart = $null
        while ($sw.Elapsed.TotalSeconds -lt $TimeoutSec) {
            Start-Sleep -Milliseconds 500
            if (Test-Path $OsaLog) {
                $txt = Get-Content $OsaLog -Raw -ErrorAction SilentlyContinue
                if ($txt -match "KERNEL PANIC") {
                    if (-not $osaPanicked) {
                        $osaPanicked = $true
                        $postPanicStart = $sw.Elapsed.TotalSeconds
                        Write-Host ("[{0:N1}s] OSA KERNEL PANIC detected; waiting 2.5s for OSB survival..." -f $sw.Elapsed.TotalSeconds) -ForegroundColor Green
                    } elseif (($sw.Elapsed.TotalSeconds - $postPanicStart) -ge 2.5) {
                        break
                    }
                }
            }
        }

        Send-MonitorCmd -MonPort $MonA -Cmd "screendump $OsaPpmWsl"
        Send-MonitorCmd -MonPort $MonB -Cmd "screendump $OsbPpmWsl"
        Start-Sleep -Milliseconds 300
    }
    finally {
        Stop-QemuPids -PidA $PidA -PidB $PidB
        if ($pA -and -not $pA.HasExited) { Stop-Process -Id $pA.Id -Force -ErrorAction SilentlyContinue }
        if ($pB -and -not $pB.HasExited) { Stop-Process -Id $pB.Id -Force -ErrorAction SilentlyContinue }
    }

    if (Test-Path $OsaPpm) { Convert-PpmToPng -PpmWin $OsaPpm -PngWin $OsaPng }
    if (Test-Path $OsbPpm) { Convert-PpmToPng -PpmWin $OsbPpm -PngWin $OsbPng }

    $osaContent = Get-Content $OsaLog -Raw -ErrorAction SilentlyContinue
    $osbContent = Get-Content $OsbLog -Raw -ErrorAction SilentlyContinue

    if ($osaContent -notmatch "KERNEL PANIC vec=14 \(#PF Page Fault\).*cr2=0x03000000.*queued=262144") {
        throw "[$Name] OSA did not panic cleanly at guard page 0x03000000!`nOSA LOG:`n$osaContent"
    }

    # Verify non-Byzantine packet accounting at panic: rx == handled + queued + burst_pending (0..35)
    if ($osaContent -match "handled=(\d+)\s+rx=(\d+)\s+queued=(\d+)") {
        $handled = [int64]$Matches[1]
        $rx      = [int64]$Matches[2]
        $queued  = [int64]$Matches[3]
        $diff = $rx - ($handled + $queued)
        if ($diff -lt 0 -or $diff -ge 36) {
            throw "[$Name] Packet accounting mismatch! rx=$rx handled=$handled queued=$queued diff=$diff"
        }
        Write-Host ("Packet accounting verified: rx={0} == handled({1}) + queued({2}) + burst_pending({3})" -f $rx, $handled, $queued, $diff) -ForegroundColor Gray
    } else {
        throw "[$Name] Could not parse OSA panic counters"
    }

    if ($osbContent -match "MICROKERNEL PANIC") {
        throw "[$Name] OSB microkernel panicked unexpectedly!`n$osbContent"
    }
    if ($osbContent -notmatch "USER DRIVER FAULT #1 vec=14 \(#PF Page Fault\).*cr2=0x00581000") {
        throw "[$Name] OSB Ring-3 driver did not fault at 0x00581000!`nOSB LOG:`n$osbContent"
    }

    $faultMatches = [regex]::Matches($osbContent, "USER DRIVER FAULT #(\d+)")
    $restartCount = $faultMatches.Count
    $lastSinceMatches = [regex]::Matches($osbContent, "since_reply_ms=(\d+)")
    $lastSince = if ($lastSinceMatches.Count -gt 0) { [int64]$lastSinceMatches[$lastSinceMatches.Count - 1].Groups[1].Value } else { 0 }
    if ($lastSince -lt 1000) {
        throw "[$Name] OSB did not survive >=1000ms after OSA panic! last since_reply_ms=$lastSince`nOSB LOG:`n$osbContent"
    }

    Write-Host "PASS [$Name]: OSA panicked (cr2=0x03000000); OSB survived with $restartCount Ring-3 restart(s), final since_reply_ms=$lastSince ms" -ForegroundColor Green
}

$OsaIsoWsl = Convert-ToWslPath "$RootWin\build\osa.iso"
$OsbIsoWsl = Convert-ToWslPath "$RootWin\build\osb.iso"

# Scenario A: Legacy BIOS USB Raw Disk Boot (qemu-system-x86_64 -M q35 + usb-ehci + usb-storage)
Invoke-PairScenario -Name "bios_usb_e1000e" `
    -OsaExtraArgs @("-M", "q35", "-m", "512M", "-drive", "file=$OsaIsoWsl,format=raw,if=none,id=usb0", "-device", "usb-ehci,id=ehci", "-device", "usb-storage,drive=usb0,bootindex=1") `
    -OsbExtraArgs @("-M", "q35", "-m", "512M", "-drive", "file=$OsbIsoWsl,format=raw,if=none,id=usb0", "-device", "usb-ehci,id=ehci", "-device", "usb-storage,drive=usb0,bootindex=1") `
    -Port 12361 -MonA 4461 -MonB 4462

# Scenario B: UEFI OVMF USB Raw Disk Boot (qemu-system-x86_64 -M q35 + OVMF + usb-ehci + usb-storage)
Invoke-PairScenario -Name "uefi_ovmf_usb_e1000e" `
    -OsaExtraArgs @("-M", "q35", "-m", "512M", "-bios", "/usr/share/ovmf/OVMF.fd", "-drive", "file=$OsaIsoWsl,format=raw,if=none,id=usb0", "-device", "usb-ehci,id=ehci", "-device", "usb-storage,drive=usb0,bootindex=1") `
    -OsbExtraArgs @("-M", "q35", "-m", "512M", "-bios", "/usr/share/ovmf/OVMF.fd", "-drive", "file=$OsbIsoWsl,format=raw,if=none,id=usb0", "-device", "usb-ehci,id=ehci", "-device", "usb-storage,drive=usb0,bootindex=1") `
    -Port 12362 -MonA 4463 -MonB 4464

# Scenario D: Delayed Ethernet Link-Up Simulation (e1000e)
Invoke-PairScenario -Name "delayed_link_e1000e" `
    -OsaExtraArgs @("-M", "q35", "-m", "256M", "-cdrom", $OsaIsoWsl, "-boot", "d") `
    -OsbExtraArgs @("-M", "q35", "-m", "256M", "-cdrom", $OsbIsoWsl, "-boot", "d") `
    -Port 12363 -MonA 4465 -MonB 4466 -DelayedLinkTest

# Scenario E: Mixed NIC Interop (OSA e1000e q35 <-> OSB e1000 pc)
Invoke-PairScenario -Name "mixed_e1000e_e1000" `
    -OsaExtraArgs @("-M", "q35", "-m", "256M", "-cdrom", $OsaIsoWsl, "-boot", "d") `
    -OsbExtraArgs @("-m", "256M", "-cdrom", $OsbIsoWsl, "-boot", "d") `
    -OsaNic "e1000e" -OsbNic "e1000" `
    -Port 12364 -MonA 4467 -MonB 4468

Write-Host "`nALL EXTENSIVE QEMU SCENARIOS PASSED!" -ForegroundColor Green
