/*
 * gatt_write_queue.c — see gatt_write_queue.h.
 *
 * Pure list manipulation; no allocation, no I/O, no logging.  Host-testable.
 */

#include "gatt_write_queue.h"
#include <stddef.h>

void gatt_wq_init(gatt_wq_t *q)
{
    q->head  = NULL;
    q->tail  = NULL;
    q->depth = 0;
}

/* Append e to the list being handed back to the caller. */
static void drop_append(gatt_wq_entry_t **list, gatt_wq_entry_t **list_tail,
                        gatt_wq_entry_t *e, gatt_wq_drop_t reason)
{
    e->next        = NULL;
    e->drop_reason = reason;
    if (*list_tail) {
        (*list_tail)->next = e;
    } else {
        *list = e;
    }
    *list_tail = e;
}

/* Remove every queued PERIODIC entry, appending them to the dropped list. */
static void discard_periodic(gatt_wq_t *q,
                             gatt_wq_entry_t **dropped,
                             gatt_wq_entry_t **dropped_tail)
{
    gatt_wq_entry_t *e         = q->head;
    gatt_wq_entry_t *keep      = NULL;
    gatt_wq_entry_t *keep_tail = NULL;
    unsigned         kept      = 0;

    while (e) {
        gatt_wq_entry_t *next = e->next;
        if (e->prio == GATT_WQ_PRIO_PERIODIC) {
            drop_append(dropped, dropped_tail, e, GATT_WQ_DROP_SUPERSEDED);
        } else {
            e->next = NULL;
            if (keep_tail) { keep_tail->next = e; } else { keep = e; }
            keep_tail = e;
            kept++;
        }
        e = next;
    }

    q->head  = keep;
    q->tail  = keep_tail;
    q->depth = kept;
}

void gatt_wq_push(gatt_wq_t *q, gatt_wq_entry_t *e, gatt_wq_entry_t **dropped)
{
    gatt_wq_entry_t *drop_head = NULL;
    gatt_wq_entry_t *drop_tail = NULL;

    e->drop_reason = GATT_WQ_DROP_NONE;

    if (e->prio == GATT_WQ_PRIO_COMMAND) {
        discard_periodic(q, &drop_head, &drop_tail);
        e->next = q->head;
        q->head = e;
        if (!q->tail) q->tail = e;
    } else {
        e->next = NULL;
        if (q->tail) { q->tail->next = e; } else { q->head = e; }
        q->tail = e;
    }
    q->depth++;

    /* Overflow: shed from the tail.  Periodics append there, so the tail is
     * the NEWEST periodic, not the oldest; commands are pushed at the head, so
     * once only commands remain the tail is the oldest command.  See
     * GATT_WQ_DROP_OVERFLOW for why dropping the newest periodic is harmless. */
    while (q->depth > GATT_WQ_DEPTH) {
        gatt_wq_entry_t *prev = NULL;
        gatt_wq_entry_t *cur  = q->head;
        while (cur && cur->next) { prev = cur; cur = cur->next; }
        if (!cur) break;
        if (prev) { prev->next = NULL; q->tail = prev; }
        else      { q->head = NULL;    q->tail = NULL; }
        q->depth--;
        drop_append(&drop_head, &drop_tail, cur, GATT_WQ_DROP_OVERFLOW);
    }

    *dropped = drop_head;
}

gatt_wq_entry_t *gatt_wq_pop(gatt_wq_t *q)
{
    gatt_wq_entry_t *e = q->head;
    if (!e) return NULL;

    q->head = e->next;
    if (!q->head) q->tail = NULL;
    q->depth--;
    e->next = NULL;
    return e;
}

gatt_wq_entry_t *gatt_wq_flush(gatt_wq_t *q)
{
    gatt_wq_entry_t *e    = q->head;
    gatt_wq_entry_t *walk = e;

    while (walk) {
        walk->drop_reason = GATT_WQ_DROP_FLUSHED;
        walk = walk->next;
    }
    gatt_wq_init(q);
    return e;
}
