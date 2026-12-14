/*
 * shutdown_tx_burst.h — what a TX tick should transmit, given shutdown state.
 *
 * Deliberately free of ESP-IDF includes so it can be compiled and tested on
 * the host (§23.2).  It decides; can_manager.c does the transmitting.
 *
 * Background: once shutdown reaches SHUTDOWN_STATE_COMPLETE the controller
 * goes quiet on the bus, which leaves a last-value observer such as
 * RaceCapture frozen on whatever the final frame happened to carry — and that
 * frame is not reliably "all off".  So COMPLETE is now announced: a short
 * burst of deliberate all-off frames, then silence.  See
 * docs/design/shutdown.md §6.3.
 */
#ifndef SHUTDOWN_TX_BURST_H
#define SHUTDOWN_TX_BURST_H

#include <stdbool.h>
#include <stdint.h>

/* Number of all-off ticks emitted on reaching shutdown-complete.  At the
 * 5 Hz TX cadence, 5 ticks is ~1 s of repetition — enough that a frame lost
 * to a full TX queue (twai_node_transmit() is non-blocking and drops rather
 * than waits) does not cost the observer its final reading. */
#define CAN_SHUTDOWN_ALL_OFF_TICKS  5u

typedef enum {
    /* Transmit the live per-slot state, as read from cam_core. */
    CAN_TX_TICK_LIVE = 0,
    /* Transmit the fixed all-off frames: every slot DISCONNECTED, telemetry
     * packed from no reading at all. */
    CAN_TX_TICK_ALL_OFF,
    /* Transmit nothing.  The burst is spent; the bus stays quiet. */
    CAN_TX_TICK_SILENT,
} can_tx_tick_action_t;

typedef struct {
    uint8_t remaining;          /* all-off ticks still owed */
    bool    complete_latched;   /* shutdown-complete already seen */
} can_shutdown_burst_t;

/* Zero-initialisation is a valid pre-shutdown state; this is for re-arming an
 * existing instance (and for tests). */
void can_shutdown_burst_reset(can_shutdown_burst_t *st);

/*
 * Advance one TX tick.  Call this ONLY on ticks that will actually attempt a
 * transmit — never on ticks suppressed for bus-off — because the burst counts
 * frames put on the wire, not time elapsed.
 *
 * Arming is edge-triggered on `shutdown_complete`, so repeated shutdown
 * requests (which leave the state at COMPLETE) do not restart the burst, and
 * a controller that somehow leaves COMPLETE and returns gets a fresh one.
 */
can_tx_tick_action_t can_shutdown_burst_tick(can_shutdown_burst_t *st,
                                             bool shutdown_complete);

#endif /* SHUTDOWN_TX_BURST_H */
