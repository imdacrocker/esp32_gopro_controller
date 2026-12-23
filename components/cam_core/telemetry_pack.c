/*
 * telemetry_pack.c — Pure per-camera CAN payload packing and scaling.
 *
 * Intentionally free of ESP-IDF includes so this file can be compiled and
 * tested on the host without the full IDF toolchain (§23.2).
 *
 * Wire format: docs/design/can-channel-states.md §1.  One 8-byte frame per
 * camera, identical layout in each, transmitted on base + (slot index).  Every
 * channel is signed: -1 = not available, -2 = something is missing or wrong.
 *
 *   byte 0    Status    -2 disconnected, -1 no camera, 1 idle, 2 recording
 *   byte 1    Battery   -2 no battery, -1 n/a, 0-3 bars, 4 charging,
 *                       5 overheating
 *   byte 2    BattPct   -1 n/a, 0-100
 *   byte 3-4  Time      int16 LITTLE-endian: -2 card error, -1 n/a, 0 full,
 *                       otherwise minutes left
 *   byte 5    GPS       -1 n/a, 0 no lock, 1 locked
 *   byte 6-7  unused, zero
 *
 * Little-endian on bytes 3-4 matches the existing gps_utc frame and
 * RaceCapture's default for multi-byte channel mapping (camera-telemetry.md
 * §6.7).  Note the contrast with the BLE side, where GoPro's own multi-byte
 * status values are big-endian — the conversion happens at the parser, not
 * here.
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

static int8_t can_status(camera_can_state_t rec_state)
{
    switch (rec_state) {
    case CAMERA_CAN_STATE_RECORDING:    return CAMERA_CAN_STATUS_RECORDING;
    case CAMERA_CAN_STATE_IDLE:         return CAMERA_CAN_STATUS_IDLE;
    case CAMERA_CAN_STATE_DISCONNECTED: return CAMERA_CAN_STATUS_DISCONNECTED;
    case CAMERA_CAN_STATE_UNDEFINED:
    default:                            return CAMERA_CAN_NOT_AVAILABLE;
    }
}

/* One channel can only say one thing, so the order here is the design:
 * overheating, then no battery, then charging, then bars.  "No battery" has to
 * beat charging because a Hero 7 on USB power claims to be charging a battery
 * that isn't there. */
static int8_t can_battery(const camera_telemetry_t *tele)
{
    if (tele->overheating || tele->overheat_latched) {
        return CAMERA_CAN_BATT_OVERHEATING;
    }
    if (tele->no_battery) {
        return CAMERA_CAN_BATT_MISSING;
    }
    if (tele->charging) {
        return CAMERA_CAN_BATT_CHARGING;
    }
    if (tele->batt_bars <= CAMERA_BATT_BARS_MAX) {
        return (int8_t)tele->batt_bars;
    }
    return CAMERA_CAN_NOT_AVAILABLE;
}

static int8_t can_batt_pct(const camera_telemetry_t *tele)
{
    if (tele->no_battery) {
        /* The camera still sends a number here, and it is 0: a dash would
         * read that as a flat battery rather than a missing one. */
        return CAMERA_CAN_NOT_AVAILABLE;
    }

    uint8_t pct = tele->batt_pct;
    if (pct == (uint8_t)CAMERA_BATT_PCT_UNKNOWN) {
        /* Hero 4-class: no status 70 at all, so fill it in from the bars that
         * generation does report (gopro-http-status.md §6).  Only the CAN
         * channel is derived — `tele->batt_pct`, and the `battery_pct` the web
         * API serves from it, still read unknown.  A genuine 0% is untouched,
         * because 0 is not the sentinel. */
        pct = telemetry_pct_from_bars(tele->batt_bars);
    }
    return (pct <= 100u) ? (int8_t)pct : CAMERA_CAN_NOT_AVAILABLE;
}

static int16_t can_time(const camera_telemetry_t *tele)
{
    /* The card is checked first: a camera with no card also reports 0 minutes,
     * which on its own would read as "full". */
    switch (tele->sd_state) {
    case CAMERA_SD_REMOVED:
    case CAMERA_SD_FORMAT_ERROR:
    case CAMERA_SD_SWAPPED:
        return CAMERA_CAN_TIME_CARD_ERROR;
    case CAMERA_SD_FULL:
        return CAMERA_CAN_TIME_FULL;
    case CAMERA_SD_BUSY:      /* clears by itself, so not an error */
    case CAMERA_SD_OK:
    case CAMERA_SD_UNKNOWN:
    default:
        break;
    }

    if (tele->rec_min_remaining == (uint16_t)CAMERA_REC_MIN_UNKNOWN) {
        return CAMERA_CAN_NOT_AVAILABLE;
    }
    if (tele->rec_min_remaining > (uint16_t)CAMERA_REC_MIN_MAX) {
        return (int16_t)CAMERA_REC_MIN_MAX;
    }
    return (int16_t)tele->rec_min_remaining;
}

static int8_t can_gps(const camera_telemetry_t *tele)
{
    switch (tele->gps) {
    case CAMERA_GPS_LOCKED:  return CAMERA_CAN_GPS_LOCKED;
    case CAMERA_GPS_NO_LOCK: return CAMERA_CAN_GPS_NO_LOCK;
    case CAMERA_GPS_UNKNOWN:
    default:                 return CAMERA_CAN_NOT_AVAILABLE;
    }
}

void telemetry_pack_camera(const camera_telemetry_t *tele,
                            camera_can_state_t        rec_state,
                            uint8_t                   out[8])
{
    if (out == NULL) {
        return;
    }

    const int8_t status  = can_status(rec_state);
    int8_t       battery = CAMERA_CAN_NOT_AVAILABLE;
    int8_t       pct     = CAMERA_CAN_NOT_AVAILABLE;
    int16_t      time    = CAMERA_CAN_NOT_AVAILABLE;
    int8_t       gps     = CAMERA_CAN_NOT_AVAILABLE;

    if (tele != NULL && (status == CAMERA_CAN_STATUS_IDLE ||
                         status == CAMERA_CAN_STATUS_RECORDING)) {
        battery = can_battery(tele);
        pct     = can_batt_pct(tele);
        time    = can_time(tele);
        gps     = can_gps(tele);
    } else if (tele != NULL && status == CAMERA_CAN_STATUS_DISCONNECTED &&
               tele->overheat_latched) {
        /* A camera that is not connected has no readings, even if some are
         * left over.  The exception is the remembered overheat, because an
         * overheated camera shuts down and drops off: this is what explains
         * the "Disconnected" beside it (camera-telemetry.md §5.3). */
        battery = CAMERA_CAN_BATT_OVERHEATING;
    }

    const uint16_t time_wire = (uint16_t)time;   /* two's complement */

    out[0] = (uint8_t)status;
    out[1] = (uint8_t)battery;
    out[2] = (uint8_t)pct;
    out[3] = (uint8_t)(time_wire & 0xFFu);
    out[4] = (uint8_t)(time_wire >> 8);
    out[5] = (uint8_t)gps;
    out[6] = 0u;
    out[7] = 0u;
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
