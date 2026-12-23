/*
 * Host-side unit tests for the CAN TX schedule (docs/design/
 * can-channel-states.md §6): which frame each tick sends, and what the
 * controller says about itself while it shuts down.
 *
 * What is easy to break silently:
 *
 *  1. Every frame goes out exactly once a round.  A slot that is skipped, or a
 *     round that sends two frames in one tick, looks fine on a quiet bench and
 *     loses frames in RaceCapture's five-deep Lua queue.
 *
 *  2. The shutdown burst is whole rounds, wherever in a round shutdown
 *     finishes.  A burst that starts mid-round would leave some cameras with
 *     fewer "disconnected" frames than others.
 *
 *  3. It ends.  The controller status frame exists so that a script can notice
 *     it stopping.
 */
#include "unity.h"
#include "tx_schedule.h"

void setUp(void) {}
void tearDown(void) {}

typedef enum { RUNNING, SHUTTING, COMPLETE } phase_t;

static can_tx_step_t next(can_tx_schedule_t *s, phase_t p)
{
    return can_tx_schedule_next(s, p == SHUTTING, p == COMPLETE);
}

/* Run one whole round and check it is the status frame, then each slot once in
 * order, all agreeing on whether this is live data. */
static void expect_round(can_tx_schedule_t *s, phase_t p,
                         uint8_t ctrl_state, bool all_off)
{
    can_tx_step_t step = next(s, p);
    TEST_ASSERT_EQUAL_INT(CAN_TX_FRAME_CTRL_STATUS, step.kind);
    TEST_ASSERT_EQUAL_UINT8(ctrl_state, step.ctrl_state);

    for (uint8_t slot = 0u; slot < CAMERA_MAX_SLOTS; slot++) {
        step = next(s, p);
        TEST_ASSERT_EQUAL_INT(CAN_TX_FRAME_CAMERA, step.kind);
        TEST_ASSERT_EQUAL_UINT8(slot, step.slot);
        TEST_ASSERT_EQUAL_INT(all_off, step.all_off);
        TEST_ASSERT_FALSE(step.burst_start);
    }
}

void test_normal_rounds_send_every_frame_once(void)
{
    can_tx_schedule_t s = {0};
    TEST_ASSERT_EQUAL_UINT(5u, CAN_TX_ROUND_FRAMES);
    for (int i = 0; i < 100; i++) {
        expect_round(&s, RUNNING, CAN_CTRL_STATE_RUNNING, false);
    }
}

void test_shutting_down_is_announced_with_live_cameras(void)
{
    can_tx_schedule_t s = {0};
    expect_round(&s, RUNNING,  CAN_CTRL_STATE_RUNNING, false);
    expect_round(&s, SHUTTING, CAN_CTRL_STATE_SHUTTING_DOWN, false);
    expect_round(&s, SHUTTING, CAN_CTRL_STATE_SHUTTING_DOWN, false);
}

void test_shutdown_sends_three_full_rounds_then_goes_quiet(void)
{
    can_tx_schedule_t s = {0};
    expect_round(&s, SHUTTING, CAN_CTRL_STATE_SHUTTING_DOWN, false);

    for (unsigned i = 0; i < CAN_SHUTDOWN_ALL_OFF_TICKS; i++) {
        expect_round(&s, COMPLETE, CAN_CTRL_STATE_SHUT_DOWN, true);
    }
    for (int i = 0; i < 1000; i++) {
        TEST_ASSERT_EQUAL_INT(CAN_TX_FRAME_NONE, next(&s, COMPLETE).kind);
    }
    TEST_ASSERT_EQUAL_UINT(3u, CAN_SHUTDOWN_ALL_OFF_TICKS);
}

void test_shutdown_finishing_mid_round_still_sends_full_rounds(void)
{
    /* Wherever in the round shutdown completes, each frame must still go out
     * CAN_SHUTDOWN_ALL_OFF_TICKS times carrying "off". */
    for (unsigned at = 0; at < CAN_TX_ROUND_FRAMES; at++) {
        can_tx_schedule_t s = {0};
        for (unsigned i = 0; i < at; i++) {
            (void)next(&s, SHUTTING);
        }

        unsigned status = 0, starts = 0, cam[CAMERA_MAX_SLOTS] = {0};
        for (int i = 0; i < 100; i++) {
            can_tx_step_t step = next(&s, COMPLETE);
            if (step.burst_start) starts++;
            if (step.kind == CAN_TX_FRAME_CTRL_STATUS) {
                TEST_ASSERT_EQUAL_UINT8(CAN_CTRL_STATE_SHUT_DOWN, step.ctrl_state);
                status++;
            } else if (step.kind == CAN_TX_FRAME_CAMERA && step.all_off) {
                cam[step.slot]++;
            }
        }
        TEST_ASSERT_EQUAL_UINT(CAN_SHUTDOWN_ALL_OFF_TICKS, status);
        TEST_ASSERT_EQUAL_UINT(1u, starts);
        for (unsigned slot = 0; slot < CAMERA_MAX_SLOTS; slot++) {
            TEST_ASSERT_EQUAL_UINT(CAN_SHUTDOWN_ALL_OFF_TICKS, cam[slot]);
        }
    }
}

void test_leaving_shutdown_resumes_live_rounds(void)
{
    /* Only a reboot does this today, but silence must not be sticky. */
    can_tx_schedule_t s = {0};
    for (int i = 0; i < 100; i++) {
        (void)next(&s, COMPLETE);
    }
    expect_round(&s, RUNNING, CAN_CTRL_STATE_RUNNING, false);
}

void test_controller_state_is_never_zero(void)
{
    /* 0 is what a consumer reads before anything has arrived. */
    TEST_ASSERT_NOT_EQUAL_UINT(0u, CAN_CTRL_STATE_RUNNING);
    TEST_ASSERT_NOT_EQUAL_UINT(0u, CAN_CTRL_STATE_SHUTTING_DOWN);
    TEST_ASSERT_NOT_EQUAL_UINT(0u, CAN_CTRL_STATE_SHUT_DOWN);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_normal_rounds_send_every_frame_once);
    RUN_TEST(test_shutting_down_is_announced_with_live_cameras);
    RUN_TEST(test_shutdown_sends_three_full_rounds_then_goes_quiet);
    RUN_TEST(test_shutdown_finishing_mid_round_still_sends_full_rounds);
    RUN_TEST(test_leaving_shutdown_resumes_live_rounds);
    RUN_TEST(test_controller_state_is_never_zero);
    return UNITY_END();
}
