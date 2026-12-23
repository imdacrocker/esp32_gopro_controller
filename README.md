# ESP32 GoPro CAN-Bus Controller

A firmware for the Autosport Labs ESP32-CAN-X2 that allows a RaceCapture trigger multiple GoPro cameras.

[![ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/L6I62CG09H)



When the RaceCapture starts logging, your GoPros start recording. When it stops, they stop. Up to **four cameras at once**, paired over BLE (Hero7+) or WiFi (Hero6 Silver and older), with a phone-friendly web UI for setup and over-the-air updates.

---

## Quick start

### Required Hardware
* <a href="https://www.autosportlabs.com/product/esp32-can-x2-dual-can-bus-automotive-grade-development-board/" target="_blank">Autosports Labs ESP32-CAN-X2</a>
* A supported GoPro



For a brand-new board (one-time provisioning):

1. Connect your ESP32-CAN-X2 to your computer via USB-C.
2. Open ESP Launchpad pre-configured for this firmware (Chromium-based browser):

   <a href="https://espressif.github.io/esp-launchpad/?flashConfigURL=https://firmware-proxy.imdacrocker.workers.dev/launchpad.toml">
     <img alt="Try it with ESP Launchpad" src="https://espressif.github.io/esp-launchpad/assets/try_with_launchpad-B9lRT94x.png" width="250" height="70">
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

### If you are on firmware 2.25.0 or higher
Newer firmware supports getting the UTC directly from the channel, so the lua code to transmit, is quite simple:

```lua
-- Pack a Unix-epoch millisecond value into 8 little-endian bytes.
-- Plain arithmetic on purpose: Lua's `bit` library is 32-bit, and a
-- millisecond epoch needs 41 bits.
local function packUint64LE(val)
    local b = {}
    for i = 1, 8 do
        b[i] = val % 256
        val  = math.floor(val / 256)
    end
    return b
end

-- Controller expects a 64-bit LE Unix epoch in ms on 0x602.
local function sendUtc()
    local utc = getChannel("Utc")        -- already epoch-ms UTC
    if not utc or utc < 1000000000000 then
        return                            -- no GPS time yet
    end
    txCAN(0, 0x602, 0, packUint64LE(math.floor(utc)))
end

-- Byte 0 non-zero = logging, on 0x600.
local function sendLogging()
    txCAN(0, 0x600, 0, {isLogging(), 0, 0, 0, 0, 0, 0, 0})
end

setTickRate(10)
local tick = 0
function onTick()
    sendLogging()                         -- 10 Hz, drives auto start/stop
    tick = tick + 1
    if tick >= 10 then                    -- 1 Hz is plenty for a clock
        tick = 0
        sendUtc()
    end
end
```
### If you are on firmware OLDER than 2.25.0
Older firmware does not support getting the UTC directly, so you have to convert the getDateTime data array back in to UTC:
```lua
-- Days since 1970-01-01 from a civil date. Closed form (Howard Hinnant's
-- days_from_civil), so no loop over years and no month table.
local function daysFromCivil(y, m, d)
    if m <= 2 then y = y - 1 end
    local era = math.floor(y / 400)
    local yoe = y - era * 400                   -- year of era  [0, 399]
    local mp  = (m + 9) % 12                    -- March = 0 ... February = 11
    local doy = math.floor((153 * mp + 2) / 5) + d - 1
    local doe = yoe * 365 + math.floor(yoe / 4) - math.floor(yoe / 100) + doy
    return era * 146097 + doe - 719468
end

-- Pack a Unix-epoch millisecond value into 8 little-endian bytes.
-- Plain arithmetic on purpose: Lua's `bit` library is 32-bit, and a
-- millisecond epoch needs 41 bits.
local function packUint64LE(val)
    local b = {}
    for i = 1, 8 do
        b[i] = val % 256
        val  = math.floor(val / 256)
    end
    return b
end

-- Controller expects a 64-bit LE Unix epoch in ms on 0x602.
local function sendUtc()
    local year, month, day, hour, minute, second, ms = getDateTime()

    -- Before GPS lock this reads back as zeros or 1970. Don't push a
    -- bogus clock at the cameras.
    if not year or year < 2000 or month < 1 or month > 12 or day < 1 then
        return
    end

    local days    = daysFromCivil(year, month, day)
    local epochMs = ((days * 86400) + (hour * 3600) + (minute * 60) + second) * 1000
                    + (ms or 0)

    txCAN(0, 0x602, 0, packUint64LE(epochMs))
end

-- Byte 0 non-zero = logging, on 0x600.
local function sendLogging()
    txCAN(0, 0x600, 0, {isLogging(), 0, 0, 0, 0, 0, 0, 0})
end

setTickRate(10)
local tick = 0
function onTick()
    sendLogging()                         -- 10 Hz, drives auto start/stop
    tick = tick + 1
    if tick >= 10 then                    -- 1 Hz is plenty for a clock
        tick = 0
        sendUtc()
    end
end
```

To see camera status, battery and recording time left on your dash as well, map the camera channels listed in [`docs/racecapture-can-mapping.md`](docs/racecapture-can-mapping.md). The full script, [`SendUTCAndLogging.lua`](SendUTCAndLogging.lua), does the same as the one above, keeps the clock running if RaceCapture loses its GPS lock, and adds a channel that shows whether the controller is still connected.

### Getting telemetry from the cameras, back on the RaceCapture

There is currently an "ESP32 Cameras" preset available, so adding is as simple as opening the CAN mapping tab in the RaceCapture app's setup, clicking PRESETS, and searching for that preset.

If you want to manually add the CAN channels, here are the specifications:

| Channel | Units | Precision | Min Value | Max Value | Rate | CAN ID | Sub ID | Mask | Offset | Length | Source type | Endian |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| `Cam1Batt` | `%` | 0 | 0 | 255 | 1 Hz | `0x610` | — | 0 | 0 | 1 | unsigned | — |
| `Cam1Flags` | — | 0 | 0 | 15 | 1 Hz | `0x610` | — | 0 | 1 | 1 | unsigned | — |
| `Cam1SD` | — | 0 | 0 | 6 | 1 Hz | `0x610` | — | 0 | 2 | 1 | unsigned | — |
| `Cam1Rec` | — | 0 | 0 | 3 | 5 Hz | `0x610` | — | 0 | 3 | 1 | unsigned | — |
| `Cam1Mins` | `min` | 0 | 0 | 65535 | 1 Hz | `0x610` | — | 0 | 4 | 2 | unsigned | **little** |
| `Cam1Bars` | `bars` | 0 | 0 | 255 | 1 Hz | `0x610` | — | 0 | 6 | 1 | unsigned | — |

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

## Setting up RaceCapture

Traffic runs both ways, and the two directions are configured in different
places on the RaceCapture:

- **RaceCapture → controller.** The logging flag is what makes the cameras
  follow the vehicle. Without it the controller still works, but you start and
  stop recording by hand from the web UI.
- **Controller → RaceCapture.** Camera state and per-camera telemetry, for
  logging alongside the rest of your data.

Set these up in either order; the controller does not need to see any traffic
to transmit its own.

### Before you start

- **Bitrate must match.** The controller defaults to **1 Mbps**. Change it in
  the web UI under **Settings → CAN-BUS Settings → CAN Baud Rate**; it applies
  on reboot.
- **Every ID below is configurable** in that same modal, standard or extended,
  and each table here names the row it lives on. The defaults are what this
  guide quotes.
- **RaceCapture's CAN ID field expects decimal**, so both forms are given
  below. Entering `610` where `1552` was meant is the single easiest way to
  get a channel that never updates.
- **Termination:** the usual 120 Ω rules apply — the controller is a node on
  your existing bus, not a bus of its own.

### What RaceCapture must send

| Purpose | ID (hex) | ID (dec) | Web UI row | Payload |
|---|---|---|---|---|
| Logging state | `0x600` | 1536 | Logging Command (RX) | Byte 0 non-zero = logging. Drives auto start/stop. |
| GPS UTC | `0x602` | 1538 | GPS UTC (RX) | 64-bit **little-endian** Unix epoch in **milliseconds**. Sets the cameras' clocks so video timestamps line up with your data. |
| Shutdown request | `0x603` | 1539 | Shutdown Request (RX) | Byte 0 non-zero = shut down. Idempotent, and entirely optional. |

Only the first is needed for recording to follow the vehicle. RaceCapture
sends CAN from a Lua script — `txCAN(bus, id, ext, data)` on a tick — so these
are three short broadcasts in whatever script you already run. Check the
function names for reading logging state against Autosport Labs' own Lua
reference for your firmware version; the frame contract above is the part this
project defines.

### What RaceCapture can log

Two transmissions, both at 5 Hz.

**Camera status — `0x601` (1537), 4 bytes** (web UI row: *Camera Status (TX)*).
One byte per camera slot, so byte 0 is camera 1. Values: `0` undefined ·
`1` disconnected · `2` idle · `3` recording.

**Per-camera telemetry — `0x610`–`0x613` (1552–1555), 8 bytes each.** One frame
per camera, at `base + (N − 1)`. The web UI row *Camera Telemetry Base (TX)*
sets the base, and the other three IDs follow it — move the base and the whole
block moves:

| Camera | ID (hex) | ID (dec) |
|---|---|---|
| 1 | `0x610` | 1552 |
| 2 | `0x611` | 1553 |
| 3 | `0x612` | 1554 |
| 4 | `0x613` | 1555 |

Map these five channels against camera 1's ID, then repeat for each further
camera, changing only the ID and the channel name. Everything is **unsigned**,
and the only multi-byte field is little-endian:

| Channel | Offset | Length | Endian | Mult | Div | Add | Units | Rate |
|---|---|---|---|---|---|---|---|---|
| `Cam1Batt` | 0 | 1 | — | 1 | 1 | 0 | `%` | 1 Hz |
| `Cam1Flags` | 1 | 1 | — | 1 | 1 | 0 | — | 1 Hz |
| `Cam1SD` | 2 | 1 | — | 1 | 1 | 0 | — | 1 Hz |
| `Cam1Rec` | 3 | 1 | — | 1 | 1 | 0 | — | 5 Hz |
| `Cam1Mins` | 4 | 2 | **little** | 1 | 1 | 0 | `min` | 1 Hz |

Bytes 6–7 are reserved and always zero — leave them unmapped. The rates are a
suggestion: everything is sent at 5 Hz, but only recording state is worth
logging that fast, since it is the channel you line up against video and lap
boundaries.

Value tables for every field — the flag bits, the seven SD states, the
recording states — are in
[`docs/racecapture-can-mapping.md`](docs/racecapture-can-mapping.md).

### Four things that look like faults and aren't

- **Set the battery channel's maximum to 255, not 100.** `255` is the
  "unknown" value. Clipping the range to 100 turns "no data" into "full
  battery", which is the one confusion the whole format exists to prevent.
  The same idea runs through every field: unknown is never zero. An SD state
  of `0` means the camera hasn't said; `1` means it says the card is fine.
- **A paired camera reading all-unknown is usually correct.** Battery 255, SD
  0, minutes 65535, recording state 1. That is a camera not currently
  connected over BLE — or one that never reports telemetry at all, which is
  every RC-emulation camera (Hero 4 and older). Frames are sent for empty
  slots too, deliberately, so "no camera in slot 3" stays distinguishable from
  a dead bus.
- **Minutes remaining is not free space.** It is recordable minutes at the
  camera's *current preset*. Change resolution and the number moves with no
  change to the card; two cameras with identical cards will disagree if their
  presets differ. It also steps rather than ticks, being refreshed every 5
  seconds.
- **Charging goes false while the cable is still in.** The bit follows the
  camera's own charging indicator, so a camera on permanent power reports
  charging until it is full and not-charging thereafter. A battery figure
  sitting near 100 is the corroborating signal.

One mapping tip: if you want the thermal flags as individual channels rather
than one byte, **bit-mode mapping has a history of endianness bugs** across
RaceCapture firmware versions. Logging `CamNFlags` as a plain byte and
decoding in analysis is the safer choice. Of the flags, bit 3 (`0x08`,
overheat latched) is the one worth having: it is sticky, so it survives the
disconnect that an overheating camera causes, where the live overheating bit
has already gone false by the time you look.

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
| [`docs/racecapture-can-mapping.md`](docs/racecapture-can-mapping.md) | Full value tables for the telemetry frames — flag bits, SD and recording states, bench checks |
| [`docs/design/camera-manager.md`](docs/design/camera-manager.md) | Camera lifecycle, driver vtable, slot persistence |
| [`docs/design/ota.md`](docs/design/ota.md) | OTA system design — partition flow, manifest schema, Worker behavior |
| [`docs/design/web-ui.md`](docs/design/web-ui.md) | UI specification + full HTTP request/response contracts |
| [`CHANGELOG.md`](CHANGELOG.md) | Release-by-release user-facing changes |

---

## License

See [LICENSE](LICENSE).
