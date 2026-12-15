#include "ble_core_internal.h"
#include "gatt_write_queue.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_npl.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "esp_log.h"
#include <stdlib.h>
#include <string.h>

static const char *TAG = "ble_core";

/* ---------------------------------------------------------------------------
 * ble_core_gatt_write — serialized ATT Write Requests, one per connection
 *
 * The OpenGoPro spec lists the command/settings/query characteristics as
 * "Write", and Hero13+ silently drop ATT Write Commands on those handles, so
 * every write here is a Write Request (write-with-response).
 *
 * An ATT bearer carries exactly ONE outstanding request at a time (Core spec
 * Vol 3 Part F §3.3.2: "a client shall not send another request until the
 * response is received").  NimBLE does not enforce that for the client:
 * ble_gattc_write() allocates a proc and calls ble_att_clt_tx_write_req(),
 * which transmits unconditionally.  Pipelining two writes therefore gets only
 * the first one answered; the second proc never completes and, after
 * BLE_GATTC_UNRESPONSIVE_TIMEOUT_MS (30 s), ble_gattc_timer() calls
 * ble_gap_terminate() on the connection.
 *
 * This file is the single chokepoint for every GoPro write, so it owns the
 * serialization: at most one request is in flight per connection, the rest
 * wait in a short per-connection queue.
 *
 * Latency contract — the device's primary job is to start recording as fast as
 * possible after RaceCapture's isLogging frame, so the command path must not
 * get slower:
 *   - Idle bearer (the normal case: a 3 s/5 s periodic cadence against ~40 ms
 *     round trips leaves the bearer idle >95% of the time) transmits
 *     immediately, on the same event-queue hop as before this queue existed.
 *   - A COMMAND write jumps ahead of any queued PERIODIC write, and discards
 *     queued PERIODIC writes for that connection outright — a keepalive or
 *     status poll is worthless next to a shutter command.
 *   - Worst case a command waits for one in-flight response: one connection
 *     interval, ~30-50 ms.  It is never queued behind more than one request.
 * Against today's behaviour that is a large improvement, because a command
 * that collided used to be dropped silently and not retried for >= 10 s.
 *
 * Threading: every queue mutation runs on the NimBLE host task — public entry
 * points post an npl event, and both the completion callback and the watchdog
 * callout already run there.  So the queue needs no lock.
 * -------------------------------------------------------------------------*/

/*
 * How long one request may stay in flight before the link is declared stuck.
 * Must stay well under NimBLE's 30 s proc expiry so we react first.
 *
 * On expiry we terminate the link rather than sending the next queued write:
 * NimBLE offers no way to cancel the orphaned proc, so transmitting again
 * would recreate exactly the pipelining this file exists to prevent.  That
 * part is forced on us; what the deadline should be is not.
 *
 * A single 5 s deadline was wrong, and hardware showed why.  A status-poll
 * write went unanswered, this watchdog terminated, and the camera
 * acknowledged our terminate 30 ms later with reason 0x16 — it was alive and
 * healthy at the link layer, merely slow to answer one ATT request (a GoPro
 * busy with SD or a mode change can be).  We destroyed a working link and
 * then spent ~8 s on a reconnect plus a 4.7 s uncached GATT re-walk.
 *
 * The supervision timeout gives the honest dividing line.  A link that is
 * genuinely deaf is dropped by the controller after
 * CONN_SUPERVISION_TIMEOUT_10MS (6 s, ble_scan.c) and the DISCONNECT handler
 * calls ble_core_gatt_write_flush(), so the dead-link case never needs this
 * watchdog at all.  Anything still outstanding past 6 s is therefore a live
 * peer that has not answered — and killing it is the wrong response.
 *
 * So the deadline follows the entry's priority:
 *
 *   PERIODIC — a keepalive or status poll.  Nothing is waiting on it and it
 *              comes round again, so give the camera room to be busy.  Well
 *              past the supervision timeout, well under NimBLE's 30 s.
 *   COMMAND  — the shutter path.  The latency contract above says a command
 *              is never queued behind more than one request, so a stuck write
 *              must still fail fast; a late shutter is worthless.
 *
 * A COMMAND arriving behind an in-flight PERIODIC therefore pulls the
 * deadline in to the command bound (see wdog_arm_locked), so the generous
 * periodic timeout can never delay a shutter.
 */
#define GATT_WRITE_TIMEOUT_CMD_MS       5000
#define GATT_WRITE_TIMEOUT_PERIODIC_MS 12000

/* Shortest deadline worth arming: one tick at the lowest plausible FreeRTOS
 * rate (100 Hz).  Below this the callout can round down to zero ticks. */
#define WDOG_MIN_ARM_MS                   10

/*
 * Ordering lives in gatt_write_queue.c (pure, host-tested).  This file owns
 * the NimBLE half: allocation, transmission, completion and the watchdog.
 */
typedef struct {
    uint16_t                 conn_handle;   /* BLE_HS_CONN_HANDLE_NONE when free */
    /*
     * Bumped every time this slot is bound to a connection or released.  A
     * completion carries the generation it was issued under, so a callback
     * that arrives after the slot has been recycled is recognised as stale
     * and ignored.  NimBLE does fail a connection's outstanding procs when
     * the link drops, which ought to make that impossible — but conn handles
     * are reused aggressively (handle 1 almost every time), this code sits
     * directly on the shutter path, and acting on a stale completion would
     * finish the wrong entry: either reporting a shutter as acked when it was
     * not, or freeing an entry twice.  Not worth depending on callback
     * ordering for.
     */
    uint32_t                 generation;
    gatt_wq_entry_t         *in_flight;
    gatt_wq_t                q;
    struct ble_npl_callout   wdog;
    bool                     wdog_inited;
    /* When the in-flight request was transmitted, for an accurate "unanswered
     * after N ms" in the log and so a COMMAND can shorten an already-running
     * periodic deadline without extending it. */
    uint32_t                 in_flight_since;
} gatt_write_link_t;

/*
 * ble_gattc_write_flat takes one void* of context, so the (slot, generation)
 * pair is packed into it rather than allocated per write.  4 bits of index
 * covers CONFIG_BT_NIMBLE_MAX_CONNECTIONS many times over.
 */
#define WDONE_TOKEN(idx, gen) ((void *)(uintptr_t)(((uint32_t)(gen) << 4) | \
                                                   ((uint32_t)(idx) & 0x0Fu)))
#define WDONE_IDX(tok)        ((int)((uintptr_t)(tok) & 0x0Fu))
#define WDONE_GEN(tok)        ((uint32_t)((uintptr_t)(tok) >> 4))

/*
 * NimBLE's clock is a tick counter; the write deadlines are in ms.  Unsigned
 * subtraction of two of these is wraparound-safe for the intervals here (a
 * single request, always well under a minute).
 */
static inline uint32_t npl_now_ms(void)
{
    return ble_npl_time_ticks_to_ms32(ble_npl_time_get());
}

static gatt_write_link_t s_links[CONFIG_BT_NIMBLE_MAX_CONNECTIONS];
static bool              s_links_inited;

static void pump_locked(gatt_write_link_t *lk);

/* ---- entry helpers ------------------------------------------------------- */

/* Map the queue's reason for letting go of an entry onto a host error code,
 * so callers see the same kind of status they would from a real ATT failure. */
static int drop_status(gatt_wq_drop_t reason)
{
    switch (reason) {
    case GATT_WQ_DROP_SUPERSEDED: return BLE_HS_EDONE;      /* not a link fault */
    case GATT_WQ_DROP_OVERFLOW:   return BLE_HS_ENOMEM;
    case GATT_WQ_DROP_FLUSHED:    return BLE_HS_ENOTCONN;
    default:                      return BLE_HS_EUNKNOWN;
    }
}

static void entry_finish(gatt_wq_entry_t *e, int att_status)
{
    if (e->cb) {
        e->cb(e->cb_arg, att_status);
    }
    free(e);
}

/* Run and release every entry the queue handed back. */
static void finish_dropped(uint16_t conn_handle, gatt_wq_entry_t *list)
{
    while (list) {
        gatt_wq_entry_t *next = list->next;
        if (list->drop_reason == GATT_WQ_DROP_OVERFLOW) {
            ESP_LOGW(TAG, "gatt write queue full on conn=%u — dropping attr=%u",
                     conn_handle, list->attr_handle);
        }
        list->next = NULL;
        entry_finish(list, drop_status(list->drop_reason));
        list = next;
    }
}

/* ---- link table (host task only) ----------------------------------------- */

static void links_init_once(void)
{
    if (s_links_inited) return;
    for (int i = 0; i < (int)ARRAY_SIZE(s_links); i++) {
        s_links[i].conn_handle = BLE_HS_CONN_HANDLE_NONE;
        gatt_wq_init(&s_links[i].q);
    }
    s_links_inited = true;
}

static void wdog_fire(struct ble_npl_event *ev);

static gatt_write_link_t *link_find(uint16_t conn_handle)
{
    links_init_once();
    for (int i = 0; i < (int)ARRAY_SIZE(s_links); i++) {
        if (s_links[i].conn_handle == conn_handle) {
            return &s_links[i];
        }
    }
    return NULL;
}

static gatt_write_link_t *link_get(uint16_t conn_handle)
{
    gatt_write_link_t *lk = link_find(conn_handle);
    if (lk) return lk;

    lk = link_find(BLE_HS_CONN_HANDLE_NONE);
    if (!lk) {
        ESP_LOGW(TAG, "gatt write: no free link slot for conn=%u", conn_handle);
        return NULL;
    }
    lk->conn_handle = conn_handle;
    lk->in_flight   = NULL;
    lk->generation++;
    gatt_wq_init(&lk->q);
    if (!lk->wdog_inited) {
        ble_npl_callout_init(&lk->wdog, nimble_port_get_dflt_eventq(),
                             wdog_fire, lk);
        lk->wdog_inited = true;
    }
    return lk;
}

/* ---- transmit / completion ----------------------------------------------- */

static int on_write_done(uint16_t conn_handle, const struct ble_gatt_error *error,
                          struct ble_gatt_attr *attr, void *arg)
{
    int idx = WDONE_IDX(arg);
    if (idx < 0 || idx >= (int)ARRAY_SIZE(s_links)) {
        return 0;
    }
    gatt_write_link_t *lk = &s_links[idx];

    /* Stale: the slot was torn down, rebound, or has nothing outstanding. */
    if (lk->generation != WDONE_GEN(arg) ||
        lk->conn_handle != conn_handle ||
        !lk->in_flight) {
        return 0;
    }

    ble_npl_callout_stop(&lk->wdog);

    gatt_wq_entry_t *e = lk->in_flight;
    lk->in_flight = NULL;

    if (error->status != 0) {
        ESP_LOGW(TAG, "gatt write status=0x%04x conn=%u attr=%u",
                 error->status, conn_handle, attr ? attr->handle : e->attr_handle);
    }
    entry_finish(e, error->status);

    pump_locked(lk);
    return 0;
}

/*
 * (Re)arm the watchdog for the in-flight entry, measured from when that entry
 * actually went on the wire.
 *
 * `to_command_bound` is for a COMMAND landing behind an in-flight PERIODIC: the
 * deadline is pulled in to the command bound, never pushed out, so unrelated
 * traffic can never hand a stuck periodic write a fresh lease.
 */
static void wdog_arm_locked(gatt_write_link_t *lk, bool to_command_bound)
{
    if (!lk->in_flight) {
        return;
    }

    uint32_t budget = (to_command_bound ||
                       lk->in_flight->prio == GATT_WQ_PRIO_COMMAND)
                          ? GATT_WRITE_TIMEOUT_CMD_MS
                          : GATT_WRITE_TIMEOUT_PERIODIC_MS;

    /* Clamp to a whole tick: ble_npl_time_ms_to_ticks32() truncates, so a
     * sub-tick value becomes a 0-tick callout, which is not reliably armed. */
    uint32_t elapsed = npl_now_ms() - lk->in_flight_since;
    uint32_t remain  = (elapsed >= budget) ? 0u : (budget - elapsed);
    if (remain < WDOG_MIN_ARM_MS) {
        remain = WDOG_MIN_ARM_MS;
    }

    ble_npl_callout_stop(&lk->wdog);
    ble_npl_callout_reset(&lk->wdog, ble_npl_time_ms_to_ticks32(remain));
}

static void wdog_fire(struct ble_npl_event *ev)
{
    gatt_write_link_t *lk = ble_npl_event_get_arg(ev);
    if (!lk || !lk->in_flight) return;

    uint16_t conn    = lk->conn_handle;
    uint32_t elapsed = npl_now_ms() - lk->in_flight_since;

    /*
     * A deaf link is dropped by the controller after the supervision timeout
     * and cleaned up by the DISCONNECT handler, so a connection still present
     * here is one whose peer is answering at the link layer: alive, and simply
     * not answering this request.  Record which it was — the two have
     * different causes and the ring is all a field reader gets.
     */
    struct ble_gap_conn_desc desc;
    bool link_up = (ble_gap_conn_find(conn, &desc) == 0);

    ESP_LOGW(TAG,
             "gatt write unanswered after %u ms: conn=%u attr=%u prio=%s (%s) — terminating link",
             (unsigned)elapsed, conn, lk->in_flight->attr_handle,
             lk->in_flight->prio == GATT_WQ_PRIO_COMMAND ? "command" : "periodic",
             link_up ? "link still up — camera alive but unresponsive at ATT"
                     : "link already gone");

    gatt_wq_entry_t *e = lk->in_flight;
    lk->in_flight = NULL;
    entry_finish(e, BLE_HS_ETIMEOUT);

    /* Fail everything still queued so callers (cam_core) retry instead of
     * believing the writes landed. */
    ble_core_gatt_write_flush(conn);

    /* The orphaned NimBLE proc cannot be cancelled, so do not transmit again
     * on this bearer: with the bearer wedged the link is unusable either way,
     * and NimBLE would terminate it itself at 30 s.  Dropping it now hands the
     * slot back to the background scan sooner.  What changed is the deadline
     * that gets us here, not this: see GATT_WRITE_TIMEOUT_PERIODIC_MS. */
    ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
}

/* Send the head of the queue if the bearer is free. */
static void pump_locked(gatt_write_link_t *lk)
{
    while (!lk->in_flight) {
        gatt_wq_entry_t *e = gatt_wq_pop(&lk->q);
        if (!e) {
            return;
        }

        lk->in_flight = e;

        int rc = ble_gattc_write_flat(lk->conn_handle, e->attr_handle,
                                       e->data, e->len, on_write_done,
                                       WDONE_TOKEN(lk - s_links, lk->generation));
        if (rc == 0) {
            lk->in_flight_since = npl_now_ms();
            wdog_arm_locked(lk, false);
            return;
        }

        /* Nothing went on the wire, so the bearer is still free — report this
         * one and take the next.  Looping rather than recursing keeps the
         * stack flat if a whole queue fails at once. */
        ESP_LOGE(TAG, "gatt write failed: conn=%u attr=%u rc=%d",
                 lk->conn_handle, e->attr_handle, rc);
        lk->in_flight = NULL;
        entry_finish(e, rc);
    }
}

/* ---- public entry points ------------------------------------------------- */

/* Carries the entry plus the connection it belongs to across the event hop;
 * the queue entry itself has no conn_handle (the link owns that). */
typedef struct {
    uint16_t         conn_handle;
    gatt_wq_entry_t *entry;
} gatt_write_post_t;

static void do_gatt_write(struct ble_npl_event *ev)
{
    gatt_write_post_t *post = ble_npl_event_get_arg(ev);
    uint16_t           conn = post->conn_handle;
    gatt_wq_entry_t   *e    = post->entry;

    free(post);
    ble_npl_event_deinit(ev);
    free(ev);

    gatt_write_link_t *lk = link_get(conn);
    if (!lk) {
        entry_finish(e, BLE_HS_ENOMEM);
        return;
    }

    /* gatt_wq_push may hand e straight back as overflow, after which it is
     * freed by finish_dropped — read what we need from it first. */
    gatt_wq_prio_t pushed_prio = e->prio;

    gatt_wq_entry_t *dropped = NULL;
    gatt_wq_push(&lk->q, e, &dropped);
    finish_dropped(conn, dropped);

    pump_locked(lk);

    /* Bearer was busy with a periodic write and a command is now waiting on it:
     * hold that write to the command deadline so the generous periodic budget
     * cannot delay a shutter. */
    if (pushed_prio == GATT_WQ_PRIO_COMMAND && lk->in_flight &&
        lk->in_flight->prio == GATT_WQ_PRIO_PERIODIC) {
        wdog_arm_locked(lk, true);
    }
}

esp_err_t ble_core_gatt_write_ex(uint16_t conn_handle, uint16_t attr_handle,
                                  const uint8_t *data, uint16_t len,
                                  ble_core_gatt_prio_t prio,
                                  ble_core_gatt_done_cb_t cb, void *cb_arg)
{
    struct ble_npl_event *ev   = calloc(1, sizeof(*ev));
    gatt_write_post_t    *post = malloc(sizeof(*post));
    gatt_wq_entry_t      *e    = malloc(sizeof(*e) + len);
    if (!ev || !post || !e) {
        free(ev);
        free(post);
        free(e);
        return ESP_ERR_NO_MEM;
    }

    e->next        = NULL;
    e->attr_handle = attr_handle;
    e->len         = len;
    e->prio        = (prio == BLE_CORE_GATT_PRIO_COMMAND) ? GATT_WQ_PRIO_COMMAND
                                                          : GATT_WQ_PRIO_PERIODIC;
    e->drop_reason = GATT_WQ_DROP_NONE;
    e->cb          = cb;
    e->cb_arg      = cb_arg;
    memcpy(e->data, data, len);

    post->conn_handle = conn_handle;
    post->entry       = e;

    ble_npl_event_init(ev, do_gatt_write, post);
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), ev);
    return ESP_OK;
}

esp_err_t ble_core_gatt_write(uint16_t conn_handle, uint16_t attr_handle,
                               const uint8_t *data, uint16_t len)
{
    return ble_core_gatt_write_ex(conn_handle, attr_handle, data, len,
                                  BLE_CORE_GATT_PRIO_COMMAND, NULL, NULL);
}

/* ---- teardown ------------------------------------------------------------ */

void ble_core_gatt_write_flush(uint16_t conn_handle)
{
    gatt_write_link_t *lk = link_find(conn_handle);
    if (!lk) return;

    ble_npl_callout_stop(&lk->wdog);

    finish_dropped(conn_handle, gatt_wq_flush(&lk->q));

    if (lk->in_flight) {
        gatt_wq_entry_t *inf = lk->in_flight;
        lk->in_flight = NULL;
        entry_finish(inf, BLE_HS_ENOTCONN);
    }

    lk->conn_handle = BLE_HS_CONN_HANDLE_NONE;
    lk->generation++;   /* invalidate any completion still in flight */
}
