/*
 * Host-side unit tests for telemetry_minutes_from_seconds() and
 * telemetry_pack_camera() (docs/design/camera-telemetry.md §6.3, §11.1).
 *
 * The two behaviours worth protecting here are easy to break silently:
 *
 *  1. "Unknown" must never be confused with zero.  A disconnected camera
 *     reports 0xFF / 0xFFFF; a camera genuinely at 0% or with under a
 *     minute left reports 0x00 / 0x0000.  Collapsing those would put
 *     "0% battery, 0 minutes left" on the bus for every absent camera.
 *
 *  2. The overheat latch must pack even when every live field is unknown.
 *     That is the disconnected-after-overheat case (§5.3) — the single
 *     sample that explains why a camera stopped recording.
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
    return t;
}

static uint16_t minutes_le(const uint8_t out[8])
{
    return (uint16_t)((uint16_t)out[4] | ((uint16_t)out[5] << 8));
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

/* ---- Packing: the all-unknown frame -------------------------------------- */

void test_all_unknown_packs_sentinels(void)
{
    camera_telemetry_t t = unknown_telemetry();
    uint8_t out[8];
    memset(out, 0xAA, sizeof(out));

    telemetry_pack_camera(&t, CAMERA_CAN_STATE_DISCONNECTED, out);

    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_PCT_UNKNOWN, out[0]);
    TEST_ASSERT_EQUAL_HEX8(0x00u, out[1]);
    TEST_ASSERT_EQUAL_HEX8((uint8_t)CAMERA_SD_UNKNOWN, out[2]);
    TEST_ASSERT_EQUAL_HEX8((uint8_t)CAMERA_CAN_STATE_DISCONNECTED, out[3]);
    TEST_ASSERT_EQUAL_HEX16(CAMERA_REC_MIN_UNKNOWN, minutes_le(out));
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_BARS_UNKNOWN, out[6]);
    TEST_ASSERT_EQUAL_HEX8(0x00u, out[7]);
}

void test_null_telemetry_still_yields_wellformed_frame(void)
{
    uint8_t out[8];
    memset(out, 0xAA, sizeof(out));

    telemetry_pack_camera(NULL, CAMERA_CAN_STATE_UNDEFINED, out);

    /* No stack garbage reaches the bus, and rec_state still lands. */
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_PCT_UNKNOWN, out[0]);
    TEST_ASSERT_EQUAL_HEX8(0x00u, out[1]);
    TEST_ASSERT_EQUAL_HEX8((uint8_t)CAMERA_SD_UNKNOWN, out[2]);
    TEST_ASSERT_EQUAL_HEX8((uint8_t)CAMERA_CAN_STATE_UNDEFINED, out[3]);
    TEST_ASSERT_EQUAL_HEX16(CAMERA_REC_MIN_UNKNOWN, minutes_le(out));
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_BARS_UNKNOWN, out[6]);
}

/*
 * The exact payload the post-shutdown all-off burst puts on the wire
 * (docs/design/shutdown.md §6.3).  can_manager builds it with precisely this
 * call, so pin every byte: a last-value observer holds this frame as its final
 * reading for the rest of the session.
 */
void test_all_off_burst_payload(void)
{
    uint8_t out[8];
    memset(out, 0xAA, sizeof(out));

    telemetry_pack_camera(NULL, CAMERA_CAN_STATE_DISCONNECTED, out);

    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_PCT_UNKNOWN, out[0]);
    TEST_ASSERT_EQUAL_HEX8(0x00u, out[1]);                    /* no flags set */
    TEST_ASSERT_EQUAL_HEX8((uint8_t)CAMERA_SD_UNKNOWN, out[2]);
    TEST_ASSERT_EQUAL_HEX8((uint8_t)CAMERA_CAN_STATE_DISCONNECTED, out[3]);
    TEST_ASSERT_EQUAL_HEX16(CAMERA_REC_MIN_UNKNOWN, minutes_le(out));
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_BARS_UNKNOWN, out[6]);
    TEST_ASSERT_EQUAL_HEX8(0x00u, out[7]);
}

/* ---- The contract that matters: unknown is not zero ---------------------- */

void test_zero_is_distinct_from_unknown(void)
{
    camera_telemetry_t flat = unknown_telemetry();
    flat.batt_pct          = 0u;    /* genuinely flat battery */
    flat.sd_state          = CAMERA_SD_OK;
    flat.rec_min_remaining = 0u;    /* genuinely under a minute left */

    uint8_t flat_out[8];
    telemetry_pack_camera(&flat, CAMERA_CAN_STATE_IDLE, flat_out);

    camera_telemetry_t absent = unknown_telemetry();
    uint8_t absent_out[8];
    telemetry_pack_camera(&absent, CAMERA_CAN_STATE_IDLE, absent_out);

    /* A flat battery and an absent reading must look different on the wire. */
    TEST_ASSERT_EQUAL_HEX8(0x00u, flat_out[0]);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, absent_out[0]);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, minutes_le(flat_out));
    TEST_ASSERT_EQUAL_HEX16(0xFFFFu, minutes_le(absent_out));
}

void test_battery_full_range_passes_through(void)
{
    const uint8_t pcts[] = { 0u, 1u, 50u, 99u, 100u };
    for (unsigned i = 0; i < sizeof(pcts) / sizeof(pcts[0]); i++) {
        camera_telemetry_t t = unknown_telemetry();
        t.batt_pct = pcts[i];

        uint8_t out[8];
        telemetry_pack_camera(&t, CAMERA_CAN_STATE_RECORDING, out);

        char msg[64];
        snprintf(msg, sizeof(msg), "batt_pct=%u", (unsigned)pcts[i]);
        TEST_ASSERT_EQUAL_HEX8_MESSAGE(pcts[i], out[0], msg);
    }
}

/* ---- Flag bit positions -------------------------------------------------- */

void test_each_flag_bit_in_isolation(void)
{
    camera_telemetry_t t;
    uint8_t out[8];

    t = unknown_telemetry();
    t.charging = true;
    telemetry_pack_camera(&t, CAMERA_CAN_STATE_IDLE, out);
    TEST_ASSERT_EQUAL_HEX8(CAMERA_TELE_FLAG_CHARGING, out[1]);

    t = unknown_telemetry();
    t.overheating = true;
    telemetry_pack_camera(&t, CAMERA_CAN_STATE_IDLE, out);
    TEST_ASSERT_EQUAL_HEX8(CAMERA_TELE_FLAG_OVERHEATING, out[1]);

    t = unknown_telemetry();
    t.cold = true;
    telemetry_pack_camera(&t, CAMERA_CAN_STATE_IDLE, out);
    TEST_ASSERT_EQUAL_HEX8(CAMERA_TELE_FLAG_COLD, out[1]);

    t = unknown_telemetry();
    t.overheat_latched = true;
    telemetry_pack_camera(&t, CAMERA_CAN_STATE_IDLE, out);
    TEST_ASSERT_EQUAL_HEX8(CAMERA_TELE_FLAG_OVERHEAT_LATCHED, out[1]);
}

void test_flag_bits_are_distinct(void)
{
    /* Four single-bit masks, no overlap, all inside the low nibble so bits
     * 4-7 stay available for the deferred temperature flags (§13). */
    TEST_ASSERT_EQUAL_HEX8(0x0Fu, (uint8_t)(CAMERA_TELE_FLAG_CHARGING
                                          | CAMERA_TELE_FLAG_OVERHEATING
                                          | CAMERA_TELE_FLAG_COLD
                                          | CAMERA_TELE_FLAG_OVERHEAT_LATCHED));
}

void test_overheating_live_and_latched_together(void)
{
    /* The normal steady state while a camera is actually cooking. */
    camera_telemetry_t t = unknown_telemetry();
    t.overheating      = true;
    t.overheat_latched = true;

    uint8_t out[8];
    telemetry_pack_camera(&t, CAMERA_CAN_STATE_RECORDING, out);

    TEST_ASSERT_EQUAL_HEX8(
        (uint8_t)(CAMERA_TELE_FLAG_OVERHEATING | CAMERA_TELE_FLAG_OVERHEAT_LATCHED),
        out[1]);
}

void test_latched_survives_all_fields_unknown(void)
{
    /*
     * §5.3, and the reason the latch exists at all: the camera overheated,
     * stopped recording, powered off and dropped its BLE link.  Every live
     * field is unknown, the slot reads DISCONNECTED — and the latch must
     * still be set, because this is the sample that explains the stop.
     */
    camera_telemetry_t t = unknown_telemetry();
    t.overheat_latched = true;   /* held through the disconnect */

    uint8_t out[8];
    telemetry_pack_camera(&t, CAMERA_CAN_STATE_DISCONNECTED, out);

    TEST_ASSERT_EQUAL_HEX8(CAMERA_TELE_FLAG_OVERHEAT_LATCHED, out[1]);
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_PCT_UNKNOWN, out[0]);
    TEST_ASSERT_EQUAL_HEX8((uint8_t)CAMERA_CAN_STATE_DISCONNECTED, out[3]);
    TEST_ASSERT_EQUAL_HEX16(CAMERA_REC_MIN_UNKNOWN, minutes_le(out));

    /* The live overheating bit is correctly clear — we are not claiming a
     * powered-off camera is currently hot, only that it was. */
    TEST_ASSERT_EQUAL_HEX8(0u, (uint8_t)(out[1] & CAMERA_TELE_FLAG_OVERHEATING));
}

/* ---- Remaining fields ---------------------------------------------------- */

void test_minutes_little_endian_byte_order(void)
{
    camera_telemetry_t t = unknown_telemetry();
    t.rec_min_remaining = 300u;   /* 0x012C — distinct bytes, so a swap shows */

    uint8_t out[8];
    telemetry_pack_camera(&t, CAMERA_CAN_STATE_RECORDING, out);

    TEST_ASSERT_EQUAL_HEX8(0x2Cu, out[4]);   /* low byte first */
    TEST_ASSERT_EQUAL_HEX8(0x01u, out[5]);
    TEST_ASSERT_EQUAL_HEX16(300u, minutes_le(out));
}

void test_sd_state_round_trips(void)
{
    const camera_sd_state_t states[] = {
        CAMERA_SD_UNKNOWN, CAMERA_SD_OK, CAMERA_SD_FULL, CAMERA_SD_REMOVED,
        CAMERA_SD_FORMAT_ERROR, CAMERA_SD_BUSY, CAMERA_SD_SWAPPED };

    for (unsigned i = 0; i < sizeof(states) / sizeof(states[0]); i++) {
        camera_telemetry_t t = unknown_telemetry();
        t.sd_state = states[i];

        uint8_t out[8];
        telemetry_pack_camera(&t, CAMERA_CAN_STATE_IDLE, out);

        char msg[64];
        snprintf(msg, sizeof(msg), "sd_state=%d", (int)states[i]);
        TEST_ASSERT_EQUAL_HEX8_MESSAGE((uint8_t)states[i], out[2], msg);
        /* One byte, not a nibble — the high nibble must stay clear. */
        TEST_ASSERT_EQUAL_HEX8_MESSAGE(0u, (uint8_t)(out[2] & 0xF0u), msg);
    }
}

void test_recording_state_round_trips(void)
{
    const camera_can_state_t states[] = {
        CAMERA_CAN_STATE_UNDEFINED, CAMERA_CAN_STATE_DISCONNECTED,
        CAMERA_CAN_STATE_IDLE, CAMERA_CAN_STATE_RECORDING };

    for (unsigned i = 0; i < sizeof(states) / sizeof(states[0]); i++) {
        camera_telemetry_t t = unknown_telemetry();
        uint8_t out[8];
        telemetry_pack_camera(&t, states[i], out);

        char msg[64];
        snprintf(msg, sizeof(msg), "rec_state=%d", (int)states[i]);
        TEST_ASSERT_EQUAL_HEX8_MESSAGE((uint8_t)states[i], out[3], msg);
    }
}

void test_reserved_byte_always_zero(void)
{
    /* Every field set, to prove byte 7 is never collateral. */
    camera_telemetry_t t;
    t.batt_pct          = 77u;
    t.batt_bars         = 2u;
    t.charging          = true;
    t.overheating       = true;
    t.cold              = true;
    t.overheat_latched  = true;
    t.sd_state          = CAMERA_SD_SWAPPED;
    t.rec_min_remaining = 0xBEEFu;

    uint8_t out[8];
    memset(out, 0xAA, sizeof(out));
    telemetry_pack_camera(&t, CAMERA_CAN_STATE_RECORDING, out);

    TEST_ASSERT_EQUAL_HEX8(0x00u, out[7]);
    /* Flag byte uses only the low nibble. */
    TEST_ASSERT_EQUAL_HEX8(0x00u, (uint8_t)(out[1] & 0xF0u));
}

/* ---- Byte 6: battery bars ------------------------------------------------ */

void test_bars_full_range_passes_through(void)
{
    for (uint8_t bars = 0u; bars <= CAMERA_BATT_BARS_MAX; bars++) {
        camera_telemetry_t t = unknown_telemetry();
        t.batt_bars = bars;

        uint8_t out[8];
        memset(out, 0xAA, sizeof(out));
        telemetry_pack_camera(&t, CAMERA_CAN_STATE_IDLE, out);

        TEST_ASSERT_EQUAL_HEX8(bars, out[6]);
        /* A Hero4 reports bars and no percentage at all, so byte 0 carries
         * the percentage derived from them while byte 6 keeps the camera's
         * own reading untouched. */
        TEST_ASSERT_EQUAL_HEX8(telemetry_pct_from_bars(bars), out[0]);
    }
}

void test_bars_zero_is_distinct_from_unknown(void)
{
    /* The same contract byte 0 has: an empty battery and an absent reading
     * must never look alike on the wire. */
    camera_telemetry_t empty = unknown_telemetry();
    empty.batt_bars = 0u;
    uint8_t empty_out[8];
    telemetry_pack_camera(&empty, CAMERA_CAN_STATE_IDLE, empty_out);

    camera_telemetry_t absent = unknown_telemetry();
    uint8_t absent_out[8];
    telemetry_pack_camera(&absent, CAMERA_CAN_STATE_IDLE, absent_out);

    TEST_ASSERT_EQUAL_HEX8(0x00u, empty_out[6]);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, absent_out[6]);
}

void test_bars_unknown_while_charging(void)
{
    /*
     * Not a packer rule but the contract the packer has to carry: status 2
     * reports charging INSTEAD of a level, so a charging camera has no bar
     * count and byte 6 must read the sentinel while the charging bit is set.
     * Asserted here because this is the one place the two land in one frame.
     */
    camera_telemetry_t t = unknown_telemetry();
    t.charging  = true;
    t.batt_bars = (uint8_t)CAMERA_BATT_BARS_UNKNOWN;

    uint8_t out[8];
    telemetry_pack_camera(&t, CAMERA_CAN_STATE_RECORDING, out);

    TEST_ASSERT_EQUAL_HEX8(CAMERA_TELE_FLAG_CHARGING,
                           (uint8_t)(out[1] & CAMERA_TELE_FLAG_CHARGING));
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_BARS_UNKNOWN, out[6]);
    /* Byte 0 derives nothing from a level that does not exist, but it does
     * say "charging" rather than "no data" — see the byte 0 tests below. */
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_PCT_CHARGING, out[0]);
}

void test_bars_and_pct_coexist(void)
{
    /* Hero5 and newer report both; neither must overwrite the other. */
    camera_telemetry_t t = unknown_telemetry();
    t.batt_pct  = 84u;
    t.batt_bars = 3u;

    uint8_t out[8];
    telemetry_pack_camera(&t, CAMERA_CAN_STATE_IDLE, out);

    TEST_ASSERT_EQUAL_HEX8(84u, out[0]);
    TEST_ASSERT_EQUAL_HEX8(3u,  out[6]);
}

/* ---- Byte 0 derived from bars -------------------------------------------- */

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
    /* No level in, no percentage out.  A charging camera lands here (§4.4). */
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_PCT_UNKNOWN,
                           telemetry_pct_from_bars((uint8_t)CAMERA_BATT_BARS_UNKNOWN));
    /* GoPro's 4 is "charging", not a fifth bar — never 133%. */
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_PCT_UNKNOWN, telemetry_pct_from_bars(4u));
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_PCT_UNKNOWN, telemetry_pct_from_bars(254u));
}

void test_pct_derived_only_when_camera_reports_none(void)
{
    /* A camera with its own percentage keeps it, whatever the bars say. */
    camera_telemetry_t t = unknown_telemetry();
    t.batt_pct  = 12u;
    t.batt_bars = CAMERA_BATT_BARS_MAX;

    uint8_t out[8];
    telemetry_pack_camera(&t, CAMERA_CAN_STATE_IDLE, out);
    TEST_ASSERT_EQUAL_HEX8(12u, out[0]);
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_BARS_MAX, out[6]);

    /* And a genuine 0% is not mistaken for "no reading" and overwritten. */
    t.batt_pct = 0u;
    telemetry_pack_camera(&t, CAMERA_CAN_STATE_IDLE, out);
    TEST_ASSERT_EQUAL_HEX8(0x00u, out[0]);
}

/* ---- Byte 0: charging, on a camera with no percentage -------------------- */

void test_charging_without_percentage_reads_101(void)
{
    /* A plugged-in Hero 4: status 2 reports charging INSTEAD of a level, so
     * there is no percentage and no bar count to derive one from.  Byte 0
     * says "charging" instead of "no data". */
    camera_telemetry_t t = unknown_telemetry();
    t.charging = true;

    uint8_t out[8];
    telemetry_pack_camera(&t, CAMERA_CAN_STATE_RECORDING, out);

    TEST_ASSERT_EQUAL_UINT8(101u, out[0]);
    TEST_ASSERT_EQUAL_UINT8(CAMERA_BATT_PCT_CHARGING, out[0]);
    /* Outside the camera's own range, so it can never be a real reading. */
    TEST_ASSERT_TRUE(CAMERA_BATT_PCT_CHARGING > 100u);
    TEST_ASSERT_TRUE(CAMERA_BATT_PCT_CHARGING != CAMERA_BATT_PCT_UNKNOWN);
    /* The flag byte still carries charging too — 101 is a convenience for a
     * consumer watching one channel, not a replacement for bit 0. */
    TEST_ASSERT_EQUAL_HEX8(CAMERA_TELE_FLAG_CHARGING,
                           (uint8_t)(out[1] & CAMERA_TELE_FLAG_CHARGING));
}

void test_charging_does_not_override_a_real_percentage(void)
{
    /* Hero 5 and newer report a percentage that charging does not affect, and
     * it is the better reading — 101 must not displace it. */
    camera_telemetry_t t = unknown_telemetry();
    t.charging = true;
    t.batt_pct = 42u;

    uint8_t out[8];
    telemetry_pack_camera(&t, CAMERA_CAN_STATE_IDLE, out);

    TEST_ASSERT_EQUAL_HEX8(42u, out[0]);

    /* Including a camera sitting at a genuine 0% on the charger. */
    t.batt_pct = 0u;
    telemetry_pack_camera(&t, CAMERA_CAN_STATE_IDLE, out);
    TEST_ASSERT_EQUAL_HEX8(0x00u, out[0]);
}

void test_charging_does_not_override_a_derived_level(void)
{
    /* Status 2 cannot report both, so this should not arise from a camera —
     * but if a level is present it is the more informative value, and the
     * order the packer applies them in is worth pinning down. */
    camera_telemetry_t t = unknown_telemetry();
    t.charging  = true;
    t.batt_bars = 2u;

    uint8_t out[8];
    telemetry_pack_camera(&t, CAMERA_CAN_STATE_IDLE, out);

    TEST_ASSERT_EQUAL_HEX8(telemetry_pct_from_bars(2u), out[0]);
}

void test_unreachable_camera_is_not_charging(void)
{
    /* The distinction 101 has to preserve: a camera that is not there reports
     * nothing at all, and must not look like one that is plugged in. */
    camera_telemetry_t absent = unknown_telemetry();
    uint8_t out[8];
    telemetry_pack_camera(&absent, CAMERA_CAN_STATE_DISCONNECTED, out);
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_PCT_UNKNOWN, out[0]);

    /* And the all-off / NULL frame likewise. */
    telemetry_pack_camera(NULL, CAMERA_CAN_STATE_DISCONNECTED, out);
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_PCT_UNKNOWN, out[0]);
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
    RUN_TEST(test_all_unknown_packs_sentinels);
    RUN_TEST(test_null_telemetry_still_yields_wellformed_frame);
    RUN_TEST(test_all_off_burst_payload);
    RUN_TEST(test_zero_is_distinct_from_unknown);
    RUN_TEST(test_battery_full_range_passes_through);
    RUN_TEST(test_each_flag_bit_in_isolation);
    RUN_TEST(test_flag_bits_are_distinct);
    RUN_TEST(test_overheating_live_and_latched_together);
    RUN_TEST(test_latched_survives_all_fields_unknown);
    RUN_TEST(test_minutes_little_endian_byte_order);
    RUN_TEST(test_sd_state_round_trips);
    RUN_TEST(test_recording_state_round_trips);
    RUN_TEST(test_reserved_byte_always_zero);
    RUN_TEST(test_bars_full_range_passes_through);
    RUN_TEST(test_bars_zero_is_distinct_from_unknown);
    RUN_TEST(test_bars_unknown_while_charging);
    RUN_TEST(test_bars_and_pct_coexist);
    RUN_TEST(test_pct_from_bars_mapping);
    RUN_TEST(test_pct_from_bars_rejects_non_levels);
    RUN_TEST(test_pct_derived_only_when_camera_reports_none);
    RUN_TEST(test_charging_without_percentage_reads_101);
    RUN_TEST(test_charging_does_not_override_a_real_percentage);
    RUN_TEST(test_charging_does_not_override_a_derived_level);
    RUN_TEST(test_unreachable_camera_is_not_charging);
    RUN_TEST(test_sd_gate_blocks_only_a_removed_card);
    RUN_TEST(test_sd_gate_never_blocks_on_unknown);
    RUN_TEST(test_sd_gate_passes_every_card_present_state);
    RUN_TEST(test_sd_gate_follows_the_gopro_remap);
    return UNITY_END();
}
