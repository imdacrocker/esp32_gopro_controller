# tools\flash_factory.ps1 — one-shot USB provisioning of a fresh board.
#
# Builds the chosen variant app + recovery, merges them into a single
# factory.bin, and writes it at 0x0. The merged image is the same artifact
# CI publishes as a release asset and that ESP Launchpad consumes — keeping
# local and remote provisioning byte-for-byte consistent.
#
# Use for a brand-new device, after a `--erase-flash`, or when OTA has
# gotten the device into a state recovery can't recover from. For daily
# dev use .\dev.ps1 instead.
#
# Variant selection:
#   .\tools\flash_factory.ps1                  # wireless (default)
#   .\tools\flash_factory.ps1 -Product wired   # wired (USB-host) variant
#
# Both variants share partitions.csv, the recovery app, and the SoftAP web
# UI; only the ota_0 app + its storage.bin differ. Recovery is a single tree
# stamped with CONFIG_PRODUCT_VARIANT at build time so its OTA route matches
# the paired main app — this script stamps it (and the app) before building,
# mirroring the CI release workflow.
#
# Monorepo layout (this script lives in tools\ at the repo root):
#   <repo>\apps\wireless\
#   <repo>\apps\wired\
#   <repo>\apps\recovery\
#
# Requires the IDF environment to be sourced first:
#   & 'C:\esp\v6.1.1\esp-idf\export.ps1'
#
# Serial port auto-detected by USB VID/PID — pass -port COMn to override.

param(
    [ValidateSet("wireless","wired")] [string]$Product = "wireless",
    [string]$port
)

$ErrorActionPreference = "Stop"

function Assert-LastExitCode {
    # Native commands (idf.py, esptool, python) report failure ONLY through
    # $LASTEXITCODE. A non-zero exit neither stops the script nor trips
    # $ErrorActionPreference above — that governs PowerShell errors, not
    # process exit codes. Without this check the script ran straight on to
    # print "Factory provisioning complete" after esptool had failed to open
    # the serial port, so a run that wrote nothing to the board looked like a
    # success. Call this after every external command.
    param([Parameter(Mandatory)] [string]$What)
    if ($LASTEXITCODE -ne 0) {
        Write-Host ""
        Write-Host "ERROR: $What failed (exit code $LASTEXITCODE)." -ForegroundColor Red
        Write-Host "Aborting -- the board has NOT been provisioned." -ForegroundColor Red
        exit $LASTEXITCODE
    }
}

# Auto-detect the ESP32 serial port by USB VID/PID — same matcher used by
# dev.ps1 (and by the ESP-IDF VS Code extension under the hood). Covers the
# ESP32-S3 native USB-JTAG/Serial device plus the two USB-UART bridges
# commonly fitted to ESP32 devkits.
function Get-EspPort {
    $candidates = Get-PnpDevice -Class Ports -Status OK -ErrorAction SilentlyContinue |
        Where-Object {
            $_.InstanceId -match 'VID_303A&PID_1001' -or  # ESP32-S3 native USB
            $_.InstanceId -match 'VID_10C4&PID_EA60' -or  # CP210x
            $_.InstanceId -match 'VID_1A86'                # CH340
        }
    $ports = @(foreach ($d in $candidates) {
        if ($d.FriendlyName -match '\((COM\d+)\)') { $matches[1] }
    })
    if (-not $ports) { throw "No ESP32 serial port detected. Plug in the board or pass -port COMn." }
    if ($ports.Count -gt 1) {
        Write-Host "Multiple ESP boards found ($($ports -join ', ')); using $($ports[0]). Pass -port to override."
    }
    return $ports[0]
}

function Resolve-Port {
    if (-not $script:port) { $script:port = Get-EspPort }
    return $script:port
}

$repo    = Resolve-Path (Join-Path $PSScriptRoot "..")
$appProj = Resolve-Path (Join-Path $repo "apps\$Product")
$recProj = Resolve-Path (Join-Path $repo "apps\recovery")
$appBld  = Join-Path $appProj "build"
$recBld  = Join-Path $recProj "build"
$outDir  = Join-Path $repo "build"
$factory = Join-Path $outDir "factory.bin"
$appBin  = Join-Path $appBld "esp32_gopro_canbus_$Product.bin"

function Stamp-ProductVariant {
    # Stamp CONFIG_PRODUCT_VARIANT into the variant app + recovery
    # sdkconfig.defaults so /api/version reports the right slug and recovery's
    # OTA route targets the paired variant. Set it explicitly even when it
    # matches the Kconfig default, so a typo there can't bake the wrong
    # variant (mirrors release-beta.yml's stamping step). Idempotent: an
    # already-correct file is left alone byte-for-byte.
    #
    # Same logic as dev.ps1's Stamp-ProductVariant — keep them in sync. Raw
    # .NET file I/O on purpose: Add-Content glues the key onto the last line
    # when the file lacks a trailing newline, Set-Content adds a stray CRLF,
    # and PS 5.1's default ANSI encoding mangles the UTF-8 comments.
    $targets = @(
        (Join-Path $repo "apps\$Product\sdkconfig.defaults"),
        (Join-Path $repo "apps\recovery\sdkconfig.defaults")
    )
    $desired = "CONFIG_PRODUCT_VARIANT=`"$Product`""
    $pattern = '(?m)^CONFIG_PRODUCT_VARIANT=[^\r\n]*'   # stop before CR so CRLF files keep it
    $utf8    = New-Object System.Text.UTF8Encoding $false
    foreach ($f in $targets) {
        if (-not (Test-Path $f)) { continue }
        $content = [IO.File]::ReadAllText($f, $utf8)
        if ($content -cmatch $pattern) {
            $new = [regex]::Replace($content, $pattern, $desired)
        } else {
            $eol = if ($content.Contains("`r`n")) { "`r`n" } else { "`n" }
            $sep = if ($content.Length -gt 0 -and -not $content.EndsWith("`n")) { $eol } else { "" }
            $new = $content + $sep + $desired + $eol
        }
        if ($new -cne $content) { [IO.File]::WriteAllText($f, $new, $utf8) }
    }
}

Stamp-ProductVariant

Write-Host "Building $Product app: $appProj"
idf.py -C $appProj build
Assert-LastExitCode "Building the $Product app"
Write-Host "Building recovery:     $recProj"
idf.py -C $recProj build
Assert-LastExitCode "Building the recovery app"

if (-not (Test-Path $outDir)) { New-Item -ItemType Directory -Path $outDir | Out-Null }

# IDF emits ota_data_initial.bin as all-0xFF, which the bootloader
# interprets as "boot factory" when a factory partition exists. Rewrite
# it to a valid seq=1 entry so first-boot lands in ota_0 (the variant app).
Write-Host "Stamping ota_data_initial.bin to select ota_0"
python "$PSScriptRoot\release\make_factory_otadata.py" `
    (Join-Path $appBld "ota_data_initial.bin")
Assert-LastExitCode "Stamping ota_data_initial.bin"

# Partition layout (see partitions.csv at repo root):
#   0x000000  bootloader.bin
#   0x008000  partition-table.bin
#   0x00F000  ota_data_initial.bin   — stamped above to select ota_0
#   0x020000  recovery (factory)     — 1 MB
#   0x120000  variant app (ota_0)    — 2 MB
#   0x320000  ota_1                  — left blank, populated on first OTA
#   0x520000  storage (LittleFS)     — 512 KB
#   0x5A0000  assets (LittleFS)      — 1.75 MB, static data; not written here
#                                      (ships via its own OTA asset update)
Write-Host "Merging factory image -> $factory"
python -m esptool --chip esp32s3 merge-bin `
    -o $factory `
    --flash_mode dio --flash_size 8MB --flash_freq 80m `
    0x000000 (Join-Path $appBld "bootloader\bootloader.bin") `
    0x008000 (Join-Path $appBld "partition_table\partition-table.bin") `
    0x00F000 (Join-Path $appBld "ota_data_initial.bin") `
    0x020000 (Join-Path $recBld "esp32_gopro_canbus_recovery.bin") `
    0x120000 $appBin `
    0x520000 (Join-Path $appBld "storage.bin")
Assert-LastExitCode "Merging the factory image"

$p = Resolve-Port
Write-Host "Flashing $p ..."
python -m esptool --chip esp32s3 -p $p -b 921600 write-flash 0x0 $factory
Assert-LastExitCode "Flashing $p"

Write-Host ""
Write-Host "Factory provisioning complete ($Product). Power-cycle the board."
Write-Host "Device should come up on SoftAP HERO-RC-XXXXXX, IP 10.71.79.1."
