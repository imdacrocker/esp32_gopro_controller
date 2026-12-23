/*
 * gpcontrol_status_parse.c — Pure JSON-to-telemetry mapping for the legacy
 * GoPro `/gp/gpControl/status` surface.
 *
 * Intentionally free of ESP-IDF includes so this file can be compiled and
 * tested on the host against real captured camera payloads, the same way
 * telemetry_pack.c is (docs/design/camera-manager.md §23.2).  No logging, no
 * sockets, no task context — the transport half is http_status.c.
 *
 * Field mapping and the per-model coverage table: docs/design/gopro-http-status.md.
 */

#include <stddef.h>
#include "cJSON.h"
#include "gpcontrol_status.h"

/* ---- Helpers ------------------------------------------------------------- */

/*
 * Fetch a status key as a non-negative integer.
 *
 * cJSON hands numbers back as doubles, and GoPro uses a signed -1 for "the
 * camera does not know" on several of these fields, so a negative reading is
 * rejected here rather than being cast into a large unsigned value.  The one
 * field where -1 is meaningful is status 33, whose raw 0xFF encoding the SD
 * lookup already maps to UNKNOWN — see sd_raw_from_json below.
 */
static bool status_u32(const cJSON *status, const char *key, uint32_t *out)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(status, key);
    if (!cJSON_IsNumber(item)) {
        return false;
    }
    double v = cJSON_GetNumberValue(item);
    if (v < 0.0 || v > 4294967295.0) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

/*
 * Status 33 is the exception to the rule above: the camera's own "unknown" is
 * the signed -1, which must reach telemetry_sd_state_from_gopro as the raw
 * 0xFF it maps to UNKNOWN, not be discarded as out of range.  Anything else
 * outside a byte is not a storage code and is rejected.
 */
static bool sd_raw_from_json(const cJSON *status, uint8_t *out)
{
    const cJSON *item =
        cJSON_GetObjectItemCaseSensitive(status, GPCONTROL_STATUS_SD_CARD);
    if (!cJSON_IsNumber(item)) {
        return false;
    }
    double v = cJSON_GetNumberValue(item);
    if (v < -1.0 || v > 255.0) {
        return false;
    }
    *out = (uint8_t)(int)v;   /* -1 becomes 0xFF == CAMERA_SD_RAW_UNKNOWN */
    return true;
}

/* All-unknown telemetry.  Mirrors cam_core's telemetry_set_unknown: explicit
 * sentinels, never a zeroed struct, because zero reads as "0 %, 0 minutes
 * left" — an emergency rather than an absence (camera-telemetry.md §5.2). */
static void set_unknown(camera_telemetry_t *out)
{
    out->batt_pct          = (uint8_t)CAMERA_BATT_PCT_UNKNOWN;
    out->batt_bars         = (uint8_t)CAMERA_BATT_BARS_UNKNOWN;
    out->charging          = false;
    out->no_battery        = false;   /* a Hero 4 always claims a battery */
    out->overheating       = false;
    out->cold              = false;
    out->overheat_latched  = false;   /* owned by cam_core — never set here */
    out->sd_state          = CAMERA_SD_UNKNOWN;
    out->rec_min_remaining = (uint16_t)CAMERA_REC_MIN_UNKNOWN;
    out->gps               = CAMERA_GPS_UNKNOWN;   /* no GPS before Hero 5 */
}

/* ---- Parse --------------------------------------------------------------- */

gpcontrol_parse_result_t gpcontrol_status_parse(const char         *json,
                                                 camera_telemetry_t *out,
                                                 uint8_t            *out_seen)
{
    uint8_t seen = 0u;

    if (out != NULL) {
        set_unknown(out);
    }
    if (out_seen != NULL) {
        *out_seen = 0u;
    }
    if (json == NULL || out == NULL) {
        return GPCONTROL_PARSE_BAD_JSON;
    }

    cJSON *root = cJSON_Parse(json);
    if (root == NULL) {
        return GPCONTROL_PARSE_BAD_JSON;
    }

    const cJSON *status = cJSON_GetObjectItemCaseSensitive(root, "status");
    if (!cJSON_IsObject(status)) {
        cJSON_Delete(root);
        return GPCONTROL_PARSE_NO_STATUS;
    }

    uint32_t v = 0u;

    /*
     * Battery presence first, because it gates both battery readings.  A
     * camera running on external power with the door open reports present = 0,
     * and whatever stale level sits in status 2 alongside it is meaningless.
     * Absent key (Hero4 reports it, but do not assume) means "assume present"
     * — the level fields are individually sentinel-guarded anyway.
     */
    bool battery_present = true;
    if (status_u32(status, GPCONTROL_STATUS_BATTERY_PRESENT, &v)) {
        seen |= GPCONTROL_SEEN_BATT_PRESENT;
        battery_present = (v != 0u);
    }

    if (battery_present &&
        status_u32(status, GPCONTROL_STATUS_BATTERY_BARS, &v)) {
        seen |= GPCONTROL_SEEN_BATT_BARS;
        /*
         * Status 2 is a single field doing two jobs: 0-3 is a level, and 4
         * means charging INSTEAD of a level, not in addition to one.  So a
         * charging camera legitimately reports no level at all — bars stay at
         * the unknown sentinel rather than being guessed, which is the whole
         * reason bars are a field of their own rather than a fake percentage
         * (camera-telemetry.md §4.4).
         */
        if (v == GPCONTROL_BATTERY_BARS_CHARGING) {
            out->charging = true;
        } else if (v <= GPCONTROL_BATTERY_BARS_MAX) {
            out->batt_bars = (uint8_t)v;
        }
        /* Anything above 4 is not a value this field defines — left unknown. */
    }

    /*
     * Battery percentage: Hero5 and newer only.  Absent on a Hero4, which is
     * exactly why `batt_bars` exists.  Out-of-range is reported as unknown
     * rather than clamped, matching the BLE parser — clamping to 100 would
     * claim a full battery on precisely the reading we cannot interpret.
     */
    if (battery_present &&
        status_u32(status, GPCONTROL_STATUS_BATTERY_PCT, &v)) {
        seen |= GPCONTROL_SEEN_BATT_PCT;
        if (v <= 100u) {
            out->batt_pct = (uint8_t)v;
        }
    }

    /*
     * Thermal.  Documented as `system_hot` only from Hero5 onwards, but the
     * key is present in captured Hero4 payloads, so reading it costs nothing
     * and a camera that omits it simply reports not-overheating.  There is no
     * `cold` equivalent and no numeric temperature anywhere on this surface.
     */
    if (status_u32(status, GPCONTROL_STATUS_SYSTEM_HOT, &v)) {
        seen |= GPCONTROL_SEEN_SYSTEM_HOT;
        out->overheating = (v != 0u);
    }

    /* SD card — the raw encoding is shared with the BLE/USB generations, so
     * the existing lookup applies unchanged. */
    uint8_t sd_raw = 0u;
    if (sd_raw_from_json(status, &sd_raw)) {
        seen |= GPCONTROL_SEEN_SD;
        out->sd_state = telemetry_sd_state_from_gopro(sd_raw);
    }

    /*
     * Recordable time.  Seconds at the camera's CURRENT PRESET — not a measure
     * of free space, and not comparable between two cameras unless they are on
     * identical presets (camera-telemetry.md §4.2).  Status 54 carries
     * absolute kB and is deliberately not read.
     */
    if (status_u32(status, GPCONTROL_STATUS_REMAINING_VIDEO, &v)) {
        seen |= GPCONTROL_SEEN_REMAINING;
        out->rec_min_remaining = telemetry_minutes_from_seconds(v);
    }

    cJSON_Delete(root);

    if (out_seen != NULL) {
        *out_seen = seen;
    }
    return GPCONTROL_PARSE_OK;
}
