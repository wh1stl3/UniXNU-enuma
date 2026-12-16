# SPDX-License-Identifier: BSD-2-Clause-Patent
# Unattended flash + COM4 capture + guaranteed fastboot return guard for enuma (d0fd0840).
# NEVER touches fe5ed56e (nuwa) or COM3.
param(
    [string]$BootImg = "d:\Code\PortingiOS\enuma\UniXNU-enuma\out\current\bootimg-0.bin",
    [string[]]$Commands = @("wifi", "dpu", "fps", "status"),
    [int]$BootTimeoutSec = 90,
    [int]$PostEnumDelaySec = 3,
    [switch]$SkipFlash
)

$ErrorActionPreference = 'Continue'
$Serial = 'd0fd0840'

function Find-EnumaCom {
    $dev = Get-CimInstance Win32_PnPEntity | Where-Object {
        $_.PNPDeviceID -like '*VID_1209&PID_316D*ENUMA*' -and $_.Name -match '\((COM\d+)\)'
    } | Select-Object -First 1
    if ($dev -and $dev.Name -match '\((COM\d+)\)') {
        return $Matches[1]
    }
    return $null
}

function Test-EnumaFastboot {
    $fb = (& fastboot devices 2>&1) -join "`n"
    return ($fb -match "(?m)^$Serial\s+fastboot")
}

function Send-EnumaComCmd([string]$Com, [string]$Cmd, [int]$WaitMs = 900) {
    $sp = New-Object System.IO.Ports.SerialPort $Com, 115200, 'None', 8, 'One'
    $sp.ReadTimeout = 1200
    $sp.WriteTimeout = 1200
    $sp.DtrEnable = $true
    $sp.RtsEnable = $true
    $sp.Open()
    try {
        $sp.DiscardInBuffer()
        $sp.Write("$Cmd`r`n")
        Start-Sleep -Milliseconds $WaitMs
        try { return $sp.ReadExisting() } catch { return "" }
    } finally {
        if ($sp.IsOpen) { $sp.Close() }
    }
}

function Ensure-EnumaFastboot {
    # Fast check (8s @ 250ms) for d0fd0840 in fastboot; if missed, enter fast persistent COM/fastboot/adb recovery poll (500ms).
    $retryCount = 0
    while ($true) {
        for ($t = 0; $t -lt 32; $t++) {
            if (Test-EnumaFastboot) {
                # Reset ABL USB state cleanly so idle fastboot won't drop into "Press any key to shutdown".
                $mds = (& fastboot -s $Serial getvar max-download-size 2>&1) -join "`n"
                if ($mds -notmatch 'max-download-size:\s*\d+') {
                    & fastboot -s $Serial reboot bootloader 2>&1 | Out-Null
                    Start-Sleep -Seconds 3
                }
                Write-Output "BACK_IN_FASTBOOT confirmed: $Serial fastboot (retries=$retryCount)"
                return $true
            }
            Start-Sleep -Milliseconds 250
        }
        $retryCount++
        Write-Output "RECOVERY_POLL[$retryCount]: $Serial not yet in fastboot; checking COM / adb / fastboot..."
        $com = Find-EnumaCom
        if ($com) {
            Write-Output "RECOVERY_POLL[$retryCount]: detected $com (XNU booted instead of fastboot) -> sending reboot-fastboot"
            Start-Sleep -Milliseconds 800
            $pong = Send-EnumaComCmd $com "ping" 400
            if ($pong -match 'pong enuma-usb-cdc') {
                Send-EnumaComCmd $com "reboot-fastboot" 400 | Out-Null
            }
            continue
        }
        $adbOut = (& adb devices 2>&1) -join "`n"
        if ($adbOut -match "(?m)^$Serial\s+device") {
            Write-Output "RECOVERY_POLL[$retryCount]: detected $Serial in adb -> adb reboot bootloader"
            & adb -s $Serial reboot bootloader 2>&1 | Out-String | Write-Output
            continue
        }
        Start-Sleep -Milliseconds 500
    }
}

if (-not $SkipFlash) {
    $prod = (& fastboot -s $Serial getvar product 2>&1) -join "`n"
    Write-Output $prod
    if ($prod -notmatch 'product:\s*enuma') {
        Write-Output "ABORT: $Serial is not product:enuma"
        exit 2
    }
    $mds = (& fastboot -s $Serial getvar max-download-size 2>&1) -join "`n"
    if ($mds -notmatch 'max-download-size:\s*\d+') {
        & fastboot -s $Serial reboot bootloader 2>&1 | Out-String | Write-Output
        Start-Sleep -Seconds 4
    }
    & fastboot -s $Serial flash boot_a $BootImg 2>&1 | Out-String | Write-Output
    if ($LASTEXITCODE -ne 0) { exit 3 }
    & fastboot -s $Serial reboot 2>&1 | Out-String | Write-Output
    if ($LASTEXITCODE -ne 0) { exit 4 }
}

$com = $null
$bootTicks = $BootTimeoutSec * 2
for ($t = 0; $t -lt $bootTicks; $t++) {
    Start-Sleep -Milliseconds 500
    $com = Find-EnumaCom
    if ($com) {
        $sec = [math]::Round(($t + 1) * 0.5, 1)
        Write-Output "FOUND_COM=$com at t=${sec}s"
        break
    }
    if ($t -gt 20 -and (Test-EnumaFastboot)) {
        $sec = [math]::Round(($t + 1) * 0.5, 1)
        Write-Output "EARLY_FALLBACK_TO_FASTBOOT at t=${sec}s"
        exit 0
    }
}

if ($com) {
    Start-Sleep -Seconds $PostEnumDelaySec
    $sp = New-Object System.IO.Ports.SerialPort $com, 115200, 'None', 8, 'One'
    $sp.ReadTimeout = 1500
    $sp.WriteTimeout = 1500
    $sp.DtrEnable = $true
    $sp.RtsEnable = $true
    try {
        $sp.Open()
        function Run-Cmd($c, $waitMs = 1000) {
            $sp.DiscardInBuffer()
            $sp.Write("$c`r`n")
            Start-Sleep -Milliseconds $waitMs
            try { return $sp.ReadExisting() } catch { return "" }
        }
        $pong = Run-Cmd "ping" 500
        Write-Output ">>> ping`n$pong"
        if ($pong -match 'pong enuma-usb-cdc') {
            $cmdList = ($Commands -join ',') -split ',' | ForEach-Object { $_.Trim() } | Where-Object { $_ -ne '' }
            foreach ($cmd in $cmdList) {
                $out = Run-Cmd $cmd 1000
                Write-Output ">>> $cmd`n$out"
            }
            $rb = Run-Cmd "reboot-fastboot" 500
            Write-Output ">>> reboot-fastboot`n$rb"
        } else {
            Write-Output "WARN: unexpected ping response on $com"
        }
    } catch {
        Write-Output "WARN: COM $com unavailable after post-enum delay ($($_.Exception.Message)); entering recovery poll"
    } finally {
        if ($sp.IsOpen) { $sp.Close() }
    }
} else {
    Write-Output "WARN: COM port not found within ${BootTimeoutSec}s; entering recovery poll"
}

Ensure-EnumaFastboot | Out-Null
