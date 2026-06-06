/*
 * test_gpcontrol_http_api.c — host unit tests for the legacy gpControl HTTP API
 * path builders.  Asserts exact path strings, return values, and truncation /
 * bad-arg handling.  The component is pure (no ESP-IDF), so the category
 * sources compile straight into this host binary.
 */
#include <string.h>
#include <time.h>

#include "unity.h"

#include "gpcontrol_http_api.h"

void setUp(void) {}
void tearDown(void) {}

/* ---- Control ------------------------------------------------------------- */

static void test_shutter(void)
{
    char buf[64];
    int n = gpcontrol_http_control_shutter(buf, sizeof(buf), true);
    TEST_ASSERT_EQUAL_STRING("/gp/gpControl/command/shutter?p=1", buf);
    TEST_ASSERT_EQUAL_INT((int)strlen(buf), n);

    gpcontrol_http_control_shutter(buf, sizeof(buf), false);
    TEST_ASSERT_EQUAL_STRING("/gp/gpControl/command/shutter?p=0", buf);
}

static void test_mode(void)
{
    char buf[64];
    gpcontrol_http_control_mode(buf, sizeof(buf), 1);
    TEST_ASSERT_EQUAL_STRING("/gp/gpControl/command/mode?p=1", buf);
    TEST_ASSERT_EQUAL_INT(-1, gpcontrol_http_control_mode(buf, sizeof(buf), -1));
}

static void test_sub_mode(void)
{
    char buf[64];
    gpcontrol_http_control_sub_mode(buf, sizeof(buf), 0, 1);
    TEST_ASSERT_EQUAL_STRING("/gp/gpControl/command/sub_mode?mode=0&sub_mode=1", buf);
    TEST_ASSERT_EQUAL_INT(-1, gpcontrol_http_control_sub_mode(buf, sizeof(buf), 0, -1));
    TEST_ASSERT_EQUAL_INT(-1, gpcontrol_http_control_sub_mode(buf, sizeof(buf), -1, 0));
}

static void test_sleep(void)
{
    char buf[64];
    gpcontrol_http_control_sleep(buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("/gp/gpControl/command/system/sleep", buf);
}

static void test_pair_complete(void)
{
    char buf[96];
    int n = gpcontrol_http_control_pair_complete(buf, sizeof(buf), true, "ESP32%20Controller");
    TEST_ASSERT_EQUAL_STRING(
        "/gp/gpControl/command/wireless/pair/complete?success=1&deviceName=ESP32%20Controller",
        buf);
    TEST_ASSERT_EQUAL_INT((int)strlen(buf), n);

    gpcontrol_http_control_pair_complete(buf, sizeof(buf), false, "x");
    TEST_ASSERT_EQUAL_STRING(
        "/gp/gpControl/command/wireless/pair/complete?success=0&deviceName=x", buf);
}

static void test_pair_complete_rejects_null(void)
{
    char buf[96];
    TEST_ASSERT_EQUAL_INT(-1, gpcontrol_http_control_pair_complete(buf, sizeof(buf), true, NULL));
}

/* ---- Query --------------------------------------------------------------- */

static void test_query_paths(void)
{
    char buf[64];
    gpcontrol_http_query_root(buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("/gp/gpControl", buf);
    gpcontrol_http_query_info(buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("/gp/gpControl/info", buf);
    gpcontrol_http_query_status(buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("/gp/gpControl/status", buf);
    gpcontrol_http_query_media_list(buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("/gp/gpMediaList", buf);
}

/* ---- Settings ------------------------------------------------------------ */

static void test_settings_set_singular(void)
{
    char buf[64];
    int n = gpcontrol_http_settings_set(buf, sizeof(buf), false, 2, 9);
    TEST_ASSERT_EQUAL_STRING("/gp/gpControl/setting/2/9", buf);
    TEST_ASSERT_EQUAL_INT((int)strlen(buf), n);
}

static void test_settings_set_plural(void)
{
    char buf[64];
    /* Hero11 plural form, raw value (bitrate-style). */
    gpcontrol_http_settings_set(buf, sizeof(buf), true, 2, 100);
    TEST_ASSERT_EQUAL_STRING("/gp/gpControl/settings/2/100", buf);
}

static void test_settings_set_rejects_negative(void)
{
    char buf[64];
    TEST_ASSERT_EQUAL_INT(-1, gpcontrol_http_settings_set(buf, sizeof(buf), false, -1, 0));
    TEST_ASSERT_EQUAL_INT(-1, gpcontrol_http_settings_set(buf, sizeof(buf), false, 0, -1));
}

static void test_settings_date_time(void)
{
    char buf[96];
    struct tm t = {0};
    t.tm_year = 2026 - 1900;
    t.tm_mon  = 5 - 1;   /* May */
    t.tm_mday = 4;
    t.tm_hour = 14;
    t.tm_min  = 30;
    t.tm_sec  = 0;
    gpcontrol_http_settings_date_time(buf, sizeof(buf), &t);
    TEST_ASSERT_EQUAL_STRING(
        "/gp/gpControl/command/setup/date_time?p=%1a%05%04%0e%1e%00", buf);
}

static void test_settings_date_time_rejects_null(void)
{
    char buf[96];
    TEST_ASSERT_EQUAL_INT(-1, gpcontrol_http_settings_date_time(buf, sizeof(buf), NULL));
}

/* ---- Truncation / bad buffer --------------------------------------------- */

static void test_truncation_returns_negative(void)
{
    char small[8];
    TEST_ASSERT_EQUAL_INT(-1, gpcontrol_http_control_shutter(small, sizeof(small), true));
}

static void test_zero_length_and_null(void)
{
    char buf[8];
    TEST_ASSERT_EQUAL_INT(-1, gpcontrol_http_control_sleep(buf, 0));
    TEST_ASSERT_EQUAL_INT(-1, gpcontrol_http_control_sleep(NULL, sizeof(buf)));
}

/* ---- Spec constants ------------------------------------------------------ */

static void test_spec_constants(void)
{
    TEST_ASSERT_EQUAL_INT(80, GPCONTROL_HTTP_PORT);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_shutter);
    RUN_TEST(test_mode);
    RUN_TEST(test_sub_mode);
    RUN_TEST(test_sleep);
    RUN_TEST(test_pair_complete);
    RUN_TEST(test_pair_complete_rejects_null);
    RUN_TEST(test_query_paths);
    RUN_TEST(test_settings_set_singular);
    RUN_TEST(test_settings_set_plural);
    RUN_TEST(test_settings_set_rejects_negative);
    RUN_TEST(test_settings_date_time);
    RUN_TEST(test_settings_date_time_rejects_null);
    RUN_TEST(test_truncation_returns_negative);
    RUN_TEST(test_zero_length_and_null);
    RUN_TEST(test_spec_constants);
    return UNITY_END();
}
