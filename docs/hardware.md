# Hardware

## Target

| Item | Detail |
|------|--------|
| SoC | ESP32-S3 |
| Module | ESP32-S3-WROOM-1 **N8R8** |
| Flash | 8 MB, quad SPI |
| PSRAM | 8 MB, **octal** SPI @ 80 MHz |
| Partition table | Custom (`partitions.csv` at repo root) — all apps share it |
| CAN transceiver | TWAI-compatible (wired to ESP32-S3 TWAI peripheral) |
| GPIO in use | `GPIO7` CAN TX, `GPIO6` CAN RX, plus the fixed native-USB pins |

Octal PSRAM occupies `GPIO33`–`GPIO37` for its extra MSPI data lines. Those pins are not exposed on the N8R8 module, and nothing in this project drives them, so there is no conflict — but any future pin assignment must stay clear of that range.

PSRAM is enabled in the wireless and wired apps as `CONFIG_SPIRAM_USE_CAPS_ALLOC`, **not** `..._USE_MALLOC`: plain `malloc()` keeps returning internal DRAM, and PSRAM is reachable only through an explicit `heap_caps_malloc(..., MALLOC_CAP_SPIRAM)`. That keeps existing BLE/WiFi/httpd allocations where they are. Recovery deliberately leaves PSRAM off — it needs no large buffers and is size-constrained.

Two things ask for PSRAM by name today:

| Consumer | Size | Lifetime |
|---|---|---|
| Static web UI assets (`http_server_core/driver.c`) | tens of KB per file | per request, with an internal-RAM fallback |
| Diagnostic log ring (`log_ring`) | `CONFIG_LOG_RING_SIZE_KB`, 1 MB by default | allocated at the top of `app_main`, never freed, **no** fallback |

Because `.bss` placement in PSRAM is *not* enabled (`CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY` stays off), anything that wants external memory must allocate it. That is deliberate: the option is a global linker-placement switch that also relocates the pre-attributed `.ext_ram.bss` sections of `lwip`/`net80211`/`pp`/`bt`, and it is mutually exclusive with `SPIRAM_MEMTEST` and `SPIRAM_IGNORE_NOTFOUND` — too much blast radius for a buffer owned by one component.

## Partition Layout

8 MB total. A/B updates enabled — the bootloader picks whichever OTA slot `otadata` last marked valid, and falls back to `factory` (recovery) on a bad image or if the 30 s rollback timer fires before `app_main` calls `esp_ota_mark_app_valid_cancel_rollback()`.

| Partition | Type | Offset | Size | Contents |
|---|---|---|---|---|
| `nvs` | data | `0x009000` | 24 KB | NVS (camera slots, OTA state, bonds) |
| `otadata` | data | `0x00F000` | 8 KB | which OTA slot is active |
| `phy_init` | data | `0x011000` | 4 KB | PHY init data |
| `factory` | app | `0x020000` | 1 MB | **recovery app** (always-present fallback) |
| `ota_0` | app | `0x120000` | 2 MB | variant app slot A |
| `ota_1` | app | `0x320000` | 2 MB | variant app slot B |
| `storage` | data | `0x520000` | 512 KB | LittleFS (web UI for the variant app) |
| `assets` | data | `0x5A0000` | 1.75 MB | LittleFS (large static reference data) |
| *(free)* | | `0x760000` | 640 KB | reserved |

Occupancy as of ESP-IDF v6.1.1: recovery 72%, variant app 71%, web UI 29%, `assets` 62% once the timezone data lands.

`storage` is kept small on purpose — it ships over OTA as a partition-sized LittleFS image, so unused space in it is paid for on every UI update.

`assets` is a general-purpose read-only partition for bulk static data that is not tied to an app release. It keeps such data out of `storage` (where it would be re-downloaded on every UI update) and out of the app image (where it would consume both OTA slots), and it is updated on its own schedule — see [`design/ota.md`](design/ota.md) §5. One subdirectory per tenant; the first is `/assets/tz/` for the timezone feature ([`design/auto-timezone.md`](design/auto-timezone.md)). Later features that need bulk data should add a subdirectory here rather than claim a partition of their own.

Changing any of these offsets requires a full reflash rather than an OTA. `nvs` stays at `0x009000` across layout changes so BLE bonds and settings survive.

See [`design/ota.md`](design/ota.md) §3 for the full partition table rationale and §6 for the boot/upgrade flow.
