/*
 * Host-side unit tests for edone_policy (BLE_HS_EDONE retry bounding).
 *
 * What these protect: the radio, and the diagnostic ring.  A camera whose host
 * connection object has been orphaned makes ble_gap_connect() refuse forever.
 * The real fix is to terminate that object (ble_scan.c), but if that ever stops
 * working the fallback must not be a 3 s retry that runs until the device is
 * power-cycled — which is exactly what a bench Hero10 did: 173 refusals in
 * 639 s, surviving a reboot, 74% of the 64 KB ring spent on one camera.
 *
 * Four consecutive refusals from one camera is not a state that can be staged
 * on demand against real hardware, so the bounding lives here.
 */
#include <string.h>
#include "unity.h"
#include "edone_policy.h"

void setUp(void) {}
void tearDown(void) {}

static const uint8_t HERO10[EDONE_ADDR_LEN] = {
    0xC1, 0x9F, 0x69, 0x84, 0x05, 0xC1
};
static const uint8_t HERO9[EDONE_ADDR_LEN] = {
    0xE8, 0xFC, 0xE3, 0x8C, 0x67, 0x28
};

/* ---- the common case: one refusal, cleared by the reconnect -------------- */

void test_first_refusal_uses_the_short_gap(void)
{
    edone_policy_t p;
    edone_policy_reset(&p);

    edone_decision_t d = edone_policy_on_refusal(&p, HERO10, 0);

    TEST_ASSERT_EQUAL_UINT(1, d.streak);
    TEST_ASSERT_EQUAL_UINT32(EDONE_RESCAN_DELAY_MS, d.rescan_delay_ms);
    TEST_ASSERT_FALSE(d.announce_stuck);
}

void test_a_zeroed_policy_is_usable_without_reset(void)
{
    edone_policy_t p;
    memset(&p, 0, sizeof(p));

    edone_decision_t d = edone_policy_on_refusal(&p, HERO10, 0);

    TEST_ASSERT_EQUAL_UINT(1, d.streak);
    TEST_ASSERT_EQUAL_UINT32(EDONE_RESCAN_DELAY_MS, d.rescan_delay_ms);
}

void test_connecting_clears_the_streak(void)
{
    edone_policy_t p;
    edone_policy_reset(&p);

    edone_policy_on_refusal(&p, HERO10, 0);
    edone_policy_on_refusal(&p, HERO10, 0);
    edone_policy_on_connected(&p, HERO10, 0);

    /* Back to attempt 1, not 3 — otherwise unrelated incidents days apart
     * would accumulate into the stuck threshold. */
    edone_decision_t d = edone_policy_on_refusal(&p, HERO10, 0);
    TEST_ASSERT_EQUAL_UINT(1, d.streak);
    TEST_ASSERT_EQUAL_UINT32(EDONE_RESCAN_DELAY_MS, d.rescan_delay_ms);
}

void test_connecting_as_a_different_peer_leaves_the_streak_alone(void)
{
    edone_policy_t p;
    edone_policy_reset(&p);

    edone_policy_on_refusal(&p, HERO10, 0);
    edone_policy_on_refusal(&p, HERO10, 0);
    edone_policy_on_connected(&p, HERO9, 0);   /* a different camera came back */

    edone_decision_t d = edone_policy_on_refusal(&p, HERO10, 0);
    TEST_ASSERT_EQUAL_UINT(3, d.streak);
}

/* ---- the bounding ------------------------------------------------------- */

void test_gap_widens_once_the_threshold_is_crossed(void)
{
    edone_policy_t p;
    edone_policy_reset(&p);

    for (unsigned i = 1; i <= EDONE_STUCK_THRESHOLD; i++) {
        edone_decision_t d = edone_policy_on_refusal(&p, HERO10, 0);
        TEST_ASSERT_EQUAL_UINT(i, d.streak);
        TEST_ASSERT_EQUAL_UINT32(EDONE_RESCAN_DELAY_MS, d.rescan_delay_ms);
        TEST_ASSERT_FALSE(d.announce_stuck);
    }

    edone_decision_t d = edone_policy_on_refusal(&p, HERO10, 0);
    TEST_ASSERT_EQUAL_UINT(EDONE_STUCK_THRESHOLD + 1, d.streak);
    TEST_ASSERT_EQUAL_UINT32(EDONE_STUCK_RESCAN_DELAY_MS, d.rescan_delay_ms);
    TEST_ASSERT_TRUE(d.announce_stuck);
}

void test_stuck_is_announced_exactly_once(void)
{
    edone_policy_t p;
    edone_policy_reset(&p);

    unsigned announcements = 0;
    for (unsigned i = 0; i < 40; i++) {
        edone_decision_t d = edone_policy_on_refusal(&p, HERO10, 0);
        if (d.announce_stuck) {
            announcements++;
        }
    }
    /* Repeating it every attempt would refill the ring this change exists to
     * stop filling. */
    TEST_ASSERT_EQUAL_UINT(1, announcements);
}

void test_gap_stays_wide_and_streak_saturates(void)
{
    edone_policy_t p;
    edone_policy_reset(&p);

    edone_decision_t d = { 0 };
    for (unsigned i = 0; i < 1000; i++) {
        d = edone_policy_on_refusal(&p, HERO10, 0);
    }
    /* Never wraps back to 0, which would silently restore the short gap. */
    TEST_ASSERT_GREATER_THAN_UINT(EDONE_STUCK_THRESHOLD, d.streak);
    TEST_ASSERT_EQUAL_UINT32(EDONE_STUCK_RESCAN_DELAY_MS, d.rescan_delay_ms);
}

/* ---- per-peer tracking --------------------------------------------------- */

void test_a_different_peer_restarts_the_count(void)
{
    edone_policy_t p;
    edone_policy_reset(&p);

    for (unsigned i = 0; i < 10; i++) {
        edone_policy_on_refusal(&p, HERO10, 0);
    }

    edone_decision_t d = edone_policy_on_refusal(&p, HERO9, 0);
    TEST_ASSERT_EQUAL_UINT(1, d.streak);
    TEST_ASSERT_EQUAL_UINT32(EDONE_RESCAN_DELAY_MS, d.rescan_delay_ms);
    TEST_ASSERT_FALSE(d.announce_stuck);
}

void test_same_bytes_different_addr_type_is_a_different_peer(void)
{
    edone_policy_t p;
    edone_policy_reset(&p);

    edone_policy_on_refusal(&p, HERO10, 0);   /* public */
    edone_decision_t d = edone_policy_on_refusal(&p, HERO10, 1);  /* random */

    TEST_ASSERT_EQUAL_UINT(1, d.streak);
}

/* ---- defensive ----------------------------------------------------------- */

void test_null_arguments_do_not_crash(void)
{
    edone_decision_t d = edone_policy_on_refusal(NULL, HERO10, 0);
    TEST_ASSERT_EQUAL_UINT32(EDONE_RESCAN_DELAY_MS, d.rescan_delay_ms);

    edone_policy_t p;
    edone_policy_reset(&p);
    d = edone_policy_on_refusal(&p, NULL, 0);
    TEST_ASSERT_EQUAL_UINT32(EDONE_RESCAN_DELAY_MS, d.rescan_delay_ms);

    edone_policy_reset(NULL);
    edone_policy_on_connected(NULL, HERO10, 0);
    edone_policy_on_connected(&p, NULL, 0);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_first_refusal_uses_the_short_gap);
    RUN_TEST(test_a_zeroed_policy_is_usable_without_reset);
    RUN_TEST(test_connecting_clears_the_streak);
    RUN_TEST(test_connecting_as_a_different_peer_leaves_the_streak_alone);
    RUN_TEST(test_gap_widens_once_the_threshold_is_crossed);
    RUN_TEST(test_stuck_is_announced_exactly_once);
    RUN_TEST(test_gap_stays_wide_and_streak_saturates);
    RUN_TEST(test_a_different_peer_restarts_the_count);
    RUN_TEST(test_same_bytes_different_addr_type_is_a_different_peer);
    RUN_TEST(test_null_arguments_do_not_crash);
    return UNITY_END();
}
