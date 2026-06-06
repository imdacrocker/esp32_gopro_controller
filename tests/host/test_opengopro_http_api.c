/*
 * test_opengopro_http_api.c — host unit tests for the Open GoPro HTTP API path
 * builders.  Asserts exact path strings, return values, and truncation/bad-arg
 * handling.  The component is pure (no ESP-IDF), so the category sources compile
 * straight into this host binary.
 */
#include <string.h>
#include <time.h>

#include "unity.h"

#include "opengopro_http_api.h"

void setUp(void) {}
void tearDown(void) {}

/* ---- Control ------------------------------------------------------------- */

static void test_shutter_start(void)
{
    char buf[64];
    int n = opengopro_http_control_shutter(buf, sizeof(buf), true);
    TEST_ASSERT_EQUAL_STRING("/gopro/camera/shutter/start", buf);
    TEST_ASSERT_EQUAL_INT((int)strlen(buf), n);
}

static void test_shutter_stop(void)
{
    char buf[64];
    int n = opengopro_http_control_shutter(buf, sizeof(buf), false);
    TEST_ASSERT_EQUAL_STRING("/gopro/camera/shutter/stop", buf);
    TEST_ASSERT_EQUAL_INT((int)strlen(buf), n);
}

static void test_wired_usb(void)
{
    char buf[64];
    opengopro_http_control_wired_usb(buf, sizeof(buf), true);
    TEST_ASSERT_EQUAL_STRING("/gopro/camera/control/wired_usb?p=1", buf);
    opengopro_http_control_wired_usb(buf, sizeof(buf), false);
    TEST_ASSERT_EQUAL_STRING("/gopro/camera/control/wired_usb?p=0", buf);
}

static void test_keep_alive(void)
{
    char buf[64];
    opengopro_http_control_keep_alive(buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("/gopro/camera/keep_alive", buf);
}

/* ---- Query --------------------------------------------------------------- */

static void test_query_paths(void)
{
    char buf[64];
    opengopro_http_query_state(buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("/gopro/camera/state", buf);
    opengopro_http_query_info(buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("/gopro/camera/info", buf);
    opengopro_http_query_version(buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("/gopro/version", buf);
}

/* ---- Settings ------------------------------------------------------------ */

static void test_settings_set(void)
{
    char buf[64];
    int n = opengopro_http_settings_set(buf, sizeof(buf), 178, 1);
    TEST_ASSERT_EQUAL_STRING("/gopro/camera/setting?setting=178&option=1", buf);
    TEST_ASSERT_EQUAL_INT((int)strlen(buf), n);
}

static void test_settings_set_rejects_negative(void)
{
    char buf[64];
    TEST_ASSERT_EQUAL_INT(-1, opengopro_http_settings_set(buf, sizeof(buf), -1, 0));
    TEST_ASSERT_EQUAL_INT(-1, opengopro_http_settings_set(buf, sizeof(buf), 0, -1));
}

static void test_settings_date_time(void)
{
    char buf[96];
    struct tm t = {0};
    t.tm_year = 2026 - 1900;
    t.tm_mon  = 6 - 1;   /* June */
    t.tm_mday = 5;
    t.tm_hour = 9;
    t.tm_min  = 7;
    t.tm_sec  = 3;
    opengopro_http_settings_date_time(buf, sizeof(buf), &t);
    TEST_ASSERT_EQUAL_STRING(
        "/gopro/camera/set_date_time?date=2026_06_05&time=09_07_03", buf);
}

static void test_settings_date_time_rejects_null(void)
{
    char buf[96];
    TEST_ASSERT_EQUAL_INT(-1, opengopro_http_settings_date_time(buf, sizeof(buf), NULL));
}

/* ---- Truncation / bad buffer --------------------------------------------- */

static void test_truncation_returns_negative(void)
{
    char small[8];
    TEST_ASSERT_EQUAL_INT(-1, opengopro_http_control_shutter(small, sizeof(small), true));
}

static void test_zero_length_and_null(void)
{
    char buf[8];
    TEST_ASSERT_EQUAL_INT(-1, opengopro_http_control_keep_alive(buf, 0));
    TEST_ASSERT_EQUAL_INT(-1, opengopro_http_control_keep_alive(NULL, sizeof(buf)));
}

/* ---- Spec constants ------------------------------------------------------ */

static void test_spec_constants(void)
{
    TEST_ASSERT_EQUAL_INT(8080, OPENGOPRO_HTTP_PORT);
    TEST_ASSERT_EQUAL_STRING("10", OPENGOPRO_STATUS_ENCODING);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_shutter_start);
    RUN_TEST(test_shutter_stop);
    RUN_TEST(test_wired_usb);
    RUN_TEST(test_keep_alive);
    RUN_TEST(test_query_paths);
    RUN_TEST(test_settings_set);
    RUN_TEST(test_settings_set_rejects_negative);
    RUN_TEST(test_settings_date_time);
    RUN_TEST(test_settings_date_time_rejects_null);
    RUN_TEST(test_truncation_returns_negative);
    RUN_TEST(test_zero_length_and_null);
    RUN_TEST(test_spec_constants);
    return UNITY_END();
}
