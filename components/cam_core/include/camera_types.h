/*
 * camera_types.h — Pure C types shared by every product variant.  No
 * ESP-IDF / NimBLE headers included here so this header can be compiled
 * by host-side unit-test targets (docs/design/camera-manager.md §23.2)
 * and by future variants whose transport stack differs from the wireless
 * app.
 *
 * Per the multi-variant restructure plan (§4), wireless-only types
 * (`cam_ble_status_t`, `wifi_cam_status_t`, `pair_attempt_*`) live next
 * to the wireless camera_manager component, not here.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Maximum number of camera slots the manager will track.  Lives in this
 * pure-logic header so pure-logic compilation units (mismatch.c,
 * reorder_validate.c) and their host tests can use it without pulling
 * in ESP-IDF headers. */
#define CAMERA_MAX_SLOTS 4

/* ---- Model identification (§5.1) ---- */
typedef enum {
    CAMERA_MODEL_UNKNOWN            = 0,

    /* GoPro RC-emulation models — IDs match GoPro's official `model_number`
     * field as returned by the HTTP `/gp/gpControl` info JSON (cross-referenced
     * against goprowifihack/CameraCodenames.md).  Cameras self-identify via
     * the UDP `cv` opcode at pair time (see docs/design/camera-manager.md §17.2.5);
     * the camera's reported `model_name` string maps to one of these enum
     * values via gopro_model_from_name().
     *
     * HERO_LEGACY_RC is the sentinel fallback when the cv probe never gets
     * a reply or returns an unrecognised model_name.  It is placed at 999
     * to stay out of the way of GoPro's official ID space. */
    CAMERA_MODEL_GOPRO_HERO2            = 1,   /* HD2.01,  codename "HERO2"        */
    CAMERA_MODEL_GOPRO_HERO3_WHITE      = 2,   /* HD3.01,  codename "Shores"       */
    CAMERA_MODEL_GOPRO_HERO3_SILVER     = 3,   /* HD3.02,  codename "Blacks"       */
    CAMERA_MODEL_GOPRO_HERO3_BLACK      = 4,   /* HD3.03,  codename "Todos"        */
    CAMERA_MODEL_GOPRO_HERO3PLUS_SILVER = 10,  /* HD3.10,  codename "Uluwatu"      */
    CAMERA_MODEL_GOPRO_HERO3PLUS_BLACK  = 11,  /* HD3.11,  codename "Bawa"         */
    CAMERA_MODEL_GOPRO_HERO4_SILVER     = 12,  /* HD4.01,  codename "Backdoor"     */
    CAMERA_MODEL_GOPRO_HERO4_BLACK      = 13,  /* HD4.02,  codename "Pipe"         */
    CAMERA_MODEL_GOPRO_HEROPLUS_LCD     = 15,  /* HD3.21,  codename "Haleiwa"      */
    CAMERA_MODEL_GOPRO_HERO4_SESSION    = 16,  /* HX1.01,  codename "Rocky Point"  */
    CAMERA_MODEL_GOPRO_HEROPLUS         = 17,  /* HD3.22,  codename "Himalayas"    */
    CAMERA_MODEL_GOPRO_HERO5_BLACK      = 19,  /* HD5.02,  codename "Streaky"      */
    CAMERA_MODEL_GOPRO_HERO5_SESSION    = 21,  /* HD5.03,  codename "Margaret River" */
    CAMERA_MODEL_GOPRO_HERO6_BLACK      = 24,  /* HD6.01,  codename "Chopes"       */
    CAMERA_MODEL_GOPRO_HERO_2018        = 34,  /* H18.01,  codename "Smoky"        */
    CAMERA_MODEL_GOPRO_HERO_LEGACY_RC   = 999, /* sentinel — see comment above     */

    /* GoPro BLE */
    CAMERA_MODEL_GOPRO_HERO7_BLACK  = 30,
    CAMERA_MODEL_GOPRO_HERO8_BLACK  = 50,
    CAMERA_MODEL_GOPRO_HERO9_BLACK  = 55,
    CAMERA_MODEL_GOPRO_HERO10_BLACK = 57,
    CAMERA_MODEL_GOPRO_HERO11_BLACK = 58,
    CAMERA_MODEL_GOPRO_HERO11_MINI  = 60,
    CAMERA_MODEL_GOPRO_HERO12_BLACK = 62,
    CAMERA_MODEL_GOPRO_MAX2         = 64,
    CAMERA_MODEL_GOPRO_HERO13_BLACK = 65,
    CAMERA_MODEL_GOPRO_LIT_HERO     = 70,

    /* Identification-only models — recognised so logs/UI show the real model
     * and the cv/info probe doesn't fall back to HERO_LEGACY_RC.  Model numbers
     * + codenames cross-checked against the hypoxic GoPro-Research camera
     * database.  IMPORTANT: these are deliberately NOT wired into any
     * gopro_model.h capability predicate (uses_rc_emulation / uses_ble_control /
     * uses_usb_control) — transport/control support is unverified on hardware.
     * They are added to gopro_model_is_gopro only.  Wire capabilities in a
     * follow-up once a unit is tested (HERO 2024 is the most likely USB-control
     * candidate: same Ambarella H22 as LIT_HERO). */
    CAMERA_MODEL_GOPRO_HERO_2014    = 14,  /* HD3.20,  codename "Bolina"          */
    CAMERA_MODEL_GOPRO_FUSION       = 22,  /* FS1.04,  codename "Superbank" (360) */
    CAMERA_MODEL_GOPRO_HERO7_WHITE  = 32,  /* H18.02,  codename "Boomer"          */
    CAMERA_MODEL_GOPRO_HERO7_SILVER = 33,  /* H18.03,  codename "Badger"          */
    CAMERA_MODEL_GOPRO_MAX          = 51,  /* H19.03,  codename "Coconuts" (360)  */
    CAMERA_MODEL_GOPRO_HERO_2024    = 66,  /* H24.03,  codename "Fraction"        */
    CAMERA_MODEL_GOPRO_MISSION1_PRO = 69,  /* H26.01,  codename "Sandbar"         */
    CAMERA_MODEL_GOPRO_MISSION1     = 71,  /* H26.02,  codename "Sandbar_Lite"    */

    /* Future manufacturer blocks: 1000+ */
} camera_model_t;

/* ---- Recording status (§7.4) ---- */
typedef enum {
    CAMERA_RECORDING_UNKNOWN = 0,
    CAMERA_RECORDING_IDLE,
    CAMERA_RECORDING_ACTIVE,
} camera_recording_status_t;

/* ---- Desired recording intent (§7.5) ---- */
typedef enum {
    DESIRED_RECORDING_UNKNOWN = 0,  /* No intent yet — mismatch correction suppressed */
    DESIRED_RECORDING_STOP    = 1,
    DESIRED_RECORDING_START   = 2,
} desired_recording_t;

/* ---- Mismatch correction action (§23.1) ---- */
typedef enum {
    MISMATCH_ACTION_NONE  = 0,
    MISMATCH_ACTION_START = 1,
    MISMATCH_ACTION_STOP  = 2,
} mismatch_action_t;

/* ---- CAN camera state (§14.2) ----
 *
 * Moved here from cam_core.h so pure-logic compilation units (telemetry_pack.c)
 * and their host tests can use it without pulling in ESP-IDF headers (§23.2).
 * cam_core.h includes this header, so every existing user is unaffected.
 */
typedef enum {
    CAMERA_CAN_STATE_UNDEFINED    = 0,
    CAMERA_CAN_STATE_DISCONNECTED = 1,
    CAMERA_CAN_STATE_IDLE         = 2,
    CAMERA_CAN_STATE_RECORDING    = 3,
} camera_can_state_t;

/* ---- Per-camera telemetry (docs/design/camera-telemetry.md §5) ----------- *
 *
 * Battery, charging, thermal and storage values read from the camera and
 * broadcast on the CAN bus.  Every field has an explicit "unknown" encoding:
 * a camera that is disconnected, or whose firmware does not report a given
 * status, must never produce a plausible-looking zero.  "0% battery, 0
 * minutes left, SD OK" reads as a genuine emergency on a dash; the sentinels
 * let a consumer mask the channel instead.
 */

#define CAMERA_BATT_PCT_UNKNOWN  0xFFu    /* camera's own range is 0-100 */
#define CAMERA_BATT_BARS_UNKNOWN 0xFFu    /* camera's own range is 0-3    */
#define CAMERA_BATT_BARS_MAX     3u       /* 4 is "charging", not a 5th bar */
#define CAMERA_REC_MIN_UNKNOWN   0xFFFFu
/* Clamp.  32767 rather than 65534 because the CAN channel is a SIGNED 16-bit
 * value: one more minute would arrive as a negative number. */
#define CAMERA_REC_MIN_MAX       0x7FFFu

/* ---- Per-camera CAN frame values (docs/design/can-channel-states.md) ------ *
 *
 * These are the numbers on the wire, and only telemetry_pack.c produces them.
 * Everything else in the firmware keeps using the enums and "unknown"
 * sentinels in this header.
 *
 * Every channel is a signed integer.  The two negatives mean the same kind of
 * thing in each:
 *   -1  not available: there is nothing to show
 *   -2  something is missing or wrong: the camera, its battery or its card
 */
#define CAMERA_CAN_NOT_AVAILABLE   (-1)

/* Byte 0, Status.  0 is never sent. */
#define CAMERA_CAN_STATUS_DISCONNECTED (-2)
#define CAMERA_CAN_STATUS_IDLE         1
#define CAMERA_CAN_STATUS_RECORDING    2

/* Byte 1, Battery.  0-CAMERA_BATT_BARS_MAX are bar counts. */
#define CAMERA_CAN_BATT_MISSING        (-2)
#define CAMERA_CAN_BATT_CHARGING       4
#define CAMERA_CAN_BATT_OVERHEATING    5

/* Bytes 3-4, Time.  0 means full; anything above is minutes left. */
#define CAMERA_CAN_TIME_CARD_ERROR     (-2)
#define CAMERA_CAN_TIME_FULL           0

/* Byte 5, GPS. */
#define CAMERA_CAN_GPS_NO_LOCK         0
#define CAMERA_CAN_GPS_LOCKED          1

/* Payload length of one per-camera telemetry frame. */
#define CAMERA_TELE_FRAME_LEN  8u

/*
 * SD-card health.  Deliberately renumbered rather than passing GoPro's
 * PRIMARY_STORAGE (status 33) values through: GoPro uses -1 for unknown,
 * which gives us no usable zero value, and a dense range keeps the enum
 * inside one frame byte with room to grow (§4.3).
 */
typedef enum {
    CAMERA_SD_UNKNOWN      = 0,
    CAMERA_SD_OK           = 1,
    CAMERA_SD_FULL         = 2,
    CAMERA_SD_REMOVED      = 3,
    CAMERA_SD_FORMAT_ERROR = 4,
    CAMERA_SD_BUSY         = 5,
    CAMERA_SD_SWAPPED      = 6,
} camera_sd_state_t;

/*
 * GoPro status 33 (`PRIMARY_STORAGE`) raw wire values, mapped onto the enum
 * above by telemetry_sd_state_from_gopro().  Kept beside that enum rather
 * than in the BLE component's spec header so the mapping and its host tests
 * share one source of truth.
 *
 * Two traps the remap exists to handle:
 *   - The camera's "unknown" is the signed -1, which arrives as 0xFF.
 *   - Raw 0 means OK, and must never be confused with CAMERA_SD_UNKNOWN == 0.
 * Raw 8 → 6 also makes the remap non-contiguous, so it is a lookup rather
 * than arithmetic.  Raw 5, 6 and 7 are undefined by GoPro.
 */
#define CAMERA_SD_RAW_OK            0x00u
#define CAMERA_SD_RAW_FULL          0x01u
#define CAMERA_SD_RAW_REMOVED       0x02u
#define CAMERA_SD_RAW_FORMAT_ERROR  0x03u
#define CAMERA_SD_RAW_BUSY          0x04u
#define CAMERA_SD_RAW_SWAPPED       0x08u
#define CAMERA_SD_RAW_UNKNOWN       0xFFu  /* the signed -1 on the wire */

/* The camera's own GPS lock, GoPro status 68.  UNKNOWN is 0 so that a zeroed
 * struct reads as "not reported" rather than as "no lock". */
typedef enum {
    CAMERA_GPS_UNKNOWN = 0,
    CAMERA_GPS_NO_LOCK = 1,
    CAMERA_GPS_LOCKED  = 2,
} camera_gps_state_t;

typedef struct {
    /* 0-100, or CAMERA_BATT_PCT_UNKNOWN.  GoPro status 70.
     *
     * Hero5 and newer only.  A Hero 4 has no percentage field at all and
     * leaves this at the sentinel, reporting `batt_bars` instead — see
     * docs/design/gopro-http-status.md.
     *
     * This field stays exactly as the camera reported it, sentinel included,
     * and so does the `battery_pct` the web API serves from it.  The CAN
     * frame's BattPct does not: the packer fills it in from `batt_bars` via
     * telemetry_pct_from_bars() when this is unknown, because a dash channel
     * reading "no data" for a whole camera generation turned out to be worse
     * than one that steps in thirds (gopro-http-status.md §6).  While such a
     * camera is charging it reports no level at all, and BattPct reads "not
     * available". */
    uint8_t           batt_pct;
    /* 0-CAMERA_BATT_BARS_MAX, or CAMERA_BATT_BARS_UNKNOWN.  GoPro status 2.
     *
     * The coarse level every generation reports, carried alongside the
     * percentage rather than instead of it so the two transports report the
     * same shape.  On a Hero 4 it is the only battery level available.
     *
     * TRAP: status 2 is one field doing two jobs — 0-3 is a level and 4 means
     * charging INSTEAD of a level.  So a CHARGING CAMERA REPORTS NO BARS: this
     * sits at the sentinel whenever `charging` is true.  That is deliberate.
     * Deriving a level from a charging camera would mean inventing one, and
     * the percentage (where a camera reports it) is unaffected by charging and
     * is the field to read instead (§4.4). */
    uint8_t           batt_bars;
    /* Camera reports bars == CHARGING (status 2 == 4).  This is "the camera
     * says it is charging", NOT "a cable is attached" — a plugged-in camera
     * that is already full reports false (§4.4). */
    bool              charging;
    /* The camera has clearly said there is no battery in it: GoPro status 1
     * read 0.  False for a camera that says nothing, so silence never reads as
     * a missing battery.  Hero 7 and Hero 9 were seen to report this
     * correctly; a Hero 4 and a Hero 10 Bones always claim a battery
     * (can-channel-states.md §2). */
    bool              no_battery;
    /* Live thermal flags, GoPro status 6 and 85.  Both false when the camera
     * is unreachable — use overheat_latched for the diagnostic signal. */
    bool              overheating;
    bool              cold;
    /* Sticky: overheating has been observed and not since been contradicted
     * by the camera itself.  Deliberately survives a disconnect, because a
     * camera that overheats stops recording and drops its BLE link — so the
     * live flag would read false at exactly the sample that explains the
     * stop.  Owned by cam_core, not by the driver (§5.3). */
    bool              overheat_latched;
    camera_sd_state_t sd_state;
    /* Recordable minutes at the camera's CURRENT PRESET, or
     * CAMERA_REC_MIN_UNKNOWN.  Derived from GoPro status 35 (seconds).
     * NOT a measure of free space: a resolution change moves this with no
     * change to the card, and two cameras on identical cards can
     * legitimately disagree (§4.2). */
    uint16_t          rec_min_remaining;
    /* Whether the camera's GPS has a lock.  GoPro status 68. */
    camera_gps_state_t gps;
} camera_telemetry_t;

/*
 * Pure mismatch step function — no side effects, no platform dependencies.
 * Exported here so mismatch.c can be compiled for host-side unit tests
 * without pulling in ESP-IDF headers (§23.2).
 */
mismatch_action_t mismatch_step(desired_recording_t       desired,
                                 camera_recording_status_t actual,
                                 bool                      grace_period_active);

/* REVIEW[cam_core:A1]: reorder is a wireless-only concept (only caller is
 * camera_manager_reorder_slots), yet this lives in cam_core. Defensible to
 * keep pure-logic test files together; flagged to decide whether it should
 * move to the wireless component. */
/*
 * Pure reorder-permutation validator — returns true iff `order` is a valid
 * permutation of [0, domain_size): exactly `domain_size` entries, each
 * index in [0, domain_size) appearing exactly once.  `count` must equal
 * `domain_size` (truncation/extension are rejected).  Used by
 * camera_manager_reorder_slots to guard against malformed inputs that
 * would otherwise duplicate or drop cameras.  No side effects, no
 * platform dependencies (§23.2).
 */
bool reorder_is_valid_permutation(const int *order, int count, int domain_size);

/*
 * Convert GoPro status 35 (recordable seconds) to the whole-minute uint16 the
 * CAN frame carries.  Truncates — never overstates how much is left — and
 * clamps to CAMERA_REC_MIN_MAX so an implausible figure can never be mistaken
 * for CAMERA_REC_MIN_UNKNOWN, nor turn negative in the signed CAN channel.  Lives here rather than in the BLE status
 * parser so the arithmetic is host-testable; the parser calls it.
 * No side effects, no platform dependencies (§23.2).
 */
uint16_t telemetry_minutes_from_seconds(uint32_t seconds);

/*
 * True iff this card state means "there is no card to record onto", and a
 * shutter command must therefore NOT be sent to the camera.
 *
 * Only CAMERA_SD_REMOVED qualifies, and the exclusions are the whole point of
 * having a named predicate rather than an inline comparison:
 *
 *   - UNKNOWN must never block.  It is the state of every camera that reports
 *     no card status at all — a Hero 4 over RC emulation, the USB driver,
 *     any slot whose first telemetry poll has not landed yet.  Blocking on
 *     "we have not heard" would silently break the shutter for a whole
 *     camera generation.
 *   - FULL, FORMAT_ERROR, BUSY and SWAPPED all have a card in the slot.  The
 *     camera itself is the right authority on whether it can write to it, and
 *     a swapped or briefly-busy card recovers on its own; second-guessing
 *     from here would suppress a start the operator could otherwise have got.
 *
 * Pure: no side effects, no platform dependencies (§23.2), so cam_core, the
 * host tests and any future variant share one definition.
 */
bool telemetry_sd_blocks_recording(camera_sd_state_t sd);

/*
 * Map a GoPro status-33 raw byte onto camera_sd_state_t (§4.3).  Any value
 * GoPro does not define — including the 0xFF that is its signed -1 — becomes
 * CAMERA_SD_UNKNOWN, so an unrecognised card state is reported as "no data"
 * rather than as a confident wrong state.  Lives here rather than in the BLE
 * status parser so the remap is host-testable; the parser calls it.
 * No side effects, no platform dependencies (§23.2).
 */
camera_sd_state_t telemetry_sd_state_from_gopro(uint8_t raw);

/*
 * Map a 0-CAMERA_BATT_BARS_MAX bar level onto the 0-100 percentage the CAN
 * frame's BattPct carries, for the Hero 4-class cameras that report no
 * percentage of their own (GoPro status 70 first appears on Hero 5).
 *
 * Bars are quantised, so the result is: 0, 33, 67, 100 and nothing between.
 * A channel fed from this drops in large steps and is not comparable with a
 * camera's own percentage — accepted deliberately, because "no data" for every
 * Hero 4 was the worse of the two
 * (docs/design/gopro-http-status.md §6).
 *
 * CAMERA_BATT_BARS_UNKNOWN, and any value above CAMERA_BATT_BARS_MAX (GoPro's
 * 4 means charging, not a fifth bar), map to CAMERA_BATT_PCT_UNKNOWN: no
 * level in, no percentage out.  Lives here so the mapping is host-testable;
 * telemetry_pack_camera() calls it.
 * No side effects, no platform dependencies (§23.2).
 */
uint8_t telemetry_pct_from_bars(uint8_t bars);

/*
 * Pack one camera's telemetry plus its recording state into the 8-byte CAN
 * payload defined in docs/design/can-channel-states.md §1.  `out` must have
 * room for CAMERA_TELE_FRAME_LEN bytes.  A NULL `tele` yields a well-formed
 * frame with every reading "not available" (still carrying rec_state), so a
 * caller that cannot read a slot never puts stale stack bytes on the bus.
 * No side effects, no platform dependencies (§23.2).
 */
void telemetry_pack_camera(const camera_telemetry_t *tele,
                            camera_can_state_t        rec_state,
                            uint8_t                   out[8]);
