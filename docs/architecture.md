# Architecture

How the ESP32 GoPro Controller is put together: repo layout, components, boot order, core affinity, network, and radio coexistence.

For deeper detail on individual subsystems, see the design docs under [`design/`](design/).

---

## Overview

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

---

## Repository Layout

```
esp32_gopro_controller/
├── apps/                           — one ESP-IDF project each
│   ├── wireless/                   — Hero control over WiFi/BLE, the default variant (web UI, CAN, OTA)
│   │   ├── components/             — wireless-app-only components
│   │   ├── web_ui/                 — index.html, app.js, style.css, updates.js, compress.py
│   │   ├── main/                   — app_main + Kconfig.projbuild
│   │   └── sdkconfig.defaults
│   ├── wired/                      — USB-host GoPro control
│   └── recovery/                   — recovery firmware (factory partition; manual + cloud OTA upload)
│       ├── components/recovery_http
│       ├── main/                   — app_main + embedded recovery.html
│       └── sdkconfig.defaults
├── components/                     — shared across apps
│   ├── cam_core                    — camera slots and telemetry packing
│   ├── can_manager                 — CAN bus
│   ├── gopro_model                 — GoPro model capability helpers
│   ├── http_server_core            — web server and shared /api/* endpoints
│   ├── log_ring                    — diagnostic log buffer
│   ├── ota_io                      — partition writer, SHA-skip, channel NVS
│   ├── shutdown_manager            — operator and CAN-triggered shutdown
│   └── wifi_manager                — SoftAP, DHCP, station tracking
├── tests/host/                     — native Unity tests (cmake + ctest, no hardware)
├── SendUTCAndLogging.lua           — the RaceCapture script
├── tools/
│   ├── firmware-proxy/             — Cloudflare Worker (deployed via wrangler)
│   └── release/make_manifest.py    — hashes built binaries into a release manifest
├── .github/workflows/
│   ├── release-beta.yml            — variant matrix; cuts v$VERSION-<variant>, moves latest-beta-<variant>
│   └── release-promote.yml         — variant matrix; pointer-move promote: latest-stable-<variant> → existing tag
├── partitions.csv                  — 8 MB layout shared by all apps (`../../partitions.csv`)
├── VERSION                         — next planned release version line
├── dev.ps1                         — daily-dev wrapper: build + OTA-flash + monitor
├── tools/flash_factory.ps1         — full-board USB provisioning
└── docs/                           — see docs/README.md for the index
```

The apps are independent ESP-IDF projects with their own `CMakeLists.txt` and `sdkconfig.defaults`. Each uses `EXTRA_COMPONENT_DIRS=../../components` to pick up the top-level shared components.

---

## Main app

```
┌─────────────────────────────────────────────────────────────────┐
│                          app_main                               │
│  log_ring → NVS → netif → event loop → components → AP →        │
│             http_server                                         │
│  (30 s rollback timer disarmed once http_server is up)          │
└────────┬──────────────────────────┬────────────────────────────┘
         │                          │
  ┌──────▼──────┐            ┌──────▼──────┐
  │  ble_core   │            │ wifi_manager│
  │  (core 1)   │            │  (core 0)   │
  └──────┬──────┘            └──────┬──────┘
         │                          │
  ┌──────▼──────┐            ┌──────▼──────┐
  │open_gopro_  │            │gopro_wifi_rc│
  │    ble      │            │  (Hero 4)   │
  │ (Hero 9+)   │            │             │
  └──────┬──────┘            └──────┬──────┘
         │                          │
  ┌──────▼──────────────────────────▼──────┐
  │             camera_manager              │
  └─────────────────┬───────────────────────┘
                    │
             ┌──────▼──────┐
             │ can_manager │
             └─────────────┘

┌──────────────────────────────────────────────────┐
│                  http_server                      │
│  esp_httpd · LittleFS /www · all /api/ handlers  │
│  (sits at the top of the dependency graph)       │
└──────────────────────────────────────────────────┘
```

## Recovery app

A stripped-down ESP-IDF project that lives in the `factory` partition. Same `wifi_manager`-based SoftAP, embedded HTML page (no LittleFS dependency), accepts manual `.bin` uploads via web form, can also auto-update from the cloud using the same `latest-{channel}-{product}/manifest.json` flow as the variant app (one tree, variant-stamped at build time per Phase 4 — see `multi-variant-restructure-plan.md` §5). No camera control, no CAN, no BLE. Reachable by:

- bootloader fallback (bad wireless app or rollback fire),
- `POST /api/ota/reboot-recovery` from the wireless app,
- or USB reflash via `tools/flash_factory.ps1`.

## Core affinity

| Core | Tasks |
|------|-------|
| Core 0 | WiFi, `esp_timer`, HTTP handlers |
| Core 1 | NimBLE host, BT controller, `can_rx` |

BLE and WiFi are pinned to opposite cores to reduce cache thrashing and radio coexistence latency.

---

## Components

### Shared (top-level `components/`)

| Component | Description |
|-----------|-------------|
| [`wifi_manager`](../components/wifi_manager/README.md) | SoftAP, DHCP, MAC spoofing, station tracking. Both apps. |
| `ota_io` | OTA partition writer, storage writer, SHA-skip NVS, channel get/set. Both apps. |

### Main-app only (`apps/wireless/components/`)

| Component | Description |
|-----------|-------------|
| [`ble_core`](../apps/wireless/components/ble_core/README.md) | NimBLE scan/connect/encrypt/notify/bond management |
| [`camera_manager`](../apps/wireless/components/camera_manager_wireless/README.md) | Slot lifecycle, NVS records, driver vtable, mismatch correction |
| [`gopro_model`](../components/gopro_model/include/gopro_model.h) | GoPro model capability helpers (`uses_rc_emulation`, `uses_ble_control`) |
| [`open_gopro_ble`](../apps/wireless/components/gopro/open_gopro_ble/README.md) | Discovery, pairing, BLE control driver for Hero 9+ |
| [`gopro_wifi_rc`](../apps/wireless/components/gopro/gopro_wifi_rc/README.md) | RC-emulation driver over WiFi (Hero 4) |
| [`can_manager`](../components/can_manager/README.md) | TWAI node, five configurable channels (logging RX / controller status TX / GPS UTC RX / shutdown RX / camera-telemetry-base TX — defaults 0x600/0x601/0x602/0x603/0x610; the telemetry base claims one id per camera slot, so 0x610 covers 0x610-0x613; frame layout in can-channel-states.md), GPS UTC, NVS persistence (bitrate + channel IDs + tz + last UTC) |
| [`http_server_core`](../components/http_server_core) | esp_httpd lifecycle + LittleFS mount + static assets + soft-recovery fallback + variant-agnostic `/api/*` (version, settings, ota, logs, shutdown). Returns the httpd handle so variant components can register more on top |
| [`http_server_wireless`](../apps/wireless/components/http_server_wireless) | Wireless-variant `/api/*` (pairing, cameras, RC) registered on top of http_server_core |
| [`log_ring`](../components/log_ring) | In-RAM diagnostic log ring buffer for user reports; vprintf hook, NVS-persisted enable toggle (default OFF). See [`design/log-capture.md`](design/log-capture.md) |
| [`shutdown_manager`](../components/shutdown_manager) | Operator + CAN-0x603 triggered system shutdown. Owns the `IDLE → SHUTTING_DOWN → COMPLETE` state machine, spawns one per-slot task that issues stop-recording + sleep + BLE-terminate + teardown (5 s deadline per slot, slow cameras don't block completion). Exposes `shutdown_manager_is_active()` as the gate consulted by `can_manager` (drop 0x600; announce all-off then stop TX), `ble_core` (suppress reconnects), and every action HTTP POST (503). See [`design/shutdown.md`](design/shutdown.md). |

### Recovery-app only (`apps/recovery/components/`)

| Component | Description |
|-----------|-------------|
| `recovery_http` | esp_httpd, embedded HTML page, manual + cloud OTA upload handlers, `/api/version`, `/api/ota/channel` |

---

## Boot Sequence (wireless app)

```c
app_main()
 0. log_ring_init()                          ← installs vprintf hook BEFORE NVS
 1. nvs_flash_init()
 1a. log_ring_load_persisted_enabled()       ← applies NVS toggle (default OFF)
 2. esp_netif_init()
 3. esp_event_loop_create_default()
 4. camera_manager_init()
 4a. shutdown_manager_init()                 ← before any subsystem that consults its gate
 5. gopro_wifi_rc_init()
 6. open_gopro_ble_init()                    ← registers is_shutdown_active w/ ble_core
 7. wifi_manager_set_callbacks(...)          ← before wifi_manager_init() so no events are lost
 8. wifi_manager_init()                      ← raises the SoftAP
 9. wifi_manager_wait_for_ap_ready()         ← AP beacon on-air before BLE engages coex
10. http_server_init()                       ← also: reboots to factory if /www/index.html is missing
11. mark_ota_valid()                         ← esp_ota_mark_app_valid_cancel_rollback(), httpd up = "healthy enough"
12. ble_core_init()                          ← starts NimBLE host; deferred until after the AP beacon
13. can_manager_register_callbacks(...)      ← on_shutdown_request → shutdown_manager_on_can_request
14. can_manager_init()
```

WiFi is brought fully up (`wifi_manager_init()` + `wait_for_ap_ready()`) *before* `ble_core_init()` starts the NimBLE controller: the ESP32 shares one antenna between WiFi and BLE, so giving the AP a clear window to get its beacon on air avoids the coex scheduler starving WiFi during BLE bring-up. The rollback is disarmed synchronously the moment `http_server_init()` returns — a listening HTTP server is taken as sufficient signal that the new app is healthy enough that the bootloader shouldn't revert to factory. (There is no soak timer; see [`design/ota.md`](design/ota.md) §11.)

---

## Network Configuration

The SoftAP uses a fixed address scheme so HTTP connections to cameras are predictable without DNS:

| Item | Value |
|------|-------|
| AP IP | `10.71.79.1` |
| Subnet | `10.71.79.0/24` |
| DHCP pool | `10.71.79.2` – `10.71.79.50` |
| SSID | `HERO-RC-XXXXXX` (last 3 MAC bytes) |
| Auth | Open (no password) |
| MAC OUI | `d8:96:85` (GoPro WiFi Remote OUI) |
| Channel | 11 (2462 MHz), HT20 |

The OUI spoof causes GoPro cameras to treat this device as a known remote type during pairing. SSID/channel/auth are shared between main and recovery so reconnect-and-reload survives a recovery round-trip.

---

## Radio Coexistence

The firmware uses Espressif's software coexistence (`CONFIG_ESP32_WIFI_SW_COEXIST_ENABLE`). Additional runtime measures:

- WiFi AP fixed to **channel 11** (2462 MHz) — clear of BLE advertising channels 37 (2402 MHz), 38 (2426 MHz), 39 (2480 MHz).
- WiFi bandwidth forced to **HT20** to avoid the upper half of a 40 MHz channel overlapping BLE.
- WiFi power-save disabled (`WIFI_PS_NONE`) so the radio stays active during BLE scan windows.
