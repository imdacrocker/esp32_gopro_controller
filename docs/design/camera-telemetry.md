# Camera Telemetry over CAN Design

**Status:** Proposed
**Date:** 2026-12-03

Design for reading battery level, charging state, and SD-card space remaining
from BLE-control GoPro cameras, and broadcasting them on the CAN bus for
RaceCapture (or any other node) to log. Closes the "Live telemetry" open item
in [`camera-manager.md`](camera-manager.md) §24 and the `battery_pct,
storage_remaining_mb` placeholder at §9. Companion to
[`can-id-configuration.md`](can-id-configuration.md),
[`camera-manager.md`](camera-manager.md) §14, and
[`web-ui.md`](web-ui.md).

Originated as a user feature request: *"retrieve the charging status, the SD
space remaining, and the battery level, then add them to a CAN channel for
consumption by the RaceCapture or anything else on the bus."*

### Scope decisions from the requester

Three refinements to the original ask, which this revision reflects
throughout:

1. **Remaining capacity is reported as minutes, not gigabytes.** Status 35
   (`REMAINING_VIDEO_TIME`) replaces status 54 (`SD_CARD_REMAINING`). This
   also removes the only 8-byte big-endian decode in the change (§4.1).
2. **Charging is a plain yes/no.** Status 115 (`USB_CONNECTED`) is not polled
   and not reported — "is the cable in" is explicitly not wanted. Charging
   comes from status 2 alone (§4.4).
3. **The web UI camera cards ship in the same release** as the CAN frames —
   §10.1 is no longer optional.

---

## 1. Goals

- Report per-camera battery percentage, charging yes/no, SD-card health, and
  remaining recording time on the CAN bus, at the same 5 Hz cadence the
  existing camera-status frame uses.
- Cost **zero additional BLE traffic**. The data rides along on the
  `GetStatusValue` poll that already runs every 5 s per slot.
- Degrade cleanly and *visibly*. A camera that is disconnected, or whose
  firmware doesn't report a given status, must produce an unambiguous
  "unknown" on the wire — never a plausible-looking zero.
- Keep the new frames configurable the same way the existing four are
  (per-channel `(ide, id)`, persisted in NVS, apply-on-reboot).
- Add nothing to the non-BLE transports' burden: the RC-emulation and
  USB drivers must compile and run untouched.

### Non-goals (v1)

- **Non-BLE transports.** RC-emulation (Hero 4 and older, UDP) has no
  equivalent status query implemented, and the wired/USB variant doesn't
  call `can_manager_init()` at all ([`main.c:143`](../../apps/wired/main/main.c)).
  Both report "unknown" and are explicitly out of scope. See §13 for why the
  wired variant is nearly free to add later.
- **Raw SD space in bytes or gigabytes.** Status 54 (`SD_CARD_REMAINING`) is
  available and an earlier revision of this design carried it. Superseded by
  remaining minutes per the scope decision above; status 54 is no longer
  polled. Deferred to §13 if a consumer ever wants absolute capacity
  alongside time.
- **USB / external-power reporting.** Status 115 (`USB_CONNECTED`) is not
  polled. See §4.4 — the distinction between "cable present" and "actually
  charging" was explicitly declined.
- **Temperature / overheating.** Status 6 (`OVERHEATING`) and 85 (`COLD`) are
  trivially addable once the frame plumbing exists, but they're not what was
  asked for. Byte 7 of the health frame is deliberately left reserved for
  them.
- **Faster than 5 Hz, or faster polling.** The CAN frames go out on the
  existing 5 Hz timer; the underlying data refreshes every 5 s. A battery
  percentage that is up to 5 s stale is fine for the use case. Nothing here
  needs the camera polled harder.
- **Async status push (`0x53` / `0x93`).** See §4.4 for why this is rejected.
- **Per-channel enable/disable.** Inherited non-goal from
  [`can-id-configuration.md`](can-id-configuration.md) §1 — the two new
  channels are always-on, and a consumer that doesn't want them ignores them.
- **Alarm/threshold logic on the controller.** We report raw values. Deciding
  that 15% battery is a problem is RaceCapture's job.

---

## 2. Summary & locked decisions

| Topic | Decision |
|---|---|
| Transport | BLE-control GoPro models only (`gopro_model_uses_ble_control`) |
| Acquisition | Extra status IDs appended to the existing 5 s `GetStatusValue` (`0x13`) poll in [`status.c`](../../apps/wireless/components/gopro/open_gopro_ble/status.c) — no new request, no new timer |
| Status IDs polled | 2, 33, 35, 70 (plus existing 10) |
| Battery level source | Status 70 (`INTERNAL_BATTERY_PERCENTAGE`), 0–100 |
| Charging source | Status 2 (`INTERNAL_BATTERY_BARS`) `== 4`, and nothing else. There is no dedicated charging status; status 115 is deliberately not used (§4.4) |
| Remaining-time source | Status 35 (`REMAINING_VIDEO_TIME`), 4-byte big-endian, seconds |
| SD health source | Status 33 (`PRIMARY_STORAGE`) enum |
| New CAN channels | Two: `cam_health` (default `0x604` std), `cam_rec_time` (default `0x605` std) |
| TX rate | 5 Hz, same `tx_timer_cb` as `cam_status` — three frames per tick |
| Frame layout style | Field-major: one field across all 4 slots per frame, matching the existing `cam_status` convention |
| Multi-byte CAN fields | **Little-endian**, matching the existing `gps_utc` frame |
| Unknown sentinels | `0xFF` (battery %), `0xFFFF` (minutes), nibble `0` (SD state), bit clear (charging) |
| Remaining-time units | uint16 **whole minutes** (1 min resolution, ~45 day range) |
| Driver surface | New **nullable** `get_telemetry` entry on `camera_driver_t`; `NULL` → cam_core synthesises all-unknown |
| Concurrency | Per-field `_Atomic` scalars on the slot context. **No new mutex** |
| Config surface | Same `/api/settings/can` endpoint and modal; both loops are already generic over `CAN_CH_COUNT` |
| Apply timing | On reboot, inherited from the existing channel model |
| Shutdown behaviour | Both new frames go silent at `SHUTDOWN_STATE_COMPLETE`, exactly like `cam_status` |
| Web UI | Camera-card battery/time display ships in the same release (§10.1) |

---

## 3. Architecture overview

```
  GoPro (BLE)
      │  GP-0076 query_write:  [0x05, 0x13, 0x0A, 0x02, 0x21, 0x23, 0x46]
      │  GP-0077 query_resp:   [0x13, 0x00, (id,len,value)*]
      ▼
┌──────────────────────────────────────────────┐
│ open_gopro_ble/status.c                      │
│   on_status_poll_timer  (5 s, per slot)      │  ← widened request only
│   gopro_status_handle_response               │  ← new TLV branches
└──────────────────┬───────────────────────────┘
                   │ writes per-field atomics
                   ▼
┌──────────────────────────────────────────────┐
│ gopro_ble_ctx_t  (open_gopro_ble_internal.h) │
│   cached_status           (existing)         │
│   tele_batt_pct   _Atomic uint8_t            │
│   tele_charging   _Atomic bool               │
│   tele_sd_state   _Atomic uint8_t            │
│   tele_rec_min    _Atomic uint16_t           │
└──────────────────┬───────────────────────────┘
                   │ driver.c  drv_get_telemetry()
                   ▼
┌──────────────────────────────────────────────┐
│ cam_core                                     │
│   camera_driver_t.get_telemetry  (nullable)  │
│   cam_core_get_telemetry(idx, out)           │  ← NULL driver entry or
└──────────────────┬───────────────────────────┘     not-ready → all-unknown
                   │
                   ▼
┌──────────────────────────────────────────────┐
│ can_manager  tx_timer_cb  (5 Hz)             │
│   frame 1: cam_status    (existing, 0x601)   │
│   frame 2: cam_health    (new,      0x604)   │
│   frame 3: cam_rec_time  (new,      0x605)   │
│   packing via telemetry_pack.c (pure logic)  │
└──────────────────┬───────────────────────────┘
                   ▼
              TWAI → RaceCapture
```

Two properties worth calling out:

- **The BLE layer does the scaling, not the CAN layer.** `status.c` converts
  the camera's 4-byte big-endian seconds figure into the whole-minute uint16
  the wire carries, so the value stored on the context is already CAN-ready.
  This keeps the byte-order handling in one place and makes the cached fields
  small enough to be individually atomic (§7.3).
- **`cam_core` never learns what a GoPro status ID is.** It passes a
  transport-neutral `camera_telemetry_t` through, exactly as it does for
  `camera_recording_status_t` today.

---

## 4. Camera-side data source

Status IDs and widths below are taken from GoPro's own auto-generated
`statuses.py` / `ble_statuses.py` in [`gopro/OpenGoPro`](https://github.com/gopro/OpenGoPro)
(`demos/python/sdk_wireless_camera_control/open_gopro/models/constants/statuses.py`).
The published spec site's status page currently 404s, so the generated SDK
source is the authoritative reference for this work.

### 4.1 Statuses polled

| ID | Hex | Name | Width | Meaning |
|---|---|---|---|---|
| 2 | `0x02` | `INTERNAL_BATTERY_BARS` | 1 B | 0–3 bars, **4 = CHARGING**. Read *only* for the charging bit (§4.4) |
| 33 | `0x21` | `PRIMARY_STORAGE` | 1 B | SD health enum, see §4.3 |
| 35 | `0x23` | `REMAINING_VIDEO_TIME` | 4 B BE | seconds of video recordable at current settings |
| 70 | `0x46` | `INTERNAL_BATTERY_PERCENTAGE` | 1 B | 0–100 |
| 10 | `0x0A` | `ENCODING` | 1 B | *existing* — recording flag |

Four added IDs, down from six in the previous revision. Statuses 1
(`BATTERY_PRESENT`), 54 (`SD_CARD_REMAINING`) and 115 (`USB_CONNECTED`) were
all dropped by the scope decisions — see §1.

Multi-byte status values are **big-endian** on the BLE wire. Status 35 is
`Int32ub`, so it needs a four-byte big-endian assemble rather than a byte
copy, but that is routine — the project already decodes a big-endian `uint32`
model number out of the `GetHardwareInfo` response. Dropping status 54 removed
the only `Int64ub` field and with it the one genuinely awkward decode in this
change.

Each entry in the response carries its own length byte, so the parser never
needs to hardcode a width; the table above is for sanity-checking, and the
parser should accept any `len` the camera reports and reject entries whose
length it can't interpret.

### 4.2 What "remaining minutes" actually measures

Status 35 is the camera's own estimate of recordable time **at the currently
active preset**. It is not a pure function of free space: switching a camera
from 1080p30 to 5.3K60 can cut the reported figure by a factor of six with no
change whatsoever to the SD card.

This is a feature for the intended use — a driver wants to know "how long can
this camera still record", which is exactly what status 35 answers and what
gigabytes-free does not. But it has two consequences worth stating plainly,
because they will otherwise look like bugs:

- **The value can jump sharply without the card changing.** Any preset or
  resolution change on the camera moves it. A log trace showing remaining
  time stepping from 180 to 30 between two samples is most likely a mode
  change, not a fault.
- **It is not comparable between cameras** unless they are on identical
  presets. Four cameras on one card size can legitimately report four
  different remaining times.

If absolute capacity is ever wanted alongside time, status 54 is still there
— see §13.

### 4.3 `PRIMARY_STORAGE` (33) enum

| Camera value | Meaning |
|---|---|
| −1 | Unknown |
| 0 | OK |
| 1 | SD card full |
| 2 | SD card removed |
| 3 | SD card format error |
| 4 | SD card busy |
| 8 | SD card swapped |

Note the signed −1. On the wire this arrives as `0xFF` in a 1-byte entry;
the parser must map it to our own "unknown" rather than to state 255.

### 4.4 Charging detection

**There is no dedicated "camera is charging" status in Open GoPro.** The
charging bit is derived from a single source:

```
charging = (status_2 == 4)      /* InternalBatteryBars.CHARGING */
```

`INTERNAL_BATTERY_BARS` is the camera's own charging indicator, and value 4 is
the camera telling us it is charging. Note that when it reads 4 you lose the
bars *level* — which is exactly why the level comes from status 70 and the two
are kept as independent reads. Status 70 is unaffected by charging state.

Status 115 (`USB_CONNECTED`) is **not polled**. An earlier revision ORed it
into the charging bit to mean "externally powered and/or charging"; the
requester asked for a plain yes/no on charging and explicitly did not want to
know whether a cable is plugged in. Dropping it is the honest reading: a
camera that is plugged in and already at 100% is *not* charging, and ORing
115 in would have reported that it was.

One behaviour to expect on the bench as a result: a camera on permanent
vehicle power will show `charging = 1` while it tops up and then drop to
`charging = 0` once full, while still plugged in. That is correct, not a
dropout — the battery percentage sitting at ~100 is the corroborating signal.
This is the most likely thing to be misread as a bug during bring-up, so it
belongs in the `can_manager` README next to the frame layout, not just here.

### 4.5 Why polling, not `0x53` register-for-updates

`QueryCmdId.REG_STATUS_VAL_UPDATE` (`0x53`) with pushes on `0x93` would give
lower latency. Rejected because:

- `0x53` registers for **all** statuses, not a chosen subset. The camera then
  pushes on every status change — preset switches, zoom, hilight counts — all
  of which we'd have to parse and discard.
- The CAN frames go out at 5 Hz regardless. Sub-second freshness on a battery
  percentage buys nothing and costs continuous BLE airtime, which is the
  scarce resource with four cameras plus a SoftAP on one radio.
- The existing poll is already proven on hardware across the supported model
  range. Widening its request is a strictly smaller change than adding a
  second response path.

### 4.6 Model coverage — unverified

Open GoPro documents these statuses as Hero9+. Statuses are historically more
permissive than settings on older firmware, and the project already relies on
that for `WIRELESS_BAND` (see the comment at
[`open_gopro_ble_spec.h`](../../apps/wireless/components/gopro/open_gopro_ble/include/open_gopro_ble_spec.h)
on status 76). The behaviour when a camera doesn't support an ID is benign:
**the camera returns `status=0x00` and simply omits that entry from the
response.** The parser already walks only the entries present, so an
unsupported ID leaves the cached field at its initial "unknown".

Consequence for the implementation: there is nothing to gate on model, and no
capability predicate to add to `gopro_model.h`. Consequence for the
**release**: the legacy-BLE generations (Hero5–8, see `camera-manager.md`
§5.3–5.4) may report some or none of these, and that can only be settled on
hardware. See §11.3.

---

## 5. Data model

### 5.1 `camera_telemetry_t`

Lives in [`camera_types.h`](../../components/cam_core/include/camera_types.h)
alongside `camera_recording_status_t`, so it stays free of ESP-IDF headers and
can be used by host-side tests (`camera-manager.md` §23.2).

```c
/* ---- Per-camera telemetry (camera-telemetry.md §5) ---- */

#define CAMERA_BATT_PCT_UNKNOWN  0xFFu
#define CAMERA_REC_MIN_UNKNOWN   0xFFFFu
#define CAMERA_REC_MIN_MAX       0xFFFEu   /* clamp; 0xFFFF reserved */

typedef enum {
    CAMERA_SD_UNKNOWN      = 0,
    CAMERA_SD_OK           = 1,
    CAMERA_SD_FULL         = 2,
    CAMERA_SD_REMOVED      = 3,
    CAMERA_SD_FORMAT_ERROR = 4,
    CAMERA_SD_BUSY         = 5,
    CAMERA_SD_SWAPPED      = 6,
} camera_sd_state_t;

typedef struct {
    /* 0-100, or CAMERA_BATT_PCT_UNKNOWN.  Status 70. */
    uint8_t           batt_pct;
    /* Camera reports bars == CHARGING (status 2 == 4).  See §4.4 — this is
     * "the camera says it is charging", not "a cable is attached". */
    bool              charging;
    /* Status 33, renumbered.  See §4.3. */
    camera_sd_state_t sd_state;
    /* Recordable minutes at the camera's current preset, or
     * CAMERA_REC_MIN_UNKNOWN.  Derived from status 35 (seconds).
     * NOT a measure of free space — see §4.2. */
    uint16_t          rec_min_remaining;
} camera_telemetry_t;
```

Four fields, down from six. `batt_present` and `usb_connected` are gone with
statuses 1 and 115.

The `rec_min_remaining` comment earns its length: the single most likely
misuse of this struct is treating it as free space, and the field name alone
doesn't prevent that.

`camera_sd_state_t` deliberately renumbers GoPro's enum rather than passing it
through, for two reasons: it gives us a `0 == unknown` that GoPro's `-1`
cannot provide, and it keeps the values dense so they fit a nibble on the wire
(§6.1).

### 5.2 Unknown is a first-class value

Every field has an explicit unknown encoding, and the default-constructed
struct *is* all-unknown:

```c
static const camera_telemetry_t k_telemetry_unknown = {
    .batt_pct          = CAMERA_BATT_PCT_UNKNOWN,
    .charging          = false,
    .sd_state          = CAMERA_SD_UNKNOWN,
    .rec_min_remaining = CAMERA_REC_MIN_UNKNOWN,
};
```

This matters more than it looks. Without it, a camera that drops off the bus
mid-session reports "0% battery, 0 minutes left, SD OK" — which on a dash
reads as a genuine emergency. The sentinels let RaceCapture mask the channel
instead. `batt_pct` of `0xFF` is unambiguous because the camera's own range
is 0–100.

Note that `charging` has no unknown state — a bool can't carry one, and it
doesn't need to. When the camera is unreachable `batt_pct` is already `0xFF`,
which is the signal a consumer gates on; a stray `charging = 0` beside it
carries no additional claim. Spending a third state on it would mean a
two-bit-per-camera field on the wire for no practical gain.

### 5.3 Scaling `REMAINING_VIDEO_TIME`

```
rec_min_remaining = clamp(camera_seconds / 60, 0, 0xFFFE)
```

- uint16 whole minutes gives a 0–65534 min (~45 day) range at 1 minute
  resolution. Far more headroom than any real card and preset combination
  needs, and 1 minute is the right granularity for a dash readout.
- Integer division truncates, so 119 s reports 1 minute. Truncating is the
  correct direction for a "how much is left" figure — it never overstates.
- Clamp to `0xFFFE`, not `0xFFFF`, so an implausibly large figure can never
  be mistaken for "unknown".
- A camera reporting under 60 s left reports 0 minutes, which is correct and
  distinct from unknown. Pair it with `sd_state` for the reason why.

---

## 6. CAN frame layout

Two new TX channels, both DLC 8, both at 5 Hz from the existing
`tx_timer_cb`.

The layout is **field-major** — one field spread across all four slots per
frame, rather than one frame per camera. This matches the established
`cam_status` convention (`bytes 0–3 = state for cam 1–4`), keeps all four
cameras at the full 5 Hz without multiplexing, and costs two channel IDs
instead of four. A consumer maps each camera's channel by a fixed byte offset,
which is the simplest case for RaceCapture's CAN mapping.

Throughout, **cam *N*** means slot *N* in the 1-based numbering the API and UI
use; byte *N*−1 in the frame.

### 6.1 `CAN_CH_CAM_HEALTH` — default `0x604` std, DLC 8

| Byte | Field | Encoding |
|---|---|---|
| 0 | Battery % cam 1 | 0–100, `0xFF` = unknown |
| 1 | Battery % cam 2 | " |
| 2 | Battery % cam 3 | " |
| 3 | Battery % cam 4 | " |
| 4 | Charging bitmask | bit *N* set = cam *N*+1 is charging |
| 5 | SD state, cams 1–2 | low nibble = cam 1, high nibble = cam 2 |
| 6 | SD state, cams 3–4 | low nibble = cam 3, high nibble = cam 4 |
| 7 | Reserved | zero — held for temperature flags (§1 non-goals, §13) |

Bits 4–7 of byte 4 are reserved-zero (`CAMERA_MAX_SLOTS` is 4).

Nibble values in bytes 5–6 are `camera_sd_state_t` (§5.1) — `0` = unknown,
`1` = OK, `2` = full, `3` = removed, `4` = format error, `5` = busy,
`6` = swapped. A nibble holds the enum exactly, which is why §5.1 keeps it
dense.

**Byte 4 is a plain "the camera says it is charging" bit** per §4.4 — one bit
per camera, no USB-cable signal folded in. The previous revision's
battery-present bitmask is gone, which is what freed byte 7 for the reserved
slot.

### 6.2 `CAN_CH_CAM_REC_TIME` — default `0x605` std, DLC 8

| Bytes | Field | Encoding |
|---|---|---|
| 0–1 | Minutes remaining, cam 1 | uint16 **little-endian**, whole minutes, `0xFFFF` = unknown |
| 2–3 | Minutes remaining, cam 2 | " |
| 4–5 | Minutes remaining, cam 3 | " |
| 6–7 | Minutes remaining, cam 4 | " |

Recordable time at each camera's **current preset** — see §4.2 for why this
is not a free-space measurement and why two cameras with identical cards can
legitimately disagree.

### 6.3 Byte order

Little-endian for the uint16s. Two reasons: it matches the existing
`gps_utc` frame, which is already documented as "64-bit little-endian Unix
epoch" in [`can_manager/README.md`](../../components/can_manager/README.md),
and it is RaceCapture's default for multi-byte CAN channel mapping. Mixing
endianness across this device's own frames would be the worse outcome.

This must be stated explicitly in the `can_manager` README protocol table —
it is the single most likely thing for an integrator to get wrong, and a
byte-swapped minutes value (`0x2C 0x01` → 300 min vs. 11265 min) is
plausible enough to go unnoticed for a while.

### 6.4 Bus load

Three frames per 200 ms tick instead of one. At the default 1 Mbps a standard
8-byte frame is roughly 110 µs on the wire, so this takes the controller's
periodic TX from ~0.06% to ~0.17% bus utilisation. The existing TX queue depth
of 8 absorbs three frames per tick with large margin. At the slowest
supported bitrate (50 kbps) three frames are ~6.6 ms per 200 ms tick, ~3.3%
— still comfortable.

---

## 7. BLE acquisition

### 7.1 The widened request

[`status.c`](../../apps/wireless/components/gopro/open_gopro_ble/status.c)
currently sends a fixed 3-byte packet. It becomes:

```c
/*
 * GetStatusValue request (7 bytes):
 *   [0] 0x06   GPBS header (general, len = 6)
 *   [1] 0x13   cmd_id = GetStatusValue
 *   [2] 0x0A   Encoding                     (recording flag)
 *   [3] 0x02   InternalBatteryBars          (== 4 means charging)
 *   [4] 0x21   PrimaryStorage               (SD health enum)
 *   [5] 0x23   RemainingVideoTime           (4-byte BE, seconds)
 *   [6] 0x46   InternalBatteryPercentage
 */
static const uint8_t k_get_status_pkt[7] = { ... };
```

`GetStatusValue` accepts an arbitrary list of status IDs in one request, so
this stays a single write and a single response — **no change to request rate
or round-trip count**. The general GPBS start-packet header carries lengths up
to 31, so the request remains a one-packet write with room to spare.

The *response* grows from ~5 bytes to 17:

```
[0x13][0x00]
[0x0A][0x01][enc]
[0x02][0x01][bars]
[0x21][0x01][storage]
[0x23][0x04][4 bytes BE seconds]
[0x46][0x01][pct]
```

17 bytes plus a 1-byte GPBS general header is 18, which fits inside the
20-byte payload of even an unnegotiated 23-byte ATT MTU. So in the common
case this stays a **single unfragmented notification** — the previous
revision's 27-byte response would have fragmented. Not something to rely on
(a camera is free to answer across packets, and may add entries), but it
means the fragmentation path is now an edge case rather than the norm.

Fragmentation needs no work either way:
[`query.c`](../../apps/wireless/components/gopro/open_gopro_ble/query.c)
already reassembles all three start-header forms and sequences continuations
per slot *and* per channel. `GPBS_MAX_RESPONSE_LEN` (512) is untouched by
this, by well over an order of magnitude.

### 7.2 Parsing

`gopro_status_handle_response()` is already a generic
`[id][len][value]` walker with a bounds check per entry. The change is
additional `else if` arms. Three of them need care:

- **ID 35** — read `len` (expect 4), decode big-endian into a `uint32_t`,
  divide by 60 and clamp per §5.3. Accept a shorter `len` by decoding the
  bytes present as a big-endian integer of that width rather than rejecting;
  firmware variation here is cheap to absorb.
- **ID 33** — map the camera enum to `camera_sd_state_t`, mapping both `0xFF`
  (signed −1) and any unrecognised value to `CAMERA_SD_UNKNOWN`.
- **ID 2** — read *only* to derive `charging` (`== 4`). Do not use it as a
  battery level; status 70 is the level. A reviewer seeing status 2 parsed
  without its 0–3 range being stored should read that as intentional.

The walker's existing `if (pos + len > body_len) break;` guard covers the new
entries without modification.

### 7.3 Concurrency

`ctx->cached_status` is currently lock-free on the stated grounds that a
single aligned enum write is atomic on Xtensa LX7, and it is written by the
NimBLE host task while read by the cam_core mismatch poll and the CAN TX
timer. **A multi-field telemetry struct does not inherit that property** — a
reader could see a new battery percentage alongside a stale SD figure, or a
torn 16-bit storage value.

Resolution: store the fields as **separate `_Atomic` scalars on the context**,
not as a struct.

```c
/* Telemetry cache — written by the status-response handler on the NimBLE
 * host task, read by drv_get_telemetry from the CAN TX timer.  Each field
 * is independently atomic; there is deliberately no cross-field invariant,
 * so a reader that observes a new battery % beside a 5-s-old remaining-time
 * figure is correct, not torn.  See camera-telemetry.md §7.3. */
_Atomic uint8_t  tele_batt_pct;   /* 0-100 or CAMERA_BATT_PCT_UNKNOWN */
_Atomic bool     tele_charging;   /* status 2 == 4 */
_Atomic uint8_t  tele_sd_state;   /* camera_sd_state_t */
_Atomic uint16_t tele_rec_min;    /* minutes or CAMERA_REC_MIN_UNKNOWN */
```

This is the right trade because **there is no cross-field invariant to
protect**. Battery percentage and remaining time are independent measurements
that happen to arrive in the same packet; no consumer derives anything from
their mutual consistency. Per-field atomicity is therefore sufficient, and it
avoids the alternative — taking a lock inside `drv_get_telemetry`, which
`cam_core` invokes *while holding its own lock*, in a path the vtable contract
requires to be non-blocking
([`cam_core.h`](../../components/cam_core/include/cam_core.h), "Drivers'
vtable methods are invoked with the cam_core lock held — they must be
non-blocking").

Dropping `usb_connected` simplifies this further than the previous revision:
with charging reduced to one bit there is no flags byte to pack, and
`tele_charging` is a plain `_Atomic bool`.

Initialise all four to their unknown sentinels. The context is zeroed at
allocation, so `tele_batt_pct` and `tele_rec_min` need explicit
initialisation at slot setup — zero means "0%" and "0 minutes left", which is
precisely the misread §5.2 exists to prevent. **This is the easiest bug to
introduce in the whole change.** `tele_charging` and `tele_sd_state` are
correct at zero (`false`, `CAMERA_SD_UNKNOWN`), which makes the two that
aren't easier to overlook, not harder.

### 7.4 Interaction with the one-shot band query

[`status.c`](../../apps/wireless/components/gopro/open_gopro_ble/status.c)
carries a load-bearing comment that its band-query globals have no slot
dimension because `pair_complete.c` is the only caller and is single-flighted.
**This change does not disturb that.** We add no new blocking query and no new
caller — only extra IDs on the existing periodic request. `band_bridge_signal`
fires only on `id == 0x4C`, which the periodic poll never requests, so the two
paths remain disjoint. The constraint documented there still applies to any
*future* blocking query.

---

## 8. cam_core surface

### 8.1 Vtable entry

New **nullable** entry on `camera_driver_t`:

```c
/*
 * Nullable — non-blocking cache read of per-camera telemetry (battery,
 * charging, SD state, recordable minutes).  Same contract as
 * get_recording_status: invoked under the cam_core lock, must not block.
 * Drivers with no telemetry source (RC-emulation, USB) leave this NULL and
 * cam_core reports all-unknown.
 * See docs/design/camera-telemetry.md.
 */
void (*get_telemetry)(void *ctx, camera_telemetry_t *out);
```

Nullable rather than required is what keeps this change off the RC-emulation
and USB drivers entirely — they are not edited at all.

### 8.2 Accessor

```c
/*
 * Snapshot a slot's telemetry.  Always writes *out: an unregistered slot, a
 * slot that isn't ready, a slot with no driver, or a driver that doesn't
 * implement get_telemetry all yield all-unknown (see §5.2).  Safe from any
 * task.  Mirrors cam_core_get_can_state.
 */
void cam_core_get_telemetry(int idx, camera_telemetry_t *out);
```

Implementation mirrors `cam_core_get_can_state`
([`cam_core.c:395`](../../components/cam_core/cam_core.c)) — `valid_idx`,
`lock()`, read, `unlock()`.

Gate on `sl->ready` exactly as `cam_core_get_can_state` does. A camera that is
registered but not ready reports all-unknown rather than its last-known
values, which keeps the health frame consistent with the status frame: a slot
showing `CAMERA_CAN_STATE_DISCONNECTED` on `0x601` must not show a confident
battery percentage on `0x604`.

**Known pre-existing hazard, deliberately matched not fixed:**
`cam_core_get_can_state` carries `REVIEW[cam_core:C1]`, flagging that it
snapshots the driver pointer, unlocks, then calls — a TOCTOU against a
concurrent teardown. `cam_core_get_telemetry` should call *under* the lock
(which the vtable's non-blocking contract permits) rather than replicate the
flagged pattern. Noted here so review doesn't read the asymmetry as an
oversight; fixing C1 itself stays out of scope.

### 8.3 Packing

A new pure-logic file, `components/cam_core/telemetry_pack.c`, with no
ESP-IDF headers, declared in `camera_types.h`:

```c
/*
 * Pack per-slot telemetry into the two 8-byte CAN payloads defined in
 * camera-telemetry.md §6.  `tele` holds CAMERA_MAX_SLOTS entries; absent
 * slots pass all-unknown.  No side effects, no platform dependencies (§23.2).
 */
void telemetry_pack_health(const camera_telemetry_t *tele, uint8_t out[8]);
void telemetry_pack_rec_time(const camera_telemetry_t *tele, uint8_t out[8]);
```

Splitting these out is what makes the wire format host-testable (§11.1), and
follows the precedent of `mismatch.c` and `reorder_validate.c`.

---

## 9. can_manager changes

### 9.1 Channel enum

```c
typedef enum {
    CAN_CH_LOGGING_CMD = 0,
    CAN_CH_CAM_STATUS,
    CAN_CH_GPS_UTC,
    CAN_CH_SHUTDOWN_REQ,
    CAN_CH_CAM_HEALTH,     /* new */
    CAN_CH_CAM_REC_TIME,   /* new */
    CAN_CH_COUNT,
} can_channel_id_t;
```

Appended, not inserted, so the existing NVS keys and the packed-`u32` format
are untouched and no migration is needed. The two new keys are simply absent
on an upgraded device and fall back to defaults through the existing
`ESP_ERR_NVS_NOT_FOUND` path.

| Addition | Location |
|---|---|
| `CHANNEL_DEFAULTS` entries `0x604`, `0x605` std | [`can_manager.c:139`](../../components/can_manager/can_manager.c) |
| `NVS_KEY_CH_HEALTH` `"ch_health"`, `NVS_KEY_CH_RECTIME` `"ch_rectime"` | `can_manager.c` NVS key block |
| `CHANNEL_NVS_KEYS` entries | [`can_manager.c:146`](../../components/can_manager/can_manager.c) |
| `RX_DISPATCH` entries — **`NULL`**, both are TX-only | [`can_manager.c:445`](../../components/can_manager/can_manager.c) |
| `CHANNEL_JSON_KEYS` `"cam_health"`, `"cam_rec_time"` | [`api_settings.c:126`](../../components/http_server_core/api_settings.c) |

Both NVS keys are within the 15-character NVS limit.

The RX dispatch table already carries a `NULL` for the TX-only `cam_status`
slot and the lookup loop already tolerates it, so TX-only channels need no new
handling. Everything else in `api_settings.c` — merge, range validation,
collision detection, reset-to-defaults — is already written as a loop over
`CAN_CH_COUNT` and picks the new channels up for free. The collision check in
particular now covers six channels with no code change.

### 9.2 TX timer

`tx_timer_cb` ([`can_manager.c:486`](../../components/can_manager/can_manager.c))
gains two frames after the existing one. Factor the repeated frame-build and
transmit into a small local helper rather than triplicating it:

```c
static void tx_one(can_channel_id_t ch, const uint8_t *data, uint8_t dlc);
```

Both existing guards must cover all three frames:

- `if (!s_can_tx_enabled) return;` — the bus-off gate.
- `if (shutdown_manager_get_state() == SHUTDOWN_STATE_COMPLETE) return;` —
  [`shutdown.md`](shutdown.md) §6.3 makes CAN silence the shutdown indicator.
  Both new frames must go silent with `cam_status`, or a RaceCapture watching
  `0x604` would see the controller as alive after shutdown.

Since both guards are at the top of the callback and precede all three
transmits, this falls out naturally — but it is worth an explicit review check,
because a `return` placed between frames would silently break the shutdown
contract.

The telemetry snapshot loop sits beside the existing status loop:

```c
camera_telemetry_t tele[CAMERA_MAX_SLOTS];
for (int i = 0; i < CAMERA_MAX_SLOTS; i++) {
    data[i] = (uint8_t)cam_core_get_can_state(i);
    cam_core_get_telemetry(i, &tele[i]);
}
```

This takes the cam_core lock twice per slot per tick — eight acquisitions per
tick, 40 per second. That is not worth optimising into a combined accessor:
the lock is uncontended in steady state, it is recursive, and the existing
code already pays it per slot for `cam_core_get_can_state`.

---

## 10. Web UI

Purely additive, following §7 of
[`can-id-configuration.md`](can-id-configuration.md).

- **`index.html`** — two more `.settings-row.can-channel-row` blocks in the
  CAN-BUS modal, `data-channel="cam_health"` and `data-channel="cam_rec_time"`,
  labelled **Camera Health (TX)** and **Camera Record Time (TX)**. Copy the
  existing rows verbatim; the markup is uniform.
- **`app.js`** — append `'cam_health'`, `'cam_rec_time'` to `CAN_CHANNEL_KEYS`
  ([`app.js:188`](../../apps/wireless/web_ui/app.js)) and add their defaults to
  the fallback map ([`app.js:368`](../../apps/wireless/web_ui/app.js)).

Everything else — per-field blur POST, live collision check, reset-to-defaults,
the reboot hint — iterates `CAN_CHANNEL_KEYS` and needs no change.

The modal grows to six channel rows plus the baud-rate row. Worth a look on a
phone in portrait, since this is a SoftAP device operated from a handset at
the trackside; if it overflows, the fix is a scroll container on the modal
body, not a layout redesign.

### 10.1 Camera cards — ships in the same release

`camera_slot_info_t` has carried a `/* Future additions: battery_pct,
storage_remaining_mb, ... */` placeholder since the original design. This
change fills it in:

- Add `camera_telemetry_t telemetry;` to `camera_slot_info_t`
  ([`camera_manager.h`](../../apps/wireless/components/camera_manager_wireless/include/camera_manager.h)),
  replacing the placeholder comment. **In-RAM only — not persisted**, so
  `CAMERA_NV_SCHEMA_VERSION` is untouched and no flash erase or re-pair is
  needed on upgrade.
- Populate it in `camera_manager_get_slot_info` via `cam_core_get_telemetry`.
- Emit it in `/api/paired-cameras`
  ([`api_cameras.c:203`](../../apps/wireless/components/http_server_wireless/api_cameras.c)).
  Note the handler builds JSON with a bounded `snprintf` into a fixed
  `BUF_SIZE` buffer and **breaks out of the loop on truncation** — four more
  fields per camera across four cameras is a meaningful addition to the
  worst-case row. Re-check the budget against four configured cameras with
  32-character names, and raise `BUF_SIZE` if it's close.
- Render on each camera card.

JSON shape, chosen so absent data is `null` rather than a sentinel the
frontend has to know about:

```json
"telemetry": {
  "battery_pct": 87,          // null when unknown
  "charging": false,
  "sd_state": "ok",           // unknown|ok|full|removed|format_error|busy|swapped
  "minutes_remaining": 142    // null when unknown
}
```

Translating `0xFF` / `0xFFFF` to `null` at the API boundary keeps the
sentinel convention where it belongs — on the CAN wire, where a null isn't
expressible — instead of leaking it into the UI.

Card display: a battery pill (percentage, with a charging indicator when
`charging` is true) and a remaining-time line formatted as `2h 22m` rather
than raw minutes. When `sd_state` is anything other than `ok`, show that
instead of the time — "SD card full" is the useful message, and "0m left"
beside it is noise.

**This is the only part of the change an operator can verify without a CAN
analyser**, which makes it disproportionately valuable during bring-up
(§11.3) — it is how the §4.6 model-coverage question gets answered in the
field rather than on the bench.

---

## 11. Implementation plan

Smallest viable slices, in order. Each is one PR-sized change.

### 11.1 cam_core — types and packer

- `camera_telemetry_t`, `camera_sd_state_t`, sentinels, and the two
  `telemetry_pack_*` declarations in `camera_types.h`.
- `components/cam_core/telemetry_pack.c` implementing them.
- Host test `tests/host/test_telemetry_pack.c` + `add_host_test` entry.

Pure addition, no behaviour change, no caller yet. Lands with its own tests
green.

Test cases: all-unknown in → `0xFF`/`0xFFFF` sentinels and a zero charging
bitmask out; one camera at each of 0%, 100%, and charging; the charging
bitmask with a non-contiguous set (cams 1 and 3 only — catches bit-order
mistakes); the nibble packing for all four slots simultaneously with distinct
`camera_sd_state_t` values (catches nibble-order mistakes, the likeliest
packing bug); little-endian byte order on a value with distinct bytes such as
300 → `0x2C 0x01`; the `0xFFFE` clamp; byte 7 of the health frame is zero;
and a slot gap (slot 2 unknown, slots 1/3/4 populated).

Worth a test of its own: **unknown must not be confused with zero**. Assert
that a 0%-battery camera packs `0x00` while an unknown one packs `0xFF`, and
that 0 minutes packs `0x0000` while unknown packs `0xFFFF`. That's the §5.2
contract, and it's the one a careless refactor breaks silently.

### 11.2 cam_core — vtable entry and accessor

- Nullable `get_telemetry` on `camera_driver_t`.
- `cam_core_get_telemetry()` per §8.2, calling under the lock.

Still no behaviour change — no driver implements the entry, so every slot
reports all-unknown.

### 11.3 open_gopro_ble — acquisition

- Status-ID defines in `open_gopro_ble_spec.h`, documented in the same style
  as the existing `GOPRO_STATUS_ID_WIRELESS_BAND` block, including the
  big-endian note on 54 and the "no dedicated charging status" note on 2.
- `_Atomic` cache fields on `gopro_ble_ctx_t`, **initialised to the unknown
  sentinels** at context creation in `driver.c` (§7.3).
- Widened `k_get_status_pkt` and the new TLV arms in `status.c`.
- `drv_get_telemetry` + the vtable entry in `driver.c`.

First slice with observable behaviour. Verify at this point with
`ESP_LOGI`-on-change in the response handler (mirroring the existing
`"recording → ACTIVE"` log) against each camera generation on the bench
**before** the CAN frames exist — this is where the §4.6 model-coverage
question gets answered, and it is much easier to read a log line than to
bisect a CAN frame.

Two things to confirm specifically on the bench here, both from §4.4:
that a plugged-in camera reports status 2 == 4 while charging, and that it
stops doing so once full. If a given generation never reports 4, charging is
simply unavailable on it, and that needs recording in §4.6 rather than
worked around.

### 11.4 can_manager — two new channels

- Enum, defaults, NVS keys, `NULL` RX dispatch entries.
- `CHANNEL_JSON_KEYS` entries in `api_settings.c`.
- `tx_timer_cb` builds and sends the two new frames via `tx_one`.
- `can_manager/README.md` protocol table: both frames, full byte layouts,
  the little-endian statement, the sentinel values, and the new NVS keys.
  Also the two integrator-facing caveats that will otherwise read as bugs —
  that `charging` drops to 0 once a plugged-in camera is full (§4.4), and
  that remaining minutes tracks the active preset rather than free space
  (§4.2).

### 11.5 web_ui — two new rows

Per §10.

### 11.6 Camera cards

Per §10.1. Ships in this release — not optional.

### 11.7 Docs

- This document's status → Implemented, with a "what shipped vs. what's in
  §11" note if anything deviated, following the precedent at the top of
  [`can-id-configuration.md`](can-id-configuration.md).
- `camera-manager.md` §24: strike the "Live telemetry" open item, point at
  this doc. §9: replace the `/* Future additions */` comment and document the
  new `telemetry` field on `camera_slot_info_t`.
- `http-api.md`: the new `telemetry` object on `/api/paired-cameras`.
- `CHANGELOG.md` under `[Unreleased] / Added`.
- `can-id-configuration.md` §2: the channel count is no longer four. A short
  note pointing here is enough — don't rewrite that document.

---

## 12. Edge cases

| Case | Behaviour |
|---|---|
| Upgraded device, no NVS keys for the new channels | Fall back to `0x604`/`0x605` through the existing not-found path. No migration, no re-pair, no flash erase. |
| Camera firmware omits a requested status ID | Entry absent from the response; cached field stays at its unknown sentinel; that field reads `0xFF`/`0xFFFF`/nibble `0` on the wire. Other fields in the same response are unaffected. |
| Camera disconnects mid-session | `sl->ready` goes false, `cam_core_get_telemetry` returns all-unknown, frames show sentinels. Consistent with `0x601` reporting `DISCONNECTED`. |
| Slot never configured | All-unknown, same as a disconnected slot. `0x601` already reports `UNDEFINED` for the distinction. |
| Camera reports `PRIMARY_STORAGE` = −1 (`0xFF`) | Maps to `CAMERA_SD_UNKNOWN` (nibble 0), not to 15. |
| Camera reports an unrecognised `PRIMARY_STORAGE` value | Maps to `CAMERA_SD_UNKNOWN`. Log once at DEBUG with the raw value. |
| Status 2 reads 4 (charging) | `charging` true; battery level still taken from status 70, which is unaffected. |
| Camera plugged in, battery full | `charging` goes **false** while still powered. Correct per §4.4, and the expected steady state for a hardwired install. `batt_pct` ≈ 100 is the corroborating signal. |
| Camera generation never reports status 2 == 4 | `charging` stays false permanently on that model. Record it in §4.6 — there is no fallback signal now that status 115 is not polled. |
| Operator changes resolution / preset mid-session | `minutes_remaining` steps sharply with no SD change. Expected (§4.2), not a fault. |
| SD card removed | `sd_state` = `CAMERA_SD_REMOVED` (nibble 3). `rec_min_remaining` is whatever the camera last reported — consumers must gate on `sd_state`, and the web UI does (§10.1). |
| Remaining time > 65534 min (~45 days) | Clamped to `0xFFFE`, never `0xFFFF`. |
| Remaining time < 60 s | Reports 0 minutes. Distinct from unknown; pair with `sd_state` for the reason. |
| Response fragments across ATT notifications | Reassembled by `query.c`'s existing per-slot, per-channel GPBS reassembly. No change. |
| Band query in flight when a periodic response arrives | Disjoint — `band_bridge_signal` only fires on `id == 0x4C`, which the periodic poll never requests (§7.4). |
| Bus enters BUS_OFF | All three TX frames suppressed by the existing `s_can_tx_enabled` gate; resumed together on recovery. |
| `SHUTDOWN_STATE_COMPLETE` | All three frames go silent together, preserving the CAN-silence shutdown indicator ([`shutdown.md`](shutdown.md) §6.3). |
| `SHUTTING_DOWN` (not yet complete) | Frames continue, showing slots transitioning to unknown as cameras are put to sleep. Matches the existing `cam_status` behaviour. |
| `/api/paired-cameras` row grows past `BUF_SIZE` | Existing handler breaks out of the loop on truncation, dropping later cameras from the response. Budget re-checked in §10.1 — four cameras, 32-char names, all telemetry present. |
| User sets `cam_health` to an ID another channel holds | 400 from the existing collision check, now covering six channels. No code change. |
| User sets `cam_health` to extended | Persists; next boot transmits with `ide=1`, via the existing `s_channels` TX header path. |
| RC-emulation or USB slot | `get_telemetry` is `NULL`; all-unknown. Drivers not edited. |

---

## 13. Open items (deferred)

- **Wired/USB variant.** Nearly free when wanted:
  [`gopro_usb.c:151`](../../apps/wired/components/gopro_usb/gopro_usb.c)
  already downloads the **entire** `/gopro/camera/state` JSON and reads only
  key `"10"`. The same statuses appear there as numeric keys `"1"`, `"2"`,
  `"33"`, `"54"`, `"70"`, `"115"`. Implementing `get_telemetry` on that driver
  is roughly ten lines of extra cJSON lookups plus the same scaling helper.
  The wired app would also need `can_manager_init()` uncommented
  ([`main.c:143`](../../apps/wired/main/main.c)), which is a separate decision.
- **RC-emulation telemetry.** Hero 4 and older expose battery and clock via
  the `YY` UDP opcode, documented but unimplemented
  (`camera-manager.md` §17.2, `gopro_wifi_rc/README.md`). No SD-space
  equivalent is known. Would need its own investigation.
- **Absolute SD space** (status 54, `Int64ub` kB). Superseded by remaining
  minutes for v1. If a consumer later wants capacity *alongside* time — to
  tell "nearly full card" from "high-bitrate preset", which minutes alone
  cannot distinguish (§4.2) — it needs a third frame, since both existing
  frames are fully allocated. Adding it back to the poll is trivial; the
  `Int64ub` decode is the only real work.
- **"USB connected" / externally powered** (status 115). Declined for v1 as
  not wanted. Byte 4 bits 4–7 of the health frame are reserved and could
  carry it per camera if the need appears.
- **Temperature.** Statuses 6 (`OVERHEATING`) and 85 (`COLD`) are bools.
  Byte 7 of the health frame is reserved for exactly this — two bits per
  camera is eight bits, which fits byte 7 precisely with no wire-format
  change. This is the cheapest future addition in the list, and the layout
  in §6.1 was chosen to keep it that way.
- **Threshold alarms on the controller.** Explicitly rejected for v1 (§1).
  RaceCapture already does threshold logic well; duplicating it here would
  mean another settings surface for no gain.
