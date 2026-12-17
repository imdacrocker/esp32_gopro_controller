# can_manager

Manages the TWAI (CAN) bus interface. Receives logging commands, GPS timestamps, and shutdown requests from a RaceCapture data logger; broadcasts per-camera telemetry back at 1 Hz.

The four CAN channels are user-configurable from the web UI (per channel `(ide, id)`). The defaults shipped from the factory — `0x600` / `0x602` / `0x603`, plus the `0x610` telemetry base, all standard 11-bit — are referenced throughout this README; substitute whatever the operator configured if those have been changed. See [`docs/design/can-id-configuration.md`](../../docs/design/can-id-configuration.md).

---

## Responsibilities

- **Logging command (default `0x600`)**: On every received frame, update `s_logging_state` and fire the `on_logging_state` callback with `LOGGING_STATE_LOGGING` or `LOGGING_STATE_NOT_LOGGING`. When `cam_core_get_auto_control()` is true, also update intent for all camera slots by calling `cam_core_set_desired_all()`. When auto-control is off, the bus state is still reported but the call into cam_core is skipped so per-slot intent set via `/api/shutter` is preserved.
- **5 s watchdog**: If no logging-command frame arrives within 5 seconds, revert `s_logging_state` to `LOGGING_STATE_UNKNOWN`. When auto-control is on, also call `cam_core_set_desired_all(DESIRED_RECORDING_UNKNOWN)` to suppress mismatch correction until the bus recovers; when auto-control is off the slot intents are left alone so manual recording state (and its mismatch-correction safety net) survives the dropout. The `on_logging_state` callback is **not** fired for the `UNKNOWN` transition.
- **GPS UTC timestamp (default `0x602`)**: Parse the 64-bit little-endian Unix epoch (ms). Fire `on_utc_acquired` exactly once per boot session, on the first valid live source — either a GPS frame (year > 2020) or a successful `can_manager_set_manual_utc_ms()` call. Subsequent frames update the stored epoch used for clock extrapolation. Each live update also calls `settimeofday()` so libc time APIs in other components return useful values.
- **Shutdown request (default `0x603`)**: On every received frame where byte 0 is non-zero, fire the `on_shutdown_request` callback. Idempotent — repeated frames during `SHUTTING_DOWN`/`SHUTDOWN_COMPLETE` are de-duped by the shutdown_manager. See [`docs/design/shutdown.md`](../../docs/design/shutdown.md).
- **Camera telemetry TX (default base `0x610`)**: Transmit one 8-byte telemetry frame per camera slot at 1 Hz via a periodic `esp_timer`, at `base + (N−1)`. Values read from `cam_core_get_telemetry()`; byte 3's recording state from `cam_core_get_can_state()`; packed by `telemetry_pack_camera()`. The TX header's `ide` flag follows the configured channel — extended-ID configurations transmit 29-bit frames. **This is the only channel the controller transmits.** See [`docs/design/camera-telemetry.md`](../../docs/design/camera-telemetry.md).
- **All-off burst at shutdown**: On reaching `SHUTDOWN_STATE_COMPLETE`, the TX timer transmits `CAN_SHUTDOWN_ALL_OFF_TICKS` (3) ticks of **fixed all-off frames** — every telemetry frame `telemetry_pack_camera(NULL, CAMERA_CAN_STATE_DISCONNECTED, buf)` — and only then goes silent. At the 1 Hz cadence that is a ~3 s tail; it was 5 ticks when the timer ran at 5 Hz. Going straight to silence froze a last-value consumer such as RaceCapture on whatever the final live frame carried, which was not reliably "all off". The decision logic is the pure `shutdown_tx_burst.c`; it sits below the bus-off gate so suppressed ticks cannot consume the burst, and it is edge-triggered so repeated shutdown requests do not re-arm it. See [`docs/design/shutdown.md`](../../docs/design/shutdown.md) §6.3.
- **Per-channel ID configuration**: Boot-time-frozen `s_channels[CAN_CH_COUNT]` array loaded from NVS, with defaults substituted for missing keys. `can_manager_set_channel()` only writes NVS; the running dispatch table and TX header are not mutated mid-session, so changes apply only after reboot.
- **Bitrate**: Persist a CAN bitrate in NVS, loaded at init, applied to the TWAI driver. Allowed values: 50k / 100k / 125k / 250k / 500k / 1M bps. Applies on next boot.
- **Timezone offset**: Persist a UTC-to-local hour offset in NVS, loaded at init, applied when setting camera date/time.
- **UTC persistence across boots**: Save the current best estimate of UTC to NVS — immediately on first session sync, and every 5 minutes thereafter. On `can_manager_init()` the saved value is restored into the in-memory anchor and pushed to the system clock, but is **not** treated as a live sync (so camera `SetDateTime` is still deferred until a real GPS / web-UI sync occurs).

---

## Dependencies

```
REQUIRES: cam_core, shutdown_manager, esp_driver_twai, esp_timer, freertos, nvs_flash
```

**Precondition:** `cam_core_init()` and `shutdown_manager_init()` must be called before `can_manager_init()`. In the wireless app, `cam_core_init()` is invoked from `camera_manager_init()`.  
`can_manager_register_callbacks()` must be called before `can_manager_init()`.

---

## Source Files

| File | Responsibility |
|------|---------------|
| `include/can_manager.h` | Public API: types, callback typedefs, init, state queries, bitrate + channel config, timezone offset, manual UTC entry |
| `can_manager.c` | TWAI node setup, ISR RX callback, RX task with 4-entry channel-lookup dispatch, TX timer, watchdog, UTC anchor + system-clock sync, NVS persistence (tz offset, last UTC, bitrate, per-channel IDs) |
| `shutdown_tx_burst.c` / `include/shutdown_tx_burst.h` | What a TX tick should carry (live / all-off / nothing) given shutdown state. Pure logic, no ESP-IDF — host-tested by `tests/host/test_shutdown_tx_burst.c` |

---

## Public API

Header: `include/can_manager.h`

```c
/* Callback registration — call before can_manager_init() */
void can_manager_register_callbacks(const can_manager_callbacks_t *cbs);

/* Start TWAI node, RX task, TX timer, and watchdog */
void can_manager_init(void);

/* Current logging state — safe to call from any task */
can_logging_state_t can_manager_get_logging_state(void);

/* Estimated current UTC in ms; returns false only when no anchor exists at all
 * (no GPS, no manual set, and no NVS-restored value).  Anchor sources include
 * the NVS-restored boot value, so this can return true before any live sync. */
bool can_manager_get_utc_ms(uint64_t *out_ms);

/* True only after a live source — GPS frame or manual web-UI set — has won
 * this boot session.  Used by camera drivers to gate SetDateTime; an
 * NVS-restored anchor never counts as session-synced. */
bool can_manager_utc_is_session_synced(void);

/* Manually set UTC from the web UI.  Returns ESP_ERR_INVALID_STATE if a live
 * source has already won this session (NVS-restored values do not block). */
esp_err_t can_manager_set_manual_utc_ms(uint64_t utc_ms);

/* CAN bitrate (bps).  set validates against the allowed list; persists to
 * NVS, applies on next boot. */
uint32_t  can_manager_get_bitrate(void);
esp_err_t can_manager_set_bitrate(uint32_t bitrate_bps);

/* Per-channel CAN identifier (ide + id).  set validates range + IDE but does
 * NOT check cross-channel collisions — that's the API handler's job.
 * Persists to NVS, applies on next boot.  See docs/design/can-id-configuration.md. */
esp_err_t can_manager_get_channel(can_channel_id_t ch, can_channel_t *out);
esp_err_t can_manager_set_channel(can_channel_id_t ch, can_channel_t value);
can_channel_t can_manager_channel_default(can_channel_id_t ch);

/* Timezone offset in NVS — clamped to IANA range [−12, +14] */
void   can_manager_set_tz_offset(int8_t hours);
int8_t can_manager_get_tz_offset(void);
```

### Callback Types

```c
/* Every received frame — for bus sniffing / development */
typedef void (*can_rx_frame_cb_t)(uint32_t id, const uint8_t *data,
                                   uint8_t len, void *arg);

/* Every logging-command frame; never called with LOGGING_STATE_UNKNOWN */
typedef void (*can_logging_state_cb_t)(can_logging_state_t state, void *arg);

/* Exactly once per boot session, on the first live UTC source — either a
 * valid GPS UTC frame or a successful can_manager_set_manual_utc_ms() call.
 * NVS-restored UTC at boot does NOT fire this callback. */
typedef void (*can_utc_acquired_cb_t)(uint64_t utc_ms, void *arg);

/* Every shutdown-request frame with byte0 != 0.  Idempotent — repeated
 * frames during SHUTTING_DOWN/SHUTDOWN_COMPLETE collapse into no-ops at
 * the shutdown_manager layer. */
typedef void (*can_shutdown_request_cb_t)(void *arg);
```

All callbacks are invoked from the RX task context. Implementations must not block indefinitely.

---

## CAN Protocol

All four CAN channels are independently configurable as Standard 11-bit or Extended 29-bit. The defaults below are what ships from the factory; user values are loaded from NVS at boot.

**`0x601` is free.** It carried a 4-byte camera-status frame (one `CAMERA_CAN_STATE_*` per slot) until byte 3 of every telemetry frame made it redundant; see [`docs/design/camera-telemetry.md`](../../docs/design/camera-telemetry.md) §6.6. The id was left unassigned rather than reused, so a bus whose other channels were already mapped keeps them.

| Default ID | Direction | Description | Channel enum |
|----|-----------|-------------|---|
| `0x600` std | RaceCapture → ESP32 | Byte 0: `isLogging` flag (non-zero = logging) | `CAN_CH_LOGGING_CMD` |
| `0x602` std | RaceCapture → ESP32 | 64-bit little-endian Unix epoch in milliseconds (GPS UTC, 25 Hz once locked) | `CAN_CH_GPS_UTC` |
| `0x603` std | RaceCapture → ESP32 | Byte 0 non-zero = request shutdown. Idempotent. | `CAN_CH_SHUTDOWN_REQ` |
| `0x610`–`0x613` std | ESP32 → RaceCapture | Per-camera telemetry, one 8-byte frame per slot at `base + (N−1)`, transmitted at 1 Hz. See below. | `CAN_CH_CAM_TELEMETRY_BASE` |

Ready-made channel definitions for the telemetry block — byte offsets, widths, endianness, enum values and the flag bits — are in [`docs/racecapture-can-mapping.md`](../../docs/racecapture-can-mapping.md).

**TX stops after shutdown, but not abruptly.** On reaching
`SHUTDOWN_STATE_COMPLETE` the timer sends 3 ticks (≈ 3 s) of fixed all-off
frames — every telemetry frame all-unknown, recording state `DISCONNECTED` —
and then the bus goes quiet for good. A consumer that holds each channel at
its last received value therefore settles on "everything off"; a consumer with
a per-channel stale timeout still sees the silence that follows. During
`SHUTTING_DOWN` the frames carry live state, so slots are seen falling to
`DISCONNECTED` as their drivers tear down. Bus-off suppresses all frames and
resumes them together, without spending the burst. See [`docs/design/shutdown.md`](../../docs/design/shutdown.md) §6.3.

RX dispatch matches the full `(id, ide)` tuple — a Standard `0x600` and an Extended `0x600` are distinct frames and reach distinct (or no) handlers. The bitrate is configurable independently; both bitrate and channel IDs apply on next boot.

### Recording State Values (telemetry byte 3)

```
CAMERA_CAN_STATE_UNDEFINED    = 0   Slot not configured
CAMERA_CAN_STATE_DISCONNECTED = 1   Camera not found or connection lost
CAMERA_CAN_STATE_IDLE         = 2   Connected, not recording
CAMERA_CAN_STATE_RECORDING    = 3   Connected and actively recording
```

### Camera Telemetry (default base `0x610`)

**This channel is a base, not a single identifier.** Camera *N* transmits on `base + (N−1)`, so the default base of `0x610` claims `0x610`–`0x613` for four slots. Setting the base also makes the rest of the block unavailable — the settings API rejects a base that collides with another channel's range, and one too close to the top of the id space to fit its block (max standard base `0x7FC` at four slots). Raising `CAMERA_MAX_SLOTS` widens the block automatically; the default was chosen as `0x610` rather than `0x604` so the `0x604`–`0x60F` run stays free for future single-frame channels.

A frame is transmitted for **every** slot, including slots with no camera. An absent camera reports the all-unknown encoding rather than going silent, so a consumer can distinguish "no camera in slot 3" from a wiring or bus fault.

| Byte | Field | Encoding |
|---|---|---|
| 0 | Battery | 0–100 percent, `101` = charging (camera reports no percentage of its own), `0xFF` = unknown |
| 1 | Flags | bit 0 charging · bit 1 overheating · bit 2 cold · bit 3 overheat latched · bits 4–7 reserved |
| 2 | SD state | 0 unknown · 1 OK · 2 full · 3 removed · 4 format error · 5 busy · 6 swapped |
| 3 | Recording state | `CAMERA_CAN_STATE_*`, 0–3 — see the table below |
| 4–5 | Minutes remaining | uint16 **little-endian**, `0xFFFF` = unknown |
| 6 | Battery bars | 0-3, `0xFF` = unknown (including while charging) |
| 7 | Reserved | zero |

Three things that look like faults but are not:

- **Unknown is not zero.** A disconnected camera reports `0xFF` battery and `0xFFFF` minutes, never `0`. A camera genuinely at 0% or with under a minute left reports `0x00` / `0x0000`. Treat the sentinels as "no data" and they will never be confused with an emergency.
- **`charging` drops to 0 while still plugged in.** The bit means *charging*, not *powered*: a camera on permanent vehicle power shows `1` while it tops up and `0` once full. The battery percentage sitting near 100 is the corroborating signal. Status 115 (`USB_CONNECTED`) is deliberately not polled, so "cable present" is not reported at all.
- **Minutes remaining can jump sharply with no SD-card change.** The camera reports recordable time *at its current preset*, so switching resolution moves it by a large factor. It is also not comparable between cameras unless they are on identical presets.

**Bit 3, overheat latched**, is sticky: once a camera has been seen overheating it stays set through disconnect and power-off, and clears only when the camera itself reports a clean state again (or on controller reboot — it is RAM-only). This exists because an overheating camera stops recording and drops off the bus, which would otherwise clear the live bit at exactly the sample that explains the stop. Bit 1 is the live reading; bit 3 is the one to look at when diagnosing why a recording ended.

Note that overheating is a **late** signal. GoPro asserts it once the camera is already in thermal trouble, and exposes no numeric temperature over BLE at all, so this cannot drive prevention — only diagnosis.

Telemetry is populated for cameras on the BLE (Open GoPro) path, and for Hero 4-class cameras over the legacy gpControl HTTP API (see [`docs/design/gopro-http-status.md`](../../docs/design/gopro-http-status.md)). Hero 3-class and USB cameras leave the driver hook unimplemented and report all-unknown.

**A Hero 4's battery percentage moves in jumps of a third.** It has no battery-percentage status at all — all it reports is a 0-3 bar level, which byte 6 carries untouched. Byte 0 is filled in from that level (0/33/67/100), so one battery channel works across every camera generation, at the cost of a reading that steps rather than slides. A drop of 33 points in one sample is the quantisation, not a flat battery. A charging camera of this kind reports charging *instead of* a level, so there is nothing to derive and byte 0 reads **`101`** — one past the top of the camera's range, so "charging" can never be read as a battery level. Byte 0 keeps the `0xFF` sentinel for a camera that is genuinely saying nothing, which is now the only thing it means on the bus. See [`docs/design/gopro-http-status.md`](../../docs/design/gopro-http-status.md) §6.1-§6.2.

---

## NVS Persistence

Namespace `can_mgr`:

| Key | Type | Purpose |
|---|---|---|
| `tz_off` | `i8` | UTC offset in whole hours, clamped to IANA range `[−12, +14]` |
| `last_utc` | `u64` | Most recent best-estimate UTC (ms) for cross-boot continuity |
| `bitrate` | `u32` | CAN bitrate in bps (50k / 100k / 125k / 250k / 500k / 1M) |
| `ch_logging` | `u32` | Packed channel: bit 31 = IDE flag (0=std, 1=ext), bits 0–28 = id |
| `ch_utc` | `u32` | Same packing — GPS UTC RX channel |
| `ch_shut` | `u32` | Same packing — shutdown request RX channel |
| `ch_telbase` | `u32` | Same packing — camera telemetry TX **base**. A stored base that no longer leaves room for its block (e.g. after `CAMERA_MAX_SLOTS` grows) is rejected at boot with a warning and the default substituted |

All channel and bitrate keys apply on next boot; the running state is frozen for the boot session.

---

## Hardware

| Parameter | Value |
|-----------|-------|
| TX GPIO | 7 |
| RX GPIO | 6 |
| Default baud rate | 1 Mbps (configurable per "NVS Persistence" above) |
| TX queue depth | 8 frames |
| Termination | Hardware (120 Ω solder jumpers, enabled by default) |

---

## Threading Model

| Context | Role |
|---------|------|
| TWAI ISR (`on_rx_done`) | Reads frame via `twai_node_receive_from_isr()`, enqueues to `s_rx_queue` |
| `can_rx` task — priority 5, core 1 | Dequeues frames, dispatches handlers, fires callbacks |
| `esp_timer` (`can_tx`) | Builds and transmits the per-camera telemetry block at 1 Hz |
| `esp_timer` (`can_watchdog`) | One-shot 5 s; resets to `UNKNOWN` if no logging-command frame arrives |
| `esp_timer` (`can_utc_save`) | Periodic 5 min UTC save to NVS once the anchor is valid |
| `can_recov` task — priority 4, core 1 | Drains bus-state queue, calls `twai_node_recover()` on BUS_OFF entries |

`s_logging_state` is a `volatile` enum (single-word, aligned — atomic on Xtensa LX7). The UTC timestamp struct is multi-field and protected by a mutex.
