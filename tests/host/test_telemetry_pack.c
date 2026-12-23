/*
 * Host-side unit tests for telemetry_minutes_from_seconds() and
 * telemetry_pack_camera() (docs/design/can-channel-states.md).
 *
 * The behaviours worth protecting here are easy to break silently:
 *
 *  1. "Not available" (-1) and "something is wrong" (-2) must never be
 *     confused with zero, or with each other.  0 is a real reading on every
 *     channel but Status: an empty battery, a full card, no GPS lock.
 *
 *  2. The remembered overheat must reach the bus even when nothing else does.
 *     That is the disconnected-after-overheat case (camera-telemetry.md §5.3)
 *     — the single sample that explains why a camera stopped recording.
 *
 * Frames are decoded here the way a logger does it, as signed integers, so a
 * test failure reads in the units the dash shows.
 */
#include <stdio.h>
#include <string.h>
#include "unity.h"
#include "camera_types.h"

void setUp(void) {}
void tearDown(void) {}

/* The all-unknown telemetry a caller gets for an absent or unready slot. */
static camera_telemetry_t unknown_telemetry(void)
{
    camera_telemetry_t t;
    memset(&t, 0, sizeof(t));
    t.batt_pct          = (uint8_t)CAMERA_BATT_PCT_UNKNOWN;
    t.batt_bars         = (uint8_t)CAMERA_BATT_BARS_UNKNOWN;
    t.charging          = false;
    t.overheating       = false;
    t.cold              = false;
    t.overheat_latched  = false;
    t.sd_state          = CAMERA_SD_UNKNOWN;
    t.rec_min_remaining = (uint16_t)CAMERA_REC_MIN_UNKNOWN;
    t.no_battery        = false;
    t.gps               = CAMERA_GPS_UNKNOWN;
    return t;
}

/* A healthy connected camera: 2 bars, 64%, 90 minutes left, GPS locked. */
static camera_telemetry_t healthy_telemetry(void)
{
    camera_telemetry_t t = unknown_telemetry();
    t.batt_bars         = 2u;
    t.batt_pct          = 64u;
    t.sd_state          = CAMERA_SD_OK;
    t.rec_min_remaining = 90u;
    t.gps               = CAMERA_GPS_LOCKED;
    return t;
}

/* The five channels as a logger decodes them: signed, Time little-endian. */
typedef struct {
    int status, battery, pct, time, gps;
} channels_t;

static channels_t decode(const uint8_t f[8])
{
    channels_t c;
    c.status  = (int8_t)f[0];
    c.battery = (int8_t)f[1];
    c.pct     = (int8_t)f[2];
    c.time    = (int16_t)(uint16_t)((uint16_t)f[3] | ((uint16_t)f[4] << 8));
    c.gps     = (int8_t)f[5];
    return c;
}

static channels_t pack(const camera_telemetry_t *t, camera_can_state_t state)
{
    uint8_t f[8];
    memset(f, 0xAA, sizeof(f));       /* anything left unwritten would show */
    telemetry_pack_camera(t, state, f);
    TEST_ASSERT_EQUAL_HEX8_MESSAGE(0u, f[6], "byte 6 must be 0");
    TEST_ASSERT_EQUAL_HEX8_MESSAGE(0u, f[7], "byte 7 must be 0");
    return decode(f);
}

static void expect(const char *what, channels_t c,
                   int status, int battery, int pct, int time, int gps)
{
    TEST_ASSERT_EQUAL_INT_MESSAGE(status,  c.status,  what);
    TEST_ASSERT_EQUAL_INT_MESSAGE(battery, c.battery, what);
    TEST_ASSERT_EQUAL_INT_MESSAGE(pct,     c.pct,     what);
    TEST_ASSERT_EQUAL_INT_MESSAGE(time,    c.time,    what);
    TEST_ASSERT_EQUAL_INT_MESSAGE(gps,     c.gps,     what);
}

/* ---- Scaling: telemetry_minutes_from_seconds ----------------------------- */

void test_minutes_truncates_and_never_overstates(void)
{
    TEST_ASSERT_EQUAL_UINT16(0u, telemetry_minutes_from_seconds(0u));
    TEST_ASSERT_EQUAL_UINT16(0u, telemetry_minutes_from_seconds(1u));
    TEST_ASSERT_EQUAL_UINT16(0u, telemetry_minutes_from_seconds(59u));
    TEST_ASSERT_EQUAL_UINT16(1u, telemetry_minutes_from_seconds(60u));
    TEST_ASSERT_EQUAL_UINT16(1u, telemetry_minutes_from_seconds(119u));
    TEST_ASSERT_EQUAL_UINT16(2u, telemetry_minutes_from_seconds(120u));
    TEST_ASSERT_EQUAL_UINT16(142u, telemetry_minutes_from_seconds(142u * 60u + 59u));
}

void test_minutes_clamps_to_max_not_unknown(void)
{
    /* Exactly MAX stays MAX. */
    TEST_ASSERT_EQUAL_UINT16((uint16_t)CAMERA_REC_MIN_MAX,
        telemetry_minutes_from_seconds((uint32_t)CAMERA_REC_MIN_MAX * 60u));

    /* One minute past MAX clamps, and must NOT become UNKNOWN. */
    uint16_t over = telemetry_minutes_from_seconds(((uint32_t)CAMERA_REC_MIN_MAX + 1u) * 60u);
    TEST_ASSERT_EQUAL_UINT16((uint16_t)CAMERA_REC_MIN_MAX, over);
    TEST_ASSERT_NOT_EQUAL_UINT16((uint16_t)CAMERA_REC_MIN_UNKNOWN, over);

    /* The CAN channel is signed, so the largest value must still be positive. */
    TEST_ASSERT_TRUE((int16_t)over > 0);

    /* Saturated input also clamps rather than wrapping. */
    uint16_t huge = telemetry_minutes_from_seconds(0xFFFFFFFFu);
    TEST_ASSERT_EQUAL_UINT16((uint16_t)CAMERA_REC_MIN_MAX, huge);
    TEST_ASSERT_NOT_EQUAL_UINT16((uint16_t)CAMERA_REC_MIN_UNKNOWN, huge);
}

/* ---- SD remap: telemetry_sd_state_from_gopro ----------------------------- */

void test_sd_remap_defined_values(void)
{
    TEST_ASSERT_EQUAL_INT(CAMERA_SD_OK,
        telemetry_sd_state_from_gopro(CAMERA_SD_RAW_OK));
    TEST_ASSERT_EQUAL_INT(CAMERA_SD_FULL,
        telemetry_sd_state_from_gopro(CAMERA_SD_RAW_FULL));
    TEST_ASSERT_EQUAL_INT(CAMERA_SD_REMOVED,
        telemetry_sd_state_from_gopro(CAMERA_SD_RAW_REMOVED));
    TEST_ASSERT_EQUAL_INT(CAMERA_SD_FORMAT_ERROR,
        telemetry_sd_state_from_gopro(CAMERA_SD_RAW_FORMAT_ERROR));
    TEST_ASSERT_EQUAL_INT(CAMERA_SD_BUSY,
        telemetry_sd_state_from_gopro(CAMERA_SD_RAW_BUSY));
    /* The non-contiguous one: raw 8 → 6, which arithmetic would get wrong. */
    TEST_ASSERT_EQUAL_INT(CAMERA_SD_SWAPPED,
        telemetry_sd_state_from_gopro(CAMERA_SD_RAW_SWAPPED));
}

void test_sd_remap_raw_ok_is_not_unknown(void)
{
    /*
     * The whole reason the enum is renumbered rather than passed through.
     * GoPro's raw 0 means "card OK"; our 0 means "no data". If these ever
     * collapse, every healthy card silently reports as unknown.
     */
    TEST_ASSERT_EQUAL_INT(CAMERA_SD_OK, telemetry_sd_state_from_gopro(0x00u));
    TEST_ASSERT_NOT_EQUAL_INT(CAMERA_SD_UNKNOWN,
                              telemetry_sd_state_from_gopro(0x00u));
}

void test_sd_remap_minus_one_is_unknown(void)
{
    /* GoPro's unknown is the signed -1, arriving as 0xFF. It must not become
     * state 255, which would be meaningless in the frame's one byte. */
    TEST_ASSERT_EQUAL_INT(CAMERA_SD_UNKNOWN,
        telemetry_sd_state_from_gopro(CAMERA_SD_RAW_UNKNOWN));
    TEST_ASSERT_EQUAL_INT(CAMERA_SD_UNKNOWN,
        telemetry_sd_state_from_gopro(0xFFu));
}

void test_sd_remap_undefined_values_are_unknown(void)
{
    /* 5, 6 and 7 are gaps in GoPro's enum, and everything above 8 is
     * unallocated. All must read as "no data", never as a real state. */
    const uint8_t undefined[] = { 5u, 6u, 7u, 9u, 10u, 0x20u, 0x7Fu, 0x80u, 0xFEu };
    for (unsigned i = 0; i < sizeof(undefined) / sizeof(undefined[0]); i++) {
        char msg[64];
        snprintf(msg, sizeof(msg), "raw=%u", (unsigned)undefined[i]);
        TEST_ASSERT_EQUAL_INT_MESSAGE(CAMERA_SD_UNKNOWN,
            telemetry_sd_state_from_gopro(undefined[i]), msg);
    }
}

void test_sd_remap_output_always_fits_one_byte(void)
{
    /* Exhaustive over the whole input domain — it is only 256 values, and
     * the frame gives this field exactly one byte. */
    for (unsigned raw = 0; raw <= 0xFFu; raw++) {
        camera_sd_state_t s = telemetry_sd_state_from_gopro((uint8_t)raw);
        TEST_ASSERT_TRUE_MESSAGE((int)s >= 0 && (int)s <= (int)CAMERA_SD_SWAPPED,
                                 "remap produced an out-of-range state");
    }
}

/* ---- Packing: every row of the plan's table (can-channel-states.md §3) --- */

void test_situations_table(void)
{
    camera_telemetry_t t;

    t = unknown_telemetry();
    expect("no camera in this slot",
           pack(&t, CAMERA_CAN_STATE_UNDEFINED), -1, -1, -1, -1, -1);
    expect("switched off or out of range",
           pack(&t, CAMERA_CAN_STATE_DISCONNECTED), -2, -1, -1, -1, -1);

    t = healthy_telemetry();
    expect("ready, 90 minutes left",
           pack(&t, CAMERA_CAN_STATE_IDLE), 1, 2, 64, 90, 1);

    t.batt_pct = 60u;
    t.rec_min_remaining = 85u;
    expect("recording, 85 minutes left",
           pack(&t, CAMERA_CAN_STATE_RECORDING), 2, 2, 60, 85, 1);

    t = healthy_telemetry();
    t.charging  = true;
    t.batt_bars = (uint8_t)CAMERA_BATT_BARS_UNKNOWN;
    t.batt_pct  = 55u;
    t.gps       = CAMERA_GPS_NO_LOCK;
    expect("ready, on charge indoors",
           pack(&t, CAMERA_CAN_STATE_IDLE), 1, 4, 55, 90, 0);

    t = healthy_telemetry();
    t.no_battery = true;
    t.batt_bars  = 0u;
    t.batt_pct   = 0u;
    expect("ready, external power, no battery",
           pack(&t, CAMERA_CAN_STATE_IDLE), 1, -2, -1, 90, 1);

    t = healthy_telemetry();
    t.batt_bars = 3u;
    t.batt_pct  = 95u;
    t.sd_state  = CAMERA_SD_REMOVED;
    t.rec_min_remaining = 0u;
    expect("ready, no card",
           pack(&t, CAMERA_CAN_STATE_IDLE), 1, 3, 95, -2, 1);

    t.sd_state = CAMERA_SD_FULL;
    expect("card full",
           pack(&t, CAMERA_CAN_STATE_IDLE), 1, 3, 95, 0, 1);

    t = healthy_telemetry();
    t.batt_pct = 40u;
    t.rec_min_remaining = 60u;
    t.overheating = true;
    t.overheat_latched = true;
    expect("recording and overheating",
           pack(&t, CAMERA_CAN_STATE_RECORDING), 2, 5, 40, 60, 1);

    t = unknown_telemetry();
    t.overheat_latched = true;
    expect("overheated and shut down",
           pack(&t, CAMERA_CAN_STATE_DISCONNECTED), -2, 5, -1, -1, -1);

    t = unknown_telemetry();
    t.charging = true;
    t.sd_state = CAMERA_SD_OK;
    t.rec_min_remaining = 90u;
    expect("Hero 4 on charge",
           pack(&t, CAMERA_CAN_STATE_IDLE), 1, 4, -1, 90, -1);

    t = unknown_telemetry();
    expect("Hero 2 or 3 recording, reports nothing else",
           pack(&t, CAMERA_CAN_STATE_RECORDING), 2, -1, -1, -1, -1);

    /* What can_manager asks for in the shutdown burst. */
    expect("controller shut down, camera assigned",
           pack(NULL, CAMERA_CAN_STATE_DISCONNECTED), -2, -1, -1, -1, -1);
    expect("controller shut down, empty slot",
           pack(NULL, CAMERA_CAN_STATE_UNDEFINED), -1, -1, -1, -1, -1);
}

void test_exact_wire_bytes(void)
{
    /* The one test that does not go through decode(): byte positions, order
     * and two's complement, spelled out. */
    camera_telemetry_t t = healthy_telemetry();
    t.rec_min_remaining = 300u;   /* 0x012C — distinct bytes, so a swap shows */

    uint8_t f[8];
    telemetry_pack_camera(&t, CAMERA_CAN_STATE_RECORDING, f);
    const uint8_t live[8] = { 0x02u, 0x02u, 64u, 0x2Cu, 0x01u, 0x01u, 0u, 0u };
    TEST_ASSERT_EQUAL_HEX8_ARRAY(live, f, 8);

    telemetry_pack_camera(NULL, CAMERA_CAN_STATE_DISCONNECTED, f);
    const uint8_t off[8] = { 0xFEu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0u, 0u };
    TEST_ASSERT_EQUAL_HEX8_ARRAY(off, f, 8);

    t.sd_state = CAMERA_SD_REMOVED;
    telemetry_pack_camera(&t, CAMERA_CAN_STATE_IDLE, f);
    TEST_ASSERT_EQUAL_HEX8(0xFEu, f[3]);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, f[4]);
}

void test_null_out_is_a_no_op(void)
{
    camera_telemetry_t t = healthy_telemetry();
    telemetry_pack_camera(&t, CAMERA_CAN_STATE_IDLE, NULL);
}

/* ---- Battery: one channel, one meaning ----------------------------------- */

void test_battery_priority(void)
{
    /* Everything at once, then peel the winners off one by one. */
    camera_telemetry_t t = healthy_telemetry();
    t.overheating = true;
    t.no_battery  = true;
    t.charging    = true;
    TEST_ASSERT_EQUAL_INT(5, pack(&t, CAMERA_CAN_STATE_IDLE).battery);

    t.overheating = false;
    TEST_ASSERT_EQUAL_INT(-2, pack(&t, CAMERA_CAN_STATE_IDLE).battery);

    t.no_battery = false;
    TEST_ASSERT_EQUAL_INT(4, pack(&t, CAMERA_CAN_STATE_IDLE).battery);

    t.charging = false;
    TEST_ASSERT_EQUAL_INT(2, pack(&t, CAMERA_CAN_STATE_IDLE).battery);
}

void test_battery_bars_pass_through(void)
{
    for (uint8_t bars = 0u; bars <= CAMERA_BATT_BARS_MAX; bars++) {
        camera_telemetry_t t = unknown_telemetry();
        t.batt_bars = bars;
        TEST_ASSERT_EQUAL_INT(bars, pack(&t, CAMERA_CAN_STATE_IDLE).battery);
    }
}

void test_silence_is_not_a_missing_battery(void)
{
    /* A camera that never says whether it has a battery is assumed to. */
    camera_telemetry_t t = unknown_telemetry();
    TEST_ASSERT_EQUAL_INT(-1, pack(&t, CAMERA_CAN_STATE_IDLE).battery);
}

void test_overheat_is_remembered_until_the_camera_is_heard_from(void)
{
    camera_telemetry_t t = healthy_telemetry();
    t.overheat_latched = true;

    /* Dropped off the bus: only the reason it stopped is reported. */
    expect("latched, disconnected",
           pack(&t, CAMERA_CAN_STATE_DISCONNECTED), -2, 5, -1, -1, -1);

    /* Back, but cam_core has not had a clean report yet. */
    TEST_ASSERT_EQUAL_INT(5, pack(&t, CAMERA_CAN_STATE_IDLE).battery);

    /* And once it has, the memory is cleared. */
    t.overheat_latched = false;
    TEST_ASSERT_EQUAL_INT(2, pack(&t, CAMERA_CAN_STATE_IDLE).battery);

    /* An empty slot has nothing to remember. */
    t.overheat_latched = true;
    expect("latched, empty slot",
           pack(&t, CAMERA_CAN_STATE_UNDEFINED), -1, -1, -1, -1, -1);
}

/* ---- BattPct ------------------------------------------------------------- */

void test_pct_full_range_passes_through(void)
{
    for (uint8_t pct = 0u; pct <= 100u; pct++) {
        camera_telemetry_t t = unknown_telemetry();
        t.batt_pct = pct;
        TEST_ASSERT_EQUAL_INT(pct, pack(&t, CAMERA_CAN_STATE_RECORDING).pct);
    }
}

void test_pct_never_leaves_its_range(void)
{
    /* 101-255 are not percentages.  Cast to signed, 200 would read -56. */
    for (unsigned raw = 101u; raw <= 0xFFu; raw++) {
        camera_telemetry_t t = unknown_telemetry();
        t.batt_pct = (uint8_t)raw;
        TEST_ASSERT_EQUAL_INT(-1, pack(&t, CAMERA_CAN_STATE_IDLE).pct);
    }
}

void test_pct_survives_charging_and_overheating(void)
{
    camera_telemetry_t t = healthy_telemetry();
    t.charging = true;
    TEST_ASSERT_EQUAL_INT(64, pack(&t, CAMERA_CAN_STATE_IDLE).pct);
    t.overheating = true;
    TEST_ASSERT_EQUAL_INT(64, pack(&t, CAMERA_CAN_STATE_IDLE).pct);
}

void test_pct_not_available_without_a_battery(void)
{
    /* Hero 7 and Hero 9 report 0% with the battery out. */
    camera_telemetry_t t = healthy_telemetry();
    t.no_battery = true;
    t.batt_pct   = 0u;
    TEST_ASSERT_EQUAL_INT(-1, pack(&t, CAMERA_CAN_STATE_IDLE).pct);

    /* Nor may the bars sneak a level back in. */
    t.batt_pct  = (uint8_t)CAMERA_BATT_PCT_UNKNOWN;
    t.batt_bars = 2u;
    TEST_ASSERT_EQUAL_INT(-1, pack(&t, CAMERA_CAN_STATE_IDLE).pct);
}

void test_pct_from_bars_mapping(void)
{
    /* Quantised in thirds, rounded, and 3 bars is exactly full. */
    TEST_ASSERT_EQUAL_UINT8(0u,   telemetry_pct_from_bars(0u));
    TEST_ASSERT_EQUAL_UINT8(33u,  telemetry_pct_from_bars(1u));
    TEST_ASSERT_EQUAL_UINT8(67u,  telemetry_pct_from_bars(2u));
    TEST_ASSERT_EQUAL_UINT8(100u, telemetry_pct_from_bars(CAMERA_BATT_BARS_MAX));
}

void test_pct_from_bars_rejects_non_levels(void)
{
    /* No level in, no percentage out.  A charging camera lands here. */
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_PCT_UNKNOWN,
                           telemetry_pct_from_bars((uint8_t)CAMERA_BATT_BARS_UNKNOWN));
    /* GoPro's 4 is "charging", not a fifth bar — never 133%. */
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_PCT_UNKNOWN, telemetry_pct_from_bars(4u));
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_PCT_UNKNOWN, telemetry_pct_from_bars(254u));
}

void test_pct_derived_only_when_camera_reports_none(void)
{
    /* A Hero 4 reports bars and no percentage. */
    camera_telemetry_t t = unknown_telemetry();
    t.batt_bars = 2u;
    TEST_ASSERT_EQUAL_INT(67, pack(&t, CAMERA_CAN_STATE_IDLE).pct);

    /* A camera with its own percentage keeps it, whatever the bars say. */
    t.batt_pct = 12u;
    TEST_ASSERT_EQUAL_INT(12, pack(&t, CAMERA_CAN_STATE_IDLE).pct);

    /* And a genuine 0% is not mistaken for "no reading" and overwritten. */
    t.batt_pct = 0u;
    TEST_ASSERT_EQUAL_INT(0, pack(&t, CAMERA_CAN_STATE_IDLE).pct);
}

/* ---- Time ---------------------------------------------------------------- */

void test_time_for_each_card_state(void)
{
    static const struct { camera_sd_state_t sd; int with_90_min; } rows[] = {
        { CAMERA_SD_UNKNOWN,      90 },   /* older cameras report no card state */
        { CAMERA_SD_OK,           90 },
        { CAMERA_SD_FULL,          0 },
        { CAMERA_SD_REMOVED,      -2 },
        { CAMERA_SD_FORMAT_ERROR, -2 },
        { CAMERA_SD_BUSY,         90 },   /* clears by itself: not an error */
        { CAMERA_SD_SWAPPED,      -2 },
    };
    for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        camera_telemetry_t t = healthy_telemetry();
        t.sd_state = rows[i].sd;
        char msg[32];
        snprintf(msg, sizeof(msg), "sd_state=%d", (int)rows[i].sd);
        TEST_ASSERT_EQUAL_INT_MESSAGE(rows[i].with_90_min,
            pack(&t, CAMERA_CAN_STATE_IDLE).time, msg);
    }
}

void test_missing_card_beats_zero_minutes(void)
{
    camera_telemetry_t t = healthy_telemetry();
    t.sd_state = CAMERA_SD_REMOVED;
    t.rec_min_remaining = 0u;
    TEST_ASSERT_EQUAL_INT(-2, pack(&t, CAMERA_CAN_STATE_IDLE).time);
}

void test_time_unknown_is_not_full(void)
{
    camera_telemetry_t t = healthy_telemetry();
    t.rec_min_remaining = (uint16_t)CAMERA_REC_MIN_UNKNOWN;
    TEST_ASSERT_EQUAL_INT(-1, pack(&t, CAMERA_CAN_STATE_IDLE).time);
    t.rec_min_remaining = 0u;
    TEST_ASSERT_EQUAL_INT(0, pack(&t, CAMERA_CAN_STATE_IDLE).time);
}

void test_time_is_never_negative_by_accident(void)
{
    camera_telemetry_t t = healthy_telemetry();
    t.rec_min_remaining = (uint16_t)CAMERA_REC_MIN_MAX;
    TEST_ASSERT_EQUAL_INT(32767, pack(&t, CAMERA_CAN_STATE_IDLE).time);

    /* The scaler never produces more, but the packer must not trust that. */
    t.rec_min_remaining = 0x8000u;
    TEST_ASSERT_EQUAL_INT(32767, pack(&t, CAMERA_CAN_STATE_IDLE).time);
    t.rec_min_remaining = 0xFFFEu;
    TEST_ASSERT_EQUAL_INT(32767, pack(&t, CAMERA_CAN_STATE_IDLE).time);
}

/* ---- GPS ----------------------------------------------------------------- */

void test_gps_has_three_distinct_values(void)
{
    camera_telemetry_t t = healthy_telemetry();
    t.gps = CAMERA_GPS_LOCKED;
    TEST_ASSERT_EQUAL_INT(1, pack(&t, CAMERA_CAN_STATE_IDLE).gps);
    t.gps = CAMERA_GPS_NO_LOCK;
    TEST_ASSERT_EQUAL_INT(0, pack(&t, CAMERA_CAN_STATE_IDLE).gps);
    t.gps = CAMERA_GPS_UNKNOWN;
    TEST_ASSERT_EQUAL_INT(-1, pack(&t, CAMERA_CAN_STATE_IDLE).gps);
}

/* ---- Connection gates every reading -------------------------------------- */

void test_leftover_readings_are_not_sent(void)
{
    camera_telemetry_t t = healthy_telemetry();
    t.charging = true;
    expect("leftovers, disconnected",
           pack(&t, CAMERA_CAN_STATE_DISCONNECTED), -2, -1, -1, -1, -1);
    expect("leftovers, empty slot",
           pack(&t, CAMERA_CAN_STATE_UNDEFINED), -1, -1, -1, -1, -1);

    /* A leftover live flag is not the remembered one. */
    t.overheating = true;
    TEST_ASSERT_EQUAL_INT(-1, pack(&t, CAMERA_CAN_STATE_DISCONNECTED).battery);
}

void test_status_is_never_zero(void)
{
    camera_telemetry_t t = healthy_telemetry();
    for (int s = CAMERA_CAN_STATE_UNDEFINED; s <= CAMERA_CAN_STATE_RECORDING; s++) {
        TEST_ASSERT_NOT_EQUAL_INT(0, pack(&t, (camera_can_state_t)s).status);
    }
}

/* ---- Shutter gate (camera-manager.md §13.3c) ----------------------------- */

void test_sd_gate_blocks_only_a_removed_card(void)
{
    TEST_ASSERT_TRUE(telemetry_sd_blocks_recording(CAMERA_SD_REMOVED));
}

void test_sd_gate_never_blocks_on_unknown(void)
{
    /* The load-bearing case.  UNKNOWN is what a Hero 4 over RC emulation, the
     * USB driver, and any slot whose first poll has not landed all report —
     * gating on it would silently break the shutter for them. */
    TEST_ASSERT_FALSE(telemetry_sd_blocks_recording(CAMERA_SD_UNKNOWN));
}

void test_sd_gate_passes_every_card_present_state(void)
{
    /* A card is in the slot in all of these.  Whether it can be written to is
     * the camera's call, not ours. */
    TEST_ASSERT_FALSE(telemetry_sd_blocks_recording(CAMERA_SD_OK));
    TEST_ASSERT_FALSE(telemetry_sd_blocks_recording(CAMERA_SD_FULL));
    TEST_ASSERT_FALSE(telemetry_sd_blocks_recording(CAMERA_SD_FORMAT_ERROR));
    TEST_ASSERT_FALSE(telemetry_sd_blocks_recording(CAMERA_SD_BUSY));
    TEST_ASSERT_FALSE(telemetry_sd_blocks_recording(CAMERA_SD_SWAPPED));
}

void test_sd_gate_follows_the_gopro_remap(void)
{
    /* End to end from the wire: GoPro's raw 2 is the one value that must stop
     * a shutter command, and its -1 (0xFF) must not. */
    TEST_ASSERT_TRUE(telemetry_sd_blocks_recording(
        telemetry_sd_state_from_gopro(CAMERA_SD_RAW_REMOVED)));
    TEST_ASSERT_FALSE(telemetry_sd_blocks_recording(
        telemetry_sd_state_from_gopro(CAMERA_SD_RAW_UNKNOWN)));
    TEST_ASSERT_FALSE(telemetry_sd_blocks_recording(
        telemetry_sd_state_from_gopro(CAMERA_SD_RAW_OK)));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_minutes_truncates_and_never_overstates);
    RUN_TEST(test_minutes_clamps_to_max_not_unknown);
    RUN_TEST(test_sd_remap_defined_values);
    RUN_TEST(test_sd_remap_raw_ok_is_not_unknown);
    RUN_TEST(test_sd_remap_minus_one_is_unknown);
    RUN_TEST(test_sd_remap_undefined_values_are_unknown);
    RUN_TEST(test_sd_remap_output_always_fits_one_byte);
    RUN_TEST(test_situations_table);
    RUN_TEST(test_exact_wire_bytes);
    RUN_TEST(test_null_out_is_a_no_op);
    RUN_TEST(test_battery_priority);
    RUN_TEST(test_battery_bars_pass_through);
    RUN_TEST(test_silence_is_not_a_missing_battery);
    RUN_TEST(test_overheat_is_remembered_until_the_camera_is_heard_from);
    RUN_TEST(test_pct_full_range_passes_through);
    RUN_TEST(test_pct_never_leaves_its_range);
    RUN_TEST(test_pct_survives_charging_and_overheating);
    RUN_TEST(test_pct_not_available_without_a_battery);
    RUN_TEST(test_pct_from_bars_mapping);
    RUN_TEST(test_pct_from_bars_rejects_non_levels);
    RUN_TEST(test_pct_derived_only_when_camera_reports_none);
    RUN_TEST(test_time_for_each_card_state);
    RUN_TEST(test_missing_card_beats_zero_minutes);
    RUN_TEST(test_time_unknown_is_not_full);
    RUN_TEST(test_time_is_never_negative_by_accident);
    RUN_TEST(test_gps_has_three_distinct_values);
    RUN_TEST(test_leftover_readings_are_not_sent);
    RUN_TEST(test_status_is_never_zero);
    RUN_TEST(test_sd_gate_blocks_only_a_removed_card);
    RUN_TEST(test_sd_gate_never_blocks_on_unknown);
    RUN_TEST(test_sd_gate_passes_every_card_present_state);
    RUN_TEST(test_sd_gate_follows_the_gopro_remap);
    return UNITY_END();
}
