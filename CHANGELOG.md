# Changelog

All notable changes to this project are documented here.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/).

User-facing changes (features, bug fixes, behavior changes) go in the dated
sections below. Each release section corresponds to a `vX.Y.Z` tag on `main`.

## [Unreleased]

## [1.5.0] - 2026-12-23

### Added
- **`SendUTCAndLogging.lua` now tells you whether the controller is still there.**
  It creates one RaceCapture channel, `CtrlStatus`: running, shutting down, shut
  down, or disconnected after five seconds of silence. RaceCapture keeps showing
  the last camera values it received if the controller loses power, even
  "Recording", so check this channel before trusting them. The camera channels
  themselves are ordinary CAN mappings. Tested on a RaceCapture/Pro MK2.
- **The controller now reads whether a camera has a battery fitted and whether
  its GPS has a lock**, on Bluetooth cameras. Hero 7 and Hero 9 report a missing
  battery correctly. A Hero 4 and a Hero 10 Black Bones always claim to have one.

### Fixed
- **`SendUTCAndLogging.lua` sent a stopped clock when RaceCapture lost its GPS
  lock.** It used the time of the last GPS fix, so the controller's clock stood
  still and a camera connecting later would have been set to the wrong time. It
  now uses RaceCapture's own running clock.
- **Removing a camera could break control of the ones listed after it.** The
  controller keeps a private record for each camera — its connection, its
  recording state — and looked that record up by the camera's position in the
  list. Taking a camera out moves every later camera up one place, so the next
  time one of those reconnected, the controller filed its connection under the
  wrong record. The camera showed as connected but ignored Record, and nothing
  retried, until the controller was restarted. Adding a camera after removing
  one, or changing the camera order through the API, could go further and send
  Record to a different camera from the one you pressed. Each camera now keeps
  its own record for as long as it is paired, wherever it sits in the list.
  Both Bluetooth cameras and the older ones controlled over WiFi were affected.

### Changed
- **BREAKING: the camera data on the CAN bus has a new, simpler layout. All
  camera channels in RaceCapture have to be set up again.** Each camera still
  sends one frame on the same ID, and it now carries five channels you can read
  at a glance:
  `Status` (disconnected, no camera, idle, recording), `Battery` (no battery, 0
  to 3 bars, charging, overheating), `BattPct`, `Time` (minutes of recording
  left, full, or card error) and `GPS` (whether the camera has a GPS lock).
  Negative numbers mean the same thing everywhere: `-1` is "not available", and
  `-2` is "missing or wrong". So a slot with no camera now looks different from
  a camera that isn't connected.
  **Delete the old channels first.** Some numbers were reused: "recording" was 3
  and is now 2, which used to mean "idle". An old setup can show believable
  wrong values. The exact card fault and the "too cold" warning are no longer on
  the bus. The web page still shows them.
  `docs/racecapture-can-mapping.md` has the new channels and a table of what each
  old one became.
- **`0x601` now carries the controller's own status** (running, shutting down,
  shut down) instead of the four camera states, which moved into each camera's
  own frame. It is there so that a RaceCapture script can notice when the
  controller goes quiet. Delete any channels you had mapped on `0x601`. The CAN
  settings screen shows it as "Controller Status (TX)", and if you had moved
  that ID, your setting is kept.
- **Camera data now goes out once a second instead of five times a second.**
  The controller was transmitting camera readings at 5 Hz even though the
  cameras themselves are only asked for those readings every five seconds, so
  four out of every five frames repeated what was already on the wire. It now
  sends once a second. Nothing on this channel is time-critical — it is there
  so you can see at a glance that a camera is connected, charging and has card
  space — and the result is a fifth of the bus traffic and a fifth of the log
  rows for the same information.
  **This does not slow down recording.** Starting and stopping cameras is
  driven the other way, by the logging command the controller *receives*, and
  that is acted on the moment the frame arrives, with no waiting on any timer.
  If you were using the recording state to find the exact moment a camera
  started, use the camera's own footage timestamps instead: it is now reported
  once a second rather than five times.
  The frames are also spread over the second rather than sent together, because
  RaceCapture's script receive queue only holds five.
  The all-off announcement sent at shutdown has been shortened from five
  repeats to three to suit the slower cadence, so it still finishes in about
  three seconds rather than stretching to five.

## [1.4.0] - 2026-12-17

### Fixed
- **The SD-card warnings on a camera card were drawn in plain grey** — "SD
  card full", "SD card busy", "SD card changed" and "SD needs formatting" were
  all meant to stand out in amber, and a conflict between two style rules left
  them looking exactly like the ordinary "2h 22m left" beside them. They now
  read amber as intended. The low-battery and overheating badges were never
  affected.
- **Hero 4 telemetry read "unknown" on every poll** — the camera was answering
  correctly all along. The controller could not find where the camera's reply
  ended its headers and began its data, so it discarded the whole payload and
  logged the reply as empty, which looked like a camera with nothing to say.
  A Hero 4 marks that boundary the way almost nothing else does: it does not
  mark it. Where a reply is supposed to leave an empty line between its headers
  and its data, this camera runs straight from one into the other, so the
  controller was hunting for something that was never sent. It now reads the
  reply's headers as the lines they are and recognises where they stop, which
  works whether or not the empty line is there. A reply it still cannot make
  sense of is logged with a sample of what arrived, and a reply that really is
  empty now says so instead of being reported as unreadable data.
  Confirmed against a Hero 4 Black over USB: ~950 bytes of camera data, read and
  reported on the first attempt after boot, with remaining recording time
  cross-checked against the free space on the card to make sure the figure is
  minutes and not something sixty times out.
  This affected every Hero 4 in every build that shipped with the feature, so
  anyone who saw blank telemetry should reflash.
- **A Hero 4 dropping off the controller every 30-45 s** — reading telemetry
  from the camera opened a fresh network connection to it every two seconds,
  and a camera of that age cannot absorb that: it holds each finished
  connection for a minute or more, runs out of room for new ones, and then
  stops answering the controller altogether — telemetry, status and keepalives
  at once — until it drops off and rejoins. The controller now tells the camera
  to let each connection go the moment it is finished with it, and asks for
  telemetry every ten seconds rather than every two. Cameras on the BLE path
  were never affected, and nor was any camera on a build without Hero 4
  telemetry.
- **RaceCapture showed stale camera state after a shutdown — a camera that was
  off could still read as connected, or even recording.** On reaching
  shutdown-complete the controller simply stopped transmitting, and a
  RaceCapture CAN channel holds its last received value, so every channel froze
  on whatever the final frame happened to carry. That frame was not reliably
  "all off", for two reasons: per-slot teardown is not synchronised to the 5 Hz
  transmit tick, so the last frame could fire up to 200 ms before the final
  slots finished; and a slot whose shutdown step failed or timed out can still
  read *idle* or *recording* when transmission ceases. Which slots were caught
  varied from one shutdown to the next, which is why it looked intermittent.
  The per-camera telemetry frames froze the same way, leaving a battery reading
  two bars on a camera that was switched off.
  The controller now announces the shutdown instead of just going quiet: on
  reaching shutdown-complete it transmits five deliberate all-off ticks —
  every slot *disconnected*, every telemetry field at its unknown sentinel —
  and only then goes silent. Repeated rather than sent once, because a
  transmit is dropped rather than queued when the bus is busy and a single
  final frame can be lost. The silence that follows is unchanged, so a logger
  configured with a per-channel stale timeout still sees the dropout it treats
  as the shutdown indicator; both kinds of consumer now end up correct.
- **Web UI could fail to load as its files grew, reporting a JavaScript syntax
  error.** Static assets were read into a buffer from `malloc()`, which on this
  build never uses PSRAM (`CONFIG_SPIRAM_USE_CAPS_ALLOC`) — so every asset
  competed with BLE, WiFi and per-camera state for internal RAM. Once
  `app.js.gz` passed ~19 KB a single contiguous internal allocation began
  failing intermittently under load, and the failure path answered the
  *script* request with the "Web UI not flashed" HTML placeholder as `200 OK`.
  The browser parsed HTML as JavaScript and reported
  `Uncaught SyntaxError: Unexpected token '<'`, so the page loaded with its
  camera list stuck on the spinner and nothing pointing at memory. Assets are
  now allocated from PSRAM (falling back to internal RAM where there is none),
  a failed read answers anything that is not a document with `500` instead of
  a plausible-looking page, and the error log reports the internal and PSRAM
  heaps separately — the old line printed totals that include PSRAM, so it
  claimed megabytes free at the moment a 20 KB internal allocation failed.

### Added
- **Telemetry for Hero 4 cameras, over their HTTP API** — a Hero 4 Black or
  Silver now reports battery level, charging, overheating, SD-card state and
  remaining recording time, on the same CAN frames and the same camera cards
  as a Hero 9. Until now only BLE-control cameras (Hero 6 and newer) reported
  anything; a Hero 4 could be started and stopped and nothing more, which is
  awkward given it is the camera most people run in a permanent install for
  its robustness.
  The data comes from `GET /gp/gpControl/status` on the camera's own HTTP
  server — the same one the controller already uses to set the camera clock —
  polled one camera at a time, every ten seconds, on a task of its own so it
  can never delay a shutter command or interrupt the keepalive that holds a
  camera on the link.
  **A Hero 4 reports its battery as a 0–3 bar level, not a percentage**, so
  there is now a separate battery-bars channel (CAN frame byte 6, and
  `battery_bars` in the API) and the camera card shows `2/3`. The controller
  deliberately does **not** convert bars into a percentage: a log reading
  "35 %" when the camera only ever said "one bar" is a number nothing stands
  behind. Expect bars to read *unknown* while a camera is charging — the
  camera reports charging instead of a level, not alongside one. Cameras that
  do report a percentage (Hero 5 and newer, and every BLE camera) now report
  both.
  Hero 4 Black and Silver are enabled today. Hero 4 Session, Hero 5, HERO+ and
  HERO 2018 serve the same endpoint and need only to be switched on once each
  has been checked on real hardware. **Hero 3, Hero 3+ and Hero 2 cannot ever
  report telemetry** — they have no status endpoint the controller can reach,
  so they will keep reading as all-unknown, which is the correct answer for
  them rather than a fault. See `docs/design/gopro-http-status.md`.
- **Camera telemetry on the CAN bus and the camera cards** — battery level,
  charging state, thermal flags, SD-card state and remaining recording time
  are now read from BLE-control cameras and published both on the bus and in
  the web UI. Telemetry rides the existing BLE status poll (no new BLE
  traffic, no extra connection) and is transmitted as **one 8-byte frame per
  camera** at 5 Hz, from a configurable base identifier: camera N transmits on
  `base + (N−1)`, default base `0x610` standard, so the stock block is
  `0x610`–`0x613`. One frame per camera rather than one field per frame means
  new fields cost reserved bytes instead of new CAN identifiers. The base has
  its own **Camera Telemetry Base (TX)** row in the CAN-BUS settings modal,
  which shows the block the base occupies (*"Uses 0x610–0x613 (4 cameras)"*)
  as you type, refuses a base with no room for its block, and reports an
  overlap against the whole range rather than just the first id.
  Each camera card now shows a battery pill, remaining time formatted as
  `2h 22m`, an SD-card message in place of the time when the card is full or
  missing, and a thermal badge. **A value the camera has not reported renders
  as nothing at all** — not `0%`, not "0m left": unknown is carried as a
  sentinel on the wire (`0xFF` / `0xFFFF`), surfaces as `null` in
  `/api/paired-cameras`, and draws no pill. Overheating is reported for
  **post-hoc diagnosis** — a latched flag survives the camera disconnecting,
  so a log can explain after the fact why a camera stopped recording, and it
  renders differently from live overheating. Not a live alarm, and the
  controller does no threshold logic: that belongs on the RaceCapture.
  `GET /api/settings/can` additionally reports a read-only `span` per channel
  so the UI holds no copy of the slot count. Wireless variant only — the
  wired firmware's USB driver reports no telemetry yet. See
  [`docs/design/camera-telemetry.md`](docs/design/camera-telemetry.md).

### Changed
- **A camera with no SD card is no longer sent start or stop commands.** It
  cannot record, so the command only ever did two things: nothing at the
  camera, and a retry every two seconds for as long as the operator's intent
  stood — on a WiFi RC camera, a burst of traffic spent on a camera that was
  always going to ignore it. The controller now checks what the camera says
  about its card first and holds the command back, saying so in the log the
  first time. **The intent is still remembered**: push a card in and the
  camera starts on the next check, with nothing to press again. Only a camera
  that positively reports *no card* is held back — a camera that has not
  reported its card at all (a Hero 3, or one that has only just connected) is
  commanded exactly as before, so nothing that worked yesterday stops working.
  A card that is full, busy or unformatted is still commanded too: the camera
  is the authority on those, and the operator can see them on the card in the
  web UI. One exception by nature: "fire all" to a group of WiFi RC cameras is
  a single broadcast every one of them hears, so it cannot be withheld from
  one of them without stopping the others recording.
- **A camera with no card now says so at the top of its card in the web UI,
  and its Record button is greyed out.** It used to read a green "Idle" — the
  same word, in the same green, as a camera that was ready to go — with a
  working Record button beside it that sent a command nothing came of. The
  badge now reads an orange **"No SD"** with a warning triangle, and the
  button is greyed out with the reason on hover. The pill lower down still
  reads "No SD card". Only "Idle" is replaced: a camera that is connecting,
  disconnected or needs re-pairing still says so, and one that is recording
  still plainly reads "Recording".
- **"0m left" now reads amber** instead of sitting in the same grey as "2h 22m
  left" — a card with no minutes on it records nothing even though the camera
  still calls the card healthy. That camera's badge and Record button are left
  alone on purpose: the controller does still command it, and changing the
  camera's resolution can put minutes back on the same card.
- **The diagnostic log now holds about a day of history instead of under two
  hours.** The log buffer has grown from 64 KB to 1 MB. It was small because it
  used to sit in the controller's own working memory, where it competed with
  the cameras, the network and the web page for the same scarce space — an
  earlier attempt to double it to 128 KB had to be reverted because it left too
  little room to serve the web UI. The buffer has been moved into the 8 MB of
  separate memory on the module, which nothing else was using, so the larger
  size costs the controller nothing; in fact it **gives back** the 64 KB the old
  buffer was occupying. Nothing about downloading or emailing a log changes, and
  a 1 MB log still downloads in a second or two.
  The practical difference is for chasing a fault that only shows up
  occasionally: at 64 KB a detailed capture filled up and threw away the
  evidence within a few minutes of starting, which is exactly how one field
  report missed the camera drop it was pulled to explain. There is now room for
  roughly an hour of full detail, or about a day of normal logging.
  The size is adjustable from 8 KB up to 4 MB for anyone building their own
  firmware. Note that a 4 MB log is an unwieldy thing to attach to an email.
- **An older camera's battery now reaches the CAN bus as a percentage, in
  steps of a third.** A Hero 4 has no battery percentage of its own — all it
  reports is a coarse 0-3 bar level — so the battery channel read "no data"
  for those cameras however full the battery was, and a dash gauge fed from it
  never moved. The controller now fills that channel in from the bar level:
  100, then 67, then 33, then 0. The reading therefore **drops in large jumps
  instead of sliding**, which is the conversion and not a sudden discharge, and
  it is not comparable with a camera that reports its own figure. The camera's
  own bar level is still sent alongside it, untouched, for anyone who wants the
  raw reading. Cameras that do report a percentage (Hero 5 and newer, and every
  Bluetooth camera) are unaffected and still send their own, including a
  genuine 0 %. Where there is no bar level either — a disconnected camera, or a
  charging one, which reports charging *instead of* a level — the channel still
  reads "no data" rather than inventing a number. The web UI is unchanged:
  these cameras' cards still show a bars badge rather than a percentage the
  camera never gave.
- **A camera on charge now reads `101` on the battery channel instead of "no
  data".** An older camera reports *charging* in place of a battery level, not
  alongside one, so there was nothing to send while it was plugged in and the
  channel read `255` — the same thing it reads for a camera that has dropped
  off the bus entirely, and it read that for as long as the camera stayed on
  charge. The channel now carries `101`, which is one step past the top of the
  camera's own range on purpose: it cannot be confused with a real percentage,
  and a gauge that clamps to 0-100 shows full rather than something
  nonsensical. It is a marker meaning "charging", not a claim about how full
  the battery is — the camera does not say, and neither does this. `255` on
  that channel now means only what it always claimed to: no reading at all.
  The charging flag and the bar-level channel are unchanged, so nothing that
  already reads those needs to change. Cameras that report their own
  percentage are unaffected: charging does not disturb that reading, so they
  keep sending it.

## [1.3.0] - 2026-12-11

### Added
- **"Needs re-pair" flag for cameras whose bond fails** — when a reconnect to
  an already-paired BLE camera can't be encrypted, the camera card now shows
  a *Needs Re-pair* badge, a one-line reason ("the camera no longer
  recognizes this controller" or "the camera stopped answering"), a hint
  that this usually follows *Reset Connections* on the camera, and a
  **Remove camera** button as the only action. Nothing is removed
  automatically. Flagged cameras are not auto-reconnected, so they no
  longer loop silently in the background scan. A rejected key flags at once;
  an unanswered encryption request (new 15 s guard on reconnects) flags
  after 3 in a row. The flag, reason, lifetime failure count and last-failure
  time persist in NVS (appended to the camera record — no re-pair needed on
  upgrade), are exposed by `/api/paired-cameras` (`needs_repair`,
  `repair_reason`, `bond_failures`, `last_bond_fail_time`), and every
  failure logs a `WARN` line with the reason and counts. The flag clears if
  a later link to that camera encrypts.
- **Wired (USB) product variant** — a second sibling firmware for connecting
  a single Hero10+ camera over USB instead of BLE/WiFi-RC. The ESP32-S3 acts
  as a USB host; the camera presents as a CDC-NCM/RNDIS network gadget and
  the controller communicates via the Open GoPro HTTP API over the USB netif.
  The SoftAP is kept purely for the web UI and browser OTA — the USB link and
  the SoftAP are independent network interfaces with no routing between them.
  Delivers the same CAN-bus trigger → start/stop/status/datetime/sleep
  behaviour and the same SoftAP web UI as the wireless variant. See
  [`docs/design/wired-variant.md`](docs/design/wired-variant.md).
  - **`apps/wired/`** — new top-level IDF project (mirrors `apps/wireless`).
    `sdkconfig.defaults` enables USB OTG host mode, disables BLE/Bluetooth
    stacks, and sets `CONFIG_PRODUCT_VARIANT="wired"`.
  - **`usb_host_net` component** — CherryUSB host bring-up, CDC-NCM/RNDIS
    class, lwIP netif + DHCP client, camera-IP derivation (`.51` from lease),
    and link-up/down callbacks modelled on `wifi_manager`'s station API.
  - **`gopro_usb` component** — implements the `camera_driver_t` vtable over
    Open GoPro HTTP. Handles enable, start/stop recording, status polling,
    datetime sync, and sleep. Registers one slot with `cam_core`.
  - **`http_server_wired` component** — thin adapter that calls
    `http_server_core_start()` then mounts wired-only endpoints (single-camera
    status, manual start/stop).
  - **Single-camera web UI** (`apps/wired/web_ui/`) — trimmed variant of the
    wireless UI using the same shared `/api/*` contract; no pairing flows,
    no multi-slot management.
- **Expanded the internal GoPro model table** — added 8 more GoPro models
  (HERO 2014, Fusion, HERO7 White, HERO7 Silver, the original Max, HERO 2024,
  MISSION1, and MISSION1 Pro) to the model enum and the "is a GoPro" check,
  cross-referenced against the hypoxic GoPro-Research camera database. These are
  recognised for **identification only** and are intentionally **not yet** wired
  into control, the capability predicates, or the web-UI model-name display —
  they remain unsupported pending hardware verification.

### Fixed
- **BLE: new cameras could not be paired once three had ever been bonded.**
  The NimBLE bond store held only 3 bonds, removing a camera never deleted
  its bond, and the startup stale-bond purge was never wired up — so after a
  few pair/remove cycles (or a camera "Reset Connections", which gives it a
  new address) the store filled up. NimBLE then refused to start pairing:
  `ble_gap_security_initiate()` failed silently, the link sat unencrypted,
  and the pair attempt timed out after 20 s with "Camera did not finish
  pairing in time". Now: bonds for cameras that are no longer configured are
  purged when the BLE host starts and whenever a camera is removed; a full
  store evicts its oldest bond instead of blocking pairing; capacity is
  raised to 6 (above the 4-camera limit); and a failed security initiate
  drops the link immediately so the failure is reported at once.
- **BLE: a pairing that failed partway left a phantom camera behind.** If the
  camera disconnected or stopped answering after bonding but before setup
  finished, its new slot stayed in RAM and the controller kept trying to
  reconnect it until reboot; only cancel and the 20 s watchdog cleaned up.
  Every failure — disconnect, timeout, cancel, watchdog — now runs one
  rollback: it drops the link and removes the slot (and its bond) if that
  pair attempt created it. Known cameras' slots are never touched.
- **BLE cameras never had their date/time set.** The `SetDateTime` (0x0D)
  packet sent over BLE split the value into separate date and time parameters
  with a type byte in front of each, but GoPro TLV commands have no
  per-parameter type byte — the camera read the first type byte as a length
  and rejected every request with INVALID_PARAMETER (status `0x02`). The
  packet now carries a single 7-byte date+time parameter
  (`09 0D 07 yy yy mm dd hh mm ss`), matching the Open GoPro spec. This
  affected both the immediate sync at connect and the deferred sync fired when
  UTC arrives from the RaceCapture or the web UI. The camera's response to
  `SetDateTime` is now logged — a rejection appears as a warning instead of a
  `DEBUG`-only line. Wi-Fi RC and wired cameras use a separate HTTP path and
  were not affected.
- **OTA: a failed re-upload could leave a stale "upload succeeded" flag.**
  The app/UI upload handlers now clear their success flag at the start of each
  attempt, before the inactive partition is erased. Previously, retrying an
  upload that then failed mid-stream could leave the flag set over a
  partially-erased slot, so a subsequent commit would boot-switch to a corrupt
  partition (the bootloader's image verification + rollback prevented an actual
  brick, but the behaviour was wrong).
- **`/api/logging-state` now bounds-guards its state-string lookup**, returning
  `"unknown"` for any out-of-range value instead of risking an out-of-bounds
  read.
- **Log capture: avoid formatting discarded log lines when capture is off.**
  With the in-RAM log ring disabled (the default), `DEBUG`/`VERBOSE` lines are
  no longer run through `vsnprintf` only to be thrown away — the tee now
  short-circuits before formatting, echoing `INFO`/`WARN`/`ERROR` to the UART
  and dropping the rest. Removes wasted CPU on the common path.
- **OTA: a failed upload could let a later re-upload skip writing against an
  erased partition.** The SHA-skip optimisation records each image's hash in
  NVS and skips re-writing an identical image. The stored hash is now cleared
  at the start of every app/UI write — before the partition is erased — instead
  of only being refreshed on success. Previously, an aborted write left the
  previous image's hash in NVS even though the partition had already been
  erased, so re-uploading that image would skip the write and commit/serve a
  corrupt partition. Especially relevant for the UI/storage image, which has no
  bootloader-rollback safety net.
- **Wi-Fi: camera tracking could break after repeated AP/STA switches.** The
  SoftAP station table is now cleared when the AP (re)starts and reuses an
  existing entry on re-association instead of always allocating a new one.
  Previously, the AP/STA bounce used during BLE-camera Wi-Fi pairing left stale
  entries behind (no per-station disconnect event is emitted when the AP is
  stopped), which over repeated cycles filled the fixed-size table and stopped
  newly-connected RC-emulation cameras from being tracked (their IP lookups
  returned 0).
- **Recovery: same OTA stale-upload-flag fix as the main app**, plus a UI-only
  commit in recovery no longer forces a boot switch to a possibly-appless
  `ota_0` (which could bounce the device back into recovery) — it now reports a
  no-reboot UI-only update, matching the main app's behaviour.
- **BLE: a camera vanishing mid-connect no longer stalls reconnect for the
  whole fleet.** BLE connection attempts now use a 30 s timeout instead of
  waiting forever. Previously, if a camera advertised and then disappeared
  (battery died, moved out of range) just as the controller tried to connect,
  the in-progress flag stayed set indefinitely and silently blocked automatic
  reconnection of every other camera until reboot. On timeout the controller
  now resumes its background reconnect scan as normal.
- **BLE: hardened the connect/encrypt callbacks** against a rare case where the
  connection descriptor could not be resolved, which previously passed an
  uninitialised peer address to internal handlers. The callback is now skipped
  cleanly in that case.
- **Pairing (BLE Hero6/7/8): out-of-memory during the Wi-Fi pair-complete step
  no longer crashes.** If the HTTP client fails to allocate, the controller now
  restores Wi-Fi AP mode and fails the pairing attempt cleanly instead of
  dereferencing a null handle.
- **Wi-Fi RC: setting the time no longer risks dropping cameras.** The HTTP
  date/time push to Hero4 cameras now runs on its own task instead of the shared
  RC work loop. Previously, when GPS time was acquired (or time was set in the
  UI), a single slow or unreachable Hero4 could block the loop that sends the
  keepalives every RC camera relies on — starving the whole fleet for several
  seconds and dropping otherwise-healthy cameras. Keepalives now keep flowing
  during time sync.
- **Removing a camera no longer disrupts the auto-recording correction of the
  others.** When a camera was deleted while other cameras were connected, the
  internal "make the camera's recording state match what was commanded" poll
  could get misrouted to the wrong camera (or silently stop) for the remaining
  cameras, because their poll timers weren't rebound to their new positions
  after the list was compacted. The remaining cameras' polls are now correctly
  re-established. Direct start/stop commands were never affected.

### Changed
- **Flash repartitioned — this release needs a full USB reflash and cannot
  be installed over the air.** `factory` grows to 1 MB (recovery no longer
  fits 768 KB on ESP-IDF v6.1.1), both OTA slots to 2 MB, `storage` shrinks
  from 3 MB to 512 KB for the ~146 KB web UI, and a new 1.75 MB
  feature-agnostic `assets` LittleFS volume is added for static data (such
  as the planned timezone database) that can be updated over the air
  independently of the app image. `nvs` keeps its offset deliberately, but
  everything after it moves, so a board has to be reprovisioned with
  `tools/flash_factory.ps1` instead of updated from the Updates panel. That
  reflash wipes NVS: **all cameras must be re-paired** and settings
  re-entered afterwards. Shrinking `storage` also cuts the UI OTA payload
  from 3,145,728 B to 524,288 B, since the image is partition-sized.
  `release-beta.yml` carried its own copy of the old offsets in its
  factory-merge step and is corrected to match.
- **`shutdown_manager` no longer depends on `open_gopro_ble`.**
  The BLE-terminate step is now routed through a new `terminate_link` vtable
  entry in `cam_core`; the BLE driver implements it, RC and USB leave it
  `NULL`. `shutdown_manager` now depends only on `cam_core` and compiles
  cleanly into the wired variant.
- **`gopro_model` promoted to a shared top-level component** at
  `components/gopro_model/`. Previously lived under
  `apps/wireless/components/gopro/`. Both the wireless gopro drivers and the
  new `gopro_usb` wired driver `REQUIRES gopro_model`.
- **`dev.ps1 -Product <variant>`** now accepts `wired` in addition to
  `wireless`, stamping `CONFIG_PRODUCT_VARIANT` and building the correct app.
- **`flash_factory.ps1`** updated to support the wired variant's flash layout
  and partition offsets.
- **CI matrix and release workflows** extended with a `wired` variant entry
  so the build, test, and release pipelines cover both apps.
  Build artefact is `esp32_gopro_canbus_wired.bin`.
- **Updated sdkconfig.defaults** for both the wired and wireless variants, enabled the Wifi and CAN in iRam, cleaned up old unused brownout settings

### Internal
- **Recovery app bumped to 1.2.0** — rebuilt on ESP-IDF v6.1.1 for the new
  1 MB `factory` partition. Recovery reporting `1.2.0` in `/api/version` is
  how to tell a unit has been reflashed with this release's `factory.bin`;
  a unit still on `1.1.0` is running the old partition table.
- **Toolchain moved to ESP-IDF v6.1.1.** All three apps build with no source
  changes and no new warnings or deprecation notices; `dependencies.lock`,
  the CI and release workflows, and the build docs follow. The `idf` floor in
  `apps/wireless/main` and `apps/wired/main` is raised from `>=6.0` to
  `>=6.1`, which is what the locks already required.
- **Octal PSRAM (8 MB) enabled on the wireless and wired apps** through
  `CAPS_ALLOC` rather than `MALLOC`, so plain `malloc()` keeps returning
  internal DRAM and no existing BLE / WiFi / httpd allocation silently moves
  to slower, non-DMA-capable memory — callers opt in with
  `MALLOC_CAP_SPIRAM`. Recovery stays PSRAM-free to protect its size budget.
- **`flash_factory.ps1` now fails the run when an external command fails.**
  It checks `$LASTEXITCODE` after each of the five external steps (both
  `idf.py` builds, the otadata stamp, merge-bin and write-flash) instead of
  printing the success banner regardless — a run that could not open the
  serial port previously reported provisioning as complete.
- `cam_core` gains a `terminate_link` vtable slot and a `cam_core_terminate_link()`
  helper; BLE driver registers its `ble_gap_terminate` implementation there.
- **Removed the dead `gopro_wifi_rc/diagnostic.c`** network-probe tool
  (`gopro_wifi_rc_diagnose()`). It was a temporary hardware bring-up aid no
  longer dispatched by any code path, but still compiled into the firmware.
  Dropped from the build, public header, and component README.

## [1.2.0] - 2026-06-03

### Internal
- **Bumped revovery app to 1.1.0** to reflect major change to release channels.
- **Multi-variant restructure (phases 1–4).** The firmware tree is now
  organised around a "product variant" axis so a future sibling controller
  (e.g. a wired/USB variant) can drop into `apps/<variant>/` and reuse
  every shared seam. Wireless is the only shipping variant before and
  after this work; no user-visible behavior change. Full plan:
  [`docs/multi-variant-restructure-plan.md`](docs/multi-variant-restructure-plan.md).
  - **Renamed** `apps/main → apps/wireless` (history preserved via
    `git mv`). Project name, `sdkconfig.defaults`, CI matrix, release
    YAML paths, and `factory.bin` merge offsets follow the new name.
    Build artefact is now `esp32_gopro_canbus_wireless.bin`.
  - **Lifted shared components** to top-level `components/`:
    `can_manager`, `log_ring`, `shutdown_manager`. Split the HTTP server
    into `http_server_core` (shared `/api/*` — settings, OTA, logs,
    system) and `http_server_wireless` (per-app handlers — pairing,
    cameras, RC, repair).
  - **Decomposed `camera_manager`** into a new shared
    `components/cam_core/` (recording-intent engine, driver vtable,
    `mismatch_step`, grace timers, recording-status cache, CAN-state
    map, time-sync fan-out — all BLE-free) plus
    `apps/wireless/components/camera_manager_wireless/` (the multi-slot
    table, NVS slot records, BLE pairing state machine, WiFi-RC glue).
    The shared `cam_core` header no longer pulls in NimBLE — BLE-typed
    declarations moved into a separate `camera_manager_ble.h`. Slot
    count is parameterised on `cam_core` so a future single-target
    variant can build with `N = 1`.
  - **Variant-aware release pipeline.** New `CONFIG_PRODUCT_VARIANT`
    Kconfig (default `"wireless"`), surfaced via `/api/version`'s new
    `product` field. The wireless and recovery update UIs read the
    field and compose a variant-aware OTA route:
    `latest-<channel>-<product>/manifest.json`. `release-beta`,
    `release-promote`, `release-dev`, and `ci` workflows are now
    parameterised over a `variant: [wireless]` matrix — each step
    stamps `CONFIG_PRODUCT_VARIANT` into the variant app and the shared
    recovery app, so one recovery source tree produces per-variant
    images. Immutable per-variant tag `v$VERSION-<variant>`; floating
    tags `latest-{beta,stable,dev}-<variant>`. Promote takes the
    unsuffixed base `v$VERSION` and the matrix appends the variant.
  - **Cloudflare Worker** drives the Launchpad TOML and a friendly
    `/<variant>/latest-<channel>/manifest.json` rewrite off a single
    `SUPPORTED_VARIANTS` list — adding a future variant is a one-line
    append. `launchpad.toml` has one `[app]` section per variant.
  - **`dev.ps1 -Product <variant>`** stamps the slug into both
    `apps/<Product>/sdkconfig.defaults` and
    `apps/recovery/sdkconfig.defaults` before `idf.py build`. `-App`
    still toggles main-vs-recovery.
  - **`make_manifest.py --product`** threads the slug into
    `manifest.product`.
- **Field-device migration note.** Existing devices that poll the
  unsuffixed `latest-stable/manifest.json` / `latest-beta/manifest.json`
  will 404 on auto-update once releases switch to the variant-suffixed
  tags. New firmware (this release onward) polls the suffixed routes.
  Recovery's manual upload flow remains a fallback for devices stuck on
  the old URL shape. The Cloudflare Worker must be redeployed
  (`cd tools/firmware-proxy && wrangler deploy`) close to the first
  variant-aware `release-beta` run.

## [1.1.0] - 2026-05-27

### Added
- **User-configurable CAN identifiers.** The four CAN frame IDs the
  controller uses are now editable from the **CAN-BUS Settings** sub-modal:
  Logging Command (RX, default `0x600`), Camera Status (TX, default
  `0x601`), GPS UTC (RX, default `0x602`), and Shutdown Request (RX,
  default `0x603`). Each channel independently picks **Standard 11-bit**
  or **Extended 29-bit** IDE and a hex identifier (entered as `0x600`).
  Live client-side validation enforces the allowed range
  (`0x008–0x7FF` std, `0x008–0x1FFFFFFF` ext) and rejects collisions
  across the four channels. A **Reset to defaults** button restores the
  factory IDs in one click. Settings persist to NVS and apply on the next
  reboot — the running dispatch table and TX header keep boot-time values
  until then. See [`docs/design/can-id-configuration.md`](docs/design/can-id-configuration.md).
- **Dev release channel.** A third OTA stream, less formal than stable
  or beta, intended for shipping work-in-progress builds to remote
  testers. A new **release-dev** GitHub Action (manual trigger from the
  Actions tab, optional branch input) builds the selected ref and
  force-moves a floating `latest-dev` release containing `manifest.json`,
  `app.bin`, `storage.bin`, and `recovery.bin`. No VERSION bump is
  required — the build is stamped `dev-<shortsha>-<utc>`. There is no
  immutable per-build tag, no promotion path to beta or stable, and no
  device-side version check: recovery installs whatever the current
  `latest-dev` manifest points at. The dev channel is **recovery-only** —
  the main app's Settings → Updates dropdown does not list it, so testers
  must boot into recovery (Advanced → Restart to Recovery) and pick
  **Dev** from the Channel selector. Includes a `--channel dev` flag on
  `tools/release/make_manifest.py` that bypasses the semver enforcement
  used for stable/beta manifests. No Cloudflare Worker changes — the
  proxy is a transparent pass-through and routes `latest-dev` URLs
  automatically.

### Changed
- **Modals dismiss only via Done/Back/Cancel or Esc.** Previously,
  tapping outside a Settings, CAN-BUS, Updates, Advanced, Power, Manage
  Cameras, or Add Camera modal dismissed it — easy to do by accident on
  a touchscreen mounted in a vehicle. Click-outside is removed; the close
  button on each modal and the **Esc** key are the only ways out.
  Disconnect / shutdown-complete / pair-in-progress overlays are
  unaffected (still non-dismissible, or use their own Cancel button).
- **CAN-BUS settings API consolidated.** `GET /api/settings/can-bitrate`
  and `POST /api/settings/can-bitrate` are replaced by
  `GET /api/settings/can` and `POST /api/settings/can`, which return /
  accept the full CAN-bus configuration (bitrate **and** the four
  channel `(ide, id)` pairs) in a single shape. POSTs accept partial
  bodies — missing fields fall back to current values, the merged set is
  validated as a unit, and persists atomically. The combined endpoint
  preserves the existing apply-on-reboot semantics for bitrate.
- **Settings menu reorganised in the web UI.** The Settings top-sheet is now
  a navigation hub rather than a single flat panel — long-form controls
  live in dedicated sub-modals reached the same Settings→sub-modal→Settings
round-trip pattern already used by Advanced Settings.
- **Power moved out of Settings** into its own top-sheet modal opened by
  a new power-icon button placed immediately right of the gear icon in
  the page header. The modal contains the existing **Reboot** (orange)
  and **Shut Down** (red) buttons, unchanged in behaviour. Removes the
  Reboot/Shut Down buttons from the bottom of the Settings modal.
- **CAN-BUS Settings sub-modal.** Added a "CAN-BUS Settings" entry button
  in Settings; tapping it opens a sub-modal containing the CAN Baud Rate
  selector, the four configurable channel rows (see Added above), a
  Reset-to-defaults button, and the orange "Reboot to apply" hint. The
  bitrate is loaded on sub-modal open instead of on Settings open.
- **Updates sub-modal.** Added an "Updates" entry button in Settings;
  tapping it opens a sub-modal containing the Channel selector, the
  "Check for updates" button, and the existing `#upd-result` panel.
  `updates.js` now refreshes the version / channel state when the
  Updates button is clicked instead of when the gear icon is clicked.
- **Settings modal body now contains:** Time Zone (inline) → CAN-BUS
  Settings → Advanced Settings → Updates → About. The "Device" and
  "Updates" section headings are dropped — every long-form group now
  lives in its own sub-modal, so the headings became redundant.
- DOM IDs that other code relies on (`can-bitrate-select`,
  `upd-channel-select`, `upd-check-btn`, `upd-result`, `reboot-btn`,
  `shutdown-btn`) are unchanged — only their parent overlay changed.
  `#can-bitrate-hint` was renamed to `#can-settings-hint` as part of
  the CAN identifier work above so the same orange hint covers any
  change to the now-configurable channel IDs as well.
- **HTTP server enables LRU socket purge.** When all 8 sockets are in use
  and a 9th client connects, ESP-IDF now evicts the least-recently-used
  socket. Mitigates slow-trickle slowloris-style stalls that could
  otherwise hold every socket and lock the UI out of the controller.
- **NVS initialization failure is now fatal at boot.** A retried
  `nvs_flash_init()` after `nvs_flash_erase()` previously ignored its
  return code; the app would proceed with NVS effectively unavailable
  and every persistence operation would silently fail. Wrapped in
  `ESP_ERROR_CHECK` so the device panics loudly instead.
- **Recovery firmware bumped to 1.0.1.** Enables
  `CONFIG_OTA_ALLOW_DEV_CHANNEL=y` so the recovery web UI's channel
  dropdown and `POST /api/ota/channel` allowlist include `"dev"` in
  addition to `"stable"` and `"beta"`. The equivalent flag in the main
  app remains off, keeping dev out of the main UI. Existing devices
  must reflash recovery (or install a stable/beta build that bundles
  the updated recovery image) before the Dev option appears.

### Fixed
- **Second camera now reliably completes first-pair when two cameras are
  paired in quick succession.** Previously, if both cameras' BLE-readiness
  pipelines completed close together (e.g. auto-reconnect at boot, or
  first-pairing two new cameras through the UI in rapid succession), the
  second pair-complete request was logged with a warning and silently
  dropped. The second camera was then marked BLE-ready but never went
  through SSID/password read, STA-join, or the HTTP wireless/pair/complete
  call — leaving it half-paired until reboot. Pair-complete now queues
  the deferred slot under a mutex and runs it when the in-flight one
  finishes.
- **Removing a camera while it's recording no longer crashes the device.**
  The mismatch-poll timer used to release the slot lock before calling
  into the driver's start_recording / stop_recording, opening a window in
  which a concurrent remove-camera could free the driver context. The
  timer now holds the lock through the dispatch.
- **Recovery's "Boot to Main" picks the correct (newer) OTA slot across
  month-name boundaries.** The previous date comparator sorted the
  ESP-IDF `__DATE__` strings lexically, so e.g. "Nov 30 2024" was reported
  as newer than "Jan 15 2025" (because 'J' < 'N'). On continuous-
  development builds the bug fired on roughly half of month transitions,
  causing recovery to boot the older image after a fresh OTA. Replaced
  with a proper "MMM DD YYYY" / "hh:mm:ss" parser; covered by a 17-case
  host unit test.
- **CAN configuration updates over the web UI are robust to TCP
  segmentation.** The HTTP body reader did a single `recv()` and assumed
  the whole body arrived in one chunk. On a congested SoftAP the ~512-byte
  CAN config POST could split across segments and the JSON parse would
  reject the truncated body. The reader now loops until the full
  `Content-Length` is received.
- **GoPro notifications are discovered correctly across firmware versions
  with non-standard GATT layouts.** The BLE driver previously assumed the
  CCCD descriptor sat immediately after each characteristic's value
  handle. Older Hero firmwares can legally place other descriptors first
  (notably the writable Characteristic User Description), in which case
  the 2-byte CCCD enable would succeed against the wrong descriptor and
  notifications would silently never arrive. Discovery now walks the
  descriptors per spec and writes to the actual 0x2902.
- **Background BLE keepalive no longer fires one stale UDP packet after
  a WiFi RC camera disconnects.** The keepalive timer's
  `esp_timer_stop()` returned before any in-flight callback drained;
  switched to `stop+delete` so disarm waits for the callback. `last_ip`
  is also cleared on disassociate so a SoftAP-reassigned IP can't route
  back to the dead slot.
- **CAN bus-off recovery no longer drops the recovery event under
  sustained bus errors.** The ISR-to-recovery-task queue depth was 4,
  one short of what a back-to-back ACTIVE→WARNING→PASSIVE→BUS_OFF cycle
  during in-progress recovery can require. Doubled to 8.

### Internal
- New host-test binaries (`tests/host/`) cover the pure-logic pieces
  extracted during this round: `test_reorder_validate` (17 cases for
  slot-reorder permutation validation), `test_app_date_compare`
  (17 cases for the OTA date/time comparator). `CAMERA_MAX_SLOTS`
  moved from `camera_manager.h` to `camera_types.h` so host tests can
  reach it without pulling in ESP-IDF deps.
    

## [1.0.9] - 2026-05-27

### Added
- **System shutdown (operator + CAN-triggered).** A new **Shut Down** button
  in Settings (below Reboot, in red) puts every paired camera to sleep,
  tears down the BLE / WiFi RC links, and parks the controller in a
  "pending reboot" state. Confirmation dialog reads *"Shut down controller?
  All cameras will be put to sleep and disconnected. You MUST reboot to
  reconnect."* Once the per-slot sequence finishes, every modal dismisses
  and the page is replaced with a full-screen **"Shut down complete! OK to
  power off"** overlay carrying an orange **REBOOT** button. The reboot
  button POSTs `/api/reboot` and then polls `/api/version` until the
  device is back before reloading, so the page actually refreshes once the
  ESP comes online again. Refreshing the page mid-shutdown lands on the
  correct screen (overlay if complete, polling if still shutting down).
- **CAN-bus shutdown trigger** on new ID **`0x603`** (RaceCapture → ESP32).
  Byte 0 non-zero requests shutdown; idempotent. Lets vehicle ignition
  logic power the rig down without touching the web UI.
- **Per-camera sleep behaviour during shutdown.** If a camera is recording,
  the controller issues stop-recording first and waits up to 1.5 s for
  confirmation, then sends the model-appropriate sleep command:
  - Hero9 / Hero10 / Hero11 / Hero12 / Hero13 — BLE TLV `0x05` on GP-0072.
  - Hero7 / Hero8 — same TLV, best-effort (firmware may reject; falls
    back to auto-sleep once keepalive stops).
  - Hero4 / Hero5 / Hero6 (any WiFi RC slot) — HTTP `GET
    /gp/gpControl/command/system/sleep`. Verified on Hero4 + Hero5;
    sent unconditionally to every RC slot.
  - Any model without a usable sleep path — keepalives just stop and the
    camera auto-sleeps on its own inactivity timer.
  Per-slot 5 s deadline; unresponsive cameras don't block shutdown from
  completing. BLE-control links are explicitly terminated after the
  sleep TLV so the camera doesn't wait through its own supervision
  timeout.
- **`POST /api/shutdown`** — kicks off the sequence. Idempotent; returns
  the current state.
- **`GET /api/shutdown`** — `{state, failed_slots[]}` for the web UI to
  poll. `state` is `idle` / `shutting_down` / `complete`.

### Changed
- **Action endpoints return `503 Service Unavailable` during shutdown.**
  Shutter, pair, scan, remove-camera, reorder-cameras, repair-camera,
  pair/cancel, rc/add, all `/api/settings/*` POSTs, and
  `POST /api/auto-control` are gated. Read-only GETs and `POST /api/reboot`
  stay open so the UI can observe state and the user keeps an escape
  hatch.
- **CAN frame handling under shutdown.** `0x600` (logging-state) frames are
  dropped silently while the state machine is not `idle` — otherwise the
  next RaceCapture frame would re-issue recording intent and undo the
  per-slot stop-recording step. `0x601` (camera status TX, 5 Hz) stops
  transmitting once the state reaches `complete`; RaceCapture-side
  observers can treat CAN silence on `0x601` as the shutdown indicator.
- **BLE background reconnect is suppressed during shutdown.** `ble_core`
  honours a new `is_shutdown_active` callback and skips the scan / connect
  loop while it returns true. Any camera-initiated reconnect that races
  the teardown is terminated by `open_gopro_ble`'s on-connect callback.

## [1.0.8] - 2026-05-26

### Added
- **Disconnected overlay in the web UI.** When the page can't reach the
  controller for ~3 consecutive requests (~3–6 s), the UI hides every modal
  and replaces the screen with a full-screen white panel: a no-Wi-Fi icon,
  "DISCONNECTED" in bold, and a blue RELOAD button. A background probe of
  `GET /api/version` runs once a second; the first 2xx response triggers
  `location.reload()` automatically, so the page comes back on its own as
  soon as the device is reachable again. RELOAD lets the user force a
  reload at any time. All UI timers are paused while disconnected so no
  stale renders or background requests fire.
- **Hero6 / Hero7 / Hero8 BLE pairing support** with a new one-shot WiFi
  pair-complete handshake at first-pair. These cameras accept BLE
  pairing at the SMP level but do not register the controller as a
  paired app until it hits the legacy
  `GET http://10.5.5.9/gp/gpControl/command/wireless/pair/complete?success=1&deviceName=<name>`
  HTTP endpoint on the camera's own WiFi AP. The new
  `apps/main/components/gopro/open_gopro_ble/pair_complete.c`
  orchestration reads the camera's SSID/password over BLE, briefly
  switches the ESP32 radio to STA mode to issue the HTTP call, and
  restores the SoftAP. Verified on Hero7 (firmware HD7.01.01.90.71,
  both stock and GoPro Labs). Hero6 and Hero8 are listed on the
  assumption they share the legacy pairing model — adjust the
  `gopro_model_needs_wifi_pair_complete()` predicate if hardware
  testing proves otherwise.
- **5 GHz fail-fast for Hero6/7/8** via BLE status 76 (`WirelessBand`).
  The ESP32-S3 radio is 2.4 GHz only — if the camera reports 5 GHz, the
  orchestration fails immediately with a precise error message
  (`"Camera on 5 GHz; set Wi-Fi Band to 2.4 GHz, re-pair"`) instead of
  thrashing through STA join attempts. Surfaced through the existing
  `/api/pair/status` polling flow.
- **`wifi_manager_sta_join()` / `wifi_manager_sta_leave()`** API in
  `components/wifi_manager/` — blocking AP-down → STA-join → AP-up
  cycle for the pair-complete dance. Connected SoftAP clients see a
  brief link drop and reconnect automatically when the AP comes back up.
- **`POST /api/repair-camera`** endpoint — clears `first_pair_complete`
  on a slot so the legacy WiFi pair-complete handshake re-runs on the
  next BLE reconnect. For use after the user runs Reset Connections on
  the camera and the camera-side app entry is wiped.
- **`CONFIG_DEVICE_IDENTITY_NAME`** Kconfig option (default
  `"ESP32 Controller"`, under "GoPro Controller — Identity") —
  centralizes the controller's display name across NimBLE GAP, GoPro
  RequestPairingFinish, and the wireless/pair/complete URL. Override
  via `idf.py menuconfig` or `sdkconfig.defaults`.
- **`pair_attempt_reset_watchdog(timeout_ms)`** — long-running
  post-BLE phases (currently just pair-complete) can extend their
  deadline beyond the default 20 s BLE-setup watchdog. The watchdog
  still catches genuine hangs.
- **Hero8 model enum** (`CAMERA_MODEL_GOPRO_HERO8_BLACK = 50`) and
  `"HERO8 Black"` mapping in `gopro_model_from_name()`.

### Changed
- **Camera pairing flow redesigned in the web UI.** The Manage Cameras
  modal now ends in a single "Add Camera" button (the previous separate
  "Add a new Bluetooth camera" and "Add a new Wifi RC Camera" buttons
  are gone). Tapping it opens a new "Add New" bottom sheet that lists
  the supported camera models — Hero3, Hero4, Hero7, Hero9, Hero10,
  Hero11, Hero12, Hero13 — as a scrollable, mobile-friendly picker.
  Selecting a model slides left to a model-specific instructions screen
  with a Back arrow to return to the list:
  - **Hero3 / Hero4** → "pair with a new WiFi RC" instructions plus the
    SoftAP connected-devices list (Add buttons), polled every 3 s.
  - **Hero7** → "pair with the GoPro App" instructions with an extra
    reminder to switch the camera Wi-Fi to 2.4 GHz manually after Reset
    Connections, and a warning that the controller's STA cycle may drop
    the user's browser session mid-pair. Same BLE Scan button as the
    other newer cameras.
  - **Hero9 / Hero10 / Hero11 / Hero12 / Hero13** → standard "pair with
    the GoPro App" instructions with a Scan button.
  Add (RC) and Pair (BLE) both hand off to the same existing
  pair-progress overlay — only the entry funnel changed.
- **Advanced Settings modal: "Done" relabelled to "Back"** to match the
  actual behaviour (closing Advanced returns to the Settings modal).
- **System Time display now ticks every second locally.** Previously the
  seconds digit only advanced when the 2 s `/api/utc` poll returned, so it
  jumped by 2 with visible jitter. The browser now extrapolates wall-clock
  time from the last poll's `epoch_ms` + a monotonic `performance.now()`
  delta and re-renders once per second. The `/api/utc` poll cadence is
  unchanged — only the display tick is local.
- **Hero7 BLE control is enabled** (was deliberately frozen in prior
  releases because of the misdiagnosed "SetShutter rejected with
  status 0x02" symptom). The rejection was actually
  "controller not registered as a paired app" — same on stock and Labs
  firmware. The pair-complete handshake above resolves it.
- **Hero6/Hero7/Hero8 removed from `gopro_model_uses_rc_emulation()`** —
  these models are now BLE-only. Existing RC-paired slots for these
  models after upgrade have no matching driver; remove via the web UI
  and re-pair via BLE. Hero5 stays in RC-emulation pending hardware
  verification of its BLE path.
- **`gopro_model_is_frozen()` returns false for all models.** Predicate
  kept as a hook for future use.
- **`RequestPairingFinish` is skipped on `needs_wifi_pair_complete`
  cameras.** On Hero7 it dismisses the on-screen pairing prompt
  prematurely and interferes with the camera-side app registration that
  the HTTP handshake drives. Other models (Hero11 Mini / Hero12 /
  Hero13 / Max 2 / Lit Hero) still receive it.
- **Non-keepalive BLE settings responses now log at INFO** so
  diagnostic state from one-shot writes (e.g. setting 178 WirelessBand)
  is visible without enabling DEBUG. Keepalive responses (fire every
  3 s) stay at DEBUG.

### Fixed
- **Hero9 no longer gets stuck in a connect / "Pairing Not Supported"
  reconnect loop.** On a quick reconnect Hero9 is slow to respond to the
  link-layer encryption-start, which the controller used to receive as
  HCI status `0x08` (Connection Timeout, NimBLE-wrapped value 520). The
  `is_transient_enc_error()` allowlist did not include this code, so the
  encryption handler took the "key mismatch" branch and called
  `ble_gap_unpair()` on a perfectly valid LTK. From there every
  subsequent reconnect failed with SMP peer error `0x05` ("Pairing Not
  Supported") because the camera was no longer in pair-mode and the
  controller had no key to resume. The classifier is now inverted: only
  HCI `BLE_ERR_AUTH_FAIL` (MIC check failed) and `BLE_ERR_PINKEY_MISSING`
  (peer lost our LTK) trigger bond deletion. Everything else preserves
  the bond and lets the reconnect scan retry on the disconnect that
  follows.

## [1.0.7] - 2026-05-18

### Fixed
- **Hero10 (and other BLE-control cameras) no longer flap between
  recording / not-recording in the UI while actually recording, and the
  camera no longer beeps every ~12 s during a take.** The BLE recording
  status poll was querying status ID 8, which is `Busy` per the OpenGoPro
  spec (transient menu-transition / settings-write state), not the
  recording flag. On Hero10 it stayed `0` for the entire duration of a
  recording, so the mismatch-correction loop kept re-issuing
  `SetShutter(ON)` after the 10 s grace expired. The poll now uses status
  ID 10 (`Encoding`), which is the actual recording flag.
- **HTTP `ESP_ERR_HTTP_INCOMPLETE_DATA` with a 2xx status is now
  treated as success in the pair-complete flow.** Hero7 returns
  malformed chunked HTTP responses (bare CR without LF in places), but
  by the time the body is streaming the camera has already processed
  the request and registered us. Previously we tore the slot down on
  this error even though the camera-side registration succeeded.
- **`wifi_manager` now subscribes to `IP_EVENT_STA_GOT_IP`.** Previous
  registration covered only the AP-side `IP_EVENT_ASSIGNED_IP_TO_CLIENT`,
  so `sta_join()` reported DHCP timeout even though the STA actually
  received an IP. Surfaced once the pair-complete flow started
  exercising STA mode.

## [1.0.6] - 2026-05-16

### Fixed
- **Fresh installs from `factory.bin` (ESP Launchpad / `flash_factory.ps1`)
  now boot directly into the main app instead of recovery.** ESP-IDF
  emits `ota_data_initial.bin` as blank, which the bootloader interprets
  as "boot factory (= recovery)" when a factory partition is present.
  The release pipeline and local provisioning script now stamp it with
  a valid otadata entry that selects `ota_0` on first boot. Recovery
  remains reachable via the rollback fallback and the "Restart to
  Recovery" button.
- **OTA updates apply reliably on first reboot, even with a serial
  monitor attached.** The new image is marked valid as soon as the HTTP
  server is serving, rather than after a 30-second soak. The old soak
  window raced with the USB-UART reset triggered by `idf.py monitor`
  attaching after an OTA push — the new image would boot, then get
  rolled back to the previous version before the timer fired. The
  shortened semantics are acceptable given the project's threat model
  (closed CAN bus, no PII — see `docs/design/ota.md` §4).

## [1.0.5] - 2026-05-16

### Added
- **Diagnostic log capture for user reports.** A 64 KB in-RAM ring buffer
  collects all `ESP_LOG` output (DEBUG and above). Toggle "Enable Logging"
  in Settings → Advanced Settings to start capturing, then download the
  log as a text file or hand it to the **Email log** button — which kicks
  off a download and opens your mail app pre-filled to the maintainer with
  attach-the-file instructions and a privacy notice covering what the log
  contains. Off by default; persisted across reboots. See
  [`docs/design/log-capture.md`](docs/design/log-capture.md).
- **About dialog** in Settings showing main app version, build date/time,
  and recovery app version.
- **Soft recovery fallback.** If the LittleFS storage partition is wiped
  or corrupted (auto-reformatted empty), the main app now reboots into
  recovery automatically rather than serving a blank "no UI" page. The
  user can re-upload the web UI from recovery's embedded form without
  needing serial access.

### Fixed
- **Hero4 cameras (WiFi RC mode) now reconnect reliably after an ESP32
  reboot.** Previously the per-slot periodic keepalive was silently
  no-op'd after a reboot because the driver's cached IP wasn't seeded
  from the persisted slot record, and the WoL retry watchdog couldn't
  arm because its silence reference was never initialised. The slot
  would sit waiting until the camera happened to transmit on its own —
  often several minutes. Reconnect now typically completes within
  seconds of the camera re-associating.

### Changed
- **WoL retry watchdog now arms after 5 s of silence (was 10 s).** Halves
  the worst-case time before the driver starts sending wake-on-LAN
  bursts at an associated-but-unresponsive Hero4.
- **Settings menu reorganized.** Logging controls, Restart-to-Recovery,
  and other power-user controls moved into a new **Advanced Settings**
  modal. The "App version / Built / Recovery" rows moved into the new
  About dialog. The collapsing "Advanced" disclosure is gone — Advanced
  Settings is now a blue button. Opening Advanced Settings dismisses the
  Settings modal so the two don't stack; closing Advanced Settings returns
  you to Settings.
- Web UI static-asset reads now log a clear diagnostic to the serial
  console (with errno + free-heap state) when `fopen` or `fread` fails,
  rather than silently falling back to the "Web UI not flashed"
  placeholder. (The placeholder still serves for genuinely missing files.)

## [1.0.4] - 2026-05-16

### Fixed:

- Fixed a bug where the can_manager could override the requested camera status even if automatic logging was turned off

## [1.0.3] - 2026-05-13

### Fixed:

- CAN controller now automatically recovers from bus-off (e.g. when the device boots before the rest of the vehicle bus is powered up) instead of requiring a reboot.
- Second paired BLE camera now connects automatically while the first camera is still in use. Previously the background scan stayed dormant after the first camera came up, so the second slot remained disconnected until the first camera went away.
- Hero 9+ no longer floods the log with "notify on unregistered handle" warnings. The camera's WiFi AP state notifications (GP-0005) are now recognised and logged at debug level instead.

## [1.0.2] - 2026-05-12

### Fixed
- Fresh installs no longer fall back to the recovery app if you reboot
  from the web UI within 30 seconds of flashing the main firmware.

## [1.0.1] - 2026-05-12

### Added
- Settings UI exposes a CAN-bus baud-rate selector so installers can match
  their vehicle's bus speed without re-flashing.

## [1.0.0] - 2026-05-08

First public release.

### Added
- ESP32-S3 firmware that bridges a vehicle CAN bus to GoPro cameras over
  BLE (Open GoPro) and Wi-Fi (Hero4 RC emulation).
- Camera manager supporting multiple paired cameras with auto-reconnect.
- SoftAP web UI for pairing, status, settings, and OTA updates.
- Recovery app on the factory partition with a self-contained web UI for
  re-flashing the main app and storage partition from a browser.
- OTA delivery via GitHub Releases with floating `latest-beta` and
  `latest-stable` tags, proxied through a Cloudflare Worker.

[Unreleased]: https://github.com/imdacrocker/esp32_gopro_controller/compare/v1.3.0...HEAD
[1.3.0]: https://github.com/imdacrocker/esp32_gopro_controller/compare/v1.2.0...v1.3.0
[1.2.0]: https://github.com/imdacrocker/esp32_gopro_controller/compare/v1.1.0...v1.2.0
[1.1.0]: https://github.com/imdacrocker/esp32_gopro_controller/compare/v1.0.9...v1.1.0
[1.0.9]: https://github.com/imdacrocker/esp32_gopro_controller/compare/v1.0.8...v1.0.9
[1.0.8]: https://github.com/imdacrocker/esp32_gopro_controller/compare/v1.0.7...v1.0.8
[1.0.7]: https://github.com/imdacrocker/esp32_gopro_controller/compare/v1.0.6...v1.0.7
[1.0.6]: https://github.com/imdacrocker/esp32_gopro_controller/compare/v1.0.5...v1.0.6
[1.0.5]: https://github.com/imdacrocker/esp32_gopro_controller/compare/v1.0.4...v1.0.5
[1.0.4]: https://github.com/imdacrocker/esp32_gopro_controller/compare/v1.0.3...v1.0.4
[1.0.3]: https://github.com/imdacrocker/esp32_gopro_controller/compare/v1.0.2...v1.0.3
[1.0.2]: https://github.com/imdacrocker/esp32_gopro_controller/compare/v1.0.1...v1.0.2
[1.0.1]: https://github.com/imdacrocker/esp32_gopro_controller/compare/v1.0.0...v1.0.1
[1.0.0]: https://github.com/imdacrocker/esp32_gopro_controller/releases/tag/v1.0.0
