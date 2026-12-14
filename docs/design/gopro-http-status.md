# Camera telemetry over the legacy gpControl HTTP API

Status: **implemented, not yet hardware-verified.** Every encoding below marked
"inferred" is read from documentation, not from a camera this project has
tested. §8 is the verification list.

Related: [`camera-telemetry.md`](camera-telemetry.md) owns the telemetry
contract — the struct, the CAN frame, the sentinels, the overheat latch. This
document owns one *source* for it: the `/gp/gpControl/status` endpoint on
Hero 4-class cameras. [`camera-manager.md`](camera-manager.md) §17 owns the
RC-emulation transport this rides on.

---

## 1. Why

Telemetry shipped for the BLE / Open GoPro generations only. RC-emulation
cameras reported all-unknown, and `camera-telemetry.md` §2 listed them as an
explicit non-goal on the grounds that Hero 4 exposes only battery and clock,
over a UDP opcode nobody had implemented.

**That premise was wrong.** A Hero 4 in Smart-Remote mode runs the same
`/gp/gpControl` HTTP server this project already drives for
`setup/date_time` and `system/sleep`, and `GET /gp/gpControl/status` returns
battery, SD state, recordable minutes and a thermal flag. The data was there
the whole time, behind HTTP rather than UDP.

Hero 4 is the target because it is what operators actually run: it is the most
robust body GoPro made for a permanent vehicle install, and it sat on the one
transport that reported nothing. A Hero 4 on the bus stops being a camera you
can only start and stop, and becomes one whose battery and card you can read in
a RaceCapture log and on its web-UI card — through the same frame layout and
the same API shape as a Hero 9.

## 2. Scope

**In:** battery level, charging, overheating, SD state and recordable minutes,
for Hero 4 Black and Silver, fed into the existing telemetry pipeline.

**Out:**

- **Recording state.** Status 8 reports recording/processing and is
  deliberately not read — see §5.
- **Hero 3-class and Hero 2.** Not deferred; impossible. See §4.
- **Absolute card space** (status 54, kB). Superseded by recordable minutes,
  exactly as on the BLE path (`camera-telemetry.md` §4.2).
- **Settings.** The response carries a whole `settings` object. Nothing reads
  it, and §6 is about why that matters.

## 3. The endpoint

```
GET http://<camera-sta-ip>/gp/gpControl/status
```

Served on the IP our SoftAP leased the camera, not on `10.5.5.9` — the camera
is a station on our AP, not an AP itself. Response:

```json
{ "status": { "1": 1, "2": 2, ... }, "settings": { "2": 9, ... } }
```

Both objects are keyed by **decimal strings**, not integers — `"35"`, not `35`.

### 3.1 Status IDs read

| ID | Meaning | Encoding | Maps to | Confidence |
|---|---|---|---|---|
| 1 | internal battery present | 0 = none, 1 = present | gates both battery fields | documented |
| 2 | internal battery level | 0–3 bars, **4 = charging** | `batt_bars`, `charging` | documented |
| 6 | `system_hot` | 0/1 | `overheating` | **inferred** — named only in the Hero 5 docs, but the key is present in Hero 4 captures |
| 33 | SD card | 0 = inserted, 2 = no card | `sd_state` | **inferred** — see §3.2 |
| 35 | remaining video time | seconds at current preset | `rec_min_remaining` | **inferred** — the Hero 4 docs state no unit |
| 70 | internal battery percentage | 0–100 | `batt_pct` | documented, **Hero 5 and newer only** |

Everything else in the object is ignored. A key that is absent leaves its field
at the unknown sentinel.

### 3.2 Two encodings that fall through the existing helpers

Worth stating because they look like coincidences and are load-bearing:

- **Status 33 needs no new mapping.** The Hero 4 documentation's `0` = inserted
  and `2` = no card coincide exactly with `CAMERA_SD_RAW_OK` and
  `CAMERA_SD_RAW_REMOVED`, so `telemetry_sd_state_from_gopro()` applies
  unchanged — including its handling of the camera's signed `-1`, which arrives
  as raw `0xFF` and maps to UNKNOWN. The parser passes `-1` through
  deliberately rather than rejecting it as out of range.
- **Status 35 is seconds**, so `telemetry_minutes_from_seconds()` applies
  unchanged. Cross-checked against the Hero 4 sample: 7523 s is 125 minutes,
  consistent with status 54's ~30 GB free at a 1080p preset.

Both are inferences. §8 verifies them.

## 4. Model coverage

The parser is a tolerant walk — read each key if present, leave it unknown if
not — so one body of code spans every generation that serves this endpoint, and
widening coverage is a one-line predicate edit rather than new parsing.

| Model | Serves `/gp/gpControl/status`? | Notes |
|---|---|---|
| **Hero 4 Black / Silver** | **Yes — enabled** | The documented status table; the only models in the predicate today |
| Hero 4 Session | Yes | No status table of its own. Its documentation says it answers GETs **only in App mode**, needing a WoL first — the highest-risk sibling |
| HERO+ / HERO+ LCD | Yes | Status 2 omits `0 = Empty`; status 44 adds `3 = Looping`. Neither is a field we read |
| HERO (2018) | Presumed yes | No separate status table published |
| Hero 5 Black / Session | Yes, a **superset** | Adds status 70 and documents status 6. The same parser yields a true battery percentage here with no change |
| Hero 6 / 7 / 8 | Yes, but not via this path | Routed over BLE by `gopro_model_uses_ble_control()`; the BLE telemetry path already covers them, so they are deliberately absent from the predicate |
| **Hero 3 / 3+ / Hero 2** | **No — and never will** | No `/gp/gpControl` endpoint at all. Status is a password-authenticated byte table at `GET /camera/sx?t=<pw>` (password from `/bacpac/sd`), and per `gopro_model.h` these have no STA-side HTTP server whatsoever. Permanently out of scope |

Enabling a model is `gopro_model_supports_http_status()` in
[`gopro_model.h`](../../components/gopro_model/include/gopro_model.h), which
lists the candidates above and why each is still pending. One model at a time,
each on a verified unit — the house rule.

## 5. Why recording state stays on UDP

Status 8 reports recording/processing, and reading it would be free. It is
deliberately not read.

`ctx->recording_status` has exactly one writer, `rc_parse_st_response()` on the
UDP `st` reply. That path is faster, costs a 13-byte datagram instead of a TCP
connection, works on Hero 2 and Hero 3 as well, and is what mismatch correction
already depends on. A second writer on a slower, model-gated transport would be
a race that buys nothing — in the worst case it would fight the UDP reading
over whether a camera is recording, and mismatch correction would act on
whichever landed last.

Telemetry is a read-only side channel here. It does not participate in control.

## 6. Battery: bars, and why there is no fake percentage

**A Hero 4 has no battery percentage.** Status 70 first appears on Hero 5.
All a Hero 4 reports is status 2: a level of 0–3 bars.

The obvious move is to map bars onto `batt_pct` — 0/1/2/3 to 10/35/60/90 or
similar — and let every existing consumer, CAN channel and UI pill work
unchanged. It was rejected. The whole telemetry design is built on the rule
that a value must never be fabricated (`camera-telemetry.md` §5.2: unknown is
never zero, because a precise-looking number on a dash gets believed). A
RaceCapture log showing "35 %" when the camera said "one bar" is exactly that
failure, and it would be indistinguishable from a real reading forever after.

So bars get a field of their own: `camera_telemetry_t.batt_bars`, carried in
**frame byte 6**, which `camera-telemetry.md` §6.1 reserved for precisely this
kind of growth — no new CAN identifier, no channel reconfiguration.

### 6.1 The trap: a charging camera reports no level

Status 2 is one field doing two jobs. `0`–`3` is a level; `4` means **charging
instead of a level**, not in addition to one. A charging camera therefore
reports no bar count at all, and `batt_bars` sits at its sentinel whenever
`charging` is true.

That is correct, not a gap. The alternatives are to invent a level or to hold
the last one, and both put a number on the dash that the camera is not standing
behind. Where a camera reports status 70, the percentage is unaffected by
charging and is the field to read instead — which is the other half of why
these are two fields and not one.

The BLE path previously discarded the bar level outright for this reason
(§4.4). It now carries it too: with somewhere honest to put it, throwing the
reading away was the worse of the two options, and both transports reporting
the same shape is what keeps the CAN frame and the UI transport-agnostic.

## 7. Implementation

Split in two so the mapping is host-testable:

| File | Role |
|---|---|
| [`gpcontrol_status_parse.c`](../../apps/wireless/components/gopro/gopro_wifi_rc/gpcontrol_status_parse.c) | **Pure.** JSON → `camera_telemetry_t`. cJSON and `camera_types.h` only, no ESP-IDF — the `telemetry_pack.c` pattern (`camera-manager.md` §23.2) |
| [`gpcontrol_status.h`](../../apps/wireless/components/gopro/gopro_wifi_rc/include/gpcontrol_status.h) | Status-ID constants, the seen-mask bits, the parse result enum |
| [`http_status.c`](../../apps/wireless/components/gopro/gopro_wifi_rc/http_status.c) | **Transport.** Task, cadence, heap buffer, per-slot atomic cache, logging |
| [`test_gpcontrol_status_parse.c`](../../tests/host/test_gpcontrol_status_parse.c) | 18 host cases over captured Hero 4 and Hero 5 payload shapes |

### 7.1 A task of its own

The poll does **not** run on the work task. `rc_http_get()` blocks for up to
`RC_HTTP_TIMEOUT_MS`, and the work task also services the 3 s per-slot
keepalive tick — a periodic blocking GET there would starve keepalives and drop
cameras off the AP. `rc_http_status_task` runs below the work task's priority,
so a shutter or a connection event always preempts a telemetry poll.

### 7.2 One camera per wake, round-robin

There is then never more than a single GET in flight, whatever the camera
count: the load is bounded by construction rather than by timeout arithmetic.
At `RC_HTTP_STATUS_POLL_INTERVAL_MS` = 2 s, a lone camera refreshes every 2 s
and four cameras every 8 s. Battery, card state and recordable minutes all move
slowly enough that this is ample; matching the BLE path's 5 s per camera was
never a goal.

A wake with nothing eligible costs one bounded scan and no network traffic,
which is the common case — most installs run cameras this predicate excludes.

### 7.3 Whole-object semantics

Unlike the BLE query, which returns only the statuses it asked for, this
response carries the camera's **entire** status object every time. An absent
key therefore means "this generation does not report it", not "unchanged since
last poll". So each parse starts from all-unknown and fills in, rather than
updating a cache in place — which also means a card pulled mid-session cannot
leave a stale `ok` behind.

### 7.4 Logging

Three deliberate choices, because a 2 s cadence is a log-flooding machine:

- `rc_http_get()` gained a `quiet` flag that demotes its five-line per-request
  trace to DEBUG. Periodic callers pass true; the one-shot date/time and sleep
  callers keep the trace, which is what makes a camera-specific HTTP failure
  legible. Warnings are unaffected.
- A non-200 is logged at DEBUG, not WARN: a camera mid-disconnect fails this
  way every couple of seconds, and the status frame already reports it as gone.
- The **raw body is dumped once per camera** at INFO. That is how a real
  capture comes back off the device, via the web UI's log download
  ([`log-capture.md`](log-capture.md)) — and how an unrecognised generation's
  surface gets identified without a serial console.

First-sighting logging mirrors the BLE driver's `note_seen()`: each status is
logged the first time a given camera reports it, so after bring-up the log
states the real per-generation surface rather than leaving it to be inferred
from which values happen to be non-sentinel.

### 7.5 Reset on disconnect

`rc_telemetry_reset()` runs at `ctx_create` and on station disconnect, so a
camera that has gone away never keeps reporting the battery and card state it
had when it left. The overheat latch is cam_core's and deliberately survives
(`camera-telemetry.md` §5.3) — that is the one signal whose whole purpose is to
outlive the disconnect.

## 8. Verification

Host tests pass (`ctest --test-dir tests/host/build`). The following needs a
Hero 4 Black or Silver paired over Smart Remote, and **none of it is done**:

1. **The gate.** `GET /gp/gpControl/status` returns HTTP 200 and a parseable
   body. The same server answers `setup/date_time` and `system/sleep` on these
   models, so it should — but a GET may be gated differently from a command,
   and the Hero 4 Session documentation's "App mode only" caveat is the warning
   shot. Read the body back via the web UI's log download. **If this fails,
   nothing below applies.**
2. Against that capture, confirm the three inferred encodings in §3.1: status
   2's bar values and its `4 = charging` sentinel; status 33's `0 = inserted` /
   `2 = no card`; and that status 35 is **seconds** — cross-check the reported
   minutes against the camera's own on-screen remaining time.
3. Pull the SD card → `sd_state` reads `removed` on CAN and on the card.
4. Apply USB power → `charging` asserts, and `batt_bars` goes to `0xFF` while
   it does (§6.1). That is the designed behaviour, not a regression.
5. **Keepalives undisturbed.** Four cameras paired; watch for any WoL retry or
   disconnect correlating with the poll cadence. This is the regression §7.1
   exists to prevent.
6. **Log ring not flooded.** Download the log after ~10 minutes of polling; at
   the default level the per-request HTTP trace must be absent.
7. **CAN frame** at `base + (N−1)`: byte 0 is `0xFF` (a Hero 4 has no
   percentage), byte 6 carries bars, byte 2 the SD enum, bytes 4–5 the minutes
   little-endian.
8. **Negative check.** A Hero 3-class camera on the same AP must issue no HTTP
   at all — the predicate excludes it, and a GET there would burn the full TCP
   SYN-retry window for nothing.

## 9. Deferred

- **Widening the predicate** to Hero 4 Session, Hero 5, HERO+ and HERO 2018.
  No parser change needed; one verified unit each.
- **Absolute card space** (status 54, kB). Fits frame byte 7 with no new CAN
  identifier if a consumer ever needs "nearly full card" distinguished from
  "high-bitrate preset", which minutes alone cannot express.
- **Hero 5's extra statuses** — 3 and 4 (`external_battery_present` /
  `_level`) are the closest thing to an external-power signal on this surface.
  Status 115 (`USB_CONNECTED`) was already declined for the BLE path.
- **The wired variant.** `gopro_usb` implements no `get_telemetry`; the modern
  `/gopro/camera/state` endpoint carries the same statuses under numeric keys
  (`camera-telemetry.md` §13).
