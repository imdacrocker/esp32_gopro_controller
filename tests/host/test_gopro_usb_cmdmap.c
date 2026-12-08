/*
 * Host-side unit tests for the wired-USB per-model command -> HTTP API family
 * map (apps/wired/components/gopro_usb/gopro_usb_cmdmap.c). The table is the
 * 1:1 code mirror of docs/design/wired-connection-workflow.md §5.2; these tests
 * lock that mirror in place so a stray cell edit or a forgotten row is caught.
 *
 * k_expected_supported below MUST list exactly the models with a row in
 * k_cmd_map. Adding a camera to the table = adding it here too.
 */
#include <stdio.h>
#include "unity.h"
#include "camera_types.h"
#include "gopro_usb_cmdmap.h"

void setUp(void) {}
void tearDown(void) {}

/* Mirror of the rows currently in k_cmd_map. */
static const camera_model_t k_expected_supported[] = {
    CAMERA_MODEL_GOPRO_HERO9_BLACK,
    CAMERA_MODEL_GOPRO_HERO10_BLACK,
};
#define N_SUPPORTED (sizeof(k_expected_supported) / sizeof(k_expected_supported[0]))

/* Models that must NOT be in the table: pre-USB-era cameras and the sentinel.
 * (Hero11/12/13 are intentionally absent too, but they are "to be added once
 * HW-verified", so we don't assert on them here to avoid churn when a row is
 * legitimately added.) */
static const camera_model_t k_expected_unsupported[] = {
    CAMERA_MODEL_UNKNOWN,
    CAMERA_MODEL_GOPRO_HERO8_BLACK,
    CAMERA_MODEL_GOPRO_HERO7_BLACK,
    CAMERA_MODEL_GOPRO_HERO4_BLACK,
};
#define N_UNSUPPORTED (sizeof(k_expected_unsupported) / sizeof(k_expected_unsupported[0]))

/* ---- model_supported ---- */

void test_expected_models_are_supported(void)
{
    for (size_t i = 0; i < N_SUPPORTED; i++) {
        char msg[64];
        snprintf(msg, sizeof(msg), "model=%d should be supported", k_expected_supported[i]);
        TEST_ASSERT_TRUE_MESSAGE(gopro_usb_model_supported(k_expected_supported[i]), msg);
    }
}

void test_pre_usb_and_unknown_are_unsupported(void)
{
    for (size_t i = 0; i < N_UNSUPPORTED; i++) {
        char msg[64];
        snprintf(msg, sizeof(msg), "model=%d should be UNSUPPORTED", k_expected_unsupported[i]);
        TEST_ASSERT_FALSE_MESSAGE(gopro_usb_model_supported(k_expected_unsupported[i]), msg);
    }
}

/* ---- cmd_family: exact cell values ---- */

void test_hero9_cells_match_doc(void)
{
    const camera_model_t m = CAMERA_MODEL_GOPRO_HERO9_BLACK;
    /* §5.2: Hero9 — OpenGoPro control verbs, but legacy gpControl for shutter
     * (modern USB shutter is firmware-unreliable) and for info (modern /info
     * 404s). */
    TEST_ASSERT_EQUAL_INT(GP_API_OG, gopro_usb_cmd_family(m, GP_CMD_TAKE_CONTROL));
    TEST_ASSERT_EQUAL_INT(GP_API_GP, gopro_usb_cmd_family(m, GP_CMD_SHUTTER));
    TEST_ASSERT_EQUAL_INT(GP_API_OG, gopro_usb_cmd_family(m, GP_CMD_STATUS));
    TEST_ASSERT_EQUAL_INT(GP_API_OG, gopro_usb_cmd_family(m, GP_CMD_KEEP_ALIVE));
    TEST_ASSERT_EQUAL_INT(GP_API_OG, gopro_usb_cmd_family(m, GP_CMD_DATE_TIME));
    TEST_ASSERT_EQUAL_INT(GP_API_GP, gopro_usb_cmd_family(m, GP_CMD_INFO));
}

void test_hero10_cells_match_doc(void)
{
    const camera_model_t m = CAMERA_MODEL_GOPRO_HERO10_BLACK;
    TEST_ASSERT_EQUAL_INT(GP_API_OG, gopro_usb_cmd_family(m, GP_CMD_TAKE_CONTROL));
    TEST_ASSERT_EQUAL_INT(GP_API_OG, gopro_usb_cmd_family(m, GP_CMD_SHUTTER));
    TEST_ASSERT_EQUAL_INT(GP_API_OG, gopro_usb_cmd_family(m, GP_CMD_STATUS));
    TEST_ASSERT_EQUAL_INT(GP_API_OG, gopro_usb_cmd_family(m, GP_CMD_KEEP_ALIVE));
    TEST_ASSERT_EQUAL_INT(GP_API_OG, gopro_usb_cmd_family(m, GP_CMD_DATE_TIME));
    TEST_ASSERT_EQUAL_INT(GP_API_GP, gopro_usb_cmd_family(m, GP_CMD_INFO));
}

/* ---- cmd_family: unsupported & bounds ---- */

void test_unsupported_model_returns_none_for_all_cmds(void)
{
    for (size_t i = 0; i < N_UNSUPPORTED; i++) {
        camera_model_t m = k_expected_unsupported[i];
        for (int c = 0; c < GP_CMD__COUNT; c++) {
            TEST_ASSERT_EQUAL_INT(GP_API_NONE, gopro_usb_cmd_family(m, (gopro_usb_cmd_t)c));
        }
    }
}

void test_out_of_range_cmd_returns_none(void)
{
    const camera_model_t m = CAMERA_MODEL_GOPRO_HERO9_BLACK;  /* a supported model */
    TEST_ASSERT_EQUAL_INT(GP_API_NONE, gopro_usb_cmd_family(m, GP_CMD__COUNT));
    TEST_ASSERT_EQUAL_INT(GP_API_NONE, gopro_usb_cmd_family(m, (gopro_usb_cmd_t)-1));
    TEST_ASSERT_EQUAL_INT(GP_API_NONE, gopro_usb_cmd_family(m, (gopro_usb_cmd_t)999));
}

/* ---- invariant: a supported model must be drivable ---- */

void test_supported_models_have_minimum_capabilities(void)
{
    /* A row that can't take control + shutter + read status + keep-alive isn't
     * actually controllable and should not be in the table (it would be better
     * modelled as UNSUPPORTED). Guards against an all-NONE / half-filled row. */
    for (size_t i = 0; i < N_SUPPORTED; i++) {
        camera_model_t m = k_expected_supported[i];
        char msg[80];
        snprintf(msg, sizeof(msg), "model=%d missing a required command path", m);
        TEST_ASSERT_TRUE_MESSAGE(gopro_usb_cmd_family(m, GP_CMD_TAKE_CONTROL) != GP_API_NONE, msg);
        TEST_ASSERT_TRUE_MESSAGE(gopro_usb_cmd_family(m, GP_CMD_SHUTTER)      != GP_API_NONE, msg);
        TEST_ASSERT_TRUE_MESSAGE(gopro_usb_cmd_family(m, GP_CMD_STATUS)       != GP_API_NONE, msg);
        TEST_ASSERT_TRUE_MESSAGE(gopro_usb_cmd_family(m, GP_CMD_KEEP_ALIVE)   != GP_API_NONE, msg);
    }
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_expected_models_are_supported);
    RUN_TEST(test_pre_usb_and_unknown_are_unsupported);
    RUN_TEST(test_hero9_cells_match_doc);
    RUN_TEST(test_hero10_cells_match_doc);
    RUN_TEST(test_unsupported_model_returns_none_for_all_cmds);
    RUN_TEST(test_out_of_range_cmd_returns_none);
    RUN_TEST(test_supported_models_have_minimum_capabilities);
    return UNITY_END();
}
