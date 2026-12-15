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
| 1 | internal battery present | 0 = none, 1 = present | gates both battery fields | **documented but does not work** on a Hero 4 — reports `1` with the battery physically removed (§8) |
| 2 | internal battery level | 0–3 bars, **4 = charging** | `batt_bars`, `charging` | **range confirmed** — `2` of 3 read from a charged Hero 4 Black (§8); `4 = charging` still untested |
| 6 | `system_hot` | 0/1 | `overheating` | **confirmed** — named only in the Hero 5 docs, but present in a Hero 4 Black capture (§8) |
| 33 | SD card | 0 = inserted, 2 = no card | `sd_state` | **confirmed, both values** — see §3.2 and §8 |
| 35 | remaining video time | seconds at current preset | `rec_min_remaining` | **confirmed seconds** — §8 has the arithmetic |
| 70 | internal battery percentage | 0–100 | `batt_pct` | documented, **Hero 5 and newer only** — confirmed absent on Hero 4 Black (§8) |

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

Both are now confirmed against a Hero 4 Black. §8 has the captures.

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

## 6. Battery: bars, and the percentage derived from them

**A Hero 4 has no battery percentage.** Status 70 first appears on Hero 5.
All a Hero 4 reports is status 2: a level of 0–3 bars.

So bars get a field of their own: `camera_telemetry_t.batt_bars`, carried in
**frame byte 6**, which `camera-telemetry.md` §6.1 reserved for precisely this
kind of growth — no new CAN identifier, no channel reconfiguration.

**CAN frame byte 0 is then filled in from byte 6**, by
`telemetry_pct_from_bars()`, for any camera that reports no percentage of its
own: 0/1/2/3 bars become 0/33/67/100 %. Only the CAN frame is derived.
`camera_telemetry_t.batt_pct`, and the `battery_pct` the web API serves from
it, stay at the sentinel, so the UI goes on showing a bars badge rather than a
percentage the camera never gave. A charging camera of this kind reports no
level to convert, and byte 0 carries **`101`** for it (§6.1). §6.2 is why that
split, and not the blanket refusal this section used to describe.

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

**On the bus, byte 0 says `101` for this case** (`CAMERA_BATT_PCT_CHARGING`).
Field-tested behaviour drove it: plug a Hero 4 in and the percentage channel
went to `255` and stayed there for as long as it was charging — which is
exactly when someone is looking at it, and is indistinguishable on that channel
from a camera that has dropped off the bus. `101` is deliberately **not** a
level: it is one past the top of the camera's range, so it cannot be mistaken
for a reading, cannot be averaged into one, and a consumer that clamps to
0–100 degrades to "full" rather than to nonsense. It says only what the camera
said — *charging* — on the channel someone is already watching. `batt_bars`
and flag bit 0 are unchanged, so a consumer that wants the distinction without
the marker still has it.

The BLE path previously discarded the bar level outright for this reason
(§4.4). It now carries it too: with somewhere honest to put it, throwing the
reading away was the worse of the two options, and both transports reporting
the same shape is what keeps the CAN frame and the UI transport-agnostic.

### 6.2 Why byte 0 is derived, when it originally was not

The first version of this design refused the mapping outright. The whole
telemetry design is built on the rule that a value must never be fabricated
(`camera-telemetry.md` §5.2: unknown is never zero, because a precise-looking
number on a dash gets believed), and a log reading "35 %" when the camera only
ever said "one bar" is exactly that failure.

**Bench testing with a Hero 4 reversed it.** The honest version of byte 0 is a
channel that reads `255` forever for a whole camera generation: a gauge that
never moves and a logged channel that has to be masked per camera — the same
"no data" the sentinel exists to signal, with none of the usefulness. A
percentage that steps in thirds is coarse, but it moves when the battery moves,
it needs no per-camera channel configuration, and it means one battery channel
works across every generation.

What keeps it from being the failure the original rule was guarding against:

- **The steps are visible as steps.** Byte 0 takes four values only — 0, 33,
  67, 100 — so a log that drops 33 points in one sample is showing the
  quantisation, not a sudden discharge. **This is accepted, not a defect**: the
  alternative on these cameras was no reading at all.
- **Byte 6 still carries the camera's own level**, untouched, so a consumer
  that wants the raw reading has it and the derivation is reversible by
  inspection.
- **Nothing is derived where there is nothing to derive from.** Bars unknown
  means byte 0 is not a level: `101` for a charging camera (§6.1) and the
  `0xFF` sentinel for one that is simply unreachable. Bars above `3` (GoPro's
  `4` is charging, not a fifth bar) are rejected rather than scaled.
- **A camera's own percentage always wins.** Byte 0 is only filled in where it
  was already the sentinel, so a genuine `0 %` is never mistaken for "no
  reading" and overwritten.
- **Only the bus sees it.** `/api/cameras` and the web UI are unchanged — the
  percentage field there is still the camera's own or `null`.

## 7. Implementation

Split in two so the mapping is host-testable:

| File | Role |
|---|---|
| [`gpcontrol_status_parse.c`](../../apps/wireless/components/gopro/gopro_wifi_rc/gpcontrol_status_parse.c) | **Pure.** JSON → `camera_telemetry_t`. cJSON and `camera_types.h` only, no ESP-IDF — the `telemetry_pack.c` pattern (`camera-manager.md` §23.2) |
| [`gpcontrol_status.h`](../../apps/wireless/components/gopro/gopro_wifi_rc/include/gpcontrol_status.h) | Status-ID constants, the seen-mask bits, the parse result enum |
| [`http_status.c`](../../apps/wireless/components/gopro/gopro_wifi_rc/http_status.c) | **Transport.** Task, cadence, heap buffer, per-slot atomic cache, logging |
| [`http_framing.c`](../../apps/wireless/components/gopro/gopro_wifi_rc/http_framing.c) | **Pure.** Where an HTTP response's body starts. Its own unit because getting it wrong is easy and silent — §8 is what that cost |
| [`test_gpcontrol_status_parse.c`](../../tests/host/test_gpcontrol_status_parse.c) | 18 host cases over captured Hero 4 and Hero 5 payload shapes |
| [`test_http_framing.c`](../../tests/host/test_http_framing.c) | 18 host cases over the three framings, truncation and embedded NULs |

### 7.1 A task of its own

The poll does **not** run on the work task. `rc_http_get()` blocks for up to
`RC_HTTP_TIMEOUT_MS`, and the work task also services the 3 s per-slot
keepalive tick — a periodic blocking GET there would starve keepalives and drop
cameras off the AP. `rc_http_status_task` runs below the work task's priority,
so a shutter or a connection event always preempts a telemetry poll.

### 7.2 One camera per wake, round-robin

There is then never more than a single GET in flight, whatever the camera
count: the load is bounded by construction rather than by timeout arithmetic.
At `RC_HTTP_STATUS_POLL_INTERVAL_MS` = 10 s, a lone camera refreshes every 10 s
and four cameras every 40 s. Battery, card state and recordable minutes all move
slowly enough that this is ample; matching the BLE path's 5 s per camera was
never a goal.

This was 2 s in the first cut, chosen on no evidence. Unlike the BLE path,
which polls over one standing connection, every wake here is a fresh TCP
connect-and-close against a camera that may be a decade old, and each leaves a
TIME_WAIT behind on the camera. 10 s cuts that rate fivefold and costs the
telemetry nothing. §8.1 is what prompted it: at 2 s this poll was knocking a
Hero 4 off the AP within 30–45 s of every promote.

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

Three deliberate choices, because a periodic poll is a log-flooding machine:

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

Host tests pass (`ctest --test-dir tests/host/build`).

**The gate is cleared.** A Hero 4 Silver on `HD4.01.03.00.00`, paired over
Smart Remote as a STA on our SoftAP, answers `GET /gp/gpControl/status` with
HTTP 200 and ~1127 bytes, every time, within 70–260 ms. The Hero 4 Session
documentation's "App mode only" caveat does not apply to this model in this
mode, and the premise the whole feature rests on is sound.

The first build to reach a camera nevertheless reported telemetry unknown on
every poll, because `rc_http_get()` looked for the header/body separator with
`strstr(buf, "\r\n\r\n")`. Two further builds were needed to work out why, and
the sequence is worth keeping, because each wrong answer looked reasonable:

1. **`strstr(buf, "\r\n\r\n")`.** ~1127 bytes arrived and nothing came out.
   The status line parsed regardless (it needs only the first space), so the
   reply was logged as `200` with a `0`-byte body — which reads like a camera
   that sent nothing rather than like a payload we threw away. That the byte
   count held at 1127 across every poll and moved to 1128 once was the tell: a
   real object whose digits change was arriving.
2. **The same, also accepting `LF LF` and `CR CR`.** A reasonable guess at an
   old embedded server, and wrong. A bounded, escaped WARN added alongside it
   returned the answer on the first try:
   `no header/body separator in 1122 bytes, first 48: "HTTP/1.0 200 OK\r\n`
   `Connection: close\r\nDate: Mon, 1"` — **CRLF throughout.** The camera's
   framing was never the problem.
3. **The actual cause: there is no empty line.** The Hero 4 ends its last
   header with a single CRLF and begins the JSON immediately. No separator of
   any spelling exists to find, so every byte-pattern hunt was looking for
   something that was not there.

`rc_http_body_offset()` therefore **walks the head as lines** instead: the
status line is skipped, a line is a header if it starts with a field-name
character and carries a colon, and the head ends at the first line that is
either empty or not a header. A body following the last header directly is
recovered because `{"status":{…` cannot be a header — a field name is a token
(RFC 9110 §5.1) and `{` is not a token character. Each line is classified from
its first byte *before* its terminator is sought, because the body is normally
the last thing in the buffer and normally unterminated.

That also removes the question the first two attempts kept getting wrong: the
walk accepts CRLF, bare LF and bare CR line endings in any mixture, so it never
has to be right about which the camera uses.

Two supporting changes stay: the WARN above, which is what identified this and
is bounded so a wedged camera cannot flood the ring; and reporting an empty
body after a 200 as exactly that rather than as "not valid JSON", since blaming
the camera for our own parsing is what sent the first investigation in the
wrong direction.

#### What the readable payloads showed

Two captures over USB from a Hero 4 Black, both parsed and cached on the first
poll after boot. The pair is more useful than either alone, because the only
difference between them is the battery and the card.

| Status | Battery in (flat), no card | **Battery removed**, 32 GB card in |
|---|---|---|
| 1 `battery_present` | `1` | **`1`** |
| 2 `battery_level` | `0` | **`0`** |
| 6 `system_hot` | `0` | `0` |
| 33 `sd_status` | `2` | **`0`** |
| 34 photos left | `0` | `4306` |
| 35 video left | `0` | `7217` |
| 54 kB free | `0` | `28655488` |
| 70 battery % | *absent* | *absent* |

**Status 1 does not work on a Hero 4.** It reports a battery present with the
battery physically removed. The parser uses it to gate the battery fields, and
on this camera that gate can never fire — so it is dead code here, kept only
because it is correct if a camera ever does report `0`. Statuses 3 and 4
(`external_battery_present` / `_level`, §9) read `0` throughout, so the BacPac
supplying power is invisible too.

The consequence is not cosmetic: **a battery-less Hero 4 and one with a dead
battery produce byte-for-byte identical telemetry.** Both report present with
zero bars, so byte 6 reads `0` and the camera card paints a low-battery warning
either way. For a permanent install — where running without a battery is a
reasonable choice, since there is no cell to swell or fail in engine-bay heat —
that is a false alarm on exactly the configuration this feature exists to
serve, and nothing on this surface can tell the two apart. Reading `0` as an
alarm is a decision in `app.js`, not something the camera asked for.

**Status 35 is seconds.** Confirmed by arithmetic rather than assertion:
`7217` with `28655488` kB free. As seconds that is 120 minutes; the same card
holds roughly 130 minutes at a 1080p30 bitrate, so the two agree. As minutes it
would be 120 hours, which would need about 1.3 TB on a 32 GB card. So
`telemetry_minutes_from_seconds()` applies unchanged and reports 120 minutes,
and §3.2's inference holds — the user-visible number is right rather than out
by 60×.

**Status 33 is confirmed at both ends**: `0` with a card in maps to
`CAMERA_SD_OK`, `2` with the card out to `CAMERA_SD_REMOVED`, exactly as
`telemetry_sd_state_from_gopro()` already assumed. Status 54's unit is kB, also
confirmed: 28655488 kB is 28.7 GB, which is what a 32 GB card reports free when
empty.

**Status 70 is absent in both**, so a Hero 4 really has no battery percentage
and §6's argument for a bars field was necessary rather than theoretical.

Still outstanding, and all of it needs a Hero 4 Black or Silver on the bench:

1. **The charging sentinel (§6.1) — partly observed.** Plugging a Hero 4 in
   drove the percentage channel to `255`, which is what status 2 reporting `4`
   produces: `batt_bars` to its sentinel, no level to derive from. That is the
   behaviour §6.1 describes, and it is why byte 0 now carries `101` there
   instead. **What has not been read back off the same frame is flag bit 0 and
   byte 6** — a `255` percentage alone is also what a camera that has gone
   quiet produces, so confirm the charging bit asserts before trusting `101`
   to appear. It needs USB power attached — see the warning under "A
   camera-side lock-up" below before trying it.
2. Against a capture with a charged battery, confirm the three inferred encodings in §3.1: status
   2's bar values and its `4 = charging` sentinel; status 33's `0 = inserted` /
   `2 = no card`; and that status 35 is **seconds** — cross-check the reported
   minutes against the camera's own on-screen remaining time.
3. Pull the SD card → `sd_state` reads `removed` on CAN and on the card.
4. Apply USB power → `charging` asserts, `batt_bars` goes to `0xFF` while it
   does, and byte 0 reads `101` (§6.1). That is the designed behaviour, not a
   regression.
5. **Keepalives undisturbed.** Four cameras paired; watch for any WoL retry or
   disconnect correlating with the poll cadence. This is the regression §7.1
   exists to prevent, and §8.1 is the open question about it.
6. **Log ring not flooded.** Download the log after ~10 minutes of polling; at
   the default level the per-request HTTP trace must be absent.
7. **CAN frame** at `base + (N−1)`: byte 0 is `0xFF` (a Hero 4 has no
   percentage), byte 6 carries bars, byte 2 the SD enum, bytes 4–5 the minutes
   little-endian.
8. **Negative check.** A Hero 3-class camera on the same AP must issue no HTTP
   at all — the predicate excludes it, and a GET there would burn the full TCP
   SYN-retry window for nothing.

#### End to end, on a Hero 4 Black

With a charged battery, a card in and USB detached, `/api/paired-cameras`
reports the camera as the feature intended:

```json
"telemetry": { "battery_pct": null, "battery_bars": 2, "charging": false,
               "overheating": false, "sd_state": "ok",
               "minutes_remaining": 120 }
```

That settles two things at once. **Status 2's 0–3 range is confirmed** — `2` is a
real mid-level reading, so the `0` seen in both earlier captures was the
battery, not the camera. And `minutes_remaining: 120` agrees with the `7217`
seconds arithmetic above at the API layer, not just in the parser.

`battery_pct` staying `null` beside a populated `battery_bars` is the whole
point of §6 working as designed: no percentage is invented, and the card shows
`2/3`.

#### A camera-side lock-up, for the record

During bring-up the camera stopped powering on: it answered a WoL burst within
20–140 ms, went silent for ~6 s, was demoted to PROBING, and cycled that way
every ~15 s indefinitely — a radio answering from standby without the camera
booting. It could not be powered on by hand either, and only pulling power
cleared it. **Not a controller fault**: `connection.c` and `udp.c` have not
changed except for one `rc_telemetry_reset()` call in the *disconnect* handler,
WoL was firing correctly throughout (every 2 s, 5-packet bursts, right IP and
MAC), and there is no power-on opcode to be missing. USB power was attached at
the time, which is the suspected trigger and the reason the charging test in
§8 carries a warning.

Worth recording because the symptom reads exactly like a reconnect regression,
and because it explains an observation that otherwise looks like a telemetry
bug: `cam_core_get_telemetry` gates live fields on `ready`, so while the camera
flapped, the API returned all-`null` telemetry even though the parse was
working. Blank telemetry on a flapping camera is the readiness gate doing its
job, not the parser failing.

### 8.1 A Hero 4 that drops off every 30–45 s

On the same bring-up, the camera repeatedly went dead while **staying
associated** to the AP: its gpControl server began answering SYN with RST
(`ECONNRESET` on connect, so its IP stack was alive and actively refusing) and
its UDP responder on 8484 stopped at the same moment. Two cycles were captured
cleanly — ready at 256 s, dead at 277 s; ready at 326 s, dead at 366 s — each
ending in `camera unresponsive — demoted to PROBING` and a re-association
about 40 s later.

**The poll causes it.** The log alone could not show that: there is no control
period in it, because the poll starts the moment `cv` identifies the model, so
every ready window was also a polled window. The control came from the person
running the camera — the same Hero 4 was solid on the build before this feature
existed. Nothing else in that commit touches the camera.

The rest of what the log settles, which narrows the mechanism:

- **The AP's inactivity eviction is a symptom, not the cause.** The
  `wifi:inactive timer … leave, reason = 4` events sit at the *end* of a dead
  window, roughly 60 s after the camera stopped transmitting. The camera goes
  quiet first; our AP then evicts a station it has heard nothing from.
- **The poll was not failing when the camera died.** In the second window the
  camera served 19 consecutive 200s and kept acking keepalives throughout,
  then stopped both at once between one poll and the next.
- **It is not the parse failure** (§8): that path touches no sockets.

So the damage is done by the only thing the poll does to the camera that
nothing else does: **open a TCP connection to it, on a timer, for ever.**

#### Why the connection itself is the problem

We speak HTTP/1.0, so the camera closes the connection once it has sent its
response. That makes the **camera** the active closer, and the active closer is
the side that holds `TIME_WAIT` — for 2×MSL, typically 60–120 s on an embedded
stack. At the original 2 s cadence the camera was being asked to hold 30–60
dead control blocks at once, against a pool that on this class of device is
usually single digits. Exhausting it produces exactly the observed signature:
SYN answered with RST, and a network task wedged badly enough to take the UDP
responder down with it.

Two changes, which between them are the fix:

- **`SO_LINGER` with a zero timeout on the poll socket** (`command.c`), so our
  `close()` sends an RST and the camera's control block is destroyed on the
  spot instead of being parked. This is the one that addresses the mechanism
  rather than the rate, and it helps under every candidate mechanism, not just
  this one: any per-connection state the camera holds past close is released
  sooner by an abort than by a graceful close. Needs `CONFIG_LWIP_SO_LINGER`,
  now set in the app's `sdkconfig.defaults`.
- **10 s instead of 2 s** (§7.2), which cuts the connection rate fivefold and
  costs the telemetry nothing.

#### What is still not proven

That `TIME_WAIT` exhaustion specifically is the mechanism. It fits the
signature, and it is the reason the fix takes the shape it does, but the
camera's socket budget is not observable from our side. Against it: the two
windows died after 9 and 19 polls, where a fixed pool predicts a repeatable
count. Alternatives that the same fix also addresses — a per-connection leak in
the camera's server, or a cap on concurrent connections it never releases —
cannot be told apart from outside.

If a Hero 4 still drops with both changes in, the mechanism is not connection
state and the next step is to stop opening connections at all: one standing
HTTP/1.1 keep-alive connection per camera, re-established only on failure.
That is a larger change with its own risk (a held-open socket is itself a
resource on the camera, and the Hero 4's server may not honour keep-alive),
which is why it is not the first attempt.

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
