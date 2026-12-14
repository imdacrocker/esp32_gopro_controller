/*
 * test_gpcontrol_status_parse.c — Host tests for the legacy GoPro
 * `/gp/gpControl/status` JSON-to-telemetry mapping.
 *
 * The fixtures below are the shapes real cameras return, reduced to the keys
 * the parser reads plus enough neighbours to prove it is not position-
 * dependent.  Two generations matter and differ:
 *
 *   - Hero4 reports status 2 (0-3 bars, 4 = charging) and NO status 70, so
 *     bars are the only battery level there is.
 *   - Hero5 reports both, plus status 6 as a documented `system_hot`.
 *
 * Everything the parser must never do is asserted as explicitly as what it
 * must: an absent key must never read as zero, and a failed parse must leave
 * the all-unknown encoding rather than a stale or half-filled struct.
 */

#include <stdio.h>
#include <string.h>
#include "unity.h"
#include "gpcontrol_status.h"

void setUp(void) {}
void tearDown(void) {}

/* ---- Fixtures ------------------------------------------------------------ */

/*
 * Hero4 Black, trimmed from a capture.  Note status 1 = 1 (battery present),
 * 2 = 2 (halfway), no 70 at all, 33 = 0 (card inserted), 35 = 7523 seconds
 * and 54 = kB free, which the parser must ignore in favour of 35.
 */
static const char *k_hero4 =
    "{\"status\":{"
      "\"1\":1,\"2\":2,\"3\":0,\"4\":0,\"6\":0,\"8\":0,\"13\":0,"
      "\"31\":1,\"32\":0,\"33\":0,\"34\":4778,\"35\":7523,"
      "\"37\":114,\"38\":5298,\"43\":0,\"44\":0,\"54\":31798784"
    "},\"settings\":{\"2\":9,\"3\":8,\"4\":0,\"68\":0}}";

/* Hero5 Black: the Hero4 keys plus 70 (percentage) and a meaningful 6. */
static const char *k_hero5 =
    "{\"status\":{"
      "\"1\":1,\"2\":3,\"6\":0,\"8\":0,\"33\":0,\"34\":4155,"
      "\"35\":6542,\"54\":27655117,\"70\":84,\"71\":12,\"72\":16"
    "},\"settings\":{\"2\":9,\"3\":8}}";

/* ---- Hero4: bars, no percentage ------------------------------------------ */

void test_hero4_maps_every_field(void)
{
    camera_telemetry_t t;
    uint8_t            seen = 0u;

    TEST_ASSERT_EQUAL(GPCONTROL_PARSE_OK,
                      gpcontrol_status_parse(k_hero4, &t, &seen));

    /* Bars carry the level; the percentage stays unknown because the camera
     * does not have the field.  This is the whole reason bars exist. */
    TEST_ASSERT_EQUAL_HEX8(2u, t.batt_bars);
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_PCT_UNKNOWN, t.batt_pct);
    TEST_ASSERT_FALSE(t.charging);

    TEST_ASSERT_EQUAL(CAMERA_SD_OK, t.sd_state);
    TEST_ASSERT_EQUAL_UINT16(7523u / 60u, t.rec_min_remaining);  /* 125 min */
    TEST_ASSERT_FALSE(t.overheating);

    /* No `cold` on this surface, ever. */
    TEST_ASSERT_FALSE(t.cold);
    /* cam_core owns the latch; the parser must not touch it. */
    TEST_ASSERT_FALSE(t.overheat_latched);

    /* The seen mask reports the real surface: everything but a percentage. */
    TEST_ASSERT_EQUAL_HEX8(GPCONTROL_SEEN_BATT_PRESENT |
                           GPCONTROL_SEEN_BATT_BARS    |
                           GPCONTROL_SEEN_SYSTEM_HOT   |
                           GPCONTROL_SEEN_SD           |
                           GPCONTROL_SEEN_REMAINING, seen);
    TEST_ASSERT_EQUAL_HEX8(0u, (uint8_t)(seen & GPCONTROL_SEEN_BATT_PCT));
}

void test_bars_levels_round_trip(void)
{
    for (unsigned bars = 0u; bars <= GPCONTROL_BATTERY_BARS_MAX; bars++) {
        char json[96];
        snprintf(json, sizeof(json), "{\"status\":{\"1\":1,\"2\":%u}}", bars);

        camera_telemetry_t t;
        TEST_ASSERT_EQUAL(GPCONTROL_PARSE_OK,
                          gpcontrol_status_parse(json, &t, NULL));
        TEST_ASSERT_EQUAL_HEX8((uint8_t)bars, t.batt_bars);
        TEST_ASSERT_FALSE(t.charging);
    }
}

void test_charging_reports_no_bar_level(void)
{
    /*
     * The trap this field is built around: status 2 == 4 means charging
     * INSTEAD of a level.  Reporting bar 4, or silently clamping it to 3,
     * would both invent a reading the camera never gave.
     */
    camera_telemetry_t t;
    TEST_ASSERT_EQUAL(GPCONTROL_PARSE_OK,
                      gpcontrol_status_parse("{\"status\":{\"1\":1,\"2\":4}}",
                                             &t, NULL));
    TEST_ASSERT_TRUE(t.charging);
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_BARS_UNKNOWN, t.batt_bars);
}

void test_bars_above_charging_sentinel_is_unknown(void)
{
    /* 5 is not a value this field defines — report no data, not bar 5. */
    camera_telemetry_t t;
    TEST_ASSERT_EQUAL(GPCONTROL_PARSE_OK,
                      gpcontrol_status_parse("{\"status\":{\"1\":1,\"2\":5}}",
                                             &t, NULL));
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_BARS_UNKNOWN, t.batt_bars);
    TEST_ASSERT_FALSE(t.charging);
}

void test_absent_battery_suppresses_both_levels(void)
{
    /* Status 1 == 0: whatever sits in 2 and 70 alongside it is meaningless. */
    camera_telemetry_t t;
    TEST_ASSERT_EQUAL(GPCONTROL_PARSE_OK,
                      gpcontrol_status_parse(
                          "{\"status\":{\"1\":0,\"2\":3,\"70\":88}}",
                          &t, NULL));
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_BARS_UNKNOWN, t.batt_bars);
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_PCT_UNKNOWN,  t.batt_pct);
}

/* ---- Hero5: the same parser, one generation richer ----------------------- */

void test_hero5_adds_percentage_without_losing_bars(void)
{
    camera_telemetry_t t;
    uint8_t            seen = 0u;

    TEST_ASSERT_EQUAL(GPCONTROL_PARSE_OK,
                      gpcontrol_status_parse(k_hero5, &t, &seen));

    TEST_ASSERT_EQUAL_HEX8(84u, t.batt_pct);
    TEST_ASSERT_EQUAL_HEX8(3u,  t.batt_bars);
    TEST_ASSERT_EQUAL(CAMERA_SD_OK, t.sd_state);
    TEST_ASSERT_EQUAL_UINT16(6542u / 60u, t.rec_min_remaining);
    TEST_ASSERT_EQUAL_HEX8(GPCONTROL_SEEN_BATT_PCT,
                           (uint8_t)(seen & GPCONTROL_SEEN_BATT_PCT));
}

void test_percentage_out_of_range_is_unknown_not_clamped(void)
{
    /* Clamping to 100 would claim a full battery on exactly the reading we
     * cannot interpret.  Same rule the BLE parser follows. */
    camera_telemetry_t t;
    TEST_ASSERT_EQUAL(GPCONTROL_PARSE_OK,
                      gpcontrol_status_parse(
                          "{\"status\":{\"1\":1,\"70\":200}}", &t, NULL));
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_PCT_UNKNOWN, t.batt_pct);
}

/* ---- Thermal ------------------------------------------------------------- */

void test_system_hot_sets_overheating(void)
{
    camera_telemetry_t t;
    TEST_ASSERT_EQUAL(GPCONTROL_PARSE_OK,
                      gpcontrol_status_parse("{\"status\":{\"6\":1}}",
                                             &t, NULL));
    TEST_ASSERT_TRUE(t.overheating);
    /* Still never the latch — that outlives any one camera. */
    TEST_ASSERT_FALSE(t.overheat_latched);
}

/* ---- SD card ------------------------------------------------------------- */

void test_sd_states_map_through_the_shared_lookup(void)
{
    /* The Hero4 doc describes 0 as "inserted" and 2 as "no card", which is
     * the same raw encoding the BLE and USB generations use — hence one
     * lookup rather than a per-transport table. */
    const struct { int raw; camera_sd_state_t want; } cases[] = {
        {  0, CAMERA_SD_OK           },
        {  1, CAMERA_SD_FULL         },
        {  2, CAMERA_SD_REMOVED      },
        {  3, CAMERA_SD_FORMAT_ERROR },
        {  4, CAMERA_SD_BUSY         },
        {  8, CAMERA_SD_SWAPPED      },
        {  6, CAMERA_SD_UNKNOWN      },  /* undefined by GoPro */
        { -1, CAMERA_SD_UNKNOWN      },  /* the camera's own "don't know" */
    };

    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char json[64];
        snprintf(json, sizeof(json), "{\"status\":{\"33\":%d}}", cases[i].raw);

        camera_telemetry_t t;
        TEST_ASSERT_EQUAL(GPCONTROL_PARSE_OK,
                          gpcontrol_status_parse(json, &t, NULL));
        TEST_ASSERT_EQUAL(cases[i].want, t.sd_state);
    }
}

/* ---- Remaining time ------------------------------------------------------ */

void test_remaining_seconds_truncate_to_minutes(void)
{
    const struct { unsigned secs; uint16_t mins; } cases[] = {
        {    0u,    0u },   /* genuinely under a minute — NOT unknown */
        {   59u,    0u },
        {   60u,    1u },
        { 7523u,  125u },
    };

    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char json[64];
        snprintf(json, sizeof(json), "{\"status\":{\"35\":%u}}", cases[i].secs);

        camera_telemetry_t t;
        TEST_ASSERT_EQUAL(GPCONTROL_PARSE_OK,
                          gpcontrol_status_parse(json, &t, NULL));
        TEST_ASSERT_EQUAL_UINT16(cases[i].mins, t.rec_min_remaining);
    }
}

void test_negative_remaining_is_unknown(void)
{
    camera_telemetry_t t;
    TEST_ASSERT_EQUAL(GPCONTROL_PARSE_OK,
                      gpcontrol_status_parse("{\"status\":{\"35\":-1}}",
                                             &t, NULL));
    TEST_ASSERT_EQUAL_UINT16(CAMERA_REC_MIN_UNKNOWN, t.rec_min_remaining);
}

/* ---- The contract that matters: absent is never zero --------------------- */

void test_empty_status_object_is_all_unknown(void)
{
    camera_telemetry_t t;
    uint8_t            seen = 0xFFu;

    TEST_ASSERT_EQUAL(GPCONTROL_PARSE_OK,
                      gpcontrol_status_parse("{\"status\":{}}", &t, &seen));

    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_PCT_UNKNOWN,  t.batt_pct);
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_BARS_UNKNOWN, t.batt_bars);
    TEST_ASSERT_EQUAL(CAMERA_SD_UNKNOWN, t.sd_state);
    TEST_ASSERT_EQUAL_UINT16(CAMERA_REC_MIN_UNKNOWN, t.rec_min_remaining);
    TEST_ASSERT_FALSE(t.charging);
    TEST_ASSERT_FALSE(t.overheating);
    TEST_ASSERT_EQUAL_HEX8(0u, seen);
}

void test_wrong_types_are_ignored_not_coerced(void)
{
    /* A string where a number belongs must read as absent, not as 0. */
    camera_telemetry_t t;
    TEST_ASSERT_EQUAL(GPCONTROL_PARSE_OK,
                      gpcontrol_status_parse(
                          "{\"status\":{\"2\":\"2\",\"35\":null,\"33\":true}}",
                          &t, NULL));
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_BARS_UNKNOWN, t.batt_bars);
    TEST_ASSERT_EQUAL_UINT16(CAMERA_REC_MIN_UNKNOWN, t.rec_min_remaining);
    TEST_ASSERT_EQUAL(CAMERA_SD_UNKNOWN, t.sd_state);
}

void test_settings_namespace_is_never_read(void)
{
    /*
     * "status" and "settings" are separate namespaces in which the same number
     * means different things.  Setting 2 is a video resolution; reading it as
     * a battery level would report resolution 9 as nine bars.
     */
    camera_telemetry_t t;
    TEST_ASSERT_EQUAL(GPCONTROL_PARSE_OK,
                      gpcontrol_status_parse(
                          "{\"status\":{\"1\":1},\"settings\":{\"2\":9,\"35\":600}}",
                          &t, NULL));
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_BARS_UNKNOWN, t.batt_bars);
    TEST_ASSERT_EQUAL_UINT16(CAMERA_REC_MIN_UNKNOWN, t.rec_min_remaining);
}

/* ---- Failure modes ------------------------------------------------------- */

void test_malformed_json_yields_all_unknown(void)
{
    /* A truncated body is the expected failure when the response outgrows the
     * read buffer, so it must degrade to "no data" and not to a partial read. */
    camera_telemetry_t t;
    memset(&t, 0x5A, sizeof(t));

    TEST_ASSERT_EQUAL(GPCONTROL_PARSE_BAD_JSON,
                      gpcontrol_status_parse("{\"status\":{\"1\":1,\"2\":",
                                             &t, NULL));
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_PCT_UNKNOWN,  t.batt_pct);
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_BARS_UNKNOWN, t.batt_bars);
    TEST_ASSERT_EQUAL(CAMERA_SD_UNKNOWN, t.sd_state);
    TEST_ASSERT_EQUAL_UINT16(CAMERA_REC_MIN_UNKNOWN, t.rec_min_remaining);
}

void test_missing_status_object_is_reported_distinctly(void)
{
    /* Valid JSON with no "status" is a different diagnosis from a bad body —
     * it means the endpoint answered with something else entirely. */
    camera_telemetry_t t;
    TEST_ASSERT_EQUAL(GPCONTROL_PARSE_NO_STATUS,
                      gpcontrol_status_parse("{\"settings\":{\"2\":9}}",
                                             &t, NULL));
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_PCT_UNKNOWN, t.batt_pct);
}

void test_null_json_is_safe(void)
{
    camera_telemetry_t t;
    uint8_t            seen = 0xFFu;
    TEST_ASSERT_EQUAL(GPCONTROL_PARSE_BAD_JSON,
                      gpcontrol_status_parse(NULL, &t, &seen));
    TEST_ASSERT_EQUAL_HEX8(CAMERA_BATT_PCT_UNKNOWN, t.batt_pct);
    TEST_ASSERT_EQUAL_HEX8(0u, seen);
}

void test_null_out_does_not_crash(void)
{
    TEST_ASSERT_EQUAL(GPCONTROL_PARSE_BAD_JSON,
                      gpcontrol_status_parse(k_hero4, NULL, NULL));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_hero4_maps_every_field);
    RUN_TEST(test_bars_levels_round_trip);
    RUN_TEST(test_charging_reports_no_bar_level);
    RUN_TEST(test_bars_above_charging_sentinel_is_unknown);
    RUN_TEST(test_absent_battery_suppresses_both_levels);
    RUN_TEST(test_hero5_adds_percentage_without_losing_bars);
    RUN_TEST(test_percentage_out_of_range_is_unknown_not_clamped);
    RUN_TEST(test_system_hot_sets_overheating);
    RUN_TEST(test_sd_states_map_through_the_shared_lookup);
    RUN_TEST(test_remaining_seconds_truncate_to_minutes);
    RUN_TEST(test_negative_remaining_is_unknown);
    RUN_TEST(test_empty_status_object_is_all_unknown);
    RUN_TEST(test_wrong_types_are_ignored_not_coerced);
    RUN_TEST(test_settings_namespace_is_never_read);
    RUN_TEST(test_malformed_json_yields_all_unknown);
    RUN_TEST(test_missing_status_object_is_reported_distinctly);
    RUN_TEST(test_null_json_is_safe);
    RUN_TEST(test_null_out_does_not_crash);
    return UNITY_END();
}
