/*
 * shutdown_tx_burst.c — see shutdown_tx_burst.h.
 *
 * Pure logic, no ESP-IDF: compiled both into the firmware and into the host
 * test suite (tests/host/test_shutdown_tx_burst.c).
 */
#include "shutdown_tx_burst.h"

#include <stddef.h>

void can_shutdown_burst_reset(can_shutdown_burst_t *st)
{
    if (st == NULL) {
        return;
    }
    st->remaining        = 0u;
    st->complete_latched = false;
}

can_tx_tick_action_t can_shutdown_burst_tick(can_shutdown_burst_t *st,
                                             bool shutdown_complete)
{
    if (st == NULL) {
        return CAN_TX_TICK_LIVE;
    }

    if (!shutdown_complete) {
        /* Drop any unspent burst along with the latch.  If the controller is
         * back to transmitting live state, an all-off frame queued behind it
         * would be a lie, and the next entry into COMPLETE arms a full burst
         * of its own anyway. */
        can_shutdown_burst_reset(st);
        return CAN_TX_TICK_LIVE;
    }

    if (!st->complete_latched) {
        st->complete_latched = true;
        st->remaining        = CAN_SHUTDOWN_ALL_OFF_TICKS;
    }

    if (st->remaining > 0u) {
        st->remaining--;
        return CAN_TX_TICK_ALL_OFF;
    }

    return CAN_TX_TICK_SILENT;
}
