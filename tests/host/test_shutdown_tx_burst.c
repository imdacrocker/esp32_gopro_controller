/*
 * Host-side unit tests for the post-shutdown TX burst (docs/design/shutdown.md
 * §6.3).
 *
 * The bug this guards against: on reaching SHUTDOWN_COMPLETE the controller
 * used to simply stop transmitting, which left a last-value observer frozen on
 * whatever the final live frame carried — not reliably "all off".  The fix is
 * a bounded burst of deliberate all-off ticks followed by silence, and three
 * properties of that burst are easy to break silently:
 *
 *  1. The burst is bounded.  "All off, forever" would destroy the silence that
 *     an observer with a stale timeout relies on as the shutdown indicator.
 *
 *  2. Arming is edge-triggered.  Repeated shutdown requests leave the state at
 *     COMPLETE (§6.1 — they are no-ops); if that re-armed the burst, the bus
 *     would never go quiet.
 *
 *  3. The counter is spent by ticks, each of which the caller turns into a
 *     transmit attempt.  The caller must not feed it ticks that transmit
 *     nothing (bus-off), which is the one thing these tests cannot enforce —
 *     see the comment at the call site in can_manager.c.
 */
#include <stdio.h>
#include "unity.h"
#include "shutdown_tx_burst.h"

void setUp(void) {}
void tearDown(void) {}

/* Count how many of the next `ticks` ticks are all-off, holding
 * shutdown_complete true throughout. */
static unsigned count_all_off(can_shutdown_burst_t *st, unsigned ticks)
{
    unsigned n = 0;
    for (unsigned i = 0; i < ticks; i++) {
        if (can_shutdown_burst_tick(st, true) == CAN_TX_TICK_ALL_OFF) {
            n++;
        }
    }
    return n;
}

/* ---- Before shutdown ------------------------------------------------------ */

void test_zero_init_is_a_valid_live_state(void)
{
    can_shutdown_burst_t st = {0};

    /* No reset call needed: can_manager's instance is a static. */
    TEST_ASSERT_EQUAL(CAN_TX_TICK_LIVE, can_shutdown_burst_tick(&st, false));
    TEST_ASSERT_EQUAL(CAN_TX_TICK_LIVE, can_shutdown_burst_tick(&st, false));
}

void test_shutting_down_still_transmits_live_state(void)
{
    can_shutdown_burst_t st;
    can_shutdown_burst_reset(&st);

    /* SHUTTING_DOWN is not COMPLETE, so the caller passes false and the bus
     * keeps seeing slots fall to DISCONNECTED in real time. */
    for (int i = 0; i < 50; i++) {
        TEST_ASSERT_EQUAL(CAN_TX_TICK_LIVE, can_shutdown_burst_tick(&st, false));
    }
}

/* ---- The burst ------------------------------------------------------------ */

void test_complete_emits_exactly_n_all_off_ticks(void)
{
    can_shutdown_burst_t st;
    can_shutdown_burst_reset(&st);

    for (unsigned i = 0; i < CAN_SHUTDOWN_ALL_OFF_TICKS; i++) {
        TEST_ASSERT_EQUAL(CAN_TX_TICK_ALL_OFF, can_shutdown_burst_tick(&st, true));
    }
}

void test_burst_is_bounded_then_silent_forever(void)
{
    can_shutdown_burst_t st;
    can_shutdown_burst_reset(&st);

    TEST_ASSERT_EQUAL_UINT(CAN_SHUTDOWN_ALL_OFF_TICKS, count_all_off(&st, 1000));

    /* And every tick from here on is silence, not another frame. */
    for (int i = 0; i < 100; i++) {
        TEST_ASSERT_EQUAL(CAN_TX_TICK_SILENT, can_shutdown_burst_tick(&st, true));
    }
}

void test_burst_is_at_least_one_tick(void)
{
    /* A zero-length burst would be the old behaviour wearing a new name. */
    TEST_ASSERT_GREATER_THAN_UINT(0u, CAN_SHUTDOWN_ALL_OFF_TICKS);
}

/* ---- Idempotence ---------------------------------------------------------- */

void test_repeated_shutdown_requests_do_not_restart_the_burst(void)
{
    can_shutdown_burst_t st;
    can_shutdown_burst_reset(&st);

    /* Spend the burst, then keep the state pinned at COMPLETE — which is what
     * a second /api/shutdown or a repeating 0x603 frame leaves behind.  The
     * total must not grow. */
    TEST_ASSERT_EQUAL_UINT(CAN_SHUTDOWN_ALL_OFF_TICKS, count_all_off(&st, 20));
    TEST_ASSERT_EQUAL_UINT(0u, count_all_off(&st, 20));
}

void test_reentering_complete_arms_a_fresh_burst(void)
{
    can_shutdown_burst_t st;
    can_shutdown_burst_reset(&st);

    TEST_ASSERT_EQUAL_UINT(CAN_SHUTDOWN_ALL_OFF_TICKS, count_all_off(&st, 20));

    /* Leaving COMPLETE (the state machine is reset on reboot, but be correct
     * if it ever happens in-session) and returning gets its own burst. */
    TEST_ASSERT_EQUAL(CAN_TX_TICK_LIVE, can_shutdown_burst_tick(&st, false));
    TEST_ASSERT_EQUAL_UINT(CAN_SHUTDOWN_ALL_OFF_TICKS, count_all_off(&st, 20));
}

void test_leaving_complete_mid_burst_drops_the_remainder(void)
{
    can_shutdown_burst_t st;
    can_shutdown_burst_reset(&st);

    TEST_ASSERT_EQUAL(CAN_TX_TICK_ALL_OFF, can_shutdown_burst_tick(&st, true));

    /* Back to live: an unspent all-off tick queued behind live state would be
     * a lie about cameras that are still up. */
    TEST_ASSERT_EQUAL(CAN_TX_TICK_LIVE, can_shutdown_burst_tick(&st, false));
    TEST_ASSERT_EQUAL(CAN_TX_TICK_LIVE, can_shutdown_burst_tick(&st, false));

    /* The next entry starts from full, not from what was left. */
    TEST_ASSERT_EQUAL_UINT(CAN_SHUTDOWN_ALL_OFF_TICKS, count_all_off(&st, 20));
}

/* ---- Defensive ------------------------------------------------------------ */

void test_null_state_does_not_crash_and_keeps_transmitting(void)
{
    /* Transmitting live state is the safe fallback: it cannot silence the bus
     * on a caller bug. */
    TEST_ASSERT_EQUAL(CAN_TX_TICK_LIVE, can_shutdown_burst_tick(NULL, true));
    can_shutdown_burst_reset(NULL);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_zero_init_is_a_valid_live_state);
    RUN_TEST(test_shutting_down_still_transmits_live_state);
    RUN_TEST(test_complete_emits_exactly_n_all_off_ticks);
    RUN_TEST(test_burst_is_bounded_then_silent_forever);
    RUN_TEST(test_burst_is_at_least_one_tick);
    RUN_TEST(test_repeated_shutdown_requests_do_not_restart_the_burst);
    RUN_TEST(test_reentering_complete_arms_a_fresh_burst);
    RUN_TEST(test_leaving_complete_mid_burst_drops_the_remainder);
    RUN_TEST(test_null_state_does_not_crash_and_keeps_transmitting);
    return UNITY_END();
}
