# Automatic Time Zone from GPS — Design

**Status:** Proposed — not started
**Date:** 2026-12-03

Cross-session reference for setting the camera UTC offset automatically from
the RaceCapture GPS position, fully offline. Companion to
[`can-id-configuration.md`](can-id-configuration.md) (CAN channel model),
[`camera-manager.md`](camera-manager.md) §14 (can_manager, UTC anchor),
[`ota.md`](ota.md) (how `storage.bin` ships), and [`web-ui.md`](web-ui.md).

---

## 1. Goals

- When the operator opts in, derive the correct UTC offset (including DST) for
  the car's current location and use it for every camera `SetDateTime`.
- Work with **no internet on the device**. The ESP32 is a SoftAP; only the
  browser reaches the internet, and only during update checks.
- Decide **once per boot**, triggered by the first live UTC (= RaceCapture has
  a GPS lock). No mid-session changes.
- Cameras receive the auto-detected offset in their *first* time sync — never
  an old offset followed by a correction.
- Degrade silently to the saved/manual offset when position, PSRAM, or the
  database is unavailable.

### Non-goals (v1)

- Re-detecting mid-session (driving across a zone border while powered).
- Historical time zone rules. We only need "now".
- Device-side downloads of the database. It ships inside `storage.bin` (§6).
- Changing the global libc `TZ`. All camera paths compute `utc + offset` then
  `gmtime_r`; the global stays `UTC0` (§5.3).

---

## 2. Background and constraints

| Item | Current state |
|---|---|
| UTC source | CAN `0x602`, 64-bit LE epoch ms, from `SendUTCAndLogging.lua`. First live frame (or manual web-UI set) fires `on_utc_acquired` once per boot. |
| Offset storage | `can_manager` NVS `can_mgr/tz_off`, `int8_t` **whole hours**, clamped −12…+14. |
| Offset consumers | `open_gopro_ble/control.c`, `gopro_wifi_rc/command.c`, `gopro_usb/gopro_usb.c`, `api_system.c` (`/api/utc`), `api_settings.c`. |
| `on_utc_acquired` context | Runs on the CAN **RX task** (`can_rx`, prio 5, core 1). Must not block. Today it calls `open_gopro_ble_sync_time_all()` + `gopro_wifi_rc_sync_time_all()` (wireless) or `gopro_usb_sync_time_all()` (wired) — all of which post work to their own tasks. |
| Flash | 8 MB, fully allocated. Free gap at `0x740000` is 768 KB. `storage` (LittleFS, 3 MB) holds ~135 KB of web UI. |
| PSRAM | 8 MB octal on the board (per vendor spec). **Not enabled** in either app's `sdkconfig.defaults`. |
| OTA | `upload-ui` rewrites the **entire** `storage` partition from `storage.bin`. Anything written to LittleFS outside that image is lost on the next UI update. |

---

## 3. Approach overview

```
RaceCapture Lua ──0x588 lat/lon──► can_manager ──(latest pos + age)──┐
               ──0x602 UTC──────► can_manager ──on_utc_acquired──►  main.c
                                                                     │
                       tz_auto OFF ─► sync cameras now (unchanged)   │
                       tz_auto ON  ─► geo_tz_auto_start() ───────────┘
                                         │  (own task)
                                         ├─ wait ≤10 s for a position
                                         ├─ read tz/timezone16.bin → PSRAM
                                         ├─ ZoneDetect lookup → "America/Chicago"
                                         ├─ tz/zones.csv → POSIX rule → offset now
                                         ├─ persist offset + zone name, free PSRAM
                                         └─ sync cameras (same calls as today)
```

Building blocks:

1. **PSRAM** enabled in both apps (§4).
2. **CAN position channel** `CAN_CH_GPS_POS`, default `0x588` (§5.1).
3. **`geo_tz` component**: vendored ZoneDetect + data files in LittleFS (§5.2–5.3).
4. **Orchestration** in `main.c` gated on an NVS `tz_auto` flag (§5.4).
5. **API + web UI** for the toggle, status, and the new CAN channel (§7).

---

## 4. PSRAM

Add to `apps/wireless/sdkconfig.defaults` and `apps/wired/sdkconfig.defaults`
(recovery unchanged):

```
CONFIG_SPIRAM=y
CONFIG_SPIRAM_MODE_OCT=y
CONFIG_SPIRAM_SPEED_80M=y
CONFIG_SPIRAM_IGNORE_NOTFOUND=y
CONFIG_SPIRAM_USE_CAPS_ALLOC=y
```

- `MODE_OCT` matches `N8R8`-class modules. Confirm the module marking first;
  `R2` parts are quad and need `CONFIG_SPIRAM_MODE_QUAD`.
- `USE_CAPS_ALLOC` means PSRAM is used **only** via explicit
  `heap_caps_malloc(..., MALLOC_CAP_SPIRAM)`. Plain `malloc` behaviour — and
  the heap-fragmentation characteristics `log-capture.md` §10 depends on —
  stay unchanged.
- `IGNORE_NOTFOUND` keeps the app booting on a board without PSRAM;
  `geo_tz` then fails its allocation and falls back (§5.3).
- PSRAM init happens in app startup, not the bootloader, so this ships via
  normal OTA `app.bin`. A bad mode setting fails early in boot and the 30 s
  rollback returns the device to recovery.
- Octal PSRAM uses GPIO 33–37. CAN is on GPIO 6/7; no other conflicts found.

**Acceptance:** boots on hardware; `heap_caps_get_free_size(MALLOC_CAP_SPIRAM)`
reports ~8 MB; internal-heap numbers in the log unchanged vs. a non-PSRAM build.

---

## 5. Firmware design

### 5.1 can_manager — `CAN_CH_GPS_POS`

**Wire format** (matches Autosport Labs' published GPS-over-CAN script):

| ID (default) | DLC | Bytes | Content |
|---|---|---|---|
| `0x588` std | 8 | 0–3 | Latitude, `int32` little-endian, degrees × 10⁷ |
| | | 4–7 | Longitude, `int32` little-endian, degrees × 10⁷ |

**Changes:**

- Append `CAN_CH_GPS_POS` to `can_channel_id_t` (before `CAN_CH_COUNT`).
  Appending keeps existing NVS keys and JSON keys stable.
- Table entries: `CHANNEL_DEFAULTS` (`{false, 0x588}`), `CHANNEL_NVS_KEYS`
  (`"ch_gpspos"`), `RX_HANDLERS` (`handle_gps_pos`), and in `api_settings.c`
  `CHANNEL_JSON_KEYS` (`"gps_pos"`). The existing loops, collision check, and
  RX dispatch iterate `CAN_CH_COUNT` and need no other change.
- `handle_gps_pos`: require `dlc >= 8`; decode two `int32_t`; reject
  |lat| > 90 or |lon| > 180, and reject exactly (0,0) as "no fix". Store under
  `s_utc_mutex` (or a new small mutex) with `esp_timer_get_time()` timestamp.
- New API:

```c
/* Latest GPS position received on CAN_CH_GPS_POS this boot.
 * Returns false if none received. age_ms = time since that frame. */
bool can_manager_get_gps_pos(double *lat, double *lon, uint32_t *age_ms);
```

- No NVS persistence of position — it is only meaningful live.

### 5.2 Data files (LittleFS)

| File | Source | Size |
|---|---|---|
| `tz/timezone16.bin` | ZoneDetect `out_v1/timezone16.bin` (~0.5 km border resolution) | 1,109,792 B |
| `tz/zones.csv` | IANA zone → POSIX TZ rule (e.g. posix_tz_db) | ~20 KB |

- Checked in under `components/geo_tz/data/` with their licenses
  (timezone-boundary-builder data is ODbL; see ZoneDetect's
  `database/timezone_DATA_LICENSE`).
- `apps/*/web_ui/compress.py` copies them into the staging dir so
  `littlefs_create_partition_image` includes them in `storage.bin`.
- `storage.bin` grows ~140 KB → ~1.25 MB (partition is 3 MB).
- The `*21` database (4.4 MB) does not fit and is not needed.

### 5.3 `geo_tz` component (shared, `components/geo_tz/`)

- Vendors ZoneDetect `library/zonedetect.{c,h}` (BSD-3-Clause, keep `LICENSE`).
  Only `ZDOpenDatabaseFromMemory` / `ZDLookup` / `ZDCloseDatabase` are used.
  **Risk:** `ZDOpenDatabase` (file path) uses `mmap`, which ESP-IDF lacks —
  expect a small `#ifdef` patch to compile it out. Record any patch in a
  `VENDORED.md` next to the source.

```c
typedef struct {
    char    zone[48];        /* "America/Chicago" */
    int16_t offset_min;      /* UTC offset at utc_ms, DST applied */
} geo_tz_result_t;

/* Blocking (~1 s, dominated by LittleFS read). Call from a task, never the
 * CAN RX task. Allocates ~1.1 MB from PSRAM and frees it before returning. */
esp_err_t geo_tz_lookup(double lat, double lon, uint64_t utc_ms,
                        geo_tz_result_t *out);
```

Lookup steps:

1. `stat` + `fopen("/www/tz/timezone16.bin")`.
2. `heap_caps_malloc(size, MALLOC_CAP_SPIRAM)` → `ESP_ERR_NO_MEM` if NULL.
3. `fread` whole file; `ZDOpenDatabaseFromMemory`; `ZDLookup(lat, lon)`;
   take the first `ZD_LOOKUP_IN_ZONE` result's zone name.
4. Close DB, `free` buffer.
5. Scan `zones.csv` line-by-line (no full load) for the zone → POSIX rule.
6. Compute the offset **without touching global `TZ`**: parse the POSIX rule
   (std offset, optional DST offset and `M.m.w.d/time` transitions) and
   evaluate it at `utc_ms`. A ~100-line parser; host-testable.
   *Alternative:* temporarily `setenv("TZ")` + `tzset` + `localtime_r`, then
   restore `UTC0` — simpler but racy against other tasks calling `localtime`.
   Prefer the parser.

Errors map to `auto_status` values (§5.4).

### 5.4 Orchestration — once per boot

New NVS keys (namespace `can_mgr`, alongside `tz_off`):

| Key | Type | Meaning |
|---|---|---|
| `tz_auto` | u8 | 0 = manual (default), 1 = auto from GPS |
| `tz_zone` | str | Last detected IANA zone, for display |

Runtime status (not persisted), exposed via API:

| `auto_status` | Meaning |
|---|---|
| `off` | `tz_auto` = 0 |
| `waiting` | Auto on, UTC not yet acquired this boot |
| `detecting` | Lookup in progress |
| `detected` | Success this boot; offset updated |
| `no_position` | No `0x588` frame within the wait window; used saved offset |
| `failed` | DB/PSRAM/lookup error; used saved offset |

**Flow** (`main.c`, both apps):

```c
static void sync_cameras(void) {            /* existing calls, unchanged */
    open_gopro_ble_sync_time_all();
    gopro_wifi_rc_sync_time_all();          /* wired: gopro_usb_sync_time_all() */
}

static void on_gps_utc_acquired(uint64_t utc_ms, void *arg) {
    if (!tz_auto_enabled()) { sync_cameras(); return; }
    geo_tz_auto_start(utc_ms, sync_cameras); /* non-blocking: spawns task */
}
```

`geo_tz_auto_start` task (one-shot, ~4 KB internal stack, deletes itself):

1. Poll `can_manager_get_gps_pos()` every 100 ms for up to **10 s**, accepting
   only positions with `age_ms < 5000`.
2. If found → `geo_tz_lookup()`. On success, if the offset differs, call the
   offset setter and save `tz_zone`.
3. **Always** invoke the `sync_cameras` callback exactly once at the end —
   success, timeout, or failure.

Properties:

- Fires once: `on_utc_acquired` is already once-per-boot.
- Manual web-UI UTC set also fires `on_utc_acquired`; auto-detect then runs
  only if a position frame happens to be on the bus. Acceptable.
- Worst-case camera sync delay vs. today: ~10 s wait + ~1 s lookup, only when
  auto is on and no position arrives. Normal case: ~1 s.
- Cameras that connect *later* in the session use the stored offset, which by
  then is the detected one.

### 5.5 Offset representation — whole hours vs. minutes  *(decision D1)*

The `int8` hours model cannot represent +5:30, +5:45, −3:30, +9:30, etc.
Auto-detection is exactly where such zones would appear.

**Recommended:** move to `int16_t` minutes in this feature.

- New NVS key `tz_off_min` (i16). On load: if absent, migrate from `tz_off`
  hours × 60. Keep writing nothing to `tz_off` afterwards.
- API: `can_manager_set_tz_offset_min()` / `can_manager_get_tz_offset_min()`;
  keep the hours getter as a rounding shim during transition, or update the
  four consumers directly (`* 3600` → `* 60`) — preferred, it's four lines.
- Range: −720 … +840 minutes.

If D1 is declined: auto-detect rounds to whole hours, sets
`auto_status = detected` but logs a warning for non-hour zones.

---

## 6. Distribution and flashing

- **Data ships in `storage.bin`.** Both the factory flash
  (`tools/flash_factory.ps1`) and OTA `upload-ui` carry it with no
  changes to partitions, manifest format, or the Worker.
- A separately-downloaded DB was rejected: `upload-ui` replaces the whole
  LittleFS partition, so the file would be wiped on every UI update unless a
  new partition (full USB reflash for every unit) or a new merge-upload path
  were added.
- Cost: the UI leg of an OTA grows by ~1.1 MB, roughly the size of the app leg.
  SHA-skip is whole-image, so any UI change re-sends the DB.
- DB refresh cadence: update the checked-in files when convenient; border
  changes that matter for race tracks are rare.

---

## 7. API and web UI

### 7.1 `GET/POST /api/settings/timezone`

```json
GET → {
  "tz_offset_hours": -5,          // legacy, rounded; kept for old UIs
  "tz_offset_minutes": -300,      // D1
  "auto": true,
  "auto_status": "detected",
  "detected_zone": "America/Chicago"
}

POST ← { "auto": true }                       // toggle only
POST ← { "tz_offset_minutes": 330 }           // manual set; rejected (409) while auto=true
POST ← { "tz_offset_hours": -5 }              // legacy, still accepted
```

### 7.2 `/api/settings/can`

Gains `channels.gps_pos` automatically via `CHANNEL_JSON_KEYS`. Collision
checking covers it with no extra code.

### 7.3 Web UI (both `apps/wireless/web_ui` and `apps/wired/web_ui`)

- **Settings → Time Zone row:** add a "Set automatically from GPS" toggle.
  When on, the offset dropdown is disabled and a status line shows e.g.
  *"America/Chicago (UTC−5) — detected at GPS lock"* or
  *"Waiting for GPS…"* / *"No GPS position on CAN — using UTC−5"*.
- With D1, the dropdown lists the standard offsets including half/quarter
  hours (~38 entries) instead of −12…+14 integers.
- `system-time-label` formatting handles `±H:MM`.
- **CAN-BUS Settings:** fifth channel row "GPS Position", and `'gps_pos'`
  added to `CAN_CHANNEL_KEYS` in `app.js`.

---

## 8. RaceCapture Lua

Add to `SendUTCAndLogging.lua` and the README snippet:

```lua
local function packInt32LE(val, b, offset)
    val = math.floor(val + 0.5)
    for i = 0, 3 do
        b[offset + i] = math.floor(val % 256)   -- floor-mod gives two's complement
        val = math.floor(val / 256)
    end
end

local posSent = false
function sendGpsPos()
    if getGpsQuality() < 1 then return end
    local lat, lon = getGpsPos()
    local data = {}
    packInt32LE(lat * 10000000, data, 1)
    packInt32LE(lon * 10000000, data, 5)
    txCAN(0, 0x588, 0, data)
    posSent = true
end

local tick = 0
function onTick()
    tick = tick + 1
    if not posSent or tick % 50 == 0 then sendGpsPos() end  -- first fix ASAP, then 1 Hz
    sendUtc()
    txCAN(0, 0x600, 0, {isLogging(), 0, 0, 0, 0, 0, 0, 0})
end
```

Sending position before UTC within the tick makes it near-certain the position
is already stored when `on_utc_acquired` fires, so the §5.4 wait is normally 0.

---

## 9. Testing

| Level | What |
|---|---|
| Host (`tests/host/`) | `geo_tz` lookup against the real `timezone16.bin` for known tracks: Road America (America/Chicago), Laguna Seca (America/Los_Angeles), Spa (Europe/Brussels), Suzuka (Asia/Tokyo), Phoenix area (America/Phoenix, no DST), Buddh/India (Asia/Kolkata, +5:30). POSIX-rule evaluator across DST transitions in both hemispheres. `int32` LE decode incl. negatives. |
| Device, no RaceCapture | Inject `0x588` / `0x602` from a USB-CAN adapter; verify ordering (position-then-UTC, UTC-then-position within 10 s, UTC with no position). |
| Device, PSRAM absent | Build with PSRAM forced off → `auto_status = failed`, cameras still synced with saved offset. |
| End-to-end | RaceCapture with updated Lua; camera clocks match local time at first sync with auto on; unchanged behaviour with auto off. |
| OTA | Upgrade from current release via web UI; `storage.bin` with DB applies; NVS `tz_off` migrates (D1). |

---

## 10. Implementation order

1. **PSRAM only** (§4). Ship/verify on hardware before anything else.
2. **CAN position channel + Lua** (§5.1, §7.2, §8). Verifiable on its own via
   `on_rx_frame` logs and the CAN-BUS settings modal.
3. **`geo_tz` + data files + host tests** (§5.2, §5.3, §9).
4. **Offset in minutes** (§5.5) if D1 accepted.
5. **Orchestration + `tz_auto` setting** (§5.4) in both `main.c`.
6. **API + web UI** (§7.1, §7.3), both variants.
7. **Docs:** `can_manager/README.md`, `can-id-configuration.md` (fifth
   channel), `http-api.md`, `architecture.md` component table, this file's
   status.

---

## 11. Open decisions

| # | Question | Recommendation |
|---|---|---|
| D1 | Store the offset in minutes instead of whole hours? | **Yes**, as part of this feature (§5.5). |
| D2 | Default for `tz_auto`? | **Off.** Operators who deliberately set cameras to a home zone shouldn't be overridden by an OTA. |
| D3 | Does the wired variant's board also have 8 MB octal PSRAM? | Confirm. If not, keep the feature wireless-only or let it fail gracefully on wired. |
| D4 | Position wait window | 10 s, tunable constant. |

---

## 12. Risks

- **ZoneDetect on ESP-IDF** — `mmap`-dependent code path must be compiled out
  (§5.3). Low effort, but untested.
- **PSRAM mode mismatch** — wrong octal/quad setting fails boot; mitigated by
  confirming the module part number and by OTA rollback.
- **Border accuracy** — `*16` resolution is ~0.5 km. A track within that
  distance of a zone border could resolve wrong; manual mode remains available.
- **OTA payload size** — UI updates become ~1.25 MB over SoftAP.
