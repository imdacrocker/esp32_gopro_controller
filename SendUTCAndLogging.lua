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
