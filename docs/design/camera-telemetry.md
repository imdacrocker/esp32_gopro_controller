# Camera Telemetry over CAN Design

**Status:** Implemented (firmware + web UI) — on branch `feature/camera_telemetry_can`.
Verified on a Hero9 Black and a Hero7 Black 2026-12-11 (§4.7); the CAN frames
themselves and the thermal behaviour are still unverified (see below).
**Date:** 2026-12-11

Design for reading battery level, charging state, thermal flags, SD-card health
and remaining recording time from BLE-control GoPro cameras, and broadcasting
them on the CAN bus for RaceCapture (or any other node) to log. Closes the
"Live telemetry" open item in [`camera-manager.md`](camera-manager.md) §24 and
the `battery_pct, storage_remaining_mb` placeholder at §9. Companion to
[`can-id-configuration.md`](can-id-configuration.md),
[`camera-manager.md`](camera-manager.md) §14, and
[`web-ui.md`](web-ui.md).

Originated as a user feature request: *"retrieve the charging status, the SD
space remaining, and the battery level, then add them to a CAN channel for
consumption by the RaceCapture or anything else on the bus."*

### Later revisions

Changes after the original release, recorded in place rather than rewritten
away:

- **§6.3 — the frame layout was replaced** by
  [`can-channel-states.md`](can-channel-states.md), which is now the authority
  for what is on the bus: five signed channels, with `-1` for "not available"
  and `-2` for "missing or wrong". The flags byte, the SD byte and the 255 /
  65535 markers are no longer sent. How the data is read from the cameras (§4,
  §7), the internal data model (§5) and the web UI (§10) still work as described
  here.
- **§6.6 — the `cam_status` frame (`0x601`) was removed.** Byte 3 of every
  telemetry frame already carried the same value from the same source, so it
  was pure duplication. `0x601` has since been given to the controller's own
  status frame ([`can-channel-states.md`](can-channel-states.md) §6).
- **§6.8 — the TX cadence dropped from 5 Hz to 1 Hz.** The channel is
  informational, nothing downstream needs its samples aligned, and the BLE
  source only refreshes every 5 s. The latency that matters is on the RX
  side (`0x600` → shutter) and is untouched by this.

### What shipped vs. what's in §11 below

§11.1 through §11.7 were implemented in order, one commit each, and the data
model (§5), frame layout (§6), BLE acquisition (§7), cam_core surface (§8) and
web UI (§10) shipped as designed. Deviations:

- **§9.2's helper shipped as a span, not a last-id.** `uint8_t
  can_manager_channel_span(can_channel_id_t)` replaced the planned
  `can_manager_telemetry_block_last(uint32_t base)`. Both callers — the
  settings API's validation and the web UI — need the *width* of an arbitrary
  channel rather than the top of one specific block, and in that form the
  collision check is a plain range-overlap test over every pair of channels
  instead of a scalar-vs-range special case. It is also what the `span` field
  on `GET /api/settings/can` (§10.1) reports, which is why the UI holds no
  copy of `CAMERA_MAX_SLOTS`. §9.2 and §11.4 have been updated to the shipped
  signature.
- **The §10.2 placeholder was already gone.** `camera_slot_info_t` had
  outgrown the `/* Future additions */` comment this change was to replace, so
  `telemetry` is simply appended. Noted inline at §10.2.
- **One fix outside the plan: `BUF_SIZE` in `api_cameras.c`.** It was a flat
  1536 against a stale ~330-byte row estimate; the real row with telemetry
  measures 459, so four cameras need 1842. The handler stops emitting rows on
  truncation, so this would have dropped a camera from the UI with no error
  anywhere. Now `CAMERA_MAX_SLOTS × 576`, and the truncation path logs.
  Details at §10.2.

**Bench verification (§11.3): two of three questions answered 2026-12-11.**
A Hero9 Black and a Hero7 Black both report all six statuses and both render
correctly on the cards; charging behaves as §4.4 predicts. Details in §4.7.
What remains unverified is the CAN side — no analyser has yet seen
`0x610`–`0x613` — and the thermal *behaviour*, which needs a genuinely hot
camera: the flags are confirmed to arrive, but how much warning status 6 gives
before a camera stops recording is still open, so §13's "live thermal warning"
stays blocked on that one measurement.

### Scope decisions

Four refinements to the original ask, which this revision reflects throughout:

1. **Remaining capacity is reported as minutes, not gigabytes.** Status 35
   (`REMAINING_VIDEO_TIME`) replaces status 54 (`SD_CARD_REMAINING`) — see
   §4.2 for the consequence.
2. **Charging is a plain yes/no.** Status 115 (`USB_CONNECTED`) is not polled
   and not reported — "is the cable in" is explicitly not wanted. Charging
   comes from status 2 alone (§4.4).
3. **Thermal flags are a goal, not a non-goal.** Overheating is a recurring
   real-world failure on these cameras. Its purpose is **post-hoc diagnosis
   in the RaceCapture log** — explaining after the fact why a camera stopped
   recording or restarted — not live alarming. §4.5 covers what the data can
   and cannot do; §5.3 covers the latch that makes it survive the shutdown it
   is describing.
4. **One frame per camera, from a configurable base ID.** Replaces the
   field-major layout of the previous revision. §6.1 records why that was the
   wrong call and what changed.

### Revision note — what changed from the previous draft

The previous draft packed one field across all four slots per frame
("field-major"), mirroring the existing 4-byte `cam_status` frame. That is now
reversed: each camera gets its own 8-byte frame, addressed as `base + slot`
(§6). The deciding argument is extensibility, laid out in §6.1 — the
requester expects to add fields, and field-major made every added field cost
a new CAN identifier.

Anyone reading a stale copy: the fields and status IDs are unchanged apart
from the thermal additions. Only the framing and channel configuration moved.

---

## 1. Goals

- Report per-camera battery percentage, charging yes/no, thermal flags,
  SD-card health and remaining recording time on the CAN bus, at the same
  5 Hz cadence the existing camera-status frame uses.
- **Make a camera's stop or restart explainable from the log alone.**
  Recording state, overheating, SD state and battery percentage in one frame,
  sampled continuously, account for nearly every reason a GoPro stops
  recording mid-session. This is the primary value of the thermal flags
  (§4.5).
- Cost **zero additional BLE traffic**. The data rides along on the
  `GetStatusValue` poll that already runs every 5 s per slot.
- Degrade cleanly and *visibly*. A camera that is disconnected, or whose
  firmware doesn't report a given status, must produce an unambiguous
  "unknown" on the wire — never a plausible-looking zero. With one documented
  exception, the overheat latch (§5.3), which exists precisely because
  "unknown" is the wrong answer at the moment a camera dies.
- **Leave room to grow without touching the channel configuration.** Adding a
  field later must not require a new CAN identifier, a new NVS key, a new
  settings row or a new UI row (§6.1).
- Keep the new frames configurable the same way the existing four are, and
  **do not block a future increase in camera count** (§6.2).
- Add nothing to the non-BLE transports' burden: the RC-emulation and USB
  drivers must compile and run untouched.

### Non-goals (v1)

- ~~**Non-BLE transports.**~~ **Superseded.** RC-emulation was listed here on
  the premise that Hero 4 exposes only battery and clock, over an unimplemented
  UDP opcode. That premise was wrong: a Hero 4 serves the same
  `/gp/gpControl/status` endpoint this project already drives for
  `setup/date_time`, carrying battery, SD state, recordable minutes and a
  thermal flag. Hero 4 Black/Silver now feed this pipeline — see
  [`gopro-http-status.md`](gopro-http-status.md). The **wired/USB variant** is
  still out of scope: `gopro_usb` implements no `get_telemetry` and the wired
  app doesn't call `can_manager_init()` at all. See §13.
- **Hero 3-class and Hero 2.** Not deferred — impossible. No `/gp/gpControl`
  endpoint and no STA-side HTTP server at all
  ([`gopro-http-status.md`](gopro-http-status.md) §4).
- **Raw SD space in bytes or gigabytes.** Status 54 (`SD_CARD_REMAINING`) is
  available and an earlier revision carried it. Superseded by remaining
  minutes per the scope decisions. Deferred to §13 if a consumer ever wants
  absolute capacity alongside time.
- **USB / external-power reporting.** Status 115 (`USB_CONNECTED`) is not
  polled. See §4.4 — the distinction between "cable present" and "actually
  charging" was explicitly declined.
- **A temperature gauge.** Not a scope choice: **Open GoPro exposes no
  numeric temperature over BLE at all** (§4.5). Two bools are the entire
  thermal surface available.
- **Live thermal alarming on the controller.** The flags are logged for later
  reading, per the scope decision. Threshold logic, warnings and alerts stay
  on the RaceCapture side, which already does them well.
- **Raising the camera count past four.** `CAMERA_MAX_SLOTS` stays 4. This
  design is required not to *block* an increase (§6.2), which is a different
  and much cheaper promise than delivering one — see §6.6 for what actually
  stands in the way.
- **Faster than 5 Hz, or faster polling.** The frames go out on the existing
  5 Hz timer; the underlying data refreshes every 5 s. Nothing here needs the
  camera polled harder.
- **Async status push (`0x53` / `0x93`).** See §4.6.
- **Per-channel enable/disable.** Inherited non-goal from
  [`can-id-configuration.md`](can-id-configuration.md) §1.

---

## 2. Summary & locked decisions

| Topic | Decision |
|---|---|
| Transport | BLE-control models (`gopro_model_uses_ble_control`), plus Hero 4-class over gpControl HTTP (`gopro_model_supports_http_status` — [`gopro-http-status.md`](gopro-http-status.md)) |
| Acquisition | Extra status IDs appended to the existing 5 s `GetStatusValue` (`0x13`) poll in [`status.c`](../../apps/wireless/components/gopro/open_gopro_ble/status.c) — no new request, no new timer |
| Status IDs polled | 2, 6, 33, 35, 70, 85 (plus existing 10). 1 (battery present) and 68 (GPS lock) added later (§4.1) |
| Battery level source | Status 70 (`INTERNAL_BATTERY_PERCENTAGE`), 0–100; plus status 2's 0–3 bar level in `batt_bars` (§4.4) |
| Charging source | Status 2 (`INTERNAL_BATTERY_BARS`) `== 4`, and nothing else (§4.4) |
| Thermal source | Status 6 (`OVERHEATING`) and 85 (`COLD`), both bool. No numeric temperature exists (§4.5) |
| Remaining-time source | Status 35 (`REMAINING_VIDEO_TIME`), 4-byte big-endian, seconds |
| SD health source | Status 33 (`PRIMARY_STORAGE`) enum |
| **Frame layout** | **One 8-byte frame per camera**, identical layout in each. Current layout: [`can-channel-states.md`](can-channel-states.md) §1 |
| **Channel config** | **One configurable base ID.** Camera *N* transmits on `base + (N−1)` (§6.2) |
| Base default | `0x610` std → block `0x610`–`0x613` at four cameras |
| TX rate | **1 Hz** per frame, one frame every 200 ms. Was 5 Hz alongside `cam_status`; see §6.8 |
| Unconfigured slots | Frame still transmitted, `-1` in every channel. Presence is constant (§6.5) |
| Multi-byte CAN fields | **Little-endian**, matching the existing `gps_utc` frame |
| Unknown sentinels | Internal only: `0xFF` (battery %), `0xFFFF` (minutes), `0` (SD state). On the bus, unknown is `-1` |
| Remaining-time units | **Whole minutes**, up to 32767 (about 22 days) |
| Overheat latch | Sticky, held through disconnect, lives on `cam_core_slot_t` (§5.3) |
| Recording state | `Status`, byte 0 of each per-camera frame. **Sole carrier** — `cam_status` (`0x601`) removed (§6.6) |
| Driver surface | **Nullable** `get_telemetry` entry on `camera_driver_t`; `NULL` → cam_core synthesises all-unknown |
| Concurrency | Per-field `_Atomic` scalars on the slot context. **No new mutex** |
| Apply timing | On reboot, inherited from the existing channel model |
| Shutdown behaviour | All frames carry a three-round all-off burst at `SHUTDOWN_STATE_COMPLETE`, then go silent (shutdown.md §6.3) |
| Web UI | Camera-card battery/time/thermal display ships in the same release (§10.2) |

---

## 3. Architecture overview

```
  GoPro (BLE)
      │  GP-0076 query_write:  [0x08, 0x13, 0x0A,0x02,0x06,0x21,0x23,0x46,0x55]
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
│   tele_flags      _Atomic uint8_t            │   charging/overheat/cold
│   tele_sd_state   _Atomic uint8_t            │
│   tele_rec_min    _Atomic uint16_t           │
└──────────────────┬───────────────────────────┘
                   │ driver.c  drv_get_telemetry()
                   │           (freed on disconnect)
                   ▼
┌──────────────────────────────────────────────┐
│ cam_core                                     │
│   camera_driver_t.get_telemetry  (nullable)  │
│   cam_core_slot_t.overheat_latched  ─────────┼─ outlives the BLE ctx (§5.3)
│   cam_core_get_telemetry(idx, out)           │  ← NULL entry or not-ready
└──────────────────┬───────────────────────────┘     → all-unknown + latch
                   │
                   ▼
┌──────────────────────────────────────────────┐
│ can_manager  tx_timer_cb  (1 Hz, §6.8)        │
│   frame 0:  base + 0   cam 1                 │
│   frame 1:  base + 1   cam 2                 │
│   frame 2:  base + 2   cam 3                 │
│   frame 3:  base + 3   cam 4                 │
│   packing via telemetry_pack.c (pure logic)  │
└──────────────────┬───────────────────────────┘
                   ▼
              TWAI → RaceCapture
```

Three properties worth calling out:

- **The BLE layer does the scaling, not the CAN layer.** `status.c` converts
  the camera's 4-byte big-endian seconds figure into the whole-minute uint16
  the wire carries, so the value stored on the context is already CAN-ready.
  This keeps byte-order handling in one place and keeps the cached fields
  small enough to be individually atomic (§7.3).
- **`cam_core` never learns what a GoPro status ID is.** It passes a
  transport-neutral `camera_telemetry_t` through, exactly as it does for
  `camera_recording_status_t` today.
- **The overheat latch lives above the driver.** `gopro_ble_ctx_t` is torn
  down when a camera disconnects, which is the one moment the overheating bit
  matters most. The latch therefore lives on `cam_core_slot_t`, which
  survives (§5.3).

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
| 1 | `0x01` | `BATTERY_PRESENT` | 1 B | bool — *added later*, for "no battery" |
| 2 | `0x02` | `INTERNAL_BATTERY_BARS` | 1 B | 0–3 bars, **4 = CHARGING**. Read *only* for the charging bit (§4.4) |
| 6 | `0x06` | `OVERHEATING` | 1 B | bool — camera is overheating (§4.5) |
| 33 | `0x21` | `PRIMARY_STORAGE` | 1 B | SD health enum, see §4.3 |
| 35 | `0x23` | `REMAINING_VIDEO_TIME` | 4 B BE | seconds recordable at current settings |
| 68 | `0x44` | `GPS_LOCK` | 1 B | bool — *added later* |
| 70 | `0x46` | `INTERNAL_BATTERY_PERCENTAGE` | 1 B | 0–100 |
| 85 | `0x55` | `COLD` | 1 B | bool — camera is too cold (§4.5) |
| 10 | `0x0A` | `ENCODING` | 1 B | *existing* — recording flag |

Six added IDs at first, and two more since. Statuses 54 (`SD_CARD_REMAINING`)
and 115 (`USB_CONNECTED`) were considered and dropped — see §1. Status 1 was
dropped too, then added together with 68 for the new frame. Tested on
2026-12-22: Hero 7 and Hero 9 report a missing battery correctly, and a Hero 10
Bones always claims to have one
([`can-channel-states.md`](can-channel-states.md) §2).

Multi-byte status values are **big-endian** on the BLE wire. Status 35 is
`Int32ub`, needing a four-byte big-endian assemble rather than a byte copy,
but that is routine — the project already decodes a big-endian `uint32` model
number out of the `GetHardwareInfo` response. No `Int64ub` field is polled,
so there is no 64-bit arithmetic anywhere in this change.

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

Note the signed −1. On the wire this arrives as `0xFF` in a 1-byte entry; the
parser must map it to our own "unknown" rather than to state 255.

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

**Revised: the bar level is now carried too, in `batt_bars`.** This section
originally had the parser discard it, on the grounds that status 70 is strictly
better. That holds wherever status 70 exists — but it does not exist on a
Hero 4, which reports status 2 and nothing else, so discarding the level there
would mean reporting no battery at all. `batt_bars` gives it somewhere honest
to go (frame byte 6), and both transports now fill both fields so the frame and
the UI stay transport-agnostic.

The consequence of the paragraph above is unchanged and is now a documented
property of that field: **a charging camera reports no bar level**, so
`batt_bars` reads its sentinel whenever `charging` is set. Deriving a level
there would mean inventing one. See
[`gopro-http-status.md`](gopro-http-status.md) §6.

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

**Verified on hardware 2026-12-11.** With two cameras connected, the Hero7 on
a charger reported `charging = true` and the Hero9 on battery reported
`charging = false`, so the `status_2 == 4` derivation is correct in both
directions. The drop to `charging = 0` at full charge is the part still
unobserved — it needs a camera left to top up — and it remains the one
behaviour to expect rather than diagnose.

### 4.5 Thermal flags — what they can and cannot do

Two bools, and that is the entire thermal surface:

| ID | Name | Meaning |
|---|---|---|
| 6 | `OVERHEATING` | Camera is overheating |
| 85 | `COLD` | Camera is too cold |

**There is no numeric temperature status in Open GoPro.** The generated status
list has no degrees field of any kind, so a thermal *gauge* — "camera 2 is at
58 °C and climbing" — is not available over BLE at any price. If that is ever
needed it is not a feature request against this design; it is a question
about whether GoPro exposes it at all, and today the answer is no.

What that leaves is a single bit per condition, and a bit is a **late**
signal. GoPro asserts `OVERHEATING` when the camera is already in thermal
trouble, not as it warms up. So this cannot drive prevention: by the time the
bit is set, the outcome is largely decided.

**Which is why the purpose is diagnosis, not warning.** The scope decision is
explicit about this: the flags exist to be logged continuously by RaceCapture
so that a camera which stopped recording mid-session can be explained
afterwards. The question being answered is not "should I intervene?" but "why
did camera 3 stop at lap 14?" — and for that, a bit sampled at 5 Hz alongside
recording state is entirely sufficient.

This reframing has two consequences that shape the rest of the design:

1. **The frame must be an explanation set, not just a telemetry set.** Byte 3
   carries recording state (§6.3) so that a log reader can see the stop and
   its cause in the same frame at the same timestamp, rather than correlating
   across two CAN IDs. SD state and battery percentage sit alongside, which
   together cover the other common stop causes — card full, card ejected,
   battery flat.
2. **The overheating bit must survive the shutdown it describes.** A camera
   that overheats stops recording, powers down, and drops its BLE link. The
   naive implementation reports all-unknown from that moment, so the log
   would show the stop with `overheating = 0` — the exact opposite of the
   truth, at the exact sample where it matters. §5.3 addresses this.

Worth measuring on the bench during §11.3: how much warning the bit actually
gives before a camera stops. If it is seconds, that confirms diagnosis as the
only viable use. If it is minutes, live warning becomes worth revisiting as a
follow-up (§13) — but the design should not assume it.

### 4.6 Why polling, not `0x53` register-for-updates

`QueryCmdId.REG_STATUS_VAL_UPDATE` (`0x53`) with pushes on `0x93` would give
lower latency. Rejected because:

- `0x53` registers for **all** statuses, not a chosen subset. The camera then
  pushes on every status change — preset switches, zoom, hilight counts — all
  of which we'd have to parse and discard.
- The CAN frames go out at 5 Hz regardless. Sub-second freshness buys nothing
  and costs continuous BLE airtime, which is the scarce resource with four
  cameras plus a SoftAP on one radio.
- The existing poll is already proven on hardware across the supported model
  range. Widening its request is a strictly smaller change than adding a
  second response path.

Note that this reasoning holds even for the thermal flags, where latency might
seem to matter: a 5 s worst-case delay on a bit whose purpose is post-hoc log
analysis is immaterial. Since #44 the poll is issued at
`BLE_CORE_GATT_PRIO_PERIODIC`, which is *discarded* rather than queued when a
command write is already waiting on that bearer, so a contended tick pushes
the worst case to the next poll. That is the right trade — a shutter must not
wait behind telemetry — and it is still immaterial for the same reason.

### 4.7 Model coverage — verified on Hero9 and Hero7

Open GoPro documents these statuses as Hero9+. Statuses are historically more
permissive than settings on older firmware, and the project already relies on
that for `WIRELESS_BAND` (see the comment on status 76 in
[`open_gopro_ble_spec.h`](../../apps/wireless/components/gopro/open_gopro_ble/include/open_gopro_ble_spec.h)).
The behaviour when a camera doesn't support an ID is benign: **the camera
returns `status=0x00` and simply omits that entry from the response.** The
parser walks only the entries present, so an unsupported ID leaves the cached
field at its initial "unknown".

Consequence for the implementation: there is nothing to gate on model, and no
capability predicate to add to `gopro_model.h`.

**Hardware result, 2026-12-11.** A **Hero9 Black** and a **Hero7 Black**, both
on BLE control, each reported **all six** polled statuses — battery bars /
charging (2), overheating (6), primary storage (33), remaining video time
(35), battery percent (70) and cold (85). This is the answer the §11.3 bench
step was for, and it is the more permissive of the two possible outcomes: the
Hero7 predates the Hero9+ documentation by two generations and still answers
every ID, which is the same leniency the project already relies on for
`WIRELESS_BAND`.

Two notes on reading that result:

- **The thermal flags are confirmed to arrive, not merely to be absent.**
  `overheating` and `cold` are plain bools, so a camera that never reports
  status 6 is indistinguishable at the API from one reporting "not hot". The
  distinction comes from the log: `note_seen()` emits
  `telemetry status reported: overheating` at INFO the first time each ID
  arrives from a slot, and both slots logged all six. That line is the cheapest
  way to re-answer this question on any new generation — no hot camera, no CAN
  analyser, just a boot and the diagnostic ring.
- **Hero5, Hero6 and Hero8 remain untested**, having no hardware here. The
  Hero7 result makes them likely to work, but "likely" is what §4.7 said about
  the Hero7 too.

A Hero4 on RC-emulation reports nothing and renders no pills, which is the
documented behaviour (§13), not a gap.

---

## 5. Data model

### 5.1 `camera_telemetry_t`

Lives in [`camera_types.h`](../../components/cam_core/include/camera_types.h)
alongside `camera_recording_status_t`, so it stays free of ESP-IDF headers and
can be used by host-side tests (`camera-manager.md` §23.2).

```c
/* ---- Per-camera telemetry (camera-telemetry.md §5) ----
 * As first shipped.  batt_bars, no_battery and gps were added later. */

#define CAMERA_BATT_PCT_UNKNOWN  0xFFu
#define CAMERA_REC_MIN_UNKNOWN   0xFFFFu
#define CAMERA_REC_MIN_MAX       0x7FFFu   /* clamp; the bus value is signed */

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
    /* Live thermal flags, status 6 and 85.  Both false when the camera is
     * unreachable — use overheat_latched for the diagnostic signal. */
    bool              overheating;
    bool              cold;
    /* Sticky: overheating has been observed and not yet cleared by a clean
     * report.  Survives disconnect, which is the whole point.  See §5.3. */
    bool              overheat_latched;
    /* Status 33, renumbered.  See §4.3. */
    camera_sd_state_t sd_state;
    /* Recordable minutes at the camera's current preset, or
     * CAMERA_REC_MIN_UNKNOWN.  Derived from status 35 (seconds).
     * NOT a measure of free space — see §4.2. */
    uint16_t          rec_min_remaining;
} camera_telemetry_t;
```

The `rec_min_remaining` comment earns its length: the single most likely
misuse of this struct is treating it as free space, and the field name alone
doesn't prevent that.

Note that `overheating` and `overheat_latched` are deliberately *both*
present. The live bit is the honest instantaneous reading; the latch is the
diagnostic. Collapsing them into one field would mean choosing which lie to
tell — either "still overheating" about a camera that is powered off, or
"not overheating" about one that just died of heat.

### 5.2 Unknown is a first-class value

Every field has an explicit unknown encoding, and the default-constructed
struct *is* all-unknown:

```c
static const camera_telemetry_t k_telemetry_unknown = {
    .batt_pct          = CAMERA_BATT_PCT_UNKNOWN,
    .charging          = false,
    .overheating       = false,
    .cold              = false,
    .overheat_latched  = false,   /* overridden by cam_core — see §5.3 */
    .sd_state          = CAMERA_SD_UNKNOWN,
    .rec_min_remaining = CAMERA_REC_MIN_UNKNOWN,
};
```

This matters more than it looks. Without it, a camera that drops off the bus
mid-session reports "0% battery, 0 minutes left, SD OK" — which on a dash
reads as a genuine emergency. The sentinels let RaceCapture mask the channel
instead. `batt_pct` of `0xFF` is unambiguous because the camera's own range
is 0–100.

One deliberate exception, at the packer and nowhere else: where a camera
reports no percentage at all but does report a bar level — a Hero 4 — the
frame carries a percentage derived from the bars, in steps of a third
([`gopro-http-status.md`](gopro-http-status.md) §6.2). The struct field, and
the `battery_pct` the web API serves from it, stay at the sentinel.

Such a camera reports charging *instead of* a level (§4.4), so there is
nothing to derive while it is plugged in. `BattPct` is then `-1` and `Battery`
says "charging". (Until the layout was replaced, the percentage byte carried a
special value of 101 for this.)

The bools have no unknown state, and don't need one: when the camera is
unreachable `batt_pct` is already `0xFF`, which is the field a consumer gates
on. A stray `charging = 0` beside it carries no additional claim. Spending a
second bit per flag on tri-state would double the flags byte for no practical
gain.

`overheat_latched` is the documented exception to the all-unknown rule — see
below.

### 5.3 The overheat latch

**The problem.** Status 6 is read over BLE and cached on `gopro_ble_ctx_t`.
When a camera overheats it stops recording and powers down, which drops the
BLE link. `cam_core`'s `ready` flag goes false, the driver context is torn
down, and §8.2 returns all-unknown from that point on. The RaceCapture log
would therefore show, at the sample where recording stops, `overheating = 0`.

That is the single most important sample in the entire log for the stated use
case, and the naive design gets it exactly wrong.

**The fix.** A sticky flag that outlives the BLE context:

```c
/* In cam_core_slot_t — NOT on the driver context, which is freed on
 * disconnect.  See camera-telemetry.md §5.3. */
bool overheat_latched;
```

Semantics:

| Event | Latch |
|---|---|
| Live report with `overheating == 1` | **set** |
| Live report with `overheating == 0` | **cleared** |
| Camera disconnects / slot not ready | **held** — unchanged |
| Slot removed by the operator, or reboot | cleared (in-RAM only) |

So the latch means *"overheating has been seen and has not since been
contradicted by the camera itself."* A camera that cooks itself and vanishes
keeps `Battery` at 5 on the wire until it comes back and says otherwise —
which is precisely the log trace that explains the stop.

**"Clean report" needs the camera to have answered.** Right after a reconnect
the driver's cache holds defaults, not news, so `overheating == 0` clears the
latch only once the camera's recording state is known. Without that, the latch
would be wiped before the camera had said anything.

**Where the update happens.** `cam_core_get_telemetry` reads the driver's live
values and folds the observed `overheating` into the slot's latch inside the
same locked section (§8.2). That makes a getter mutate state, which is worth
flagging in review, but the alternative — a separate tick function called from
the TX timer — adds a second call path over the same lock for no benefit. The
getter is called at a steady 5 Hz from one place, so "read and latch" is well
defined.

**Not persisted.** The latch is in-RAM. A reboot clears it. That is correct:
the diagnostic record lives in the RaceCapture log, not in the controller's
flash, and a latch surviving a power cycle would report a stale condition
about a camera that may since have been swapped.

**Why not the same treatment for `cold`.** Cold is not a failure mode anyone
has reported on these cameras, and a cold camera does not shut down and
disappear — it warms up. If that proves wrong the same latch pattern applies,
with one more bool and one more bit.

### 5.4 Scaling `REMAINING_VIDEO_TIME`

```
rec_min_remaining = clamp(camera_seconds / 60, 0, 0x7FFF)
```

- Whole minutes up to 32767 is about 22 days. Far more headroom than any real
  card and preset combination needs, and 1 minute is the right granularity for a
  dash readout.
- Integer division truncates, so 119 s reports 1 minute. Truncating is the
  correct direction for a "how much is left" figure — it never overstates.
- Clamp to `0x7FFF`, because the bus value is signed: anything larger would
  read as negative, and so as "not available" or "card error". (It was `0xFFFE`
  while the field was unsigned.)
- A camera reporting under 60 s left reports 0 minutes, which is correct and
  distinct from unknown. Pair it with `sd_state` for the reason why.

The arithmetic itself lives in `telemetry_pack.c` as
`telemetry_minutes_from_seconds()` rather than inline in the BLE status
parser, so the truncation and the clamp are covered by host tests (§11.1).
The parser calls it, so §3's "the BLE layer does the scaling" still holds —
only the arithmetic moved somewhere testable.

---

## 6. CAN frame layout

### 6.1 Why one frame per camera

The previous revision of this document used a **field-major** layout — one
field spread across all four slots per frame (`bytes 0–3 = battery % for cams
1–4`), mirroring the existing `cam_status` frame. That has been reversed. The
reasoning is worth recording, because the original argument was weak and the
replacement is not obvious from the frame diagrams alone.

**The original argument was consistency with `cam_status`.** That frame is
four bytes, one per slot. But it is a precedent of exactly one frame, carrying
exactly one field, and it is not going away under either layout. Shaping a
much larger and still-growing surface around a single four-byte legacy frame
was the wrong trade.

**The deciding argument is the cost of adding a field.** The requester expects
to add more data and has said so explicitly. Compare:

| | Field-major | Camera-major |
|---|---|---|
| Spare capacity | 1 reserved byte + 4 flag bits, across both frames | 2 reserved bytes + 5 flag bits, **per camera** |
| Cost of one new byte-wide field | A third CAN ID: new NVS key, new settings row, new UI row, new collision entry | A byte definition and a line in the packer |
| Cost of the field after that | A fourth CAN ID | Nothing |

Field-major was already nearly full after the thermal flags were added. The
next request would have forced a third configurable channel, and the one after
that a fourth — each one a permanent addition to the settings modal.

**The secondary argument is camera count.** Field-major scales badly: battery
percentage alone goes from 4 bytes to 8, the uint16 minutes field physically
cannot hold more than four cameras in an 8-byte frame, and every consumer's
byte offsets shift when the count changes. Camera-major scales by adding
frames while **the per-camera layout never changes** — so a RaceCapture
configuration for cameras 1–4 keeps working untouched if 5–8 ever appear.

**What it costs.** Three things, stated plainly:

- **More frames on the wire.** Five per tick instead of three at four
  cameras. See §6.5. ~~Superseded by §6.6 and §6.8:~~ `cam_status` was
  later removed and the cadence dropped to 1 Hz, so it is now four frames
  per second rather than twenty-five.
- ~~**Two conventions in one device.**~~ **Resolved.** This originally read:
  "`cam_status` stays field-major because it is shipped and already mapped
  in the field; the telemetry frames are camera-major. That is a genuine
  wart, and naming it is better than pretending the device is uniform."
  §6.6 removed `cam_status`, so the device is now uniformly camera-major
  and the wart is gone.
- **A range of identifiers instead of two scalars**, which complicates
  collision validation (§6.4).

### 6.2 Base-ID addressing

The obvious objection to camera-major is that it multiplies configurable IDs —
four now, eight later, each one a settings row in a modal that already has
five. That objection dissolves by configuring a **single base** and deriving
the rest:

```
camera N (1-based) transmits on   base + (N - 1)
```

One settings row, one NVS key, one validation rule, **at any camera count**.
That is fewer rows than the two the previous revision needed.

| | Value |
|---|---|
| Channel enum | `CAN_CH_CAM_TELEMETRY_BASE` |
| Default | `0x610`, standard 11-bit |
| Occupied block (4 cameras) | `0x610` – `0x613` |
| NVS key | `ch_telbase` (within the 15-char NVS limit) |
| JSON key | `cam_telemetry_base` |
| UI label | **Camera Telemetry Base (TX)** |

`0x610` rather than `0x604` deliberately: a clean nibble boundary is easier to
reason about when reading a bus trace, and it leaves `0x604`–`0x60F` free for
any future *scalar* channel that isn't per-camera.

**Nothing needs reserving.** This is the direct answer to "should we reserve
frames for 6 or 8 cameras?" — no, because the block is derived from
`CAMERA_MAX_SLOTS` at build time and grows on its own if that define ever
changes. Pre-allocating eight identifiers to carry four cameras' traffic would
consume the operator's identifier space for nothing. The only new obligation
is that the operator should place the base somewhere with headroom, which the
UI helps with by displaying the computed range (§10.1).

### 6.3 Per-camera frame — `base + (N−1)`, DLC 8

**The layout this section defined has been replaced.** The current one, with
what every value means, is in [`can-channel-states.md`](can-channel-states.md)
§1–§2, and as RaceCapture settings in
[`racecapture-can-mapping.md`](../racecapture-can-mapping.md):

| Byte | Field | Encoding, signed |
|---|---|---|
| 0 | `Status` | -2 disconnected · -1 no camera · 1 idle · 2 recording |
| 1 | `Battery` | -2 no battery · -1 not available · 0–3 bars · 4 charging · 5 overheating |
| 2 | `BattPct` | -1 not available · 0–100 |
| 3–4 | `Time` | int16 **little-endian**: -2 card error · -1 not available · 0 full · minutes |
| 5 | `GPS` | -1 not available · 0 no lock · 1 locked |
| 6–7 | Unused | zero |

<details>
<summary>The original layout, sent up to v1.4.0</summary>

| Byte | Field | Encoding, unsigned |
|---|---|---|
| 0 | Battery % | 0–100, `101` = charging and this camera reports no percentage, `0xFF` = unknown |
| 1 | Flags | bit0 charging · bit1 overheating · bit2 cold · bit3 overheat latched · bits 4–7 reserved |
| 2 | SD state | `camera_sd_state_t`, 0–6 (§5.1) |
| 3 | Recording state | `CAMERA_CAN_STATE_*`, 0–3 |
| 4–5 | Minutes remaining | uint16 little-endian, `0xFFFF` = unknown |
| 6 | Battery bars | 0–3, `0xFF` = unknown, also while charging |
| 7 | Reserved | zero |

</details>

### 6.4 Validation of a base ID

The existing checker compares four scalar `(ide, id)` pairs for uniqueness
([`can-id-configuration.md`](can-id-configuration.md) §5 step 6). The base
channel occupies a **range**, so that check changes shape:

1. **Range fits the IDE.** `base + CAMERA_MAX_SLOTS − 1` must be ≤ `0x7FF`
   for standard, ≤ `0x1FFFFFFF` for extended. A base of `0x7FE` with four
   cameras is rejected, not silently wrapped.
2. **Lower bound unchanged.** `base ≥ 0x008`.
3. **No overlap with any scalar channel.** Each of the other channels' ids
   must fall outside `[base, base + CAMERA_MAX_SLOTS − 1]` when the IDE
   matches.
4. **Error message names the clash concretely** — "Camera Telemetry Base
   `0x600`–`0x603` overlaps Logging Command `0x600`" is actionable in a way
   that "id collision" is not.

Rule 1 is the one most likely to be missed in implementation, and it is the
one that would put malformed identifiers on a vehicle bus.

### 6.5 Bus load, TX queue and unconfigured slots

At four cameras the controller sends **five frames a second**: its own one-byte
status and one frame per camera. They go out 200 ms apart, one per timer tick,
because RaceCapture's Lua receive queue holds only five frames
([`can-channel-states.md`](can-channel-states.md) §6). The table below was
worked out for the four camera frames sent together, and the status frame adds
less than a quarter to it.

| Bitrate | Four 8-byte std frames | Share of a 1 s tick | (was: five frames / 200 ms tick) |
|---|---|---|---|
| 1 Mbps (default) | ~0.44 ms | ~0.04 % | ~0.3 % |
| 250 kbps | ~2.1 ms | ~0.21 % | ~1.3 % |
| 50 kbps (slowest supported) | ~10.5 ms | ~1.05 % | ~6.5 % |

Comfortable everywhere, and now with an order of magnitude in hand at the
slowest supported bitrate.

**`CAN_TX_QUEUE_DEPTH` is 16**
([`can_manager.c`](../../components/can_manager/can_manager.c)) — it was
raised from 8 when this block landed, which an earlier revision of this
section failed to record and then cited as a prerequisite for raising the
camera count. It is not: a tick queues a single frame, however many cameras
there are.

**Unconfigured slots still transmit**, carrying all-unknown. The alternative —
skipping empty slots — was rejected because a consumer that sees a CAN ID
appear and disappear has to distinguish "no camera configured" from "bus
fault", whereas a constantly-present frame full of `-1` says exactly one
thing. It also keeps the number of frames per second constant rather than a
function of operator configuration. Sparse transmission is noted as a deferred option in §13 for a
future high-count, low-bitrate setup.

### 6.6 `cam_status` (`0x601`) — removed

> **Since then:** `0x601` is in use again, for a different purpose. It carries
> the controller's own one-byte status, so that a script can tell when the
> controller has gone quiet ([`can-channel-states.md`](can-channel-states.md)
> §6). Recording state is now byte 0 of each camera frame, not byte 3. The rest
> of this section is the record of why the old frame was removed.

**This section originally kept `cam_status` and justified duplicating recording
state into byte 3. The frame has since been removed and byte 3 is now its sole
carrier.** What follows is the revised reasoning; the original text is quoted
below it, because the argument that changed is worth keeping on the record.

`0x601` carried exactly one thing — one `CAMERA_CAN_STATE_*` per slot in bytes
0–3 — and byte 3 of each telemetry frame already carried the same value, from
the same `cam_core_get_can_state()`, at the same cadence, with the same all-off
behaviour at shutdown. It was pure duplication, so removing it costs no
information at all.

**What was actually given up**, stated plainly:

- **The single-frame snapshot.** `0x601` put all four slots in one frame: one
  arbitration, one timestamp, delivered atomically. Four frames are four
  independent arbitrations. This is worth nothing to the consumers that exist:
  RaceCapture holds each CAN channel at its own last received value and samples
  on its own clock, so it never saw those four bytes as one instant anyway.
  **Nothing downstream requires these samples to line up** — the whole channel
  is an at-a-glance check that a camera is connected, charging and has card
  space.
- **Nothing else.** Frame-loss granularity in fact improves: a dropped `0x601`
  cost all four slots for a tick; a dropped telemetry frame costs one camera's.

**What removing it bought:**

1. **One convention, not two.** `cam_status` was the only field-major frame on
   the device, and §6.1 named that split as a genuine wart it was accepting.
   It is now gone.
2. **The expansion path never touches a deployed frame.** Four bytes cannot
   represent cameras 5–8. With recording state carried per camera, raising
   `CAMERA_MAX_SLOTS` adds frames and changes no existing layout.
3. **A settings row, an NVS key (`ch_status`), a JSON key, an enum member, a
   validation entry and a UI row**, in both app variants.
4. **A false claim in the code comments.** The original text below asserted the
   duplication could not drift because both values came from one
   `cam_core_get_can_state()` call. They did not — `tx_timer_cb` called it once
   per loop, in two separate loops. Microseconds apart and so never observed,
   but the invariant as stated was not the one the code had.

**Why `0x601` was left unassigned rather than reused.** Closing the gap (UTC to
`0x601`, shutdown to `0x602`) buys tidiness and costs every already-mapped bus
configuration an edit. A hole in an id map is free; a renumber is not. `0x601`
now joins `0x604`–`0x60F` as spare space for a future scalar channel.

**Arbitration priority was considered and declined as a reason to move the
telemetry base.** Recording state moved from `0x601` to `0x610`–`0x613`, so it
now arbitrates behind everything else the device touches. At four frames per
second that is unmeasurable, and the controller's only latency-sensitive path
is RX (§6.8). If this device ever shares a loaded 50 kbps bus with a real ECU
network, moving the base to `0x604` would restore the priority and still leave
`0x608`–`0x60F` free — noted here so the option is on the record, not because
it is needed.

**What a camera-count increase would require**, so the scope of this design's
"don't block it" promise stays clear:

- `CONFIG_BT_NIMBLE_MAX_CONNECTIONS` is **5**
  ([`sdkconfig.defaults:22`](../../apps/wireless/sdkconfig.defaults)). Eight
  cameras needs nine. Raising it on an ESP32-S3 that simultaneously runs a
  SoftAP on one shared antenna is an RF and RAM question, not a config edit —
  and it is the real ceiling.
- ~~`CAN_TX_QUEUE_DEPTH` 8 → at least 16.~~ Already 16, and §6.5 was stale in
  saying otherwise. Not a blocker.
- `CAMERA_MAX_SLOTS` appears ~70 times across 26 files, but it *is* a single
  `#define` — the codebase is parameterised rather than littered with
  hardcoded 4s. This is the easy part.
- Web UI slot grid, NVS slot records, and the RF coexistence budget.

<details>
<summary>The original §6.6, superseded</summary>

> `cam_status` is **unchanged**: still four bytes, one `CAMERA_CAN_STATE_*` per
> slot, still at `0x601` by default. Existing RaceCapture configurations keep
> working with no edit.
>
> Byte 3 of each telemetry frame duplicates that slot's value. This is
> deliberate, for two reasons:
>
> 1. **Diagnosis** (§4.5). A log reader seeing a camera stop wants the cause in
>    the same frame at the same timestamp, not correlated across two CAN IDs
>    with different sample instants.
> 2. **Expansion.** `cam_status` is four bytes and already deployed, so it can
>    never represent cameras 5–8 without a breaking change to a frame other
>    people have mapped. Carrying recording state per-camera means the
>    expansion path never has to touch it.
>
> The duplication cannot drift: both values come from the same
> `cam_core_get_can_state()` call in the same loop iteration (§9.3).

Reason 1 is the one that survived — it is now the only reason, and it is
served better without a second frame. Reason 2 argued for duplication and
turned into the argument for removal. The closing claim was factually wrong;
see point 4 above.

</details>

### 6.7 Byte order

Little-endian for the 16-bit minutes value. Two reasons: it matches the existing `gps_utc`
frame, already documented as "64-bit little-endian Unix epoch" in
[`can_manager/README.md`](../../components/can_manager/README.md), and it is
RaceCapture's default for multi-byte CAN channel mapping. Mixing endianness
across this device's own frames would be the worse outcome.

This must be stated explicitly in the `can_manager` README protocol table — it
is the single most likely thing for an integrator to get wrong, and a
byte-swapped minutes value (`0x2C 0x01` → 300 min vs. 11265 min) is plausible
enough to go unnoticed for a while.

### 6.8 TX cadence — 1 Hz

**Was 5 Hz.** The original rationale, in §6.5's code comment, was that "byte 3
carries the live recording state, and a steady cadence is what a data logger
expects". The cadence is still steady; it is simply slower, because 5 Hz was
oversampling its own source by 25x:

- **The BLE status poll refreshes every 5 s.** Battery, SD state, thermal flags
  and remaining minutes physically cannot change faster than that, so four
  fifths of every second's frames carried bytes already on the wire.
- **The channel is informational.** It exists so an operator can see at a
  glance that a camera is connected, charging and has space. Nothing
  downstream needs these samples aligned with anything.
- **Recording state is the only field that can change between polls**, and a
  1 s worst-case lag on an informational display of it is not worth 5x the bus
  traffic and 5x the log rows.

**This changes nothing about the latency that matters.** The one
latency-sensitive path on this bus runs the other way: a `0x600` frame flipping
`isLogging` must reach the shutter as fast as possible. That path is ISR →
`s_rx_queue` → `rx_task` → `cam_core_set_desired_all()`, which dispatches to
the driver **synchronously, inside the RX task**, and never consults the TX
timer. Shutdown (`0x603`) takes the same path. Lowering the TX rate if anything
helps it slightly, by waking the `esp_timer` task a fifth as often and leaving
the TWAI TX path idle more of the time.

**Consequences recorded elsewhere:**

- `CAN_SHUTDOWN_ALL_OFF_TICKS` dropped 5 → 3. The burst is counted in ticks, so
  at 1 Hz five ticks would have stretched the post-shutdown tail to 5 s, and
  the shutdown screen's REBOOT button can truncate it at any point. Three
  keeps three chances against a dropped frame and bounds the tail at ~3 s.
  See [`shutdown.md`](shutdown.md) §6.3.
- This used to advise a longer per-channel stale timeout in RaceCapture. Its
  published firmware has no such setting for CAN channels. The Lua script in
  [`racecapture-can-mapping.md`](../racecapture-can-mapping.md) §4 shows when the
  controller has been quiet for 5 s instead. It can't clear the camera channels.

**Why not slower.** 0.5 Hz or less would save little beyond what 1 Hz already
saves — bus load is already under 0.05 % at the default bitrate — and makes a
glance at the logger feel laggy when an operator presses record and waits to
see it land. 1 Hz also matches the web UI's own `/api/paired-cameras` poll, so
the two surfaces refresh at the same rate.

---

## 7. BLE acquisition

### 7.1 The widened request

[`status.c`](../../apps/wireless/components/gopro/open_gopro_ble/status.c)
currently sends a fixed 3-byte packet. It becomes:

```c
/*
 * GetStatusValue request (11 bytes):
 *   [0]  0x0A  GPBS header (general, len = 10)
 *   [1]  0x13  cmd_id = GetStatusValue
 *   [2]  0x0A  Encoding                     (recording flag)
 *   [3]  0x01  BatteryPresent               (added later)
 *   [4]  0x02  InternalBatteryBars          (== 4 means charging)
 *   [5]  0x06  Overheating
 *   [6]  0x21  PrimaryStorage               (SD health enum)
 *   [7]  0x23  RemainingVideoTime           (4-byte BE, seconds)
 *   [8]  0x44  GpsLock                      (added later)
 *   [9]  0x46  InternalBatteryPercentage
 *   [10] 0x55  Cold
 */
static const uint8_t k_get_status_pkt[11] = { ... };
```

`GetStatusValue` accepts an arbitrary list of status IDs in one request, so
this stays a single write and a single response — **no change to request rate
or round-trip count**. The general GPBS start-packet header carries lengths up
to 31, so the request remains a one-packet write with room to spare.

The *response* grows from ~5 bytes to 32 (26 before the last two were added):

```
[0x13][0x00]
[0x0A][0x01][enc]
[0x02][0x01][bars]
[0x06][0x01][overheating]
[0x21][0x01][storage]
[0x23][0x04][4 bytes BE seconds]
[0x46][0x01][pct]
[0x55][0x01][cold]
[0x01][0x01][battery present]
[0x44][0x01][gps lock]
(in the order requested)
```

32 bytes exceeds the 20-byte payload of an unnegotiated 23-byte ATT MTU, so on
a connection that never negotiates up the response arrives as a GPBS
extended-13 start packet plus one continuation. (An intermediate draft of this
design fit in a single packet at 17 bytes; the two thermal statuses push it
back over.) This needs no work:
[`query.c`](../../apps/wireless/components/gopro/open_gopro_ble/query.c)
already reassembles all three start-header forms and sequences continuations
per slot *and* per channel. `GPBS_MAX_RESPONSE_LEN` (512) is untouched, by well
over an order of magnitude.

### 7.2 Parsing

`gopro_status_handle_response()` is already a generic `[id][len][value]` walker
with a bounds check per entry. The change is additional `else if` arms. Four
need care:

- **ID 35** — read `len` (expect 4), decode big-endian into a `uint32_t`,
  divide by 60 and clamp per §5.4. Accept a shorter `len` by decoding the
  bytes present as a big-endian integer of that width rather than rejecting;
  firmware variation here is cheap to absorb.
- **ID 33** — map the camera enum to `camera_sd_state_t`, mapping both `0xFF`
  (signed −1) and any unrecognised value to `CAMERA_SD_UNKNOWN`.
- **ID 2** — read *only* to derive `charging` (`== 4`). Do not use it as a
  battery level; status 70 is the level. A reviewer seeing status 2 parsed
  without its 0–3 range being stored should read that as intentional.
- **ID 6** — any non-zero value sets the overheating bit. The latch is *not*
  updated here; that happens in `cam_core` (§5.3), because this handler runs
  on the NimBLE host task and has no access to the slot record.

The walker's existing `if (pos + len > body_len) break;` guard covers the new
entries without modification.

**Log on change, not on every poll.** Follow the existing
`"recording → ACTIVE"` pattern for the thermal bits specifically — an
`ESP_LOGW` when overheating goes true is worth having in the device's own log
ring ([`log-capture.md`](log-capture.md)) independently of the CAN frames,
since it is the same diagnostic question asked of a different log.

### 7.3 Concurrency

`ctx->cached_status` is currently lock-free on the stated grounds that a
single aligned enum write is atomic on Xtensa LX7, and it is written by the
NimBLE host task while read by the cam_core mismatch poll and the CAN TX
timer. **A multi-field telemetry struct does not inherit that property** — a
reader could see a new battery percentage alongside a stale minutes figure, or
a torn 16-bit value.

Resolution: store the fields as **separate `_Atomic` scalars on the context**,
not as a struct.

```c
/* Telemetry cache — written by the status-response handler on the NimBLE
 * host task, read by drv_get_telemetry from the CAN TX timer.  Each field
 * is independently atomic; there is deliberately no cross-field invariant,
 * so a reader that observes a new battery % beside a 5-s-old remaining-time
 * figure is correct, not torn.  See camera-telemetry.md §7.3. */
_Atomic uint8_t  tele_batt_pct;   /* 0-100 or CAMERA_BATT_PCT_UNKNOWN */
_Atomic uint8_t  tele_flags;      /* bit0 charging, bit1 overheating, bit2 cold */
_Atomic uint8_t  tele_sd_state;   /* camera_sd_state_t */
_Atomic uint16_t tele_rec_min;    /* minutes or CAMERA_REC_MIN_UNKNOWN */
```

This is the right trade because **there is no cross-field invariant to
protect**. Battery percentage, thermal state and remaining time are
independent measurements that happen to arrive in the same packet; no consumer
derives anything from their mutual consistency. Per-field atomicity is
therefore sufficient, and it avoids the alternative — taking a lock inside
`drv_get_telemetry`, which `cam_core` invokes *while holding its own lock*, in
a path the vtable contract requires to be non-blocking
([`cam_core.h`](../../components/cam_core/include/cam_core.h), "Drivers'
vtable methods are invoked with the cam_core lock held — they must be
non-blocking").

The three live flags share one byte so that `charging`, `overheating` and
`cold` can't be observed in an inconsistent combination — they are read from
one response and belong together. The *latch* is not in this byte: it lives a
layer up, under the cam_core lock (§5.3).

Initialise all four to their unknown sentinels. The context is zeroed at
allocation, so `tele_batt_pct` and `tele_rec_min` need explicit initialisation
at slot setup — zero means "0%" and "0 minutes left", which is precisely the
misread §5.2 exists to prevent. **This is the easiest bug to introduce in the
whole change.** `tele_flags` and `tele_sd_state` are correct at zero (all
flags clear, `CAMERA_SD_UNKNOWN`), which makes the two that aren't easier to
overlook, not harder.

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
 * charging, thermal, SD state, recordable minutes).  Same contract as
 * get_recording_status: invoked under the cam_core lock, must not block.
 * A driver with no telemetry source leaves this NULL and cam_core reports
 * all-unknown (the USB driver today; the RC driver implements the entry but
 * reports unknown for a model it does not poll).  Does NOT populate overheat_latched — that
 * is cam_core's, since it must outlive this driver's context.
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
 * implement get_telemetry all yield all-unknown (§5.2) — except
 * overheat_latched, which reflects the slot's sticky flag regardless (§5.3).
 *
 * Side effect: folds a live overheating observation into the slot's latch.
 * Called at a steady 5 Hz from can_manager's TX timer.  Safe from any task.
 */
void cam_core_get_telemetry(int idx, camera_telemetry_t *out);
```

Shape, under the lock throughout:

1. `valid_idx(idx)` → else all-unknown, return.
2. `lock()`.
3. If registered, ready, has a driver, and `get_telemetry != NULL`: call it,
   then set the latch if it says `overheating`, or clear it if it doesn't and
   the camera's recording state is known (§5.3).
4. Otherwise: fill all-unknown. **Leave the latch alone** — holding it through
   a disconnect is the point.
5. `out->overheat_latched = sl->overheat_latched;` in both branches.
6. `unlock()`.

Gate the live fields on `sl->ready` exactly as `cam_core_get_can_state` does,
so a slot whose state is `CAMERA_CAN_STATE_DISCONNECTED` never shows a
confident battery percentage. The latch is the single deliberate exception.

**On locking, and a nearby pre-existing marker.** `cam_core_get_telemetry`
calls the driver *under* the lock. That is permitted — the vtable contract
requires `get_telemetry` to be non-blocking — and it is required here anyway,
since the latch update touches the slot record. It also matches what
`cam_core_get_can_state` already does.

The `REVIEW[cam_core:C1]` marker in `cam_core.c` flags the
snapshot-then-unlock-then-call pattern on the **shutdown helpers**
(`cam_core_invoke_sleep`, `cam_core_invoke_terminate_link`,
`cam_core_teardown_slot`), not on the query functions. This design neither
inherits nor worsens that; fixing C1 stays out of scope.

### 8.3 Packing

A new pure-logic file, `components/cam_core/telemetry_pack.c`, with no ESP-IDF
headers, declared in `camera_types.h`:

```c
/* Seconds (GoPro status 35) → the whole-minute uint16 the frame carries.
 * Truncates, and clamps to CAMERA_REC_MIN_MAX so a large figure can never
 * read as CAMERA_REC_MIN_UNKNOWN.  Called by the BLE status parser. */
uint16_t telemetry_minutes_from_seconds(uint32_t seconds);

/*
 * Pack one camera's telemetry plus its recording state into the 8-byte CAN
 * payload defined in camera-telemetry.md §6.3.  A NULL `tele` yields a
 * well-formed all-unknown frame (still carrying rec_state), so a caller that
 * cannot read a slot never puts stale stack bytes on the bus.  No side
 * effects, no platform dependencies (§23.2).
 */
void telemetry_pack_camera(const camera_telemetry_t *tele,
                            camera_can_state_t        rec_state,
                            uint8_t                   out[8]);
```

One pack function rather than two, and it takes a single camera rather than an
array — the camera-major layout means the packer has no cross-slot concerns at
all, which makes it markedly simpler to test than the field-major version it
replaces.

Two supporting details settled during implementation:

- **`camera_can_state_t` moved from `cam_core.h` to `camera_types.h`.** The
  packer needs it and `cam_core.h` pulls in `esp_err.h` / `esp_timer.h`, which
  a host test cannot compile. `cam_core.h` includes `camera_types.h`, so every
  existing user is unaffected.
- **The bus values are `#define`s in `camera_types.h`** (`CAMERA_CAN_STATUS_*`,
  `CAMERA_CAN_BATT_*` and friends) rather than literals in the packer, so the
  packer and the host tests cannot disagree about them. (They replaced the flag
  bit masks when the layout changed.)

Splitting it out is what makes the wire format host-testable (§11.1), and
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
    CAN_CH_CAM_TELEMETRY_BASE,   /* new — occupies a block, see §6.2 */
    CAN_CH_COUNT,
} can_channel_id_t;
```

Appended, not inserted, so the existing NVS keys and the packed-`u32` format
are untouched and no migration is needed. The new key is simply absent on an
upgraded device and falls back to the default through the existing
`ESP_ERR_NVS_NOT_FOUND` path.

| Addition | Location |
|---|---|
| `CHANNEL_DEFAULTS` entry `0x610` std | [`can_manager.c:139`](../../components/can_manager/can_manager.c) |
| `NVS_KEY_CH_TELBASE` `"ch_telbase"` | `can_manager.c` NVS key block |
| `CHANNEL_NVS_KEYS` entry | [`can_manager.c:146`](../../components/can_manager/can_manager.c) |
| `RX_DISPATCH` entry — **`NULL`**, TX-only | [`can_manager.c:445`](../../components/can_manager/can_manager.c) |
| `CHANNEL_JSON_KEYS` `"cam_telemetry_base"` | [`api_settings.c:126`](../../components/http_server_core/api_settings.c) |

The RX dispatch table carries a `NULL` for TX-only channels and the lookup
loop skips them, so they need no special handling. Note the consequence: an
inbound frame whose id equals the base is claimed by this channel and
dropped rather than falling through — worth one line in the README. (When
this was written `cam_status` was the only TX-only entry. Today they are the
telemetry base and the controller status frame.)

### 9.2 Range validation

`can_manager_set_channel` gains a branch for the base channel implementing
§6.4 rules 1–2 (range fits the IDE, lower bound). Cross-channel overlap
(rule 3) stays the API handler's job, consistent with the existing split
documented in [`can_manager.h`](../../components/can_manager/include/can_manager.h).

`api_settings.c`'s collision check changes from an all-pairs scalar comparison
to scalar-vs-scalar plus scalar-vs-range. Everything else in that handler —
merge, range validation, reset-to-defaults — is already a loop over
`CAN_CH_COUNT` and picks the new channel up for free.

A small helper keeps the arithmetic in one place:

```c
/* Consecutive identifiers the channel claims from its configured id: 1 for
 * every scalar channel, CAMERA_MAX_SLOTS for the telemetry base. */
uint8_t can_manager_channel_span(can_channel_id_t ch);
```

Exported rather than kept private because the settings API needs it to reject
a bad base with a specific message, and reports it to the web UI as `span`
(§10.1) so the block width has exactly one definition.

### 9.3 TX timer

`tx_timer_cb` ([`can_manager.c:486`](../../components/can_manager/can_manager.c))
gains a per-slot loop after the existing frame. Factor the frame-build and
transmit into a local helper rather than duplicating it:

```c
static void tx_frame(uint32_t id, bool extended, const uint8_t *data, uint8_t dlc);
```

```c
uint8_t status[CAMERA_MAX_SLOTS];
const can_channel_t tel = s_channels[CAN_CH_CAM_TELEMETRY_BASE];

for (int i = 0; i < CAMERA_MAX_SLOTS; i++) {
    camera_can_state_t st = cam_core_get_can_state(i);

    camera_telemetry_t t;
    cam_core_get_telemetry(i, &t);

    uint8_t payload[8];
    telemetry_pack_camera(&t, st, payload);
    tx_frame(tel.id + (uint32_t)i, tel.extended, payload, 8);
}
```

**Revised by §6.6.** This loop also built a `status[]` array for a trailing
`cam_status` frame, and this paragraph claimed that reading
`cam_core_get_can_state(i)` once per slot and using it for both that byte and
byte 3 made the duplication incapable of drifting. The shipped code did not
do that — it called the getter once in each of two separate loops — and the
frame is now gone. The timer has since changed again: it sends one frame per
tick, chosen by the pure `tx_schedule.c`, rather than looping over the slots.

Both existing guards must cover every frame:

- `if (!s_can_tx_enabled) return;` — the bus-off gate.
- The shutdown-complete check. Every telemetry frame must stop, or a
  RaceCapture watching the block would see the controller as alive after
  shutdown.

  **Revised after this design shipped.** This originally read
  `if (shutdown_manager_get_state() == SHUTDOWN_STATE_COMPLETE) return;`,
  on the grounds that [`shutdown.md`](shutdown.md) §6.3 makes CAN silence the
  shutdown indicator. Going straight to silence turned out to freeze every
  channel on its last received value — a battery reading 2 bars forever on a
  camera that is switched off. Reaching `COMPLETE` now transmits a short
  all-off burst first, each telemetry frame packed by
  `telemetry_pack_camera()` with `NULL` for the readings, and *then* goes
  quiet. See the rewritten `shutdown.md` §6.3 for why. The
  structural point above is unchanged: both guards still sit at the top of
  the callback and cover every frame.

Both guards sit at the top of the callback and precede the loop, so this falls
out naturally — but it is worth an explicit review check, because a `return`
placed inside the loop would silently break the shutdown contract.

This takes the cam_core lock twice per slot per tick — eight acquisitions per
tick, 40 per second. Not worth optimising into a combined accessor: the lock
is uncontended in steady state, it is recursive, and the existing code already
pays it per slot for `cam_core_get_can_state`.

**Every frame must come from the static TX pool, never a stack local.**
`twai_node_transmit()` is zero-copy: it keeps the caller's `twai_frame_t *`
and the `buffer` pointer inside it. With the controller idle it transmits
synchronously, so a stack-local frame appears to work; with the controller
busy it queues the *pointer* and the TX-done ISR dereferences it later, by
which time the callback's stack frame is gone. That crash was diagnosed and
fixed for `cam_status` in #44 (`twaifd_len2dlc` assert / `LoadProhibited` in
`_node_start_tx_batch_from_isr`), and the telemetry frames had the same defect
— worse, since the per-slot loop both queued four frames per tick and reused
one stack buffer across iterations. `can_manager.c` now holds a single
round-robin pool, `tx_pool_take()` hands out a slot and its payload buffer,
and both frame kinds draw from it. Two consequences for anyone extending this
callback: take a pool slot for a new frame, and if a channel ever carries more
than `CAMERA_TELE_FRAME_LEN` bytes, widen `CAN_TX_PAYLOAD_MAX` — a
`_Static_assert` fails the build rather than letting a payload overrun its
pool row. The pool is `CAN_TX_QUEUE_DEPTH + 2` deep, which bounds the
driver's outstanding references (queue depth plus one in flight) regardless of
how many frames a tick produces.

---

## 10. Web UI

### 10.1 Settings modal

One new row, following §7 of
[`can-id-configuration.md`](can-id-configuration.md).

- **`index.html`** — one more `.settings-row.can-channel-row` in the CAN-BUS
  modal, `data-channel="cam_telemetry_base"`, labelled **Camera Telemetry
  Base (TX)**. Copy an existing row; the markup is uniform.
- **`app.js`** — append `'cam_telemetry_base'` to `CAN_CHANNEL_KEYS`
  ([`app.js:188`](../../apps/wireless/web_ui/app.js)) and add its default to
  the fallback map ([`app.js:368`](../../apps/wireless/web_ui/app.js)).
- **The UI does not hardcode the block width.** `GET /api/settings/can`
  reports a read-only `span` per channel — `1` for the scalar channels,
  `CAMERA_MAX_SLOTS` for the base — and the client derives its range hint and
  overlap check from that. Without it, `CAMERA_MAX_SLOTS` would need a second
  copy in JavaScript, and raising the slot count would silently leave the UI
  validating a block narrower than the one the firmware transmits. `POST`
  ignores the field. A client that sees no `span` (older firmware) falls back
  to `1`, which is exactly the pre-telemetry behaviour.
- **Computed-range hint.** Beneath the row, render the block the base
  occupies — "Uses `0x610`–`0x613` (4 cameras)" — recomputed as the operator
  types. This is what makes §6.2's "place it with headroom" actionable
  instead of a documentation footnote.
- **Collision rendering.** The live collision check must highlight an overlap
  against the *range*, with the concrete message from §6.4 rule 4.

Net effect on the modal: six rows, one fewer than the previous revision's
seven, and it stays six however many cameras the firmware grows to support.

### 10.2 Camera cards — ships in the same release

`camera_slot_info_t` has carried a `/* Future additions: battery_pct,
storage_remaining_mb, ... */` placeholder since the original design. This
change fills it in:

- Add `camera_telemetry_t telemetry;` to `camera_slot_info_t`
  ([`camera_manager.h`](../../apps/wireless/components/camera_manager_wireless/include/camera_manager.h)).
  (The `/* Future additions */` placeholder this was to replace had already
  been dropped as the struct grew; the field is simply appended.)
  **In-RAM only — not persisted**, so
  `CAMERA_NV_SCHEMA_VERSION` is untouched and no flash erase or re-pair is
  needed on upgrade.
- Populate it in `camera_manager_get_slot_info` via `cam_core_get_telemetry`.
- Emit it in `/api/paired-cameras`
  ([`api_cameras.c:203`](../../apps/wireless/components/http_server_wireless/api_cameras.c)).
  Note the handler builds JSON with a bounded `snprintf` into a fixed
  `BUF_SIZE` buffer and **breaks out of the loop on truncation** — several
  more fields per camera across four cameras is a meaningful addition to the
  worst-case row. Re-check the budget against four configured cameras with
  32-character names, and raise `BUF_SIZE` if it's close.
- Render on each camera card.

JSON shape, chosen so absent data is `null` rather than a sentinel the
frontend has to know about:

```json
"telemetry": {
  "battery_pct": 87,          // null when unknown
  "charging": false,
  "overheating": false,
  "overheat_latched": false,
  "cold": false,
  "sd_state": "ok",           // unknown|ok|full|removed|format_error|busy|swapped
  "minutes_remaining": 142    // null when unknown
}
```

Translating `0xFF` / `0xFFFF` to `null` at the API boundary keeps the sentinel
convention where it belongs — on the CAN wire, where a null isn't expressible
— instead of leaking it into the UI.

**The wired variant omits the object entirely.** `gopro_usb` implements no
`get_telemetry`, so an all-unknown object would cost bytes and render nothing;
[`api_camera_wired.c`](../../apps/wired/components/http_server_wired/api_camera_wired.c)
leaves it out, as it already does for the re-pair fields, and the card
renderer treats absent and all-unknown identically. Nothing in the UI forks on
variant.

**Buffer budget.** The handler's `BUF_SIZE` was a flat 1536 with a per-row
estimate of ~330. The real row with telemetry is **459 bytes**, so four
cameras need 1842 — it would have overflowed, and this handler's response to
overflow is to stop emitting rows, i.e. a camera quietly missing from the UI.
`BUF_SIZE` is now `CAMERA_MAX_SLOTS × 576`, so the slot count drives it, and
the truncation path logs a warning instead of failing silently.

Card display:

- A battery pill: an inline battery glyph whose fill tracks the percentage,
  then the number. While charging the glyph carries a bolt instead of a level,
  because the camera's own indicator hides the level while it charges (§4.4) —
  drawing a bar there would be inventing one. An unreported percentage draws
  an empty cell, not a flat one.
- A remaining-time line formatted as `2h 22m` rather than raw minutes.
- When `sd_state` is anything other than `ok`, show that instead of the time
  — "SD card full" is the useful message, and "0m left" beside it is noise.
  Both that pill and the remaining-time pill carry the SD glyph, since both
  are statements about the card and only one of them is ever on screen.
- **"0m left" is amber**, not the neutral grey of "2h 22m left". A card with
  no minutes on it records nothing even though the camera still reports the
  card itself as `ok`. It stays a *remaining-time* pill and only the colour
  changes — the figure is still the useful one, and §4.2 means a preset change
  can move it back off zero, so it is a warning and not a verdict. The badge
  and the Record button are untouched in this case for the same reason: the
  firmware still commands such a camera.

#### No card: one state, said three times on the same card

`sd_state == "removed"` is the one telemetry value the firmware acts on — it
withholds the shutter command entirely
([`camera-manager.md`](camera-manager.md) §13.3c) — so the card says so in the
three places an operator's eye lands, all in the same orange (`#b26a00`):

| Where | Normally | With no card |
|---|---|---|
| Status badge, top of the card | green **Idle** | orange **No SD**, with the warning triangle |
| Record button, bottom of the card | green, live | greyed out and disabled, with the reason on hover |
| Card pill | "2h 22m left" | amber **No SD card** |

- **The badge substitution replaces `idle` and nothing else.** On any other
  status the camera's own state is the more important message — "Not
  Connected" and "Needs Re-pair" are already actionable — and a `recording`
  camera must never have the fact that it is rolling hidden behind a card
  warning. "Idle" is the one label that is strictly true and operationally
  useless here: it is the same word, in the same green, as a camera that will
  record the moment it is asked. `no_sd` is therefore a **card-level
  substitute, not an API status**; `/api/paired-cameras` is unchanged and
  still reports `idle`, because that is what the camera reports.
- **The button is greyed out, not hidden.** A button that vanishes reads as a
  bug in the page; a disabled one with a reason on hover reads as a problem
  with the camera, which is what it is. It is disabled for Stop as well as
  Record, because the firmware gate does not distinguish either — a camera
  reporting `recording` with no card is self-contradictory and should not
  happen, and if it ever does, a disabled Stop tells the truth about what the
  controller will send.
- **The pill keeps the ordinary amber** rather than escalating to red. The
  badge and the button now carry the signal, and a third, louder colour for
  the same condition would make one problem look like two.
- `SD_STATE_BLOCKS_SHUTTER` and `camShutterBlocked()` in `app.js` mirror
  `telemetry_sd_blocks_recording()`, and like it they **fail open**: a camera
  that has reported nothing about its card (no telemetry object at all on the
  wired variant, a Hero 3, a slot whose first poll has not landed) renders
  exactly as before. The UI must never grey out a button the controller would
  have honoured. A state added to one side and not the other leaves the page
  telling the operator the opposite of the truth.
- The glyphs are inline SVG using `currentColor`, matching the existing
  status icons, so the low-battery and SD-warning colours tint them with no
  extra rule.
- **A thermal badge when `overheating` or `overheat_latched` is set.** These
  render differently on purpose: live overheating is a present-tense warning,
  while a latched flag on a disconnected camera reads as "last seen
  overheating" — that distinction is the whole value of §5.3 and it should be
  visible, not collapsed into one icon.

**This is the only part of the change an operator can verify without a CAN
analyser**, which makes it disproportionately valuable during bring-up
(§11.3) — it is how the §4.7 model-coverage question gets answered in the
field rather than on the bench.

---

## 11. Implementation plan

Smallest viable slices, in order. Each is one PR-sized change.

### 11.1 cam_core — types and packer

- `camera_telemetry_t`, `camera_sd_state_t`, sentinels, and
  `telemetry_pack_camera` declared in `camera_types.h`.
- `components/cam_core/telemetry_pack.c`.
- Host test `tests/host/test_telemetry_pack.c` + `add_host_test` entry.

Pure addition, no behaviour change, no caller yet. Lands with its own tests
green via `.\dev.ps1 host-test`.

Test cases:

- All-unknown in → `0xFF`, `0xFFFF`, zero flags, `CAMERA_SD_UNKNOWN` out.
- Battery at 0, 1, 100; the `0xFF` sentinel distinct from 0.
- Each flag bit individually, to pin bit positions: charging only →
  `byte1 == 0x01`; overheating only → `0x02`; cold only → `0x04`; latched
  only → `0x08`.
- Overheating live *and* latched together → `0x0A`, since that is the
  normal steady state while a camera is cooking.
- Latched set while all live fields are unknown → the disconnected-after-
  overheat case from §5.3, which is the single most important behaviour in
  this file.
- Little-endian byte order on a value with distinct bytes: 300 →
  `0x2C 0x01`.
- The `0xFFFE` clamp, and 0 minutes distinct from unknown.
- Recording state round-trips into byte 3 for all four enum values.
- Bytes 6–7 are zero, and flag bits 4–7 are zero.

(The tests were rewritten for the current layout; see
[`can-channel-states.md`](can-channel-states.md) §7.)

Worth a test of its own: **unknown must not be confused with zero**, per the
§5.2 contract. That is what a careless refactor breaks silently.

### 11.2 cam_core — vtable entry, accessor and latch

- Nullable `get_telemetry` on `camera_driver_t`.
- `overheat_latched` on `cam_core_slot_t`.
- `cam_core_get_telemetry()` per §8.2, calling under the lock and folding the
  latch.

Still no behaviour change — no driver implements the entry, so every slot
reports all-unknown with the latch clear.

### 11.3 open_gopro_ble — acquisition

- Status-ID defines in `open_gopro_ble_spec.h`, documented in the same style
  as the existing `GOPRO_STATUS_ID_WIRELESS_BAND` block, including the
  big-endian note on 35, the "no dedicated charging status" note on 2, and
  the "no numeric temperature exists" note on 6.
- `_Atomic` cache fields on `gopro_ble_ctx_t`, **initialised to the unknown
  sentinels** at context creation in `driver.c` (§7.3).
- Widened `k_get_status_pkt` and the new TLV arms in `status.c`, with
  log-on-change for the thermal bits (§7.2).
- `drv_get_telemetry` + the vtable entry in `driver.c`.

First slice with observable behaviour. Verify with the log-on-change output
against each camera generation on the bench **before** the CAN frames exist —
this is where §4.7's model-coverage question gets answered, and reading a log
line beats bisecting a CAN frame.

Three things to confirm specifically on the bench here:

- ~~A plugged-in camera reports status 2 == 4 while charging~~ — **confirmed
  2026-12-11** on a Hero7 (charging) alongside a Hero9 (not), §4.4. The
  "stops once full" half is still unobserved.
- ~~Status 6 is reported at all on each generation~~ — **confirmed
  2026-12-11** for Hero9 and Hero7; both reported all six statuses, §4.7.
  Hero5/6/8 remain untested for want of hardware.
- **How much warning status 6 gives** before a hot camera stops recording
  (§4.5) — **still open.** This determines whether live warning is ever worth
  revisiting, and it needs a genuinely hot camera; the other two questions
  were answerable from a cold bench, this one is not.

### 11.4 can_manager — the telemetry block

- Enum, default, NVS key, `NULL` RX dispatch entry.
- `can_manager_channel_span()` + range validation (§9.2).
- `CHANNEL_JSON_KEYS` entry and the scalar-vs-range collision check in
  `api_settings.c`.
- `tx_timer_cb` per-slot loop via `tx_frame` (§9.3).
- `can_manager/README.md` protocol table: the block, its derivation from the
  base, the full byte layout, the little-endian statement, the sentinel
  values, the new NVS key, and the base-claims-inbound-frames note.
  Also the integrator-facing caveats that will otherwise read as bugs — that
  `charging` drops to 0 once a plugged-in camera is full (§4.4), that
  remaining minutes tracks the active preset rather than free space (§4.2),
  and that `overheat_latched` persists across a disconnect by design (§5.3).

### 11.5 web_ui — settings row

Per §10.1, including the computed-range hint and range collision rendering.

### 11.6 Camera cards

Per §10.2. Ships in this release — not optional.

### 11.7 Docs

- This document's status → Implemented, with a "what shipped vs. what's in
  §11" note if anything deviated, following the precedent at the top of
  [`can-id-configuration.md`](can-id-configuration.md).
- `camera-manager.md` §24: strike the "Live telemetry" open item, point at
  this doc. §9: replace the `/* Future additions */` comment and document the
  new `telemetry` field on `camera_slot_info_t`.
- `can-id-configuration.md` §2: the channel count is no longer four, and one
  channel is now a range rather than a scalar. A short note pointing here is
  enough — don't rewrite that document.
- `http-api.md`: the new `telemetry` object on `/api/paired-cameras`, and the
  read-only `span` field now reported per channel by
  `GET /api/settings/can` (§10.1).
- `CHANGELOG.md` under `[Unreleased] / Added`.

---

## 12. Edge cases

| Case | Behaviour |
|---|---|
| Upgraded device, no NVS key for the base | Falls back to `0x610` through the existing not-found path. No migration, no re-pair, no flash erase. |
| Camera firmware omits a requested status ID | Entry absent from the response; cached field stays at its unknown sentinel. Other fields in the same response are unaffected. |
| Camera disconnects mid-session | `sl->ready` goes false; live fields report sentinels. **`overheat_latched` is held** (§5.3). Byte 3 reports `DISCONNECTED`. |
| **Camera overheats, stops recording, powers off** | Byte 3 goes to `DISCONNECTED`, live flags clear, `overheat_latched` stays set. This is the trace the feature exists to produce. |
| Camera overheats, cools, reconnects, reports clean | Latch clears on that first clean report. The log retains the earlier window. |
| Overheated camera never comes back | Latch stays set for the rest of the session, until the slot is removed or the controller reboots. |
| Controller reboots after an overheat | Latch clears — it is in-RAM by design. The record lives in the RaceCapture log. |
| Slot never configured | All-unknown, latch clear, frame still transmitted (§6.5). Byte 3 reports `UNDEFINED`, which is what distinguishes it from a camera that is merely disconnected. |
| Camera reports `PRIMARY_STORAGE` = −1 (`0xFF`) | Maps to `CAMERA_SD_UNKNOWN` (0), not 255. |
| Camera reports an unrecognised `PRIMARY_STORAGE` value | Maps to `CAMERA_SD_UNKNOWN`. Log once at DEBUG with the raw value. |
| Status 2 reads 4 (charging) | `charging` true; battery level still from status 70, unaffected. |
| Camera plugged in, battery full | `charging` goes **false** while still powered. Correct per §4.4, and the expected steady state for a hardwired install. |
| Camera generation never reports status 2 == 4 | `charging` stays false on that model permanently. Record in §4.7; there is no fallback signal. |
| Camera generation never reports status 6 | Thermal diagnosis unavailable on that model. Record in §4.7. |
| Operator changes resolution / preset mid-session | `minutes_remaining` steps sharply with no SD change. Expected (§4.2), not a fault. |
| SD card removed | `sd_state` = `CAMERA_SD_REMOVED`. `minutes_remaining` is whatever was last reported — consumers gate on `sd_state`, and the UI does (§10.2). |
| Remaining time > 65534 min | Clamped to `0xFFFE`, never `0xFFFF`. |
| Remaining time < 60 s | Reports 0 minutes. Distinct from unknown. |
| Base set so the block would exceed the IDE range | Rejected at the API with §6.4 rule 1. Never reaches the TWAI driver. |
| Base set so the block overlaps a scalar channel | 400 with the concrete overlap message (§6.4 rule 4). Nothing persisted. |
| Inbound frame arrives on the base id | Claimed by the TX-only channel and dropped rather than falling through to another handler. Documented in the README. |
| Base set to an extended id | Persists; next boot transmits the whole block with `ide=1`. |
| `CAMERA_MAX_SLOTS` raised to 8 | Block grows automatically; **`CAN_TX_QUEUE_DEPTH` 8 becomes insufficient at 9 frames/tick** (§6.5), and NimBLE connections are the real blocker (§6.6). |
| Response fragments across ATT notifications | Reassembled by `query.c`'s existing per-slot, per-channel GPBS reassembly. Expected at default MTU now (§7.1). |
| Band query in flight when a periodic response arrives | Disjoint — `band_bridge_signal` only fires on `id == 0x4C`, never requested by the periodic poll (§7.4). |
| Bus enters BUS_OFF | All frames suppressed by the existing `s_can_tx_enabled` gate; resumed together. |
| `SHUTDOWN_STATE_COMPLETE` | All frames carry the all-off encoding for a 5-tick burst, then go silent together — last-value consumers settle on "off", and the CAN-silence indicator still follows ([`shutdown.md`](shutdown.md) §6.3). |
| `SHUTTING_DOWN` (not yet complete) | Frames continue, showing slots transitioning as cameras are slept. |
| `/api/paired-cameras` row grows past `BUF_SIZE` | Existing handler breaks out of the loop on truncation, dropping later cameras. Budget re-checked in §10.2. |
| USB slot, or an RC slot whose model is not gpControl-capable | All-unknown, latch clear. The USB driver leaves `get_telemetry` NULL; the RC driver implements it but its cache stays at the unknown encoding for a camera it never polls ([`gopro-http-status.md`](gopro-http-status.md) §4). |
| Hero 4-class RC slot | Battery **bars** (not a percentage), charging, overheating, SD state, minutes. `cold` is always false — that status does not exist on this surface. |

---

## 13. Open items (deferred)

- **Live thermal warning.** Depends entirely on the §11.3 bench measurement
  of how much warning status 6 gives. If it is minutes rather than seconds, a
  web-UI warning or a dedicated CAN alarm bit becomes worth designing. If it
  is seconds, this stays closed permanently and diagnosis is the only honest
  use.
- **Wired/USB variant.** Nearly free when wanted:
  [`gopro_usb.c:151`](../../apps/wired/components/gopro_usb/gopro_usb.c)
  already downloads the **entire** `/gopro/camera/state` JSON and reads only
  key `"10"`. The same statuses appear there as numeric keys `"2"`, `"6"`,
  `"33"`, `"35"`, `"70"`, `"85"`. Implementing `get_telemetry` on that driver
  is roughly a dozen lines of extra cJSON lookups plus the same scaling
  helper. The wired app would also need `can_manager_init()` uncommented,
  which is a separate decision.
- ~~**RC-emulation telemetry.**~~ **Done, and the reasoning here was wrong.**
  This entry claimed Hero 4 exposes only battery and clock via the `YY` UDP
  opcode, with no SD-space or thermal equivalent known. In fact Hero 4-class
  cameras serve `/gp/gpControl/status` over HTTP with battery (status 2), SD
  state (33), recordable seconds (35) and a thermal flag (6) — the data was
  behind HTTP, not UDP. Implemented for Hero 4 Black/Silver; see
  [`gopro-http-status.md`](gopro-http-status.md). Hero 3-class genuinely has
  nothing, for the reason in §2.
- **Absolute SD space** (status 54, `Int64ub` kB). Superseded by remaining
  minutes. If a consumer later wants capacity *alongside* time — to tell
  "nearly full card" from "high-bitrate preset", which minutes alone cannot
  distinguish (§4.2) — it now fits in a camera's spare bytes 6–7 with **no
  new CAN identifier**, which is exactly the flexibility §6.1 was chosen for.
- **"USB connected" / externally powered** (status 115). Declined for v1.
  Fits a spare byte if the need appears.
- **Sparse transmission.** Skipping frames for unconfigured slots, rejected in
  §6.5 for predictability. Worth revisiting only for a high-camera-count
  install on a slow bus.
- **Camera count past four.** Not blocked by this design, but gated on
  NimBLE connection capacity and RF coexistence — see §6.6 for the full list.
- **Threshold alarms on the controller.** Explicitly rejected (§1).
  RaceCapture already does threshold logic well.
