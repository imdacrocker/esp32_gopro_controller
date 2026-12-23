# Development

How to build, flash, and iterate on the firmware. To put a released version on a board, use the [quick start](../README.md) instead.

## Prerequisites

- **ESP-IDF v6.1.1** (the project pins this version explicitly in the workflows)
- **Target:** `esp32s3`; the board is an 8 MB-flash ESP32-CAN-X2
- **PowerShell** (`dev.ps1` and `flash_factory.ps1` are PS scripts, and the paths below are native Windows paths)
- **`curl.exe`** (ships with Windows 10/11) for the OTA upload helpers

Source the IDF environment once per shell:

```powershell
& 'C:\esp\v6.1.1\esp-idf\export.ps1'
```

---

## Daily dev — `dev.ps1`

`dev.ps1` lives at the repo root and wraps build + OTA-flash + monitor. Run from the repo root:

```powershell
.\dev.ps1                              # build + OTA-flash + monitor (wireless app)
.\dev.ps1 build                        # build only
.\dev.ps1 flash                        # build + OTA-flash (no monitor)
.\dev.ps1 flash-usb                    # build + USB-flash the app to ota_0
.\dev.ps1 monitor                      # idf.py monitor

.\dev.ps1 -Product wired build         # the wired (USB-host) variant; default is wireless
.\dev.ps1 -Product wired flash-usb

.\dev.ps1 -App recovery build          # build the recovery app
.\dev.ps1 -App recovery flash-usb      # USB-flash recovery to the factory slot

.\dev.ps1 -ip 10.71.79.1 ...           # override target IP (default = SoftAP IP)
.\dev.ps1 -port COM7 ...               # override serial port (default: auto-detect)
```

There are two ways to flash:

| | What it writes | When to use it |
|---|---|---|
| **OTA** (`flash`) | app + web UI into the *inactive* OTA slot, over WiFi | Normal dev loop: no cable, no partition-table risk |
| **USB** (`flash-usb`) | just the app binary, straight to its slot | First bring-up, a device that won't boot, or recovery |

**OTA** posts to `http://10.71.79.1/api/ota/{upload-app,upload-ui,commit}`, then the device reboots and is back in about 5 seconds. Your laptop must be joined to the `HERO-RC-XXXXXX` SoftAP first. The recovery app can't be flashed this way.

**USB** writes only the app binary. It leaves the bootloader, partition table, recovery slot, and web UI alone.

---

## First flash from blank — `flash_factory.ps1`

For a brand-new board, after `python -m esptool erase-flash`, or when OTA has left the device in a state recovery can't dig it out of:

```powershell
.\tools\flash_factory.ps1                  # wireless (default)
.\tools\flash_factory.ps1 -Product wired
```

This builds the variant app and recovery, merges everything into one `factory.bin`, and writes it at `0x0`. That is the same image CI publishes and ESP Launchpad flashes. It includes a stamped `ota_data_initial` that selects `ota_0`, so the bootloader lands in the main app on first boot, not recovery. (IDF emits the file blank by default, and a blank otadata makes the bootloader default to factory.)

| Offset | Partition | Image |
|---|---|---|
| `0x000000` | bootloader | `build\bootloader\bootloader.bin` |
| `0x008000` | partition table | `build\partition_table\partition-table.bin` |
| `0x00F000` | `otadata` | `build\ota_data_initial.bin` (stamped, see above) |
| `0x020000` | `factory` | `esp32_gopro_canbus_recovery.bin` |
| `0x120000` | `ota_0` | `esp32_gopro_canbus_<variant>.bin` |
| `0x320000` | `ota_1` | left blank; the first OTA fills it |
| `0x520000` | `storage` | `build\storage.bin` (LittleFS web UI) |
| `0x5A0000` | `assets` | not written here |

[`partitions.csv`](../partitions.csv) is the source for these. [`hardware.md`](hardware.md) has the sizes.

**Without building:** download `factory.bin` from the [latest release](https://github.com/imdacrocker/esp32_gopro_controller/releases/latest) and use ESP Launchpad's **DIY** tab to flash it at address `0x0`.

---

## Build manually (without dev.ps1)

Each app under `apps\` is its own ESP-IDF project, so `idf.py` works normally from inside it, for example in VS Code with the ESP-IDF extension. There is no IDF project at the repo root.

```powershell
cd apps\wireless
idf.py build
idf.py -p COM7 monitor
```

> ⚠️ **Do not run `idf.py flash`.** It writes the app to `factory` (`0x20000`), the recovery slot, and rewrites `otadata` blank so the bootloader boots from there. You lose the recovery image, and because the app is bigger than that 1 MB slot, it also overwrites the start of `ota_0`. Use the commands below, or `.\dev.ps1 flash-usb` from the root.

**USB-flash the app**, from its own directory:

```powershell
# apps\wireless
python -m esptool --chip esp32s3 -p COM7 -b 921600 write-flash 0x120000 build\esp32_gopro_canbus_wireless.bin

# apps\wired
python -m esptool --chip esp32s3 -p COM7 -b 921600 write-flash 0x120000 build\esp32_gopro_canbus_wired.bin

# apps\recovery  (factory slot)
python -m esptool --chip esp32s3 -p COM7 -b 921600 write-flash 0x20000 build\esp32_gopro_canbus_recovery.bin
```

Add the web UI when you've changed anything under `web_ui\`:

```powershell
python -m esptool --chip esp32s3 -p COM7 -b 921600 write-flash 0x520000 build\storage.bin
```

**OTA**, joined to the device's SoftAP, from `apps\wireless` or `apps\wired`:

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

`X-Sha256` and `X-Size` are mandatory on both uploads, and `X-Size` must match `Content-Length`. Skip the `upload-ui` call if only the firmware changed. `commit` sets the boot partition and reboots.

### Things to watch for

- **After any `sdkconfig.defaults` change,** delete that app's live `sdkconfig` so the new defaults are picked up.
- **Variant stamping.** `dev.ps1 -Product` and `flash_factory.ps1 -Product` write `CONFIG_PRODUCT_VARIANT` into both the app's and recovery's `sdkconfig.defaults`, so `/api/version` reports the right variant. Building by hand uses whatever is already in those files, so `apps\recovery` reports whichever variant was stamped last.

---

## Host-side unit tests

Pure-logic sources that don't include ESP-IDF headers are unit-tested on the
development host — no board or IDF toolchain required, just CMake and a C
compiler (Unity is fetched and pinned by CMake at configure time). See the test
strategy in [`design/camera-manager.md`](design/camera-manager.md) §23.

```bash
cmake -S tests/host -B tests/host/build
cmake --build tests/host/build
ctest --test-dir tests/host/build --output-on-failure
```

Run these from a shell where you have **not** sourced `export.ps1`. IDF puts the
xtensa cross-compiler ahead on PATH, and it can't link a runnable host binary.

CI (`.github/workflows/ci.yml`) runs these on every push/PR alongside an
`idf.py build` of both apps.

---

## Web UI development

Two separate UIs, one per app:

- **Main app:** [`apps/wireless/web_ui/`](../apps/wireless/web_ui/) — `index.html`, `style.css`, `app.js`, `updates.js`. Compressed by `compress.py` at build time and packed into the `storage` LittleFS partition. Served from `http://10.71.79.1/`.
- **Recovery app:** [`apps/recovery/main/recovery.html`](../apps/recovery/main/recovery.html) — single embedded HTML page (no LittleFS dependency), served from the same address when recovery is the running app.

After editing wireless-app web files:

```powershell
.\dev.ps1 flash    # picks up storage.bin changes via OTA
```

On first boot with a blank or corrupted storage partition, LittleFS formats automatically. The browser will show a placeholder page until the storage partition is flashed.

---

## Verifying a flash actually took

Every `idf.py build` updates the `build_date`/`build_time` fields exposed at `/api/version`, surfaced as a **Built** row in the Updates panel. If that row doesn't change after a flash, the new bytes didn't land — useful when chasing cache or partition issues.
