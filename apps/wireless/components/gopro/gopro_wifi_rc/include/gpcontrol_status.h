/*
 * gpcontrol_status.h — Parser for the legacy GoPro `/gp/gpControl/status`
 * JSON telemetry surface (Hero4 through Hero5, HERO+, HERO 2018).
 *
 * Deliberately free of ESP-IDF headers: the implementation
 * (gpcontrol_status_parse.c) depends only on cJSON and camera_types.h, so it
 * compiles for the host-side unit tests against real captured camera payloads
 * (docs/design/camera-manager.md §23.2).  The transport, the poll cadence and
 * all logging live in http_status.c, which is the ESP-IDF half.
 *
 * Protocol reference: docs/design/gopro-http-status.md.
 */
#pragma once

#include <stdint.h>
#include "camera_types.h"

/* ---- Status IDs (keys of the response's "status" object) -----------------
 *
 * The response keys these as DECIMAL STRINGS, not integers — `"35"`, not 35 —
 * which is why these are string literals rather than numeric constants.
 *
 * Note that the "status" and "settings" objects are separate namespaces: the
 * same number means different things in each.  Everything here reads only the
 * "status" object.
 */
#define GPCONTROL_STATUS_BATTERY_PRESENT  "1"   /* 0 = none, 1 = present      */
#define GPCONTROL_STATUS_BATTERY_BARS     "2"   /* 0-3 bars, 4 = charging     */
#define GPCONTROL_STATUS_SYSTEM_HOT       "6"   /* 0/1 — overheating          */
#define GPCONTROL_STATUS_SD_CARD          "33"  /* raw GoPro storage encoding */
#define GPCONTROL_STATUS_REMAINING_VIDEO  "35"  /* seconds at current preset  */
#define GPCONTROL_STATUS_BATTERY_PCT      "70"  /* 0-100 — Hero5 and newer    */

/* Status 2's charging sentinel.  Same value as the BLE path's
 * GOPRO_BATTERY_BARS_CHARGING — it is the same camera status, read over a
 * different transport. */
#define GPCONTROL_BATTERY_BARS_CHARGING   4u

/* Highest real bar level.  4 is the charging sentinel, not a fifth bar. */
#define GPCONTROL_BATTERY_BARS_MAX        3u

/* ---- "Which statuses did this camera actually report?" --------------------
 *
 * Returned so the caller can log each field the first time a given camera
 * reports it.  After bring-up the log then states the real per-generation
 * telemetry surface, rather than leaving us to infer it from which values
 * happen to be non-sentinel.
 */
#define GPCONTROL_SEEN_BATT_PRESENT  0x01u
#define GPCONTROL_SEEN_BATT_BARS     0x02u
#define GPCONTROL_SEEN_BATT_PCT      0x04u
#define GPCONTROL_SEEN_SYSTEM_HOT    0x08u
#define GPCONTROL_SEEN_SD            0x10u
#define GPCONTROL_SEEN_REMAINING     0x20u

typedef enum {
    GPCONTROL_PARSE_OK = 0,
    GPCONTROL_PARSE_BAD_JSON,    /* not JSON at all, or truncated             */
    GPCONTROL_PARSE_NO_STATUS,   /* parsed, but carries no "status" object    */
} gpcontrol_parse_result_t;

/*
 * Parse a `/gp/gpControl/status` response body into `out`.
 *
 * `out` is ALWAYS written, result code regardless, and always starts from the
 * all-unknown encoding (0xFF battery and bars, 0xFFFF minutes, SD unknown,
 * flags clear) — so a failed parse reports "no data" rather than leaving the
 * caller's previous reading in place, and an absent key can never be mistaken
 * for a reading of zero.
 *
 * Unlike the BLE query, which returns only the statuses it was asked for, this
 * response carries the camera's WHOLE status object every time.  A key that is
 * absent therefore means "this generation does not report it", not "unchanged
 * since last poll" — which is why each parse starts from unknown rather than
 * updating a cache in place.  It also means a card pulled mid-session cannot
 * leave a stale `ok` behind.
 *
 * `out->overheat_latched` is left false: that field is owned by cam_core,
 * because it has to outlive any one camera's connection (camera-telemetry.md
 * §5.3).  Callers must not report it from a driver.
 *
 * `out_seen`, if non-NULL, receives the OR of the GPCONTROL_SEEN_* bits for
 * the keys that were present and well-formed.
 */
gpcontrol_parse_result_t gpcontrol_status_parse(const char         *json,
                                                 camera_telemetry_t *out,
                                                 uint8_t            *out_seen);
