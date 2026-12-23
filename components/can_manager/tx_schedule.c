/*
 * tx_schedule.c — see tx_schedule.h.
 *
 * Pure logic, no ESP-IDF: compiled both into the firmware and into the host
 * test suite (tests/host/test_tx_schedule.c).
 */
#include "tx_schedule.h"

can_tx_step_t can_tx_schedule_next(can_tx_schedule_t *st,
                                   bool shutting_down,
                                   bool shutdown_complete)
{
    can_tx_step_t step = { .kind = CAN_TX_FRAME_NONE };

    if (st->position == 0u) {
        st->action = can_shutdown_burst_tick(&st->burst, shutdown_complete);
        if (st->action == CAN_TX_TICK_SILENT) {
            return step;          /* stay at the start of the round */
        }

        const bool all_off = (st->action == CAN_TX_TICK_ALL_OFF);

        step.kind        = CAN_TX_FRAME_CTRL_STATUS;
        step.ctrl_state  = all_off       ? CAN_CTRL_STATE_SHUT_DOWN
                         : shutting_down ? CAN_CTRL_STATE_SHUTTING_DOWN
                                         : CAN_CTRL_STATE_RUNNING;
        step.burst_start = all_off &&
            st->burst.remaining == CAN_SHUTDOWN_ALL_OFF_TICKS - 1u;
    } else {
        step.kind    = CAN_TX_FRAME_CAMERA;
        step.slot    = (uint8_t)(st->position - 1u);
        step.all_off = (st->action == CAN_TX_TICK_ALL_OFF);
    }

    st->position = (uint8_t)((st->position + 1u) % CAN_TX_ROUND_FRAMES);
    return step;
}
