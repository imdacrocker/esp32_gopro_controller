#pragma once

/*
 * gatt_write_queue — ordering policy for pending ATT writes on one connection.
 *
 * Deliberately free of ESP-IDF and NimBLE headers so it can be compiled and
 * unit-tested on the development host (same arrangement as cam_core's
 * mismatch.c, see docs/design/camera-manager.md §23.2).  It owns no memory and
 * performs no I/O: entries are allocated and freed by the caller, and every
 * entry the queue stops tracking is handed back so the caller can run its
 * completion callback.
 *
 * The policy exists to protect shutter latency.  An ATT bearer carries one
 * outstanding request at a time, so writes to a camera are serialized; this
 * decides who goes first when they are not.
 */

#include <stdbool.h>
#include <stdint.h>

/* Deep enough for a command burst plus both periodic streams. */
#define GATT_WQ_DEPTH 6

typedef enum {
    /* Housekeeping that repeats on its own: keepalive, status poll.  Worth
     * nothing next to a command, and cheap to skip — it comes round again. */
    GATT_WQ_PRIO_PERIODIC = 0,
    /* Control traffic the user or the CAN bus asked for.  Shutter above all:
     * the device's job is to start recording the moment RaceCapture reports
     * it is logging. */
    GATT_WQ_PRIO_COMMAND  = 1,
} gatt_wq_prio_t;

/* Why the queue let go of an entry without sending it. */
typedef enum {
    GATT_WQ_DROP_NONE = 0,
    /* A command arrived, making this queued periodic write pointless. */
    GATT_WQ_DROP_SUPERSEDED,
    /* The queue is full, and shedding takes the tail.  That is the lowest
     * priority work in the queue, but not the oldest: periodics append at the
     * tail, so the entry shed is the NEWEST periodic.  Only once nothing but
     * commands remains is the tail the oldest, commands being pushed at the
     * head.  Dropping the newest periodic is harmless — a keepalive and a
     * status poll are byte-identical every time they are issued. */
    GATT_WQ_DROP_OVERFLOW,
    /* The link went away. */
    GATT_WQ_DROP_FLUSHED,
} gatt_wq_drop_t;

typedef struct gatt_wq_entry {
    struct gatt_wq_entry *next;
    uint16_t              attr_handle;
    uint16_t              len;
    gatt_wq_prio_t        prio;
    gatt_wq_drop_t        drop_reason;   /* set when handed back undelivered */
    void                (*cb)(void *arg, int status);
    void                 *cb_arg;
    uint8_t               data[];        /* allocated with the struct */
} gatt_wq_entry_t;

typedef struct {
    gatt_wq_entry_t *head;    /* next to send */
    gatt_wq_entry_t *tail;
    unsigned         depth;
} gatt_wq_t;

/* Reset q to empty.  Does not touch any entries it may have held. */
void gatt_wq_init(gatt_wq_t *q);

/*
 * Insert e according to its priority.
 *
 *   COMMAND  — goes to the head, so it never waits behind queued work, and
 *              first discards every queued PERIODIC entry.  Two commands
 *              queued back-to-back therefore leave newest-first: the newest
 *              intent is the live one.
 *   PERIODIC — appended at the tail.
 *
 * Entries the queue gives up (superseded periodics, then any overflow past
 * GATT_WQ_DEPTH, always taken from the tail) are returned as a NULL-terminated
 * list through *dropped, each with drop_reason set.  The caller must run their
 * callbacks and free them.  *dropped is always written.
 */
void gatt_wq_push(gatt_wq_t *q, gatt_wq_entry_t *e, gatt_wq_entry_t **dropped);

/* Remove and return the head, or NULL when empty. */
gatt_wq_entry_t *gatt_wq_pop(gatt_wq_t *q);

/*
 * Detach every entry, returning them as a NULL-terminated list with
 * drop_reason = GATT_WQ_DROP_FLUSHED.  The queue is left empty.
 */
gatt_wq_entry_t *gatt_wq_flush(gatt_wq_t *q);

/* Number of entries waiting. */
static inline unsigned gatt_wq_depth(const gatt_wq_t *q) { return q->depth; }
