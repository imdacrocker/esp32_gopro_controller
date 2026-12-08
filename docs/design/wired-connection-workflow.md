# Wired (USB) variant — camera connection workflow

Status: **active design** (logic-level workflow). Describes how the wired
controller *should* behave, end to end, from power-on through a camera being
connected, identified, and controlled — including disconnect, reconnect, and
the hardware power-recovery path.

This is the "production intent" companion to
[`wired-variant.md`](wired-variant.md) (which records the component
architecture and the phased build-out). Where the current code carries
diagnostic scaffolding — the link-up endpoint *sweep* and the full
`camera/state` JSON dump in `gopro_usb.c handle_link_up()` — this document
defines the lean steady-state flow those probes were exploratory work toward.
The probes are characterization tooling, not the workflow; this doc is what
remains once they are removed.

---

## 1. Goal & scope

**Control every camera that can connect over USB.** The controller is not
limited to a model allowlist — if a camera enumerates and gets a link, the goal
is to drive it. Today that is **Hero9 and up**; older cameras may be brought
online later.

Two things are deliberately *separate*:

- **What can connect** — gated by the USB/NCM host driver (which USB network
  classes / quirks it accepts). Widening this to older cameras is a *driver*
  change.
- **The connect trigger** — "a device attached and got a DHCP lease." This is
  the same signal before and after any driver change. The workflow in this doc
  hangs off that trigger and does **not** change when the driver gate widens.

So once a camera is connected, the job is: **explore what kind of camera it is,
then look up which command path drives each function for that model.** Cameras
in the Hero9–Hero11 range are expected to need a **mix** of OpenGoPro
(`/gopro/...`) and legacy gpControl (`/gp/gpControl/...`) depending on the
function. The heart of this document is that map (§5).

Older cameras will have quirks that have to be characterized on hardware; for
now assume the mapped path works and refine the map as real cameras are tested.

---

## 2. Actors

| Actor | Owns |
|-------|------|
| `usb_host_net` | The USB host bus + camera *link* (attach/detach, DHCP lease, camera IP). Emits `on_usb_link(up, camera_ip)`. Runs the re-enumeration recovery watchdog. The connectability gate lives here. |
| `gopro_usb` (driver) | The camera *session*: identify → select command map → take control → mark ready → keep-alive/poll/record/time-sync. Owns the single `cam_core` slot 0. |
| `cam_core` | Recording-intent engine. A *ready* slot receives START/STOP intent and feeds the 0x601 CAN status frame. |
| `can_manager` | Translates 0x600 → recording intent and 0x602 → UTC anchor; transmits 0x601 status. |
| web UI | Surfaces slot state (connecting / connected / recording) and manual Record/Stop. |
| **VBUS control (final HW)** | Independent GPIO-driven load switch that can hard-kill camera power. Not yet built; see §8. |

The driver is the only owner of the HTTP session. Everything the driver does
in response to a link event runs on its single worker task (commands posted to
`s_queue`); vtable callbacks never block.

---

## 3. Network topology (recap)

```
[phone/laptop] --WiFi--> SoftAP (ESP DHCP server, 10.71.79.1)   # web UI + OTA only
[GoPro] <--USB CDC-NCM/RNDIS--> ESP USB host (ESP DHCP client)  # camera control
```

The camera is a USB network *gadget* running its own DHCP *server*; the ESP is
the DHCP *client* and derives the camera IP (`.51`) from its lease.
`usb_host_net` surfaces that IP (network byte order) via the link callback.
Both API generations are reachable at that one IP — modern on **:8080**, legacy
gpControl on **:80**. The two netifs are independent — losing the camera never
affects the UI.

---

## 4. Connection state machine

The slot moves through these logical phases. `usb_host_net` drives the link
half; `gopro_usb` drives the session half.

```
        power on
           │
           ▼
   ┌──────────────┐  no camera attached / no DHCP lease
   │   IDLE       │◄──────────────────────────────────────┐
   └──────┬───────┘                                        │
          │ on_usb_link(up, ip)                            │
          ▼                                                │
   ┌──────────────┐  identify model (§5.1, fixed order)    │
   │ IDENTIFYING  │──── can't identify ───► retry / §7.2 ──┤
   └──────┬───────┘                                        │
          │ model known                                    │
          ├──── model not in command map ──┐               │
          │ supported                       ▼               │
          ▼                         ┌───────────────┐       │
   ┌──────────────┐                 │ UNSUPPORTED    │       │
   │ TAKING CTRL  │                 │ (report model  │       │
   └──────┬───────┘                 │  to user; no   │       │
          │ control ok              │  control)      │       │
          ▼                         └───────┬───────┘       │
   ┌──────────────┐                         │               │
   │ READY         │                         │ on_usb_link(down)
   └──────┬───────┘                         └───────────────┤
          │ on_usb_link(down) / session lost                │
          └─────────────────────────────────────────────────┘
                                  │
                                  ▼
                         (link-recovery watchdog, §7.2)
```

Two distinct non-ready outcomes:

- **Can't identify** — neither identity endpoint answered. This is a *transient*,
  not a product state: retry within the first-contact window (§5.4), then let
  the recovery watchdog re-enumerate (§7.2).
- **UNSUPPORTED** — the camera *was* identified but has no entry in the command
  map (a model the controller cannot drive). This is a *terminal* state for that
  session: the slot never goes ready, and the UI explicitly names the connected
  camera and reports that it is unsupported by the controller. It clears only on
  unplug. This is distinct from "can't identify" — the user gets a definite
  answer ("HERO8 Black connected — not supported"), not a spinner.

Every camera that connects and is in the map is treated as a control target.

State is not a literal enum in the driver today (it tracks `camera_ip`,
`cached`, `model`); promoting it to an explicit `conn_state` is a reasonable
cleanup (§9).

---

## 5. The command-path map (heart of the workflow)

Once connected, every function the driver needs is resolved through a
per-model map: **(model, command) → (API family, path, port)**. The path
builders already exist in two shared reference components:

- **OG** = `opengopro_http_api` → `/gopro/...` on **:8080**
- **GP** = `gpcontrol_http_api` → `/gp/gpControl/...` on **:80**

### 5.1 Identify (bootstrap — model not yet known)

Identity can't use the per-model map (we don't know the model yet), so it uses
a **fixed probe order**. Decision (2026-06-06): newer cameras (Hero12/13) are
expected to still answer legacy `gpControl/info`, so try it first and fall back
to the modern endpoint:

1. `GET /gp/gpControl/info` (**GP**, port 80) — `gpcontrol_http_query_info()`.
   Legacy `"info"`-wrapped `{model_number, model_name, firmware_version, ...}`.
2. On non-200, `GET /gopro/camera/info` (**OG**, port 8080) —
   `opengopro_http_query_info()`. Modern flat `{"info":{...}}` shape.

Parse `model_number` from whichever answers → `camera_model_t`
(`gopro_model_from_name` for the string path). GoPro's `model_number` matches
the enum numbering. Optionally also note the Open GoPro API version from
`GET /gopro/version` (OG) for diagnostics.

Once the model is known, select that model's column in the map below for
everything after.

### 5.2 Per-function path matrix

Cell legend: **OG** = OpenGoPro `/gopro/...`:8080 · **GP** = gpControl
`/gp/gpControl/...`:80 · **?** = expected but **not yet HW-verified** ·
**—** = n/a. Only the **Hero9** column is hardware-verified
([`HERO9_HTTP_SUPPORT.md`](../../apps/wired/HERO9_HTTP_SUPPORT.md)); every
other cell is a starting assumption to confirm on hardware.

| Command | Builder | Hero9 | Hero10 | Hero11 | Hero12 | Hero13 |
|---------|---------|:-----:|:------:|:------:|:------:|:------:|
| Hardware info | `*_query_info` | **GP** | GP? | GP? | GP? | GP? |
| API version | `opengopro_http_*` | OG `/gopro/version` | OG? | OG? | OG? | OG? |
| Take control (wired) | `opengopro_http_control_wired_usb` | OG | OG? | OG? | OG? | OG? |
| Shutter start | `*_control_shutter(.,true)` | **GP** ⚠ | OG? | OG? | OG? | OG? |
| Shutter stop | `*_control_shutter(.,false)` | **GP** ⚠ | OG? | OG? | OG? | OG? |
| Recording status | state `"10"` / `*_query_status` | OG `/state` | OG? | OG? | OG? | OG? |
| Keep-alive | `opengopro_http_control_keep_alive` | OG | OG? | OG? | OG? | OG? |
| Set date/time | `opengopro_http_settings_date_time` | OG | OG? | OG? | OG? | OG? |

⚠ **Hero9 shutter uses legacy gpControl** (`/gp/gpControl/command/shutter?p=1|0`)
— the modern OpenGoPro USB shutter is firmware-unreliable on the Hero9, so the
map routes its shutter to the legacy command instead (chosen 2026-06-07). To be
confirmed on hardware that legacy start *and* stop both work over USB.

Notes on filling the map:
- The matrix is the contract; the *implementation* is a static const table the
  driver indexes by model (§5.5). That keeps per-model branching out of the
  request code.
- **No per-command runtime fallback.** Each cell resolves to exactly **one**
  path for that model — the single best command, determined on hardware. A `?`
  cell just means "best guess, not yet confirmed"; testing replaces it with the
  one chosen family, never an OG-or-GP try-both. (Fallback exists *only* during
  identify, §5.1, because there the model — and therefore the map column — is
  not yet known.) A model with no workable path for a required command is
  **UNSUPPORTED** (§4), not a fall-back-and-hope case.
- Adding an older camera = adding a row to the table (a model entry), not
  changing the flow.

### 5.3 Endpoint reference

| Function | OG path (:8080) | GP path (:80) |
|----------|-----------------|----------------|
| Hardware info | `/gopro/camera/info` | `/gp/gpControl/info` |
| API version | `/gopro/version` | — |
| Take control | `/gopro/camera/control/wired_usb?p=1` | — |
| Shutter | `/gopro/camera/shutter/start`\|`/stop` | `/gp/gpControl/command/shutter?p=1`\|`0` |
| Status | `/gopro/camera/state` (status `"10"`) | `/gp/gpControl/status` |
| Keep-alive | `/gopro/camera/keep_alive` | — |
| Date/time | `/gopro/camera/set_date_time` | `/gp/gpControl/command/setup/date_time` |

Legacy `/gp/gpControl/*` literals with no modern equivalent stay built by
`gpcontrol_http_api`; never add modern paths to that component or vice versa.

### 5.4 Representing the map in C

The §5.2 matrix transcribes directly into a readable static const table — there
is no need to derive it from `gopro_model.h` predicates, and a table is far
easier to amend per hardware test. The design-doc matrix is the human source of
truth; the C table is its 1:1 mechanical mirror (one cell ↔ one entry), so a
reviewer can diff them by eye.

**Location:** the table is a wired-USB transport concern (no other variant
selects OG-vs-gpControl per command), so it lives with the wired driver in
`apps/wired/components/gopro_usb/gopro_usb_cmdmap.{c,h}` — **not** in the shared
`gopro_model` component, which is reserved for primitive, cross-variant model
predicates. The map is still ESP-IDF-free (only `camera_types.h`), so it is
host-testable like `gopro_model` and the `*_http_api` components.

The shape: enumerate the **commands**, and give each supported model one row
indexed by command. A cell is just which API family to use (the family implies
port + which component's builder to call); `GP_API_NONE` marks a command the
model doesn't support.

```c
typedef enum { GP_API_NONE = 0, GP_API_OG, GP_API_GP } gopro_api_family_t;

typedef enum {
    GP_CMD_TAKE_CONTROL = 0, GP_CMD_SHUTTER, GP_CMD_STATUS,
    GP_CMD_KEEP_ALIVE, GP_CMD_DATE_TIME, GP_CMD_INFO, GP_CMD__COUNT,
} gopro_usb_cmd_t;

typedef struct {
    camera_model_t     model;
    gopro_api_family_t family[GP_CMD__COUNT];   /* indexed by gopro_usb_cmd_t */
} gopro_usb_cmd_map_t;

/* One row per SUPPORTED model. A model absent from this table is UNSUPPORTED
 * (§4): identified, named to the user, never driven. Mirror of §5.2. */
static const gopro_usb_cmd_map_t k_cmd_map[] = {
    { CAMERA_MODEL_GOPRO_HERO9_BLACK, {
        [GP_CMD_TAKE_CONTROL] = GP_API_OG, [GP_CMD_SHUTTER]    = GP_API_OG,
        [GP_CMD_STATUS]       = GP_API_OG, [GP_CMD_KEEP_ALIVE] = GP_API_OG,
        [GP_CMD_DATE_TIME]    = GP_API_OG, [GP_CMD_INFO]       = GP_API_GP,
    }},
    /* … Hero10 (best-guess) + Hero11/12/13 as confirmed on hardware … */
};
```

The public lookups (`gopro_usb_cmd_family(model, cmd)` →
`gopro_api_family_t`, and `gopro_usb_model_supported(model)`) let the driver's
generic request path read the family, call the matching builder
(`GP_API_OG`→`opengopro_http_*`, `GP_API_GP`→`gpcontrol_http_*`) on the matching
port, and run the one request. No per-call branching, no fallback. Lookup miss
(`GP_API_NONE` / unsupported) → UNSUPPORTED. Adding a camera is one new row;
changing a chosen path is one cell edit.

(If a model ever needs different *paths* within the same family for the same
logical command, the cell grows from an enum to a small `{family, builder}`
struct — but the OG/GP grid covers everything in §5.2 today.)

### 5.5 First-contact timing

The camera's HTTP app comes up a beat after the USB gadget enumerates, so the
first identify attempts must retry. Budget: **10 s** from link-up to declaring
identify-failure (then hand off to the recovery watchdog, §7.2). This is a
starting value and will be tuned, so it lives in one adjustable definition:

```c
#define GOPRO_USB_FIRST_CONTACT_TIMEOUT_MS  10000  /* link-up → identify-fail */
```

---

## 6. Phase-by-phase logic

### 6.0 IDLE — boot, no camera

After `app_main`: SoftAP/web UI/OTA reachable, CAN status frame reporting
**disconnected** for slot 0, `usb_host_net` host bus running and waiting for a
device. Resting state whenever no camera is attached.

### 6.1 Link up → identify → take control → ready

1. `on_usb_link(true, ip)` → post `CMD_LINK_UP`; return immediately (worker does
   the rest). Link up means TCP to the camera is reachable, **not** that the
   HTTP app is ready — the camera boots its server a beat after the gadget
   enumerates, so treat the first identify request as the readiness probe and
   allow bounded retries.
2. **Identify** (§5.1): `gpControl/info` → fall back to OpenGoPro info. Parse
   model. Can't identify within the first-contact window
   (`GOPRO_USB_FIRST_CONTACT_TIMEOUT_MS`, §5.5) → §7.2 (recovery watchdog).
3. **Look up the command map** for the model (§5.2). **Model not in the table →
   UNSUPPORTED:** log it, publish the camera's name + an "unsupported" marker
   for the UI (so the user is told *which* camera connected and that it can't be
   driven), leave the slot not-ready, and stop. The session ends only on unplug.
4. **Take control** via the mapped path (Hero9+: `control/wired_usb?p=1`).
   Confirm 200; bounded retry on failure.
5. **Seed status** with one status read (mapped path; OG state field `"10"`).
6. `cam_core_slot_set_ready(0, true)`. If a UTC anchor already exists
   (`can_manager_get_utc_ms`), do an initial time sync now.

From here cam_core dispatches recording intent and the 0x601 CAN frame reports
IDLE/RECORDING. CAN and the web UI drive the camera for free.

### 6.2 Steady state (READY)

Driven by the 3 s poll timer plus external intent, **each function using its
mapped path**:

- **Keep-alive** every tick — keeps the wired-control session alive.
- **Status poll** every tick → refresh the cache (corrects optimistic values
  set by vtable START/STOP).
- **Record START/STOP** — vtable posts `CMD_START`/`CMD_STOP`; worker issues the
  mapped shutter path, then re-polls to confirm. Vtable sets the cache
  optimistically so UI/CAN react instantly.
- **Time sync** on 0x602 → mapped `set_date_time`.

A run of consecutive keep-alive/poll failures while the USB link still reports
*up* means the **session** died though the *link* is alive — tear down to
not-ready and re-identify (or escalate to §6.3). Distinct from a clean
link-down.

### 6.3 Link down — `on_usb_link(false, 0)`

`cam_core_slot_set_ready(0, false)`, clear `camera_ip`/model/cache. CAN/UI
revert to disconnected. Host bus stays up; `usb_host_net` re-arms its recovery
watchdog and waits for the next attach.

---

## 7. Failure & recovery

### 7.1 Transport / timeout (per request)

5 s timeout (`HTTP_TIMEOUT_MS`). One failure is not fatal — retry next tick.
Escalation ladder:

1. One failed request → ignore, retry next tick.
2. N consecutive failures while link up → session lost → not-ready,
   re-identify (§6.2).
3. Link reported down → §6.3.
4. Link never comes back within the watchdog window → §7.2.

### 7.2 Re-enumeration failure (link-recovery watchdog)

Known hardware quirk: after a *brief* ESP host absence (OTA flash + reboot) the
camera's hub re-enumerates but its RNDIS network function never re-presents —
the camera holds stale USB-gadget state because an external powered hub kept its
VBUS alive (memory `project_wired_vbus_control`).

`usb_host_net` mitigates with a `recovery_task` watchdog (HW-verified
2026-06-05): if no link comes up within a timeout (8 s base, exp backoff to
32 s; re-armed on drop), it calls `usbh_deinitialize(0)` + `usbh_initialize(0,
…)`. CherryUSB's deinit drops the ESP32 **root-port VBUS**
(`dwc2_drivebus(bus,0)`), forcing a cold re-enumeration. Only works when the
**ESP32 actually supplies VBUS** — defeated by an external powered hub.

### 7.3 Power-cycle escalation (final HW) → §8

When the stack-cycle does not clear the camera (battery-less camera on final
hardware), the controller must **hard-kill VBUS** under independent control,
then re-enumerate. Last rung of the recovery ladder.

---

## 8. Status mapping (slot → CAN / UI)

| Condition | Slot ready? | CAN 0x601 / UI |
|-----------|-------------|----------------|
| No USB link | no | disconnected |
| Link up, identifying / taking control | no | connecting |
| Ready, idle | yes | connected / idle |
| Ready, recording (status `"10"`=1) | yes | recording |
| Identify failing (transient) | no | connecting (then recovery) |
| **UNSUPPORTED** (identified, not in map) | no | "`<model>` — unsupported" |

The web UI renders the single slot via the shared `/api/paired-cameras`
contract; "connecting" vs "disconnected" comes from `usb_host_net_is_up()` when
the slot is not yet ready. The UNSUPPORTED case needs the model name + an
unsupported flag carried through that contract so the card can name the camera
and state it isn't driveable (rather than sitting on a generic "connecting").

---

## 9. Final-hardware power path (forward-looking)

Assumes the controller can, as a last resort, force the camera to reboot. On
final hardware (battery-less camera):

- VBUS to the GoPro is gated by an ESP32 GPIO-driven high-side load switch /
  FET, **independent** of CherryUSB — keep the power-kill decision out of
  `usb_host_net`'s software watchdog.
- Recovery ladder: session retry → stack-cycle (root-port VBUS via CherryUSB)
  → **independent VBUS hard-kill** → wait → re-enumerate.
- A clean operator/CAN shutdown cuts camera VBUS as part of power-down (the
  driver's `sleep` vtable stays NULL — no HTTP power-off needed when VBUS goes
  away).

Intent, not yet built; recorded so the state machine and board design stay
aligned. See memory `project_wired_vbus_control`.

---

## 10. Delta from current code (the "unwind")

What this workflow changes vs. the original `gopro_usb.c`. Items 1–3 (plus the
first-contact half of 4) landed 2026-06-06; 5–6 remain.

1. **[DONE]** **Remove the diagnostics from `handle_link_up()`** — the endpoint
   *sweep* (`k_probe_paths`) and the full `camera/state` JSON dump were
   characterization tooling. Findings are captured in `HERO9_HTTP_SUPPORT.md`;
   the steady-state flow does not sweep.
2. **[DONE]** **Reverse the identify order (§5.1)** — `identify_once()` tries
   legacy `gpControl/info` first, falls back to modern `/gopro/camera/info`.
   `parse_info()` handles both the legacy `{"info":{…}}` wrap and the modern flat
   shape, and a string-or-number `model_number`.
3. **[DONE]** **Introduce the command-path map (§5.2)** — `issue_cmd()` resolves
   `(model, cmd)` through `gopro_usb_cmdmap` and dispatches to the OG or GP
   builder on the matching port; no hard-coded paths remain. The
   `uses_usb_control()` gate is gone — readiness is now "model has a map row"
   (`gopro_usb_model_supported()`); an identified model with no row becomes
   UNSUPPORTED (`s_ctx.unsupported`, surfaced via `gopro_usb_is_unsupported()`).
4. **[PARTIAL]** **Bounded retries on first contact / take-control (§6.1)** —
   first-contact identify now retries across
   `GOPRO_USB_FIRST_CONTACT_TIMEOUT_MS` (10 s). Take-control is still a single
   attempt — bounded retry there is TODO.
5. **[TODO]** **Session-loss detection (§6.2, §7.1)** — N consecutive
   keep-alive/poll failures while the link is up should tear the session down
   rather than silently spinning.
6. **[TODO, optional]** explicit `conn_state` enum so §4 is literal in code.

---

## 11. Resolved decisions

- **Map storage → static const table** (§5.4). A readable C table indexed by
  model, the 1:1 mirror of the §5.2 matrix — not derived from `gopro_model.h`
  predicates. The doc matrix is the source of truth; the table is its
  transcription.
- **No per-command fallback** (§5.2). Each (model, command) resolves to exactly
  one path, chosen on hardware. Fallback exists only during identify (§5.1),
  where the model isn't known yet. No try-both at steady state.
- **First-contact budget → 10 s**, in `GOPRO_USB_FIRST_CONTACT_TIMEOUT_MS`
  (§5.5). Starting value, tunable.

## 12. Open questions

- **Older cameras (≤Hero8) over USB** — which USB network class they present
  (the driver gate) and which command family they answer; new rows in §5.2 once
  one is on the bench.
- **VBUS switch wiring** — confirmed on the final board revision (§9).
