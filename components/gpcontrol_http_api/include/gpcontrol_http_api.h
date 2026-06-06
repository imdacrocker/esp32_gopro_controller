/*
 * gpcontrol_http_api.h — shared reference for the LEGACY GoPro "gpControl" HTTP
 * API (the /gp/gpControl/... endpoints; Hero2 through Hero11).
 *
 * Pure reference, NOT a client.  This component answers exactly two questions:
 *   1. "What is the request path?"   -> the gpcontrol_http_*() path builders.
 *   2. "What are the spec constants?" -> the GPCONTROL_HTTP_* macros below.
 *
 * It owns NO transport (esp_http_client/sockets), NO response parsing, and NO
 * state or threading — drivers own all of that, including the legacy quirks
 * (HTTP/1.0-only on Hero4, expected TCP RSTs, Hero7 malformed chunked replies).
 * Builders emit only the path (e.g. "/gp/gpControl/command/shutter?p=1"); the
 * caller composes scheme/host/port.  The whole component is therefore
 * host-testable with no ESP-IDF dependency.
 *
 * It also owns NO camera_model_t awareness.  The legacy surface drifted across
 * a decade (e.g. singular "setting" on Hero4/5/9 vs plural "settings" on
 * Hero11; Hero9 accepts shutter-start but not shutter-stop over WiFi), but that
 * per-model knowledge lives in components/gopro_model/include/gopro_model.h
 * predicates — builders take only primitive flags (e.g. bool plural_path).
 *
 * Scope: the legacy gpControl spec only.  The MODERN Open GoPro HTTP surface
 * ("/gopro/...", port 8080, Hero9/10+) is a DIFFERENT API generation and lives
 * in opengopro_http_api — never add it here.
 *
 * See docs/design/gpcontrol-http-api.md.
 */
#ifndef GPCONTROL_HTTP_API_H
#define GPCONTROL_HTTP_API_H

/* TCP port the legacy gpControl HTTP server listens on (HTTP/1.0 on Hero4). */
#define GPCONTROL_HTTP_PORT 80

#include "gpcontrol_http_control.h"
#include "gpcontrol_http_query.h"
#include "gpcontrol_http_settings.h"

#endif /* GPCONTROL_HTTP_API_H */
