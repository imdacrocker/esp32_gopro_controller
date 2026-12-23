# CAN channel redesign: one simple frame per camera, plus a controller status

**Status:** Implemented. Host tests pass, both products build, and the wireless
firmware runs on a controller with four cameras. A RaceCapture/Pro MK2 reads all
20 camera channels and `CtrlStatus` correctly. The rest of the bench checks are
still to do (§8).
**Date:** 2026-12-22

Replaces the seven-byte per-camera frame with five channels a driver can read
at a glance: status, battery, battery percentage, recording time left and GPS
lock. Still one frame per camera, on the same IDs (`0x610`–`0x613`), once a
second.

Also adds a small status frame from the controller itself on `0x601`, so a Lua
script can tell when the controller has gone quiet (§6).

Supersedes the frame layout in [`camera-telemetry.md`](camera-telemetry.md)
§6.3.

---

## 1. The frame

| Byte | Channel | Type | Values |
|---|---|---|---|
| 0 | `Status` | signed, 1 byte | -2 to 2 |
| 1 | `Battery` | signed, 1 byte | -2 to 5 |
| 2 | `BattPct` | signed, 1 byte | -1 to 100 |
| 3–4 | `Time` | signed, 2 bytes, little-endian | -2 to 32767 minutes |
| 5 | `GPS` | signed, 1 byte | -1 to 1 |
| 6–7 | Unused | – | Sent as 0 |

The channels are packed from the start with no gaps. `Time` starting on an odd byte is fine: RaceCapture reads a
2-byte value from any offset.

The two negative values mean the same kind of thing everywhere:

- **`-1` = not available.** There is nothing to show.
- **`-2` = something is missing or wrong:** the camera (`Status`), its battery
  (`Battery`) or its card (`Time`).

## 2. The channels

### `Status`

| Value | Dash text | When |
|---|---|---|
| `-2` | Disconnected | A camera is assigned but isn't connected, or is linked but hasn't said whether it is recording |
| `-1` | Not available | No camera is assigned to this slot |
| `1` | Idle | Connected, not recording |
| `2` | Recording | Connected and recording |

`0` is never sent.

A card problem does not change `Status`. The camera still reads `1`, and `Time`
shows the problem.

### `Battery`

| Value | Dash text |
|---|---|
| `-2` | No battery |
| `-1` | Not available |
| `0` | Empty |
| `1` | Low |
| `2` | Medium |
| `3` | Full |
| `4` | Charging |
| `5` | Overheating |

One value can only say one thing, so the order is: **overheating, then no
battery, then charging, then bars.** `BattPct` still shows the level while the
camera is charging or overheating.

**"No battery"** means a connected camera running on external power with its
battery out. All four cameras were tested that way on 2026-12-22, powered over
USB:

| Camera | Says it has a battery? | Bars | Percent | New `Battery` |
|---|---|---|---|---|
| Hero 9 Black | **No** (correct) | 0, sometimes "charging" for a few seconds | 0 | `-2` |
| Hero 7 Black | **No** (correct) | Charging | 0 | `-2` |
| Hero 4 Black | Yes (wrong) | Charging | Not reported | `4` |
| Hero 10 Black Bones | Yes (wrong) | 2 | 80 | `2` (wrong, out of scope) |

- **Hero 7 and Hero 9** report it properly. "No battery" has to beat "charging":
  the Hero 7 claims to charge a battery that isn't there, and the controller's
  log shows the Hero 9 briefly doing the same. Fitting batteries while they were
  connected changed both to "yes" (Hero 9 at 100%, Hero 7 at 95%), so the status
  really does follow the battery.
- **Hero 4 can't be fixed.** It always claims a battery, so it reads `4`,
  "Charging", on USB. The part of its status reply that could be compared with
  an earlier one, taken with a battery fitted, showed no other battery clue.
- **Hero 10 Bones: out of scope for now.** It has no battery at all, but claims
  one, so it will keep showing 2 bars and 80%. If this is picked up later: it
  calls itself a "HERO10 Black" with the same model number, but its firmware
  version starts `H21.01.71`, where GoPro's catalogue implies `H21.01.01` for
  the normal Hero 10. That was seen on one camera only.

A camera on permanent power reads `4` while it tops up, then `3` once it stops
charging. That can lag: the Hero 9 still said "charging" at 100%.

**After an overheating shutdown,** the camera drops off, so its live warning
disappears just when it is needed. The controller already remembers it, so it
keeps sending `5` until the camera reconnects and reports that it is no longer
too hot. Reconnecting alone doesn't clear it: the camera has to answer first. The dash
then shows `Status` "Disconnected" beside `Battery` "Overheating", which
explains why it stopped. The memory also clears if the slot is removed or the
controller restarts.

### `BattPct`

| Value | Dash text | When |
|---|---|---|
| `-1` | Not available | No camera, not connected, no battery, or the camera doesn't report a level |
| `0`–`100` | The percentage | |

A Hero 4 only reports bars, so its percentage steps through 0, 33, 67 and 100.
While it is charging it reports no level at all, so `BattPct` is `-1` and
`Battery` says "Charging". The old special value of 101 is gone.

### `Time`

| Value | Dash text | When |
|---|---|---|
| `-2` | Card error | Card missing, format error, or card swapped |
| `-1` | Not available | No camera, not connected, or the camera doesn't report it |
| `0` | Full | Card full, or less than a minute left |
| `1` or more | Minutes left | At the camera's current video settings |

- The card state is checked first, so a missing card reads `-2` even if the
  camera also reports 0 minutes.
- "Busy" is not an error. It clears by itself, so `Time` keeps showing minutes.
- A disconnected camera reads `-1`, not `-2`. Otherwise every camera that is
  simply switched off would show "Card error".

### `GPS`

| Value | Dash text | When |
|---|---|---|
| `-1` | Not available | No camera, not connected, or the camera doesn't report GPS |
| `0` | No GPS lock | The camera reports no lock |
| `1` | GPS locked | The camera reports a lock |

- This is the camera's own GPS, not RaceCapture's. It tells you whether the
  footage will carry position data.
- GoPro only reports yes or no. There is no satellite count or accuracy.
- Tested over Bluetooth: Hero 7, Hero 9 and Hero 10 Bones all answer, and the
  Hero 9 reported a lock.
- A camera without GPS may answer `0` instead of nothing, and would then read
  "No GPS lock".
- Listed for the Black models from Hero 5 to Hero 11 and for MAX. Not Hero 4,
  Hero 5 Session or Hero 12. The controller can only read it over Bluetooth, so
  from Hero 6 up. The lists used don't cover Hero 8 or 13.

## 3. What each situation looks like

| Situation | `Status` | `Battery` | `BattPct` | `Time` | `GPS` |
|---|---|---|---|---|---|
| No camera in this slot | -1 | -1 | -1 | -1 | -1 |
| Camera switched off or out of range | -2 | -1 | -1 | -1 | -1 |
| Ready, 90 minutes left | 1 | 2 | 64 | 90 | 1 |
| Recording, 85 minutes left | 2 | 2 | 60 | 85 | 1 |
| Ready, on charge indoors | 1 | 4 | 55 | 90 | 0 |
| Ready, on external power with no battery | 1 | -2 | -1 | 90 | 1 |
| Ready, no card | 1 | 3 | 95 | -2 | 1 |
| Card full | 1 | 3 | 95 | 0 | 1 |
| Recording and overheating | 2 | 5 | 40 | 60 | 1 |
| Overheated and shut down | -2 | 5 | -1 | -1 | -1 |
| Hero 4, ready, charging or on USB with no battery | 1 | 4 | -1 | 90 | -1 |
| Hero 2, 3 or 5, recording (reports nothing else over WiFi) | 2 | -1 | -1 | -1 | -1 |
| Controller shut down, camera assigned | -2 | -1 | -1 | -1 | -1 |

The wired USB product doesn't read battery, card or GPS data yet, so those
channels stay at `-1` there.

## 4. What is dropped

These were in the old frame and are not on CAN any more. The camera drivers and
the web API still have them.

| Dropped | What replaces it |
|---|---|
| Exact card state | `Time`: full is `0`, any fault is `-2`. The dash can't tell a missing card from a format error |
| Charging and overheating flags | `Battery` 4 and 5 |
| "Too cold" flag | Nothing |

## 5. This breaks existing RaceCapture setups

`Status` reuses numbers that used to mean something else:

| Value | Before (`Rec`) | Now (`Status`) |
|---|---|---|
| 1 | Disconnected | Idle |
| 2 | Idle | Recording |
| 3 | Recording | Never sent |

An old label set on the new channel would show a recording camera as "Idle".
Every channel also moves to a new place in the frame, so **all channels must be
re-mapped when the firmware is updated.** A setup that hasn't been updated can
show believable wrong values. For example, its old `Rec` channel now reads part
of `Time`, so a camera with 2 minutes left shows "Idle" and one with 3 minutes
left shows "Recording".

The camera channels are ordinary CAN mappings. For each camera:

1. Delete the old channels.
2. Add the new ones from §1, all **signed**, and `Time` as little-endian.
3. Set the minimum to `-2`.
4. Give any "low battery" or "low time" alert a floor of 0, or it will also
   fire for `-1` and `-2`.

Also delete any old channels on `0x601`. That ID now carries the controller's
own status (§6).

RaceCapture keeps the last values if the controller loses power, and could show
"Recording" indefinitely. Its published firmware has **no timeout setting** for
CAN channels. The Lua script in §6 adds a channel that shows when this has
happened.

**Limits:** five channels on four cameras is 20 channels. RaceCapture's published
firmware allows 100 on the Pro MK2, MK3 and Track MK2, and counts channels made
in Lua separately. The **original Track** has no Lua and allows only 10 mappings, which is
enough for two cameras.

**If the dash won't put text on negative numbers,** map the channel as unsigned
and label `255` for `-1` and `254` for `-2` (`65535` and `65534` for `Time`).
The controller sends the same bytes either way.

## 6. Controller status frame (`0x601`)

One frame a second, one byte long. It exists so that a Lua script can notice
when it stops.

| Byte | Channel | Type | Values |
|---|---|---|---|
| 0 | `State` | unsigned, 1 byte | 1 running, 2 shutting down, 3 shut down |

On shutdown, the last three frames say `3`. Then this frame and the camera
frames all stop.

**Reusing `0x601` is fine.** Nothing else sends on it. Version 1.4.0 and earlier
used it for the four camera states, so an updated car may still have those
channels mapped, and they would show nonsense. They have to be deleted (§5).

### Reading it in Lua

The script publishes **one channel, `CtrlStatus`**: the state above, or `-2` when
nothing has been heard for 5 seconds. It leaves the camera channels alone, and
they stay ordinary CAN mappings.

An earlier version of this plan had the script read the camera frames too, so it
could set them to `-1` when the controller went quiet. That was dropped for
something simpler: map the cameras as usual, and let one channel say whether they
can be trusted. The cost is that camera channels keep their last values after a
power loss. `setChannel` only works on channels the script made with
`addChannel`, so a script can't reset a mapped one.

Checked against RaceCapture's published firmware source:

1. **Mapped channels and Lua can share a bus.** Each received frame updates the
   mapped channels first. Lua then gets a copy from its own queue, so reading a
   frame in Lua doesn't take it away from the mappings. The exception is
   `setCANfilter`, which filters the whole bus and would affect both. The script
   doesn't use it.
2. **`rxCAN` has to be told not to wait:** `rxCAN(BUS, 0)`. Without the second
   value it waits up to 100 ms every time, which would hold up the recording
   command.
3. **The time comes from the clock, not from counting ticks.** With the
   controller off and nothing else on the bus, each `txCAN` waits its full
   100 ms. The script sends two per tick, so ticks run about ten times
   slower just when the timeout matters. In simulation, a 5-second limit counted
   in ticks took about 40 seconds.
4. **The bus can't be too busy.** Lua's receive queue holds only five frames,
   shared by everything on that bus, and new frames are dropped when it is full.
   The controller therefore spaces its five frames 200 ms apart instead of
   sending them together. In simulation `CtrlStatus` was reliable up to about 200
   other frames a second. From about 300 it dropped to `-2` by mistake dozens of
   times an hour. On a bus like that, put the controller on RaceCapture's second
   CAN bus, which has its own queue. Mapped channels don't use this queue.
5. **Errors can't reach the recording command.** Three errors in a row stop the
   whole script, so the new code runs inside `pcall`.

```lua
local STATUS_ID, LOST_MS = 0x601, 5000
local statusCh, lastSeen = nil, nil

local function addStatusChannel()
    statusCh = addChannel("CtrlStatus", 1, 0, -2, 3)
    setChannel(statusCh, -2)
end

local function readStatus()
    for _ = 1, 10 do                       -- a limit, in case the bus is busy
        local id, ext, d = rxCAN(BUS, 0)   -- 0 = don't wait
        if id == nil then break end
        if id == STATUS_ID then
            lastSeen = getUptime()
            setChannel(statusCh, d[1])
        end
    end
    if lastSeen and getUptime() - lastSeen > LOST_MS then
        setChannel(statusCh, -2)
        lastSeen = nil
    end
end

-- pcall: three errors in a row stop the whole script, and a status readout must
-- never take the recording command down with it.
pcall(addStatusChannel)

setTickRate(50)
function onTick()
    sendUtc()
    txCAN(BUS, 0x600, 0, {isLogging(), 0, 0, 0, 0, 0, 0, 0}) -- Send the isLogging
    pcall(readStatus)
end
```

This is part of [`SendUTCAndLogging.lua`](../../SendUTCAndLogging.lua), where
`BUS` is set at the top. It loads and runs on a RaceCapture/Pro MK2. The 5-second
limit has only been tested in a simulation. Channel names can be at most 11 characters.

## 7. Firmware changes

| File | Change |
|---|---|
| [`camera_types.h`](../../components/cam_core/include/camera_types.h) | Name the new channel values. Add GPS lock (which can also be unknown) and "no battery". Lower the largest `Time` from 65534 to 32767, because a signed value has half the range (still about 22 days). Remove the flag bits |
| [`telemetry_pack.c`](../../components/cam_core/telemetry_pack.c) | New layout and the priority rules from §2. The bars-to-percentage conversion stays, but the special value 101 for charging goes |
| [`cam_core.c`](../../components/cam_core/cam_core.c) | Treat an unknown recording state as not connected. It used to read as idle. The remembered overheating clears only once the camera has answered. Side effect: the wired product's camera card says "connecting" until the first recording state arrives |
| [`status.c`](../../apps/wireless/components/gopro/open_gopro_ble/status.c) (Bluetooth cameras) | Add battery present (status 1) and GPS lock (status 68) to the existing 5-second request and read the replies. The request grows from 9 to 11 bytes and still fits in one packet |
| [`can_manager.c`](../../components/can_manager/can_manager.c) | At shutdown, send `-1` for empty slots, where all four used to be marked disconnected. Send the controller status frame too. Space the five frames 200 ms apart, each still once a second, instead of sending them together. The shutdown messages stay three full rounds |
| [`tx_schedule.c`](../../components/can_manager/tx_schedule.c) (new) | Decides which frame goes out on each 200 ms tick. Kept apart from `can_manager.c` so it can be tested on a PC |
| [`api_settings.c`](../../components/http_server_core/api_settings.c) and both web UIs | Bring back a CAN settings row, "Controller Status (TX)", default `0x601`. Reuse the old saved setting, `ch_status`, so a controller whose `0x601` was moved keeps its address |

The internal states and "unknown" markers stay as they are, and only the packer
translates them. The camera frame IDs and their base address setting don't
change. Hero 4 and older connect over WiFi, and that driver only marks the two
new readings as unknown: Hero 4 has no GPS and can't report a missing battery. "No battery" is
only used when a camera clearly reports it. A camera that says nothing is
assumed to have one.

### Tests

[`test_telemetry_pack.c`](../../tests/host/test_telemetry_pack.c) covers the
layout and [`test_tx_schedule.c`](../../tests/host/test_tx_schedule.c) the
sending order. Together they cover every row of the table in §3, plus:

- Overheating beats no battery, no battery beats charging, and charging beats
  bars.
- A camera that doesn't report whether it has a battery never reads `-2`.
- With no battery, `BattPct` is `-1` even if the camera reports 0.
- Overheating survives a disconnect, and clears when the camera reports it has
  cooled.
- A missing card beats a reported 0 minutes; a busy card doesn't hide the time.
- Leftover readings on a disconnected slot are not sent.
- The largest `Time` is still positive.
- GPS lock, no lock and unknown are three different values.
- Bytes 6 and 7 are always 0.
- The controller's state follows the shutdown steps.
- All five frames go out once in every second, and the shutdown messages still
  go out three times each.

### Docs

The mapping guide, the Lua script, the component READMEs and the older design
docs were updated to match. Two corrections came out of this work:

- **The Hero 4 battery test** in [`gopro-http-status.md`](gopro-http-status.md)
  §8. Its reading of 0 bars came from a flat battery that was fitted but not
  charging, on a special power adapter. With the battery out on USB, a Hero 4
  reports charging. It still claims a battery either way.
- **The advice to set a per-channel stale timeout in RaceCapture.** Its published
  firmware has no such setting for CAN channels.

### Order

One pull request, so users re-map once.

## 8. Checking it works

1. Host tests pass, and both products build.
2. On the bench, with RaceCapture connected:

| Setup | Expect |
|---|---|
| Empty slot | -1 on every channel |
| Paired camera, switched off | `Status` -2, the rest -1 |
| Camera connects | `Status` 1, then the other readings appear |
| Start recording | `Status` 2 |
| Take the card out while idle | `Time` -2, `Status` still 1 |
| Plug in a camera that isn't full | `Battery` 4, and `BattPct` still shows the level (Hero 6 and newer) |
| Hero 7 or Hero 9 on USB with the battery out | `Battery` -2, `BattPct` -1. Fit a battery and both show readings |
| Take a camera with GPS outdoors | `GPS` goes from 0 to 1 |
| Controller shutdown | Paired slots -2, empty slots stay -1, `CtrlStatus` 3. About 5 seconds later `CtrlStatus` goes to -2, and the camera channels stay as they are |
| Pull the controller's power | Within about 5 seconds `CtrlStatus` goes to -2. The camera channels keep their last values. The recording command keeps being sent |
| Power it back up | `CtrlStatus` returns to 1 and the camera channels update by themselves |

Overheating is hard to produce on demand, so expect to rely on the host tests
for it.

**Checked on 2026-12-23** with a RaceCapture/Pro MK2 (firmware 2.25.1) and four
idle cameras, a Hero 9, Hero 7, Hero 4 and Hero 10 Bones. Every channel matched
what the controller reported, including the negative values: `Time` -2 with no
card, and `GPS` -1 on the Hero 4. Also seen: `Battery` 4 on a charging Hero 7,
with `BattPct` still at 97.

**Still to do:** the rows about recording, an empty slot, a disconnected camera,
taking a card or battery out, shutdown and power loss.

## 9. Sources

- [GoPro status list](https://github.com/gopro/OpenGoPro/blob/main/demos/python/sdk_wireless_camera_control/open_gopro/models/constants/statuses.py)
  and [descriptions](https://github.com/gopro/OpenGoPro/blob/main/demos/python/sdk_wireless_camera_control/open_gopro/api/ble_statuses.py)
- [Per-model status lists](https://github.com/KonradIT/goprowifihack), which
  don't cover Hero 8, 12 or 13
- RaceCapture Lua: [functions](https://github.com/autosportlabs/RaceCapture-Pro_firmware/blob/master/src/lua/luaLoggerBinding.c),
  [error handling](https://github.com/autosportlabs/RaceCapture-Pro_firmware/blob/master/src/lua/luaTask.c)
  and the [`rxCAN` queue](https://github.com/autosportlabs/RaceCapture-Pro_firmware/blob/master/include/CAN/CAN_aux_queue.h)
- [RaceCapture CAN decoding](https://github.com/autosportlabs/RaceCapture-Pro_firmware/blob/master/src/CAN/can_mapping.c)
  and mapping limits ([MK3](https://github.com/autosportlabs/RaceCapture-Pro_firmware/blob/master/platform/mk3/capabilities.h),
  [original Track](https://github.com/autosportlabs/RaceCapture-Pro_firmware/blob/master/platform/rct/capabilities.h))
