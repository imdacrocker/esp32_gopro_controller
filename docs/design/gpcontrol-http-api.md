# Legacy gpControl HTTP API — shared reference component

**Status:** Planned
**Date:** 2026-06-06
**Component:** `components/gpcontrol_http_api` (top-level, shared by all apps)

A shared, **pure reference** for the *legacy* GoPro "gpControl" / Smarty HTTP
API (the `/gp/gpControl/...` endpoints documented in the community
[goprowifihack](https://github.com/KonradIT/goprowifihack) project). It is the
single source of truth for the legacy endpoint paths and spec constants this
project uses, so that the wired and wireless apps stop hard-coding the URL
strings inline.

It is the deliberate sibling of `opengopro_http_api`. That component's design
doc already calls this out:

> The Hero4 / Hero2–5 cameras use a different, **legacy** HTTP surface
> (`/gp/gpControl/...`, RC keep-alive, etc.) ... If those legacy endpoints are
> ever centralized, they go in their own namespace — never mixed into this
> component.

This component *is* that namespace.

## Why "gpControl", not "gopro"

GoPro has shipped two distinct HTTP API generations:

- **Open GoPro** (`/gopro/...`, port 8080) — the modern, officially documented
  spec (Hero10+, plus Hero9 at an older API version). Lives in
  `opengopro_http_api`.
- **gpControl / Smarty** (`/gp/gpControl/...`, port 80) — the older mobile-app
  API reverse-engineered by the community, spanning nearly a decade of cameras
  (Hero2 through Hero11). This component.

The Hero12/13 generation drops gpControl entirely and is Open-GoPro-only, so
this component's camera coverage is intentionally bounded at the top by Hero11.

## Boundary: reference, not logic

Identical contract to `opengopro_http_api`. This component answers exactly two
questions: **"what is the URL path?"** and **"what are the spec's magic
constants?"** Nothing else.

It contains:

- **Path builders** — pure functions that format a request path into a
  caller-provided buffer. No allocation, no transport, no state.
- **Spec constants** — the HTTP port, etc.

It deliberately does **not** contain:

- `esp_http_client` / sockets / any transport. Drivers own the HTTP session
  (and the legacy quirks: HTTP/1.0-only on Hero4, expected TCP RSTs, malformed
  chunked replies on Hero7, etc.).
- Request queueing, threading, retries, or readiness state.
- Response parsing. Drivers own cJSON / binary parsing.
- **Any `camera_model_t` awareness** (see next section).

Consequence: the whole component is **host-testable** with no ESP-IDF
dependency, and it can never accrete driver logic.

## Per-camera compatibility lives in `gopro_model.h`, not here

The legacy surface genuinely drifted across the decade, and "which endpoint
works on which camera" is a real concern:

- **Path shape changed.** Hero4/5/9 use the singular `/gp/gpControl/setting/<id>/<value>`;
  Hero11 uses the plural `/gp/gpControl/settings/<id>/<value>`.
- **Capability gaps.** Hero9 over WiFi accepts shutter *start* but **not**
  shutter *stop*; sync-time works over WiFi but not USB; etc.

Rather than fold a `camera_model_t` → endpoint table into this component (which
would break the pure-reference boundary and pull in `camera_types.h`), the
per-model knowledge stays where this codebase already keeps all such branching:
the inline predicates in `components/gopro_model/include/gopro_model.h`
(`uses_rc_emulation`, `supports_http_datetime`, …).

The builders therefore take **primitive flags**, never a model enum. Example:
`gpcontrol_http_settings_set()` takes a `bool plural_path`, and the caller feeds
it from a (future) `gopro_model_gpcontrol_settings_path_plural(model)`
predicate. The component stays model-agnostic; the model map stays in one place.

Those predicates are added **the day the first consumer branches on them** — not
speculatively. No empty predicates, mirroring this component's "no empty
builders" rule.

## API shape

Path builders write into a caller buffer and return the byte count (excluding
the NUL), or `-1` on truncation or a bad argument — exactly matching
`opengopro_http_api`:

```c
// Control
int gpcontrol_http_control_shutter(char *buf, size_t n, bool start);
int gpcontrol_http_control_mode(char *buf, size_t n, int mode);
int gpcontrol_http_control_sub_mode(char *buf, size_t n, int mode, int sub_mode);
int gpcontrol_http_control_sleep(char *buf, size_t n);
int gpcontrol_http_control_pair_complete(char *buf, size_t n, bool success,
                                          const char *device_name /* pre-URL-encoded */);

// Query (static legacy probe paths)
int gpcontrol_http_query_root(char *buf, size_t n);        // /gp/gpControl
int gpcontrol_http_query_info(char *buf, size_t n);        // /gp/gpControl/info
int gpcontrol_http_query_status(char *buf, size_t n);      // /gp/gpControl/status
int gpcontrol_http_query_media_list(char *buf, size_t n);  // /gp/gpMediaList

// Settings
int gpcontrol_http_settings_set(char *buf, size_t n, bool plural_path,
                                int setting_id, int value);
int gpcontrol_http_settings_date_time(char *buf, size_t n, const struct tm *t);
```

Spec constants live in the umbrella header:

```c
#define GPCONTROL_HTTP_PORT 80   /* legacy gpControl listens on :80 (HTTP/1.0) */
```

The builders emit only the **path**. The caller composes scheme/host/port —
keeping host construction out keeps the component free of any IP/netif notion,
same as `opengopro_http_api`.

### `pair_complete` device-name encoding

`gpcontrol_http_control_pair_complete()` does **not** URL-encode `device_name` —
the builder is pure formatting. The caller must pass an already-percent-encoded
string (the wireless app already does this: `urlencode(CONFIG_DEVICE_IDENTITY_NAME, …)`
in `pair_complete.c` before composing the URL).

### `date_time` encoding

The legacy date/time path encodes six bytes as `%XX` hex in the order
`year%100, month, day, hour, minute, second`, e.g. 2026-05-04 14:30:00 →
`/gp/gpControl/command/setup/date_time?p=%1a%05%04%0e%1e%00`. The times are
**local**; callers must apply the tz offset before formatting (same as the
existing RC path).

## Layout

Mirrors `opengopro_http_api`. Only the categories we actually use are built —
**no empty skeletons**.

```
components/gpcontrol_http_api/
  include/gpcontrol_http_api.h        # umbrella: shared constants + category includes
  include/gpcontrol_http_control.h
  include/gpcontrol_http_query.h
  include/gpcontrol_http_settings.h
  gpcontrol_http_internal.h           # private emit() helper (not installed)
  control.c
  query.c
  settings.c
  CMakeLists.txt
```

## First cut (today's usage + core control)

The legacy strings currently hard-coded across the firmware, which this
component centralizes:

| Endpoint | Current call site |
|---|---|
| `command/wireless/pair/complete` | `apps/wireless/.../open_gopro_ble/pair_complete.c` |
| `command/setup/date_time` | `apps/wireless/.../gopro_wifi_rc` (`RC_HTTP_PATH_DATETIME_FMT`) |
| `command/system/sleep` | `apps/wireless/.../gopro_wifi_rc` (`RC_HTTP_PATH_SLEEP`) |
| `/gp/gpControl`, `/info`, `/status`, `/gp/gpMediaList` | `apps/wired/components/gopro_usb` (Hero9 legacy probe) |

Plus the **core control** surface needed to drive Hero9–Hero11 over WiFi-HTTP if
that path is pursued: `shutter`, `mode`, `sub_mode`, and the generic `setting`
builder.

This first cut stands the component up **with host tests only**; the existing
call sites are intentionally *not* refactored yet (lower risk to working
firmware). Migration — and the matching `gopro_model.h` predicates — happens
when a consumer is wired up, the same way `gopro_usb` adopted
`opengopro_http_api`.

## Host test

`tests/host/test_gpcontrol_http_api.c` asserts exact path strings, return
values, and truncation / bad-arg handling. Because the component is pure, the
category sources compile straight into the host binary (no ESP-IDF).
