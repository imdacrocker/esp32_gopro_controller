# RaceCapture Lua script

This script runs on your RaceCapture and connects it to the controller. It:

- tells the controller when RaceCapture is logging, so the cameras start and stop,
- sends the time, so the cameras' clocks are right,
- creates a `CtrlStatus` channel that shows whether the controller is connected.

The camera channels (status, battery, time left) don't come from this script.
They are CAN mappings: see [`racecapture-can-mapping.md`](racecapture-can-mapping.md).

The original RaceCapture/Track has no Lua, so it can't run this script.

---

## Which script do I need?

| RaceCapture firmware | Use |
|---|---|
| 2.25.0 or newer | The preset, or [the current script](#script-for-firmware-2250-or-newer) |
| Older than 2.25.0 | [The older-firmware script](#script-for-firmware-older-than-2250) |

The only difference is how they get the time. Older firmware has no `Utc`
channel, so the script has to work the time out from the date.

If you can, update RaceCapture and use the current script. On older firmware the
clock stops whenever the GPS lock is lost.

---

## Load the script

**From the preset** (firmware 2.25.0 or newer):

1. In the RaceCapture app, open **Setup → Scripting**.
2. Press **Presets**, open **Shared**, and find **ESP32 Camera Telemetry**.
3. Import it, then write the configuration to your RaceCapture.

**By hand:** copy the right script from below into **Setup → Scripting**, then
write the configuration to your RaceCapture.

> **Already have a script?** Either way replaces it. See
> [Combining it with your own script](#combining-it-with-your-own-script).

---

## Script for firmware 2.25.0 or newer

This is the same as [`SendUTCAndLogging.lua`](../SendUTCAndLogging.lua).

```lua
-- RaceCapture CAN bus the controller is on: 0 = CAN 1, 1 = CAN 2
local BUS = 0

local function packUint64LE(val)
    local b = {}
    for i = 1, 8 do
        b[i] = math.floor(val % 256)
        val  = math.floor(val / 256)
    end
    return b
end

function sendUtc()
    -- Milliseconds since 1970, UTC. Not getDateTime(): that returns the time of the
    -- last GPS fix, so it stands still whenever the GPS lock is lost.
    local utc = getChannel("Utc")
    if not utc or utc < 1000000000000 then
        return                             -- no GPS time yet
    end
    txCAN(BUS, 0x602, 0, packUint64LE(math.floor(utc)))
end

-- Controller status, received from the ESP32 on 0x601 once a second and published
-- as one channel, CtrlStatus:
--   1 running, 2 shutting down, 3 shut down, -2 nothing heard for 5 seconds
-- The camera channels (0x610-0x613) are not handled here. Map them as ordinary
-- CAN channels: docs/racecapture-can-mapping.md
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

Tested on a RaceCapture/Pro MK2 with firmware 2.25.1.

---

## Script for firmware older than 2.25.0

```lua
-- RaceCapture CAN bus the controller is on: 0 = CAN 1, 1 = CAN 2
local BUS = 0

local function packUint64LE(val)
    local b = {}
    for i = 1, 8 do
        b[i] = math.floor(val % 256)
        val  = math.floor(val / 256)
    end
    return b
end

-- Days since 1970-01-01 from a calendar date. Closed form (Howard Hinnant's
-- days_from_civil), so no loop over years and no month table.
local function daysFromCivil(y, m, d)
    if m <= 2 then y = y - 1 end
    local era = math.floor(y / 400)
    local yoe = y - era * 400                   -- year of era  [0, 399]
    local mp  = (m + 9) % 12                    -- March = 0 ... February = 11
    local doy = math.floor((153 * mp + 2) / 5) + d - 1
    local doe = yoe * 365 + math.floor(yoe / 4) - math.floor(yoe / 100) + doy
    return era * 146097 + doe - 719468
end

function sendUtc()
    -- This is the time of the last GPS fix, so it stands still whenever the GPS
    -- lock is lost. Firmware 2.25.0 and newer has a Utc channel that keeps going.
    local year, month, day, hour, minute, second, ms = getDateTime()

    -- Before GPS lock this reads back as zeros or 1970. Don't send that.
    if not year or year < 2000 or month < 1 or month > 12 or day < 1 then
        return
    end

    local days    = daysFromCivil(year, month, day)
    local epochMs = ((days * 86400) + (hour * 3600) + (minute * 60) + second) * 1000
                    + (ms or 0)
    txCAN(BUS, 0x602, 0, packUint64LE(epochMs))
end

-- Controller status, received from the ESP32 on 0x601 once a second and published
-- as one channel, CtrlStatus:
--   1 running, 2 shutting down, 3 shut down, -2 nothing heard for 5 seconds
-- The camera channels (0x610-0x613) are not handled here. Map them as ordinary
-- CAN channels: docs/racecapture-can-mapping.md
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

Tested in a Lua 5.1 interpreter, but not yet on a RaceCapture.

---

## Combining it with your own script

RaceCapture runs one script, with one `onTick`. To add this to yours:

1. Copy everything above `setTickRate(50)` to the top of your script.
2. Copy the three lines inside `onTick` into your own `onTick`.
3. Keep your tick rate if you like. At 10 or more the cameras still react
   quickly, but a slow tick makes `CtrlStatus` less reliable on a busy bus.

Don't add `setCANfilter`. It filters the whole bus, so it can block the camera
channels too.

---

## Using a different CAN bus or different IDs

- **CAN bus:** change `BUS` at the top of the script. `0` is CAN 1 and `1` is
  CAN 2.
- **CAN IDs:** if you changed them in the controller's web UI under
  **Settings → CAN-BUS Settings**, change them in the script to match.

This is what the script sends and receives:

| Purpose | ID (default) | In decimal | Name in the web UI | Contents |
|---|---|---|---|---|
| Logging state, sent | `0x600` | 1536 | Logging Command (RX) | Byte 0 is non-zero while logging |
| Time, sent | `0x602` | 1538 | GPS UTC (RX) | Milliseconds since 1970 in UTC, 64-bit little-endian |
| Controller status, received | `0x601` | 1537 | Controller Status (TX) | Byte 0: 1 running, 2 shutting down, 3 shut down |

The controller also accepts an optional **shutdown request** on `0x603` (1539):
send it with byte 0 non-zero and the controller stops the cameras and shuts down.
The scripts above don't use it.

---

## If something isn't working

**The cameras don't start with logging.** Check that:

1. **Automatic Control** is on in the controller's web UI.
2. The camera shows as connected there, and **Record All** works with Automatic
   Control turned off. If not, the problem is the camera, not the CAN bus.
3. RaceCapture and the controller use the same CAN speed. The controller's
   default is 1 Mbps, under **Settings → CAN-BUS Settings → CAN Baud Rate**.
4. `BUS` in the script is the RaceCapture CAN port you wired to.

**The controller's time is wrong or missing.** RaceCapture sends nothing until it
has the time from GPS. Take it outside, or press **Sync** in the web UI.

**`CtrlStatus` keeps dropping to `-2`.** Lua's receive queue holds only five
frames, shared by everything on that bus. In simulation this was fine up to about
200 other frames a second. From about 300, `CtrlStatus` dropped to `-2` by mistake
dozens of times an hour. On a bus like that, put the controller on RaceCapture's
second CAN bus. The mapped camera channels aren't affected.
