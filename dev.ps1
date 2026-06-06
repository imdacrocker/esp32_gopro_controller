# dev.ps1 - daily dev wrapper for the monorepo.
#
# Usage:
#   .\dev.ps1                                # build + OTA-flash + monitor (wireless variant, default)
#   .\dev.ps1 build                          # build only
#   .\dev.ps1 flash                          # build + OTA-flash (no monitor)
#   .\dev.ps1 flash-usb                      # build + USB-flash to running slot
#   .\dev.ps1 monitor                        # idf.py monitor
#   .\dev.ps1 -App recovery build            # build the recovery app
#   .\dev.ps1 -App recovery flash-usb        # build + USB-flash recovery to factory slot
#   .\dev.ps1 -Product wireless ...          # variant selector (default: wireless)
#   .\dev.ps1 -Product wired all             # build + OTA-flash + monitor the wired variant
#   .\dev.ps1 -Product wired flash-usb       # build + USB-flash the wired app to ota_0
#   .\dev.ps1 -ip 10.71.79.1 ...             # override target IP (default = variant SoftAP IP)
#   .\dev.ps1 -port COM7 ...                 # override serial port (default: auto-detect)
#
# Variant scheme:
#   -Product picks which variant's app tree to build (apps/<Product>) and
#   stamps CONFIG_PRODUCT_VARIANT into that app's sdkconfig.defaults +
#   apps/recovery/sdkconfig.defaults so /api/version reports the right slug
#   (Phase 4 — see docs/multi-variant-restructure-plan.md §6). Shipping
#   variants today are "wireless" (Hero RC over WiFi/BLE) and "wired"
#   (USB-host); recovery is variant-agnostic, stamped at build time.
#
#   Both variants serve the web UI + OTA from the shared wifi_manager SoftAP
#   at 10.71.79.1 (the wired camera lives on a separate USB netif, which is
#   NOT the OTA target). The $variantIp table below is the seam if a variant
#   ever moves its UI off that address.
#
#   `-App wireless` historically meant "the main app" — keep it as the
#   default for muscle memory. With -Product set it means "the variant's
#   main app", i.e. apps/<Product>. `-App recovery` is always apps/recovery
#   (one tree, variant-stamped at build time).
#
# OTA flow (`flash`, `all`) is variant-app only — recovery has no
# storage.bin and is only reflashed over USB. See tools\flash_factory.ps1
# for full board provisioning.
#
# Requires the IDF environment to be sourced first:
#   & 'C:\esp\v6.0.1\esp-idf\export.ps1'

param(
    [Parameter(Position=0)] [string]$cmd = "all",
    [ValidateSet("wireless","recovery")] [string]$App = "wireless",
    [ValidateSet("wireless","wired")] [string]$Product = "wireless",
    [string]$ip,
    [string]$port
)

$ErrorActionPreference = "Stop"

# Make builds work from any fresh shell. Each PowerShell invocation starts
# clean (no persisted env), so idf.py is usually not on PATH. If it's missing,
# source the IDF export script ourselves instead of failing. Override the IDF
# location with $env:IDF_EXPORT_PS1 if it ever moves off C:\esp\v6.0.1.
function Ensure-IdfEnv {
    if (Get-Command idf.py -ErrorAction SilentlyContinue) { return }
    $export = if ($env:IDF_EXPORT_PS1) { $env:IDF_EXPORT_PS1 } `
              else { "C:\esp\v6.0.1\esp-idf\export.ps1" }
    if (-not (Test-Path $export)) {
        throw "idf.py not on PATH and IDF export script not found at $export. " +
              "Set `$env:IDF_EXPORT_PS1 to your esp-idf\export.ps1, or source it manually."
    }
    Write-Host "Sourcing IDF environment: $export"
    & $export | Out-Null
    if (-not (Get-Command idf.py -ErrorAction SilentlyContinue)) {
        throw "Sourced $export but idf.py still not on PATH."
    }
}

# Per-variant default OTA/web-UI target. Both variants currently expose the
# web UI on the shared SoftAP at 10.71.79.1; the table is the single place to
# change if a variant ever serves it elsewhere. An explicit -ip always wins.
$variantIp = @{ wireless = "10.71.79.1"; wired = "10.71.79.1" }
if (-not $ip) {
    $ip = $variantIp[$Product]
    if (-not $ip) { $ip = "10.71.79.1" }
}

# Auto-detect the ESP32 serial port by USB VID/PID, the same way the ESP-IDF
# VS Code extension does. Matches the ESP32-S3 native USB-JTAG/Serial device
# plus the two USB-UART bridges commonly found on ESP32 devkits.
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

$repo = $PSScriptRoot

# Map -App + -Product onto the actual project dir + artifact name. When
# -App is "wireless", we treat it as "the variant's main app" and resolve
# to apps/<Product>; -App "recovery" is always apps/recovery.
$projName = if ($App -eq "recovery") { "recovery" } else { $Product }
$proj     = Join-Path $repo "apps\$projName"

# Build artifact names come from the project() call in each app's CMakeLists,
# which follows the esp32_gopro_canbus_<variant> convention. Recovery is
# variant-agnostic and keeps esp32_gopro_canbus_recovery regardless of
# CONFIG_PRODUCT_VARIANT.
$binName = if ($App -eq "recovery") { "esp32_gopro_canbus_recovery.bin" } else { "esp32_gopro_canbus_$Product.bin" }
$bin     = Join-Path $proj "build\$binName"
$ui      = Join-Path $proj "build\storage.bin"   # variant-app only

# USB-flash offset: variant app goes to ota_0, recovery to factory. Offsets
# come from partitions.csv (shared by all apps), so they're variant-agnostic.
$usbOffset = if ($App -eq "recovery") { "0x20000" } else { "0xE0000" }

function Stamp-ProductVariant {
    # Stamp CONFIG_PRODUCT_VARIANT into the relevant sdkconfig.defaults so
    # /api/version reports the right slug and any variant-conditional code
    # paths take the matching branch. Idempotent: if the key is already
    # there with the right value, the file is left alone byte-for-byte.
    #
    # Raw .NET file I/O on purpose: Add-Content glues the key onto the last
    # line when the file lacks a trailing newline, Set-Content adds a stray
    # CRLF, and PS 5.1's default ANSI encoding mangles the UTF-8 comments.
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

function Build {
    Ensure-IdfEnv
    Stamp-ProductVariant
    # Force __DATE__/__TIME__ in esp_app_desc to refresh every build.
    # ESP-IDF v6.0.1's esp_app_format/CMakeLists.txt has no force-rebuild
    # rule on esp_app_desc.c, so incremental builds reuse the cached .obj
    # and the embedded compile timestamp stays stale — defeating the
    # "Built" row in the web UI as a flash-took-effect signal.
    $appDescObj = Join-Path $proj `
        "build\esp-idf\esp_app_format\CMakeFiles\__idf_esp_app_format.dir\esp_app_desc.c.obj"
    if (Test-Path $appDescObj) { Remove-Item -Force $appDescObj }
    idf.py -C $proj build
}
function Monitor { Ensure-IdfEnv; idf.py -C $proj -p (Resolve-Port) monitor }

function Sha256OfFile($path) {
    return (Get-FileHash -Algorithm SHA256 $path).Hash.ToLower()
}

function Curl-Post($url, $headers, $bodyPath) {
    # curl.exe ships with Windows 10/11. Using it because Invoke-RestMethod
    # has trouble with raw binary bodies plus custom headers in PS 5.1.
    $args = @("--fail", "--silent", "--show-error", "-X", "POST")
    foreach ($k in $headers.Keys) { $args += @("-H", "$($k): $($headers[$k])") }
    if ($bodyPath) { $args += @("--data-binary", "@$bodyPath") }
    $args += $url
    & curl.exe @args
    if ($LASTEXITCODE -ne 0) { throw "POST $url failed (exit $LASTEXITCODE)" }
}

function FlashOta {
    if ($App -eq "recovery") { throw "OTA flow is variant-app only. Drop -App recovery or use flash-usb." }
    if (-not (Test-Path $bin)) { throw "$bin missing - run build first" }

    $appSha  = Sha256OfFile $bin
    $appSize = (Get-Item $bin).Length
    Write-Host "Uploading app.bin ($appSize bytes, sha=$appSha) -> http://$ip ..."
    Curl-Post "http://$ip/api/ota/upload-app" `
              @{ "X-Sha256" = $appSha; "X-Size" = $appSize; "Content-Type" = "application/octet-stream" } `
              $bin

    if (Test-Path $ui) {
        $uiSha  = Sha256OfFile $ui
        $uiSize = (Get-Item $ui).Length
        Write-Host "Uploading storage.bin ($uiSize bytes, sha=$uiSha) ..."
        Curl-Post "http://$ip/api/ota/upload-ui" `
                  @{ "X-Sha256" = $uiSha; "X-Size" = $uiSize; "Content-Type" = "application/octet-stream" } `
                  $ui
    }

    Write-Host "Committing & rebooting ..."
    Curl-Post "http://$ip/api/ota/commit" @{}
    Write-Host "Done. Device should be back on $ip in ~5 s."
}

function FlashUsb {
    Build
    $p = Resolve-Port
    Write-Host "USB-flashing $projName app to $usbOffset on $p ..."
    python -m esptool --chip esp32s3 -p $p -b 921600 write_flash $usbOffset $bin
}

# Native host C toolchain for the tests/host Unity suite. These are scoop
# packages (gcc/cmake/ninja) and live on the persistent user PATH, but a shell
# whose environment was captured before they were installed won't see them yet
# — so prepend their dirs here. Self-healing and idempotent; new shells that
# already have them on PATH are unaffected.
function Ensure-HostToolchain {
    $scoop   = if ($env:SCOOP) { $env:SCOOP } else { "$env:USERPROFILE\scoop" }
    $gccBin  = Join-Path $scoop "apps\gcc\current\bin"
    $shims   = Join-Path $scoop "shims"
    foreach ($d in @($gccBin, $shims)) {
        if ((Test-Path $d) -and (($env:Path -split ';') -notcontains $d)) {
            $env:Path = "$d;$env:Path"
        }
    }
    foreach ($tool in "gcc","cmake","ninja") {
        if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
            throw "Host test toolchain incomplete: '$tool' not found. " +
                  "Install with:  scoop install gcc cmake ninja"
        }
    }
}

function HostTest {
    # Native host unit tests — completely independent of the ESP-IDF build.
    # Do NOT source the IDF env here: IDF puts the xtensa cross-compiler ahead
    # on PATH, which can't produce a runnable host binary.
    Ensure-HostToolchain
    $buildDir = Join-Path $repo "tests\host\build"
    # A build cache created under a different toolchain/path root (e.g. a prior
    # WSL /mnt/c run) makes CMake error out — start clean if the compiler moved.
    $cache = Join-Path $buildDir "CMakeCache.txt"
    if (Test-Path $cache) {
        $cc = Select-String -Path $cache -Pattern '^CMAKE_C_COMPILER:.*=(.*)$' -EA SilentlyContinue
        if ($cc -and $cc.Matches[0].Groups[1].Value -notmatch 'gcc') {
            Write-Host "Stale host build cache ($($cc.Matches[0].Groups[1].Value)); wiping $buildDir"
            Remove-Item -Recurse -Force $buildDir
        }
    }
    cmake -S (Join-Path $repo "tests\host") -B $buildDir -G Ninja
    if ($LASTEXITCODE -ne 0) { throw "cmake configure failed" }
    cmake --build $buildDir
    if ($LASTEXITCODE -ne 0) { throw "host test build failed" }
    ctest --test-dir $buildDir --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw "host tests failed" }
}

switch ($cmd) {
    "build"     { Build }
    "flash"     { Build; FlashOta }
    "flash-usb" { FlashUsb }
    "monitor"   { Monitor }
    "host-test" { HostTest }
    "all"       { Build; FlashOta; Monitor }
    default     { Write-Host "usage: .\dev.ps1 [build|flash|flash-usb|monitor|host-test|all] [-App wireless|recovery] [-Product <variant>] [-ip IP] [-port COMn]" }
}
