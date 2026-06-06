# Open GoPro HTTP API — shared reference component

**Status:** Planned
**Date:** 2026-06-05
**Component:** `components/opengopro_http_api` (top-level, shared by all apps)

A shared, **pure reference** for the modern [Open GoPro HTTP
API](https://gopro.github.io/OpenGoPro/http) (Hero10+ `/gopro/...` endpoints).
It is the single source of truth for endpoint paths and spec constants so that
the wired and wireless apps don't each hard-code URL strings.

## Why "opengopro", not "gopro"

The name is deliberate. This component covers **only** the official Open GoPro
HTTP spec. It is **not** a home for every GoPro-over-HTTP thing in this repo:

- The Hero4 / Hero2–5 cameras use a different, **legacy** HTTP surface
  (`/gp/gpControl/...`, RC keep-alive, etc.) handled by `gopro_wifi_rc` and the
  `open_gopro_ble` pair-complete handshake. That work is a **separate API
  generation** and stays where it lives.
- If those legacy endpoints are ever centralized, they go in their own
  namespace — never mixed into this component.

## Boundary: reference, not logic

This component answers exactly two questions: **"what is the URL path?"** and
**"what are the spec's magic constants?"** Nothing else.

It contains:

- **Path builders** — pure functions that format a request path into a
  caller-provided buffer. No allocation, no transport, no state.
- **Spec constants** — status field IDs, the HTTP port, etc.

It deliberately does **not** contain:

- `esp_http_client` / sockets / any transport. Drivers own the HTTP session.
- Request queueing, threading, retries, or readiness state.
- Response parsing. Drivers own cJSON parsing (the component only names the
  field IDs they look up).

Consequence: the whole component is **host-testable** with no ESP-IDF
dependency, and it can never accrete driver logic.

## API shape

Path builders write into a caller buffer and return the byte count (excluding
the NUL), or `-1` on truncation or a bad argument:

```c
// returns bytes written (excl. NUL), or -1 on truncation / bad arg
int opengopro_http_control_shutter(char *buf, size_t n, bool start);
int opengopro_http_control_wired_usb(char *buf, size_t n, bool enable);
int opengopro_http_control_keep_alive(char *buf, size_t n);

int opengopro_http_query_state(char *buf, size_t n);
int opengopro_http_query_info(char *buf, size_t n);
int opengopro_http_query_version(char *buf, size_t n);

int opengopro_http_settings_set(char *buf, size_t n, int setting_id, int option_id);
int opengopro_http_settings_date_time(char *buf, size_t n, const struct tm *t);
```

Spec constants live in the umbrella header, e.g.:

```c
#define OPENGOPRO_HTTP_PORT             8080
#define OPENGOPRO_STATUS_ENCODING       "10"   /* 1 while recording */
```

The builders emit only the **path** (e.g. `/gopro/camera/shutter/start`). The
caller composes scheme/host/port — drivers already do this, and keeping host
construction out keeps the component free of any IP/netif notion.

## Layout

Only the categories we actually use are built — **no empty skeletons** for
Analytics / COHN / Presets / Media. They get added the day a driver needs them.

```
components/opengopro_http_api/
  include/opengopro_http_api.h       # umbrella: shared constants + includes the category headers
  include/opengopro_http_control.h
  include/opengopro_http_query.h
  include/opengopro_http_settings.h
  control.c
  query.c
  settings.c
  CMakeLists.txt
```

## First cut (grounded in real usage)

The only current Open-GoPro-HTTP consumer is the wired `gopro_usb` driver, so
the first cut covers exactly what it uses, and `gopro_usb` is refactored to
consume the component as the proof that the surface is ergonomic:

- **Control**: `wired_usb`, `shutter/start|stop`, `keep_alive`
- **Query**: `camera/state`, `camera/info`, `version`
- **Settings**: `set_date_time`, plus the generic `setting?setting=&option=` builder
- **Host test** `tests/host/test_opengopro_http_api.c` asserting exact path
  strings and truncation behavior.

## Future consumers

The forward-looking justification (not built now): the wireless app drives
cameras over BLE today, but COHN and direct WiFi-HTTP control are the natural
path for it to eventually talk to modern cameras — at which point it reuses
this same reference instead of forking its own endpoint strings.
