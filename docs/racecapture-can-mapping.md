# RaceCapture CAN mapping — camera telemetry

How to decode the controller's camera-telemetry frames in RaceCapture. The
authoritative frame definition is
[`design/camera-telemetry.md`](design/camera-telemetry.md) §6.3; this page is
that layout expressed as channel-mapping values, so the byte offsets don't
have to be worked out at the car.

Field names below are RaceCapture's CAN-channel-mapping terms. They vary a
little between firmware versions and between the app and the web
configurator — "Offset" is sometimes "CAN Offset", "Length" sometimes
"CAN Length" — but the *values* are what matter and those don't change.

---

## 1. Which IDs to listen on

One 8-byte frame per camera, transmitted at **1 Hz**, at
`base + (N − 1)` for camera N. The base is configurable in the controller's
web UI (**Settings → CAN BUS → Camera Telemetry Base (TX)**); at the default
base of `0x610`:

| Camera | CAN ID (default) |
|---|---|
| 1 | `0x610` |
| 2 | `0x611` |
| 3 | `0x612` |
| 4 | `0x613` |

All standard 11-bit IDs unless you switched the channel to extended. **If you
change the base, every ID above moves with it** — the block is always four
consecutive IDs, one per camera slot, whether or not that slot has a camera
paired.

Frames are sent for **every** slot, including empty ones, which report
all-unknown. That is deliberate: "camera 3 is not here" should be
distinguishable from a wiring fault, and an absent frame cannot do that.

**These four frames are now the only thing the controller transmits.** There
used to be a combined camera-status frame as well (`0x601` by default, 4
bytes, one per camera, recording state only). It has been removed: byte 3 of
each telemetry frame carried exactly the same value, so it was pure
duplication.

**If you have `0x601` mapped, those channels will go silent.** Re-map them
onto byte 3 of the matching telemetry id — `Cam1Rec` moves from `0x601`
offset 0 to `0x610` offset 3, `Cam2Rec` from `0x601` offset 1 to `0x611`
offset 3, and so on. Same values, same meaning (§3). `0x601` itself is now
unassigned and the controller never sends it; nothing else moved.

---

## 2. Channel mappings

Every field here is **unsigned**, with a multiplier of 1, a divider of 1 and an
adder of 0. The only multi-byte field is `CamNMins`, which is
**little-endian** — byte 4 is the low byte. Every rate is 1 Hz, which is the
rate the controller transmits at.

The complete set, at the default base of `0x610`. **If you moved the base,
shift every CAN ID below by the same amount** — the four IDs always travel
together, one per camera slot.

| Channel name | CAN ID | Offset | Length | Endian | Mult | Div | Add | Units | Rate |
|---|---|---|---|---|---|---|---|---|---|
| `Cam1Batt` | `0x610` | 0 | 1 | — | 1 | 1 | 0 | `%` | 1 Hz |
| `Cam1Flags` | `0x610` | 1 | 1 | — | 1 | 1 | 0 | — | 1 Hz |
| `Cam1SD` | `0x610` | 2 | 1 | — | 1 | 1 | 0 | — | 1 Hz |
| `Cam1Rec` | `0x610` | 3 | 1 | — | 1 | 1 | 0 | — | 1 Hz |
| `Cam1Mins` | `0x610` | 4 | 2 | **little** | 1 | 1 | 0 | `min` | 1 Hz |
| `Cam1Bars` | `0x610` | 6 | 1 | — | 1 | 1 | 0 | `bars` | 1 Hz |
| `Cam2Batt` | `0x611` | 0 | 1 | — | 1 | 1 | 0 | `%` | 1 Hz |
| `Cam2Flags` | `0x611` | 1 | 1 | — | 1 | 1 | 0 | — | 1 Hz |
| `Cam2SD` | `0x611` | 2 | 1 | — | 1 | 1 | 0 | — | 1 Hz |
| `Cam2Rec` | `0x611` | 3 | 1 | — | 1 | 1 | 0 | — | 1 Hz |
| `Cam2Mins` | `0x611` | 4 | 2 | **little** | 1 | 1 | 0 | `min` | 1 Hz |
| `Cam2Bars` | `0x611` | 6 | 1 | — | 1 | 1 | 0 | `bars` | 1 Hz |
| `Cam3Batt` | `0x612` | 0 | 1 | — | 1 | 1 | 0 | `%` | 1 Hz |
| `Cam3Flags` | `0x612` | 1 | 1 | — | 1 | 1 | 0 | — | 1 Hz |
| `Cam3SD` | `0x612` | 2 | 1 | — | 1 | 1 | 0 | — | 1 Hz |
| `Cam3Rec` | `0x612` | 3 | 1 | — | 1 | 1 | 0 | — | 1 Hz |
| `Cam3Mins` | `0x612` | 4 | 2 | **little** | 1 | 1 | 0 | `min` | 1 Hz |
| `Cam3Bars` | `0x612` | 6 | 1 | — | 1 | 1 | 0 | `bars` | 1 Hz |
| `Cam4Batt` | `0x613` | 0 | 1 | — | 1 | 1 | 0 | `%` | 1 Hz |
| `Cam4Flags` | `0x613` | 1 | 1 | — | 1 | 1 | 0 | — | 1 Hz |
| `Cam4SD` | `0x613` | 2 | 1 | — | 1 | 1 | 0 | — | 1 Hz |
| `Cam4Rec` | `0x613` | 3 | 1 | — | 1 | 1 | 0 | — | 1 Hz |
| `Cam4Mins` | `0x613` | 4 | 2 | **little** | 1 | 1 | 0 | `min` | 1 Hz |
| `Cam4Bars` | `0x613` | 6 | 1 | — | 1 | 1 | 0 | `bars` | 1 Hz |

Byte 7 is reserved and always zero — don't map it; it is where the next field
will land without needing a new CAN ID.

**You probably don't need all twenty-four.** Map only the slots you actually
run — an empty slot transmits, but it only ever reports all-unknown. Per
camera, the useful minimum is `Rec` (offset 3), `Batt` (offset 0), `SD`
(offset 2) and `Flags` (offset 1); those four answer "is it connected, is it
rolling, has it got card space, is it cooking". `Mins` is nice to have, and
`Bars` is redundant on anything Hero 5 or newer — those cameras report a real
percentage, so `Batt` already carries the better reading (§3).

**Sample rates** are a suggestion, not a constraint — but there is no longer
any point logging these faster than the controller sends them, which is
**1 Hz for everything**. It used to be 5 Hz; the cadence was dropped because
battery, SD state and remaining minutes only change on the camera's own
5-second status poll, and nothing on this channel is time-critical. It is
there so you can see at a glance that a camera is connected, charging and has
card space.

**If you were logging recording state at 5 Hz to line up against video and
lap boundaries, that resolution is gone** — the controller now reports it
once a second. The camera's own footage timestamps remain the precise
reference for cutting video; this channel tells you *whether* a camera was
rolling, not the exact frame it started.

### Suggested min/max, if your firmware asks for them

| Channel | Min | Max |
|---|---|---|
| `CamNBatt` | 0 | 255 |
| `CamNFlags` | 0 | 15 |
| `CamNSD` | 0 | 6 |
| `CamNRec` | 0 | 3 |
| `CamNMins` | 0 | 65535 |
| `CamNBars` | 0 | 255 |

Set the battery maximum to **255, not 100** — 255 is the "unknown" value and
clipping it to 100 would turn "no data" into "full battery", which is exactly
the confusion the wire format is designed to prevent. `101` is a real value on
this channel too, meaning *charging* (§3), so a maximum of 100 would swallow
that as well. Same for `CamNBars`: 255, not 3.

---

## 3. Decoding the values

### Battery percentage (byte 0)

`0`–`100` is the percentage. **`255` means unknown** — the camera has not
reported a battery level (disconnected, or an older model that doesn't answer
that status). It is not 0%, and it is not an error.

**On a Hero 4 this channel steps in thirds.** That generation has no
battery-percentage status at all; it reports a coarse 0-3 bar count, and the
controller converts it — 0/33/67/100 — so one battery channel works for every
camera. Expect `100 → 67 → 33 → 0`, four values and nothing between: a 33-point
drop between samples is the conversion, not a sudden discharge. `CamNBars`
still carries the camera's own level if you want the raw reading.

**`101` means charging**, on a camera that reports no percentage of its own.
Those cameras report charging *instead of* a level, so there is no percentage
to send while one is plugged in; `101` is one past the top of the range on
purpose, so it cannot be mistaken for a reading and a gauge clamped to 0–100
shows full rather than something nonsensical. `255` here now means only what
it says: no reading at all.

### Battery bars (byte 6)

`0`–`3`, the camera's own coarse level. **`255` means unknown.**

Two things to expect, neither of which is a fault:

- **It reads 255 whenever the charging bit is set.** The camera reports
  charging *instead of* a level, not alongside one, so there is genuinely no
  bar count while it charges. Read the percentage then: the camera's own,
  where it gives one, or `101` where it does not.
- **Cameras that report a percentage report bars too.** Hero 5 and newer, and
  every BLE camera, fill in both, and there `CamNBatt` is the camera's own
  figure — the bars-to-percentage conversion applies only where the camera
  reports no percentage at all. The two do not always agree closely, bars
  being quantised to four steps, so pick one as your primary channel per
  camera type rather than averaging them.

### Flags (byte 1)

A bitfield. If your RaceCapture firmware supports a bitmask or bit-offset
mapping, map each bit as its own channel; otherwise log the byte and decode
in analysis.

| Bit | Mask | Meaning |
|---|---|---|
| 0 | `0x01` | Charging |
| 1 | `0x02` | Overheating (live) |
| 2 | `0x04` | Cold (live) |
| 3 | `0x08` | Overheat latched (sticky) |
| 4–7 | `0xF0` | Reserved, always zero |

**Bit 3 is the one to log.** Bits 1 and 2 are live readings and go false the
moment a camera drops its BLE link — and an overheating camera stops recording
and drops its link, so the live bit reads false at exactly the sample that
would have explained the stop. Bit 3 is sticky: once overheating has been
observed it stays set until the camera itself reports otherwise, and it
survives the disconnect. If you are trying to answer "why did camera 2 stop
recording at lap 14", bit 3 is the channel that answers it.

A camera cooking normally shows bits 1 **and** 3 together (`0x0A`).

### SD state (byte 2)

| Value | Meaning |
|---|---|
| 0 | Unknown — no data |
| 1 | OK |
| 2 | Full |
| 3 | Removed |
| 4 | Format error |
| 5 | Busy |
| 6 | Swapped |

Values 0 and 1 are deliberately distinct: 0 is "the camera hasn't said", 1 is
"the camera says the card is fine".

### Recording state (byte 3)

| Value | Meaning |
|---|---|
| 0 | Undefined |
| 1 | Disconnected |
| 2 | Idle (connected, not recording) |
| 3 | Recording |

This is the same encoding the removed `0x601` camera-status frame used, so a
channel re-pointed from there needs no other change.

### Minutes remaining (bytes 4–5)

**uint16, little-endian** — byte 4 is the low byte. `65535` means unknown.

Two things this is *not*:

- **It is not free space.** It is recordable minutes at the camera's current
  preset. Changing resolution or framerate moves this number with no change to
  the card, and two cameras with identical cards will legitimately disagree if
  their presets differ. A low value means "little recording time", not
  "nearly full card".
- **It is not a countdown.** It is refreshed from the camera every 5 seconds
  and will step rather than tick.

---

## 4. Two readings that look like faults and aren't

**Charging drops to 0 while still plugged in.** The charging bit comes from
the camera's own charging indicator, so a camera on permanent vehicle power
reports charging while it tops up and then reports *not* charging once full —
still plugged in, still powered. The battery percentage sitting at ~100 is the
corroborating signal. The controller deliberately does not report "a cable is
attached" (see `camera-telemetry.md` §4.4).

**A paired camera reports all-unknown.** Battery `255`, bars `255`, SD `0`,
minutes `65535`, recording state `1` (disconnected). That's a camera that isn't
currently connected, or one that doesn't support these statuses at all.

Which cameras report telemetry:

- **BLE cameras** (Hero 6 and newer) — all fields. Verified on hardware:
  **Hero 9 Black and Hero 7 Black** (`camera-telemetry.md` §4.7).
- **Hero 4 Black / Silver** over the gpControl HTTP API — bars rather than a
  percentage, no `cold` flag. **Implemented but not yet hardware-verified**
  (`gopro-http-status.md` §8).
- **Hero 3-class and Hero 2** — never. Those cameras have no status endpoint
  this controller can reach at all, so all-unknown is the permanent and
  correct reading for them.

---

## 5. After a shutdown

When the controller shuts down (the web UI's SHUTDOWN button, or a `0x603`
frame), it does **not** simply stop transmitting. On reaching shutdown-complete
it sends **three all-off ticks — about three seconds — and then goes quiet.**
Every telemetry frame carries the all-unknown encoding: battery `255`, bars
`255`, SD `0`, minutes `65535`, recording state `1`.

Those values are fixed, not a final reading of the cameras.

This matters because **a RaceCapture CAN channel holds its last received
value.** Without the burst, every channel would freeze on whatever the last
live frame happened to carry — and that frame was not reliably "all off", so a
camera that had been switched off could keep reading as connected or even
recording, differently from one shutdown to the next. Nothing synchronises a
camera's teardown with the transmit tick, and a camera whose shutdown step
times out can be left reading *recording*.

The burst repeats because a frame can be dropped if the bus is busy at that
moment; three gives it margin.

**If you want the shutdown itself to show up as a dropout** rather than as
"all cameras off", set a per-channel stale timeout (RaceCapture's "Stale
Value"/timeout setting) on these channels — **3 to 5 seconds** against the
1 Hz cadence. A timeout under ~2 s will now trip on ordinary traffic; if you
configured one against the old 5 Hz cadence, raise it.

The silence after the burst is permanent until the controller is rebooted, so
the channels will go stale and stay stale. Both behaviours are correct; the
burst just means you get a sensible reading whether or not you configured one.

---

## 6. Checking it on the bench

If no telemetry appears at all, check in this order:

1. **Is the controller's firmware new enough?** Open
   `http://10.71.79.1/api/settings/can` — if the `channels` object has no
   `cam_telemetry_base` entry, the firmware predates this feature. (The web UI
   and the firmware are separate flash images and can be updated
   independently, so the camera cards can show telemetry support while the app
   has none, or the reverse.)
2. **Is the base where you think it is?** The same endpoint reports the
   configured `id` and a `span` of 4. Changes to it apply on reboot.
3. **Is the camera reporting?** `http://10.71.79.1/api/paired-cameras` shows
   each camera's `telemetry` object with `null` for anything unreported. If it
   is `null` there, the camera isn't sending it and the CAN side is working
   correctly by carrying "unknown".
