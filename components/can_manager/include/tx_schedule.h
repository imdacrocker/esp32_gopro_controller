/*
 * tx_schedule.h — which frame each TX tick sends.
 *
 * Deliberately free of ESP-IDF includes so it can be compiled and tested on
 * the host (camera-manager.md §23.2).  It decides; can_manager.c does the
 * transmitting.
 *
 * One ROUND is every frame the controller sends, once: the controller status
 * frame, then one telemetry frame per camera slot.  A round takes one second,
 * spread over CAN_TX_ROUND_FRAMES evenly spaced ticks instead of being sent in
 * one go, because RaceCapture's Lua receive queue holds only five frames and
 * drops the rest.  See docs/design/can-channel-states.md §6.
 */
#ifndef TX_SCHEDULE_H
#define TX_SCHEDULE_H

#include <stdbool.h>
#include <stdint.h>

#include "camera_types.h"        /* CAMERA_MAX_SLOTS */
#include "shutdown_tx_burst.h"

/* Frames in one round: controller status + one per camera slot. */
#define CAN_TX_ROUND_FRAMES  (1u + CAMERA_MAX_SLOTS)

/* Byte 0 of the controller status frame.  0 is never sent, so a consumer that
 * reads 0 knows nothing has arrived. */
#define CAN_CTRL_STATE_RUNNING        1u
#define CAN_CTRL_STATE_SHUTTING_DOWN  2u
#define CAN_CTRL_STATE_SHUT_DOWN      3u

/* Payload length of the controller status frame. */
#define CAN_CTRL_STATUS_FRAME_LEN     1u

typedef enum {
    CAN_TX_FRAME_NONE = 0,       /* the bus stays quiet this tick */
    CAN_TX_FRAME_CTRL_STATUS,    /* send ctrl_state on the status channel */
    CAN_TX_FRAME_CAMERA,         /* send the telemetry frame for `slot` */
} can_tx_frame_kind_t;

typedef struct {
    can_tx_frame_kind_t kind;
    uint8_t             ctrl_state;   /* CAN_CTRL_STATE_*, for CTRL_STATUS */
    uint8_t             slot;         /* camera slot, for CAMERA */
    bool                all_off;      /* CAMERA: announce "off", not live data */
    bool                burst_start;  /* first frame of the shutdown burst */
} can_tx_step_t;

/* Zero-initialisation is a valid starting state. */
typedef struct {
    can_shutdown_burst_t burst;
    can_tx_tick_action_t action;     /* what the current round carries */
    uint8_t              position;   /* next frame within the round */
} can_tx_schedule_t;

/*
 * Advance one TX tick and say what to send.
 *
 * What a round carries is decided at its start and held to its end, so every
 * round is complete: the shutdown burst is always whole rounds, even when
 * shutdown finishes partway through one.
 *
 * Call this ONLY on ticks that will actually attempt a transmit — never on
 * ticks suppressed for bus-off — because the burst counts rounds put on the
 * wire, not time elapsed.
 */
can_tx_step_t can_tx_schedule_next(can_tx_schedule_t *st,
                                   bool shutting_down,
                                   bool shutdown_complete);

#endif /* TX_SCHEDULE_H */
