/*
 * telemetry_pack.c — Pure per-camera CAN payload packing and scaling.
 *
 * Intentionally free of ESP-IDF includes so this file can be compiled and
 * tested on the host without the full IDF toolchain (§23.2).
 *
 * Wire format: docs/design/camera-telemetry.md §6.3.  One 8-byte frame per
 * camera, identical layout in each, transmitted on base + (slot index):
 *
 *   byte 0    battery %          0-100, 101 = charging (no percentage from
 *                                this camera), 0xFF = unknown; on a camera
 *                                that reports no percentage of its own,
 *                                derived from byte 6
 *   byte 1    flags              bit0 charging      bit1 overheating
 *                                bit2 cold          bit3 overheat latched
 *                                bits 4-7 reserved, zero
 *   byte 2    SD state           camera_sd_state_t, 0-6
 *   byte 3    recording state    camera_can_state_t, 0-3
 *   byte 4-5  minutes remaining  uint16 LITTLE-endian, 0xFFFF = unknown
 *   byte 6    battery bars       0-3, 0xFF = unknown (also while charging)
 *   byte 7    reserved, zero
 *
 * Little-endian on bytes 4-5 matches the existing gps_utc frame and
 * RaceCapture's default for multi-byte channel mapping (§6.7).  Note the
 * contrast with the BLE side, where GoPro's own multi-byte status values are
 * big-endian — the conversion happens at the parser, not here.
 */
#include <stddef.h>   /* NULL -- camera_types.h does not guarantee it, and the
                      * host-test build has no ESP-IDF headers to drag it in */
#include "camera_types.h"

/* ---- Scaling -------------------------------------------------------------- */

uint16_t telemetry_minutes_from_seconds(uint32_t seconds)
{
    uint32_t minutes = seconds / 60u;   /* truncates: never overstates */

    if (minutes > CAMERA_REC_MIN_MAX) {
        /* Clamp to MAX, not to UNKNOWN — an implausibly large figure is still
         * a reading, and must not masquerade as "no data". */
        return (uint16_t)CAMERA_REC_MIN_MAX;
    }
    return (uint16_t)minutes;
}

uint8_t telemetry_pct_from_bars(uint8_t bars)
{
    if (bars > CAMERA_BATT_BARS_MAX) {
        /* Covers CAMERA_BATT_BARS_UNKNOWN (0xFF) and GoPro's 4 ("charging",
         * not a fifth bar) alike: no level in, no percentage out. */
        return (uint8_t)CAMERA_BATT_PCT_UNKNOWN;
    }
    /* Rounded, so 2 bars reads 67 rather than 66 and 3 bars reads exactly
     * 100.  The same mapping the web UI already uses to fill its battery
     * glyph from a bar count. */
    return (uint8_t)((bars * 100u + CAMERA_BATT_BARS_MAX / 2u)
                     / CAMERA_BATT_BARS_MAX);
}

/* ---- Recording gate ------------------------------------------------------ */

bool telemetry_sd_blocks_recording(camera_sd_state_t sd)
{
    /* Deliberately the single state that means "no card present".  The
     * reasoning for every exclusion lives on the declaration in
     * camera_types.h — change both together or not at all. */
    return sd == CAMERA_SD_REMOVED;
}

/* ---- Packing -------------------------------------------------------------- */

void telemetry_pack_camera(const camera_telemetry_t *tele,
                            camera_can_state_t        rec_state,
                            uint8_t                   out[8])
{
    if (out == NULL) {
        return;
    }

    /*
     * Start from the all-unknown encoding.  A NULL `tele` therefore still
     * produces a well-formed frame — carrying the recording state, which the
     * caller knows independently — rather than leaving whatever was on the
     * caller's stack to be transmitted.
     */
    out[0] = (uint8_t)CAMERA_BATT_PCT_UNKNOWN;
    out[1] = 0u;
    out[2] = (uint8_t)CAMERA_SD_UNKNOWN;
    out[3] = (uint8_t)rec_state;
    out[4] = (uint8_t)(CAMERA_REC_MIN_UNKNOWN & 0xFFu);
    out[5] = (uint8_t)((CAMERA_REC_MIN_UNKNOWN >> 8) & 0xFFu);
    out[6] = (uint8_t)CAMERA_BATT_BARS_UNKNOWN;
    out[7] = 0u;

    if (tele == NULL) {
        return;
    }

    /* Passed through verbatim where the camera reports one.  No clamping:
     * the value's range is the camera's business and a silent fix-up here
     * would hide a parser bug rather than surface it. */
    out[0] = tele->batt_pct;
    if (out[0] == (uint8_t)CAMERA_BATT_PCT_UNKNOWN) {
        /* Hero 4-class: no status 70 at all, so byte 0 is filled in from the
         * bar level that generation does report (gopro-http-status.md §6).
         * Only byte 0 is derived — `tele->batt_pct`, and the `battery_pct`
         * the web API serves from it, still read unknown, so the UI goes on
         * showing bars as bars.  A genuine 0% is untouched, because 0 is not
         * the sentinel. */
        out[0] = telemetry_pct_from_bars(tele->batt_bars);

        if (out[0] == (uint8_t)CAMERA_BATT_PCT_UNKNOWN && tele->charging) {
            /* Such a camera reports charging INSTEAD of a level (§4.4), so
             * there is nothing to derive and byte 0 would otherwise read
             * "no data" for as long as the camera is plugged in — which is
             * exactly when an operator looks at it.  101 says "charging"
             * from outside the camera's own 0-100 range, so it can never be
             * mistaken for a reading.  Still the sentinel when the camera is
             * simply unreachable: that is not charging, it is nothing. */
            out[0] = (uint8_t)CAMERA_BATT_PCT_CHARGING;
        }
    }

    uint8_t flags = 0u;
    if (tele->charging)         { flags |= (uint8_t)CAMERA_TELE_FLAG_CHARGING; }
    if (tele->overheating)      { flags |= (uint8_t)CAMERA_TELE_FLAG_OVERHEATING; }
    if (tele->cold)             { flags |= (uint8_t)CAMERA_TELE_FLAG_COLD; }
    if (tele->overheat_latched) { flags |= (uint8_t)CAMERA_TELE_FLAG_OVERHEAT_LATCHED; }
    out[1] = flags;

    out[2] = (uint8_t)tele->sd_state;

    out[4] = (uint8_t)(tele->rec_min_remaining & 0xFFu);
    out[5] = (uint8_t)((tele->rec_min_remaining >> 8) & 0xFFu);

    /* Passed through verbatim like byte 0, sentinel included.  Expect this to
     * read 0xFF whenever the charging bit is set — status 2 reports charging
     * INSTEAD of a level, so there is no bar count to carry (§4.4). */
    out[6] = tele->batt_bars;
}

camera_sd_state_t telemetry_sd_state_from_gopro(uint8_t raw)
{
    /*
     * An explicit lookup, not arithmetic: raw 8 maps to 6, and raw 5-7 are
     * undefined by GoPro.  Anything unrecognised — 0xFF (the signed -1)
     * included — falls through to UNKNOWN, so a firmware that invents a new
     * card state reports "no data" rather than a confident wrong state.
     */
    switch (raw) {
    case CAMERA_SD_RAW_OK:           return CAMERA_SD_OK;
    case CAMERA_SD_RAW_FULL:         return CAMERA_SD_FULL;
    case CAMERA_SD_RAW_REMOVED:      return CAMERA_SD_REMOVED;
    case CAMERA_SD_RAW_FORMAT_ERROR: return CAMERA_SD_FORMAT_ERROR;
    case CAMERA_SD_RAW_BUSY:         return CAMERA_SD_BUSY;
    case CAMERA_SD_RAW_SWAPPED:      return CAMERA_SD_SWAPPED;
    default:                         return CAMERA_SD_UNKNOWN;
    }
}
