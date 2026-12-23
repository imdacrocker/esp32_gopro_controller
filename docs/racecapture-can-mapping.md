# RaceCapture CAN mapping: camera channels

How to read the controller's camera data in RaceCapture: what is on the bus,
what each value means, and how to get it into your channels.

The camera channels are ordinary CAN mappings (§3). A small Lua script adds one
more channel, `CtrlStatus`, that tells you whether the controller itself is
still there (§4). Both work side by side on the same bus.

The design and the reasons behind it are in
[`design/can-channel-states.md`](design/can-channel-states.md).

> **Updating from 1.4.0 or earlier? Every camera channel has to be set up
> again.** The bytes moved and some numbers now mean something else, so an old
> setup can show believable wrong values, such as "Idle" for a camera that is
> recording. See §5.

---

## 1. What the controller sends

Five frames, each once a second:

| CAN ID (default) | In decimal | Frame | Length |
|---|---|---|---|
| `0x601` | 1537 | Controller status | 1 byte |
| `0x610` | 1552 | Camera 1 | 8 bytes |
| `0x611` | 1553 | Camera 2 | 8 bytes |
| `0x612` | 1554 | Camera 3 | 8 bytes |
| `0x613` | 1555 | Camera 4 | 8 bytes |

They are standard 11-bit IDs. Both can be changed in the controller's web UI
under **Settings → CAN-BUS Settings**. The camera IDs are always four in a row,
starting at **Camera Telemetry Base (TX)**, so changing the base moves all four.

Every camera slot sends its frame, including empty ones. That way "no camera
here" looks different from a wiring fault.

### Camera frame

The same layout for every camera. Every channel is **signed**.

| Byte | Channel | Type | Values |
|---|---|---|---|
| 0 | `Status` | signed, 1 byte | -2 to 2 |
| 1 | `Battery` | signed, 1 byte | -2 to 5 |
| 2 | `BattPct` | signed, 1 byte | -1 to 100 |
| 3–4 | `Time` | signed, 2 bytes, little-endian | -2 to 32767 minutes |
| 5 | `GPS` | signed, 1 byte | -1 to 1 |
| 6–7 | Unused | – | Always 0 |

### Controller status frame

| Byte | Channel | Type | Values |
|---|---|---|---|
| 0 | `State` | unsigned, 1 byte | 1 running, 2 shutting down, 3 shut down |

The script in §4 turns this into the `CtrlStatus` channel. Don't map it directly.

---

## 2. What the values mean

The two negative values mean the same kind of thing on every channel:

- **`-1` = not available.** There is nothing to show.
- **`-2` = something is missing or wrong:** the camera (`Status`), its battery
  (`Battery`) or its card (`Time`).

### `Status`

| Value | Suggested dash text | When |
|---|---|---|
| `-2` | Disconnected | A camera is assigned but isn't connected yet, or has dropped off |
| `-1` | Not available | No camera in this slot |
| `1` | Idle | Connected, not recording |
| `2` | Recording | Connected and recording |

`0` is never sent.

### `Battery`

| Value | Suggested dash text |
|---|---|
| `-2` | No battery |
| `-1` | Not available |
| `0` | Empty |
| `1` | Low |
| `2` | Medium |
| `3` | Full |
| `4` | Charging |
| `5` | Overheating |

It shows the most important one: overheating, then no battery, then charging,
then the level.

### `BattPct`

`0`–`100` is the percentage. `-1` means there isn't one: no camera, not
connected, no battery fitted, or a camera that doesn't report a level.

### `Time`

| Value | Suggested dash text | When |
|---|---|---|
| `-2` | Card error | Card missing, needs formatting, or swapped |
| `-1` | Not available | No camera, not connected, or the camera doesn't report it |
| `0` | Full | Card full, or less than a minute left |
| `1` or more | Minutes left | |

This is recording time at the camera's **current video settings**, not free
space. Changing resolution or frame rate changes it, and two cameras with the
same card can show different numbers.

### `GPS`

| Value | Suggested dash text | When |
|---|---|---|
| `-1` | Not available | No camera, not connected, or the camera doesn't report GPS |
| `0` | No GPS lock | |
| `1` | GPS locked | |

This is the camera's own GPS, not RaceCapture's. It tells you whether the
footage will carry position data.

---

## 3. Map the camera channels

### With the presets

There is one preset for each camera: **ESP32-CAN-X2 Cam1**, **ESP32-CAN-X2 Cam2**,
**ESP32-CAN-X2 Cam3** and **ESP32-CAN-X2 Cam4**.

1. In the RaceCapture app, open **Setup → CAN Mapping**.
2. Press **Presets**, open **Shared**, and find **ESP32-CAN-X2 Cam1**.
3. Import it. Do the same for each other camera you have.
4. Write the configuration to your RaceCapture.

Check that the channels are on the CAN bus the controller is wired to. The names
should match the table below. If you see `Batt`, `Flags`, `SD`, `Rec` or `Mins`
instead, that is the old layout: see §5.

### By hand

Add the channels below in **Setup → CAN Mapping**, on the bus the controller is
connected to. These settings are the same for all of them:

| Setting | Value |
|---|---|
| Source type | **Signed** |
| Rate | 1 Hz |
| Multiplier, divider, adder | 1, 1, 0 |
| Precision | 0 |
| Sub ID | None |
| Mask | 0 |

**RaceCapture's CAN ID field expects decimal**, so both forms are in the table.
Entering `610` instead of `1552` gives you a channel that never updates.

If you moved the base ID, shift every CAN ID below by the same amount.

| Channel name | CAN ID | Offset | Length | Type | Endian | Min | Max | Units |
|---|---|---|---|---|---|---|---|---|
| `Cam1Status` | `0x610` (1552) | 0 | 1 | Signed | – | -2 | 2 | – |
| `Cam1Battery` | `0x610` (1552) | 1 | 1 | Signed | – | -2 | 5 | – |
| `Cam1BattPct` | `0x610` (1552) | 2 | 1 | Signed | – | -2 | 100 | `%` |
| `Cam1Time` | `0x610` (1552) | 3 | 2 | Signed | **little** | -2 | 32767 | `min` |
| `Cam1GPS` | `0x610` (1552) | 5 | 1 | Signed | – | -2 | 1 | – |
| `Cam2Status` | `0x611` (1553) | 0 | 1 | Signed | – | -2 | 2 | – |
| `Cam2Battery` | `0x611` (1553) | 1 | 1 | Signed | – | -2 | 5 | – |
| `Cam2BattPct` | `0x611` (1553) | 2 | 1 | Signed | – | -2 | 100 | `%` |
| `Cam2Time` | `0x611` (1553) | 3 | 2 | Signed | **little** | -2 | 32767 | `min` |
| `Cam2GPS` | `0x611` (1553) | 5 | 1 | Signed | – | -2 | 1 | – |
| `Cam3Status` | `0x612` (1554) | 0 | 1 | Signed | – | -2 | 2 | – |
| `Cam3Battery` | `0x612` (1554) | 1 | 1 | Signed | – | -2 | 5 | – |
| `Cam3BattPct` | `0x612` (1554) | 2 | 1 | Signed | – | -2 | 100 | `%` |
| `Cam3Time` | `0x612` (1554) | 3 | 2 | Signed | **little** | -2 | 32767 | `min` |
| `Cam3GPS` | `0x612` (1554) | 5 | 1 | Signed | – | -2 | 1 | – |
| `Cam4Status` | `0x613` (1555) | 0 | 1 | Signed | – | -2 | 2 | – |
| `Cam4Battery` | `0x613` (1555) | 1 | 1 | Signed | – | -2 | 5 | – |
| `Cam4BattPct` | `0x613` (1555) | 2 | 1 | Signed | – | -2 | 100 | `%` |
| `Cam4Time` | `0x613` (1555) | 3 | 2 | Signed | **little** | -2 | 32767 | `min` |
| `Cam4GPS` | `0x613` (1555) | 5 | 1 | Signed | – | -2 | 1 | – |

Field names vary a little between RaceCapture versions, for example "Offset" or
"CAN Offset". The values don't change.

### Tips

- **Map only the cameras you use.** An empty slot only ever sends `-1`.
- **Give "low battery" and "low time" alerts a floor of 0.** Otherwise they also
  fire for `-1` and `-2`.
- **If your dash can't put text on negative numbers,** map the channel as
  unsigned and label `255` for `-1` and `254` for `-2`. For `Time` they are
  `65535` and `65534`. The controller sends the same bytes either way.
- **The original RaceCapture/Track allows only 10 mappings,** which is enough
  for two cameras. Published firmware for the Pro MK2, MK3 and Track MK2 allows
  100.
- **Mapped channels hold their last value** if the controller loses power. That
  is what `CtrlStatus` is for (§4).

---

## 4. Add `CtrlStatus` with the Lua script

RaceCapture keeps the last value it received on a CAN channel, and its published
firmware has **no timeout setting** for them. If the controller loses power, a
camera can go on showing "Recording" indefinitely.

The [RaceCapture Lua script](racecapture-lua.md) covers that. It creates one
channel:

| `CtrlStatus` | Suggested dash text | When |
|---|---|---|
| `-2` | Disconnected | Nothing heard from the controller for 5 seconds, or not yet |
| `1` | Running | |
| `2` | Shutting down | |
| `3` | Shut down | Shown for about 7 seconds, then `-2` once the controller is quiet |

**Put `CtrlStatus` on your dash, or give it an alert.** While it is `-2`, ignore
the camera channels: they are showing old values. The script can't clear them,
because RaceCapture only lets a script change channels that it made itself.

RaceCapture updates the mapped channels from every frame first, then passes Lua a
copy, so the mappings and the script don't get in each other's way.

How to load the script, which version your firmware needs, and what to do on a
busy bus are in [`racecapture-lua.md`](racecapture-lua.md).

**Tested on a RaceCapture/Pro MK2** (firmware 2.25.1): the script loads, and
`CtrlStatus` and all 20 camera channels read correctly with four cameras. The
change to `-2` after a power loss has only been simulated so far.

---

## 5. Updating from an earlier version

1. **Delete every old camera channel:** `Batt`, `Flags`, `SD`, `Rec`, `Mins` and
   `Bars` for each camera.
2. **Delete anything mapped on `0x601`.** Version 1.4.0 and earlier sent the four
   camera states there. It now carries the controller's own status.
3. Add the new channels (§3).
4. Load the [script](racecapture-lua.md).

What happened to each old channel:

| Old channel | Now |
|---|---|
| `Rec` | `Status`, **with different numbers**: idle was 2 and is now 1, recording was 3 and is now 2 |
| `Batt` | `BattPct`. Unknown was 255 and is now `-1`. The special value 101 for charging is gone |
| `Bars` | `Battery`, values 0 to 3 |
| `Flags` | Charging is `Battery` 4 and overheating is `Battery` 5. "Too cold" is no longer sent |
| `SD` | `Time`: full is `0`, any card fault is `-2` |
| `Mins` | `Time`. Unknown was 65535 and is now `-1` |

---

## 6. Readings that look wrong but aren't

**"Charging" goes away while the camera is still plugged in.** The camera
reports that it is charging, not that a cable is attached. Once full it reads
`3`. That can lag: a Hero 9 still said "charging" at 100%. It also goes away
while the camera is recording: GoPro's Hero 7 manual says the battery doesn't
charge during a recording and starts again when you stop. Until then `Battery`
shows the level.

**"Disconnected" together with "Overheating".** The camera got too hot and shut
itself down. The controller remembers the overheating, so the dash can show why
the camera stopped. It clears when the camera reconnects and has cooled down.

**A Hero 4's percentage jumps by a third.** That camera only reports bars, so
`BattPct` steps through 0, 33, 67 and 100. While it charges it reports no level
at all, so `BattPct` is `-1` and `Battery` is `4`.

**A Hero 4 with no battery says "Charging".** On USB power it claims to be
charging a battery whether or not one is fitted.

**A Hero 10 Black Bones shows a battery level.** It has no battery, but claims
one.

What each camera reports:

| Camera | Channels |
|---|---|
| Hero 6 and newer (Bluetooth) | All of them. `GPS` depends on the model |
| Hero 4 Black and Silver | All but `GPS` |
| Everything else on WiFi: Hero 2, Hero 3, Hero 4 Session, Hero 5 | `Status` only |

---

## 7. When the controller shuts down or loses power

**Shutdown** (the web UI's SHUTDOWN button, or a `0x603` frame): the controller
sends three last rounds, about three seconds. In those, `State` is `3`, cameras
read `-2` on `Status`, empty slots read `-1`, and all other channels are `-1`.
Then it goes quiet until it is restarted. The camera channels stay on those
values, which are correct, and `CtrlStatus` goes from `3` to `-2` about five
seconds later.

**Power loss:** nothing more is sent. The camera channels keep their last values,
and `CtrlStatus` changes to `-2` after about five seconds.

---

## 8. Checking it on the bench

If no camera data appears, check in this order:

1. **Do the bus speeds match?** RaceCapture and the controller must use the same
   one. The controller's default is 1 Mbps, under **Settings → CAN-BUS Settings →
   CAN Baud Rate**. Changes apply after a restart.
2. **Is the bus wired and terminated?** CAN H goes to CAN H and CAN L to CAN L,
   on the board's **CAN 1** port. A CAN bus needs a 120 Ω terminator at each end
   and none in between.
3. **Is the controller's firmware new enough?** Open
   `http://10.71.79.1/api/settings/can`. If `channels` has no
   `controller_status` entry, the firmware predates this layout. The web pages
   and the firmware are updated separately, so the settings screen alone doesn't
   prove it.
4. **Are the IDs what you expect?** The same page lists every configured `id`.
   Changes apply after a restart.
5. **Is the camera reporting?** `http://10.71.79.1/api/paired-cameras` shows each
   camera's `telemetry`, with `null` for anything it hasn't reported. If it is
   `null` there, `-1` on the bus is correct.
