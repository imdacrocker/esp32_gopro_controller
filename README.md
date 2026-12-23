# ESP32 GoPro CAN-Bus Controller

A firmware for the Autosport Labs ESP32-CAN-X2 that allows a RaceCapture trigger multiple GoPro cameras.

When the RaceCapture starts logging, your GoPros start recording. When it stops, they stop. Up to **four cameras at once**, paired over BLE (Hero9 black+) or WiFi (Hero9 Silver and older), with a phone-friendly web UI for setup and over-the-air updates.

---

## Quick start

For a brand-new board (one-time provisioning):

1. Connect your ESP32-CAN-X2 to your computer via USB-C.
2. Open ESP Launchpad pre-configured for this firmware (Chromium-based browser):

   <a href="https://espressif.github.io/esp-launchpad/?flashConfigURL=https://firmware-proxy.imdacrocker.workers.dev/launchpad.toml">
     <img alt="Try it with ESP Launchpad" src="https://espressif.github.io/esp-launchpad/assets/try_with_launchpad.png" width="250" height="70">
   </a>

3. Click **Connect** and pick the serial port the board enumerated on.
4. Click **Flash** — the merged factory image (bootloader + partition table + recovery + wireless app + UI) is written in one pass.
5. When flashing finishes, power-cycle the board.

That's it for USB. The board boots straight into the wireless app.

Then on your phone or laptop:

1. Join the WiFi network **`HERO-RC-XXXXXX`** (open, no password — last 3 MAC bytes in the SSID).
2. Open **<http://10.71.79.1/>** in a browser.
3. Set your UTC offset from the settings menu at the top right.
4. Add cameras from the Add/Manage cameras menu at the bottom.

> **No internet on the flashing machine?** Download `factory.bin` from the [latest release](https://github.com/imdacrocker/esp32_gopro_controller/releases/latest) and use Launchpad's **DIY** tab to flash it at address `0x0`.

To send information from the RaceCapture, you will need to use Lua.  Here is an example script (the IDs `0x600` and `0x602` below are the factory defaults — if you've changed them in **Settings → CAN-BUS Settings** on the web UI, update the script to match):

```lua
local function isLeapYear(year)
    return (year % 4 == 0 and year % 100 ~= 0) or (year % 400 == 0)
end

-- Days per month lookup (non-leap year)
local DAYS_IN_MONTH = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31}

local function daysInMonth(month, year)
    if month == 2 and isLeapYear(year) then
        return 29
    end
    return DAYS_IN_MONTH[month]
end

local function dateToEpochMs(year, month, day, hour, minute, second, ms)
    -- Accumulate full years since epoch
    local days = 0
    for y = 1970, year - 1 do
        days = days + (isLeapYear(y) and 366 or 365)
    end

    -- Accumulate full months in the current year
    for m = 1, month - 1 do
        days = days + daysInMonth(m, year)
    end

    -- Add remaining days in current month (day is 1-based)
    days = days + (day - 1)

    -- Convert everything to milliseconds and add sub-second component
    local totalMs = ((days * 86400) + (hour * 3600) + (minute * 60) + second) * 1000 + ms
    return totalMs
end

local function packUint64LE(val)
    local b = {}
    for i = 1, 8 do
        b[i] = math.floor(val % 256)
        val  = math.floor(val / 256)
    end
    return b
end

function sendUtc()
    local year, month, day, hour, minute, second, ms = getDateTime()

    if year <= 1970 then
        return
    end

    local epochMs = dateToEpochMs(year, month, day, hour, minute, second, ms)
    local data    = packUint64LE(epochMs)

    txCAN(0, 0x602, 0, data)
end

setTickRate(50)
function onTick()
    sendUtc()
    txCAN(0, 0x600, 0, {isLogging(), 0, 0, 0, 0, 0, 0, 0}) -- Send the isLogging
end
```

To see camera status, battery and recording time left on your dash as well, map the camera channels listed in [`docs/racecapture-can-mapping.md`](docs/racecapture-can-mapping.md). The full script, [`SendUTCAndLogging.lua`](SendUTCAndLogging.lua), does the same as the one above, keeps the clock running if RaceCapture loses its GPS lock, and adds a channel that shows whether the controller is still connected.

Full instructions, manual builds, and recovery flows are in [`docs/development.md`](docs/development.md).

---

## Features

- **Four GoPros in parallel** — mix any camera combination from Hero2 (with Wifi BackPack) up to a Her13 black.
- **CAN-bus driven** — Reads RaceCapture logging state. Auto-start/auto-stop recording follows the vehicle.
- **Updates Camera Date/Time** - 
- **Mobile web UI** — Pair cameras, see status, change settings, install updates from any phone connected to the device's SoftAP. No cloud account.
- **Over-the-air updates** — Stable and beta channel updates, with automatic update checks (for devices with multiple connection capability, eg cellular internet and Wifi to the ESP32)
- **Recovery partition** — Always-present factory app catches any failed update and exposes a manual-upload web UI as a last resort.

---

## How it works

The device runs a SoftAP at `10.71.79.1`. You join it from a phone or laptop and open the web UI. Cameras pair to the device (BLE bond or WiFi association), then it relays start/stop commands triggered by the CAN bus.

```
   ┌───────────────────────────┐
   │  Vehicle CAN bus          │
   │  (RaceCapture logging)    │
   └─────────────┬─────────────┘
                 │
         ┌───────▼────────┐
         │   ESP32-S3     │      ──► up to 4 GoPros
         │  (this device) │            BLE  / WiFi RC
         └───────┬────────┘
                 │ SoftAP 10.71.79.1
         ┌───────▼────────┐
         │  Phone browser │
         │  (setup + OTA) │
         └────────────────┘
```

Full architecture, components, boot order, core affinity, and radio coexistence are in [`docs/architecture.md`](docs/architecture.md).

---

## Building and flashing from source

Everything above is the end-user path (ESP Launchpad). This section is for
building the firmware yourself and getting it onto a board.

**Prerequisites**

- **ESP-IDF v6.0.1**, installed at `C:\esp\v6.0.1\esp-idf` (override with
  `$env:IDF_EXPORT_PS1` if yours lives elsewhere)
- **PowerShell** — `dev.ps1` and `tools\flash_factory.ps1` are PS scripts, and
  all paths below are native Windows paths
- **`curl.exe`** (ships with Windows 10/11) — used by the OTA upload path
- Target is always `esp32s3`; the board is an 8 MB-flash ESP32-CAN-X2

**Two ways in, and the trade-off**

| | What it writes | When to use it |
|---|---|---|
| **OTA** (`flash`) | app + web UI into the *inactive* OTA slot, over WiFi | normal dev loop; no cable, no partition-table risk |
| **USB** (`flash-usb`) | just the app binary, straight to its slot offset | first bring-up, a device that won't boot, or recovery |

OTA requires your laptop to be joined to the device's SoftAP
(`HERO-RC-XXXXXX`, web UI at `http://10.71.79.1/`). The recovery app has no
OTA path at all — it is USB-only.

**Where each image lives** (from [`partitions.csv`](partitions.csv)):

| Offset | Partition | Image |
|---|---|---|
| `0x000000` | bootloader | `build\bootloader\bootloader.bin` |
| `0x008000` | partition table | `build\partition_table\partition-table.bin` |
| `0x00F000` | `otadata` | `build\ota_data_initial.bin` (must be stamped, see below) |
| `0x020000` | `factory` | `esp32_gopro_canbus_recovery.bin` |
| `0x0E0000` | `ota_0` | `esp32_gopro_canbus_<variant>.bin` |
| `0x290000` | `storage` | `build\storage.bin` (LittleFS web UI) |
| `0x590000` | `ota_1` | left blank; first OTA fills it |

---

### From the repo root — `.\dev.ps1`

This is the supported path. Source the IDF environment once per shell before
calling it:

```powershell
& 'C:\esp\v6.0.1\esp-idf\export.ps1'
```

```powershell
.\dev.ps1                              # build + OTA-flash + monitor (wireless)
.\dev.ps1 build                        # build only
.\dev.ps1 flash                        # build + OTA-flash, no monitor
.\dev.ps1 flash-usb                    # build + USB-flash the app to its slot
.\dev.ps1 monitor                      # serial monitor
```

Pick the variant with `-Product`, and the recovery image with `-App`:

```powershell
.\dev.ps1 -Product wireless flash      # Hero RC over WiFi/BLE (default)
.\dev.ps1 -Product wired build         # USB-host GoPro control
.\dev.ps1 -Product wired flash-usb
.\dev.ps1 -App recovery flash-usb      # recovery -> factory slot (USB only)
```

Overrides: `-ip 10.71.79.1` for the OTA target, `-port COM7` for the serial
port (otherwise auto-detected by USB VID/PID).

`-Product` also stamps `CONFIG_PRODUCT_VARIANT` into the app's and recovery's
`sdkconfig.defaults`, so `/api/version` reports the right slug.

**OTA** (`flash`) uploads `app.bin`, then `storage.bin` if present, then commits
and reboots — the device is back on `10.71.79.1` in about 5 seconds.
**USB** (`flash-usb`) writes *only* the app binary with esptool, at `0xE0000`
for a variant app or `0x20000` for recovery. It deliberately leaves the
bootloader, partition table, recovery slot, and web UI alone.

### First flash of a blank board — `tools\flash_factory.ps1`

For a new board, after `python -m esptool erase_flash`, or when OTA has left
the device in a state recovery can't dig it out of:

```powershell
.\tools\flash_factory.ps1                  # wireless (default)
.\tools\flash_factory.ps1 -Product wired
```

It builds the variant app *and* recovery, stamps `ota_data_initial.bin` so the
bootloader picks `ota_0` instead of falling back to factory, merges everything
into `build\factory.bin`, and writes it at `0x0`. That merged image is
byte-for-byte what CI publishes and Launchpad flashes.

---

### From inside an app workspace

Each app under `apps/` is its **own** ESP-IDF project (own `CMakeLists.txt` and
`sdkconfig`), so `idf.py` works normally if you open
`apps\wireless`, `apps\wired`, or `apps\recovery` directly — e.g. in VS Code
with the ESP-IDF extension. There is no IDF project at the repo root, so
`idf.py` won't run there; that's what `dev.ps1` is for.

Source the environment once per shell, exactly as for `dev.ps1`:

```powershell
& 'C:\esp\v6.0.1\esp-idf\export.ps1'
```

**Build and monitor** work as usual:

```powershell
cd apps\wireless
idf.py build
idf.py -p COM7 monitor
```

> ⚠️ **Do not run `idf.py flash` here.** It writes the app to the partition
> table's default boot partition — which in this layout is **`factory`**
> (`0x20000`), the recovery slot — and rewrites `otadata` blank, so the
> bootloader then boots that factory slot. You lose the recovery image and end
> up running from the wrong partition. Use the explicit esptool offsets below,
> or `.\dev.ps1 flash-usb` from the root.

**USB-flash the app only** (the equivalent of `.\dev.ps1 flash-usb`), from the
app directory:

```powershell
# apps\wireless
python -m esptool --chip esp32s3 -p COM7 -b 921600 write_flash 0xE0000 build\esp32_gopro_canbus_wireless.bin

# apps\wired
python -m esptool --chip esp32s3 -p COM7 -b 921600 write_flash 0xE0000 build\esp32_gopro_canbus_wired.bin

# apps\recovery  (factory slot)
python -m esptool --chip esp32s3 -p COM7 -b 921600 write_flash 0x20000 build\esp32_gopro_canbus_recovery.bin
```

Add the web UI when you've changed anything under `web_ui\`:

```powershell
python -m esptool --chip esp32s3 -p COM7 -b 921600 write_flash 0x290000 build\storage.bin
```

**OTA from an app workspace** (the equivalent of `.\dev.ps1 flash`) — joined to
the device's SoftAP, from `apps\wireless` or `apps\wired`:

```powershell
$bin = "build\esp32_gopro_canbus_wireless.bin"
$sha = (Get-FileHash -Algorithm SHA256 $bin).Hash.ToLower()
curl.exe --fail -X POST -H "X-Sha256: $sha" -H "X-Size: $((Get-Item $bin).Length)" `
         -H "Content-Type: application/octet-stream" --data-binary "@$bin" `
         http://10.71.79.1/api/ota/upload-app

$ui    = "build\storage.bin"
$uiSha = (Get-FileHash -Algorithm SHA256 $ui).Hash.ToLower()
curl.exe --fail -X POST -H "X-Sha256: $uiSha" -H "X-Size: $((Get-Item $ui).Length)" `
         -H "Content-Type: application/octet-stream" --data-binary "@$ui" `
         http://10.71.79.1/api/ota/upload-ui

curl.exe --fail -X POST http://10.71.79.1/api/ota/commit
```

`X-Sha256` and `X-Size` are mandatory on both uploads, and `X-Size` must match
`Content-Length`. Skip the `upload-ui` call if only the firmware changed;
`commit` sets the boot partition and reboots.

### Gotchas

- **Variant stamping.** `dev.ps1 -Product` and `flash_factory.ps1 -Product`
  write `CONFIG_PRODUCT_VARIANT` into both the app's and recovery's
  `sdkconfig.defaults`. Building by hand inside an app dir uses whatever is
  already in those files — so `apps\recovery` built directly reports whichever
  variant was stamped last, not necessarily the one you want.
- **After editing `sdkconfig.defaults`,** delete that app's live `sdkconfig` so
  the new defaults are actually picked up.
- **Host tests want the native toolchain, not IDF.** Run them from a shell
  where you have *not* sourced `export.ps1` — IDF puts the xtensa
  cross-compiler ahead on PATH and it can't link a runnable host binary:
  `cmake -S tests\host -B tests\host\build`, `cmake --build tests\host\build`,
  `ctest --test-dir tests\host\build --output-on-failure`.
- **Did the flash take?** `/api/version` exposes `build_date`/`build_time`,
  shown as the **Built** row in the web UI's Updates panel. If that row doesn't
  move after a flash, the new bytes didn't land.

More detail — ESP-IDF setup, the web UI dev loop, release flows — is in
[`docs/development.md`](docs/development.md).

---

## Repo map

```
esp32_gopro_controller/
├── apps/                 — one ESP-IDF project each; build from here or via dev.ps1
│   ├── wireless/         — Hero RC over WiFi/BLE (web UI, CAN, OTA) — default variant
│   ├── wired/            — USB-host GoPro control
│   └── recovery/         — recovery firmware (factory partition, manual reflash UI)
├── components/           — shared across apps (wifi_manager, cam_core, can_manager, ota_io, ...)
├── tests/host/           — native Unity tests (cmake + ctest, no hardware)
├── tools/                — flash_factory.ps1, Cloudflare Worker, release manifest helper
├── docs/                 — see Documentation below
├── dev.ps1               — build / flash / monitor wrapper (run from the repo root)
└── partitions.csv        — shared 8 MB layout
```

Component-level READMEs live alongside their source: [`wifi_manager`](components/wifi_manager/README.md), [`ble_core`](apps/wireless/components/ble_core/README.md), [`open_gopro_ble`](apps/wireless/components/gopro/open_gopro_ble/README.md), [`gopro_wifi_rc`](apps/wireless/components/gopro/gopro_wifi_rc/README.md), [`can_manager`](components/can_manager/README.md), [`camera_manager_wireless`](apps/wireless/components/camera_manager_wireless/README.md), [`cam_core`](components/cam_core/).

---

## Documentation

| Page | What's in it |
|------|--------------|
| [`docs/architecture.md`](docs/architecture.md) | Repo layout, component graph, boot sequence, core affinity, network, radio coex |
| [`docs/hardware.md`](docs/hardware.md) | SoC, flash, 8 MB partition layout |
| [`docs/development.md`](docs/development.md) | ESP-IDF setup, `dev.ps1`, `flash_factory.ps1`, manual builds, web UI dev loop |
| [`docs/releases.md`](docs/releases.md) | Channel model, cutting and promoting releases |
| [`docs/http-api.md`](docs/http-api.md) | Endpoint reference for the web UI's `/api/*` |
| [`docs/design/camera-manager.md`](docs/design/camera-manager.md) | Camera lifecycle, driver vtable, slot persistence |
| [`docs/design/ota.md`](docs/design/ota.md) | OTA system design — partition flow, manifest schema, Worker behavior |
| [`docs/design/web-ui.md`](docs/design/web-ui.md) | UI specification + full HTTP request/response contracts |
| [`CHANGELOG.md`](CHANGELOG.md) | Release-by-release user-facing changes |

---

## License

See [LICENSE](LICENSE).
