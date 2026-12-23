/*
 * shutdown_tx_burst.h — what a TX round should transmit, given shutdown state.
 *
 * A "tick" here is one ROUND of frames, one second long: tx_schedule.c calls
 * this once at the start of each round and spreads the round's frames out.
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

/*
 * Number of all-off ticks emitted on reaching shutdown-complete.  The burst
 * exists because twai_node_transmit() is non-blocking and DROPS rather than
 * waits when the driver's TX queue is full, so a single final frame can
 * simply be lost; repeating it buys margin.
 *
 * 3, not the 5 this was when a round was sent five times a second.  At one
 * round a second, 5 would stretch the burst to a 5 s tail after
 * shutdown-complete — and the shutdown screen's REBOOT button can cut it short
 * at any point, so a long tail is a tail that may not be sent.  3 s keeps
 * three chances against a dropped frame while bounding the wait, and the drop
 * risk is itself lower now that frames go out one at a time.
 */
#define CAN_SHUTDOWN_ALL_OFF_TICKS  3u

typedef enum {
    /* Transmit the live per-slot state, as read from cam_core. */
    CAN_TX_TICK_LIVE = 0,
    /* Transmit the fixed all-off frames: controller "shut down", assigned
     * cameras "disconnected", and every reading "not available". */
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
