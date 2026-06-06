# Hero9 Black — Working HTTP Endpoints (USB)

Findings from probing a **HERO9 Black** over the wired USB link from
`gopro_usb` (`apps/wired/components/gopro_usb/gopro_usb.c`). Captured by sweeping
a table of candidate endpoints at link-up and logging each status code.

## TL;DR

- The Hero9 reports Open GoPro API **version `2.0`** (`GET /gopro/version`).
- It implements the modern `/gopro/...` **control/query verbs**, but **NOT** the
  modern **hardware-info** endpoint `/gopro/camera/info` (→ **404**).
- For hardware info you must fall back to the **legacy** `/gp/gpControl/info`,
  which returns model / firmware / serial.
- The legacy `/gp/gpControl/*` surface is still fully alive on the Hero9.

## Camera identity (from `/gp/gpControl/info`)

```json
{"info":{
  "model_number":55,
  "model_name":"HERO9 Black",
  "firmware_version":"HD9.01.01.72.70",
  "serial_number":"C3441325843842",
  "board_type":"0x05",
  "ap_mac":"2674f72382d4",
  "ap_ssid":"GP25843842",
  "ap_has_default_credentials":"0",
  "capabilities":"16",
  "lens_count":"1",
  "update_required":"0",
  "required_networks":["ble"],
  "http_keepalive":1
}}
```

> **Model number 55 = HERO9 Black.** Per project notes the Hero9 is **not** on
> the USB-control allowlist (`gopro_model_uses_usb_control()` is Hero10+), and its
> USB shutter is firmware-broken — so treat this as query-capable, not
> control-capable, over USB.

## Endpoint sweep results

| Endpoint | Status | Notes |
|---|---|---|
| `GET /gopro/version` | **200** | Body: `{"version":"2.0"}` — Open GoPro API version |
| `GET /gopro/camera/info` | **404** | Modern GetHardwareInfo **NOT supported** on Hero9 |
| `GET /gopro/camera/state` | **200** | Full status + settings maps (numeric-keyed JSON) |
| `GET /gopro/camera/get_date_time` | **200** | `{"date":"YYYY_MM_DD","time":"HH_MM_SS"}` |
| `GET /gopro/camera/presets/get` | **200** | Full preset group / preset arrays |
| `GET /gopro/media/list` | **200** | Modern media list (`{"id":..,"media":[..]}`) |
| `GET /gopro/webcam/version` | **200** | `{"version":4,"usb_3_1_compatible":true,"max_lens_support":false}` |
| `GET /gp/gpControl` | **200** | Legacy root: schema, modes, full settings catalog |
| `GET /gp/gpControl/info` | **200** | **Legacy hardware info** (see above) — use this for model id |
| `GET /gp/gpControl/status` | **200** | Legacy status+settings map (same shape as `/gopro/camera/state`) |
| `GET /gp/gpMediaList` | **200** | Legacy media list (same content as `/gopro/media/list`) |

## Practical guidance for the driver

- **Hardware info / model detection:** try `/gopro/camera/info` first; on a
  non-200, fall back to `/gp/gpControl/info` and parse `root → "info" →
  model_number / model_name`. (The Hero9 returns the `"info"`-wrapped legacy
  shape; the modern Hero12/13 response is flat, so a robust parser should handle
  both.)
- **Recording status:** `/gopro/camera/state` works — read status field `"10"`
  (encoding; 1 = recording), same as on Hero10+.
- **Control verbs** (`control/wired_usb`, `shutter/start|stop`, `keep_alive`,
  `setting`, `set_date_time`) use the modern paths the driver already builds via
  the `opengopro_http_api` component. Shutter over USB is unreliable on Hero9.

## Notes / scope

The legacy `/gp/gpControl/*` endpoints are **not** part of the shared
`components/opengopro_http_api` (which is modern-spec-only by design). Any Hero9
fallback that needs them keeps those path literals **local to the wired driver**.

_Captured 2026-06-06 against firmware `HD9.01.01.72.70`._
