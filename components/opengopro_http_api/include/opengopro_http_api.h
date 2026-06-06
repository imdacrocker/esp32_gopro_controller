/*
 * opengopro_http_api.h — shared reference for the modern Open GoPro HTTP API.
 *
 * Pure reference, NOT a client.  This component answers exactly two questions:
 *   1. "What is the request path?"   -> the opengopro_http_*() path builders.
 *   2. "What are the spec constants?" -> the OPENGOPRO_HTTP_* macros below.
 *
 * It owns NO transport (esp_http_client/sockets), NO response parsing, and NO
 * state or threading — drivers own all of that.  Builders emit only the path
 * (e.g. "/gopro/camera/shutter/start"); the caller composes scheme/host/port.
 * The whole component is therefore host-testable with no ESP-IDF dependency.
 *
 * Scope: the OFFICIAL Open GoPro spec only (Hero10+, https://gopro.github.io/
 * OpenGoPro/http).  The legacy Hero4 / Hero2-5 HTTP surface ("/gp/gpControl/...",
 * RC keep-alive) is a DIFFERENT API generation and lives in gopro_wifi_rc / the
 * open_gopro_ble pair-complete handshake — never add it here.
 *
 * See docs/design/opengopro-http-api.md.
 */
#ifndef OPENGOPRO_HTTP_API_H
#define OPENGOPRO_HTTP_API_H

/* TCP port the Open GoPro HTTP server listens on (wired USB and WiFi alike). */
#define OPENGOPRO_HTTP_PORT 8080

/* Open GoPro camera-state "status" field IDs (camera/state JSON "status" map).
 * These name the integers drivers look up after parsing; parsing stays in the
 * driver.  Add IDs here as drivers start consuming them. */
#define OPENGOPRO_STATUS_ENCODING "10" /* 1 while the camera is recording */

#include "opengopro_http_control.h"
#include "opengopro_http_query.h"
#include "opengopro_http_settings.h"

#endif /* OPENGOPRO_HTTP_API_H */
