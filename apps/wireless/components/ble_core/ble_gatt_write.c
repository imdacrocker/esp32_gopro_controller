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
 *   - Idle bearer (the normal case) transmits immediately, on the same
 *     event-queue hop as before this queue existed.  Measured on a Hero9 and a
 *     Hero7: the 3 s keepalive and 5 s status poll together occupy the busier
 *     link 5.8% of the time, so it is idle ~94%.
 *   - A COMMAND write jumps ahead of any queued PERIODIC write, and discards
 *     queued PERIODIC writes for that connection outright — a keepalive or
 *     status poll is worthless next to a shutter command.
 *   - Worst case a command waits for one in-flight response.  That wait is one
 *     ATT round trip, NOT one connection interval: measured at 75 ms best,
 *     85 ms median, 185 ms worst over 133 samples, i.e. several intervals.
 *     Still an order of magnitude inside GATT_WRITE_TIMEOUT_CMD_MS, and fine
 *     for a shutter.  It is never queued behind more than one request.
 *
 * Against today's behaviour that is a large improvement, because a command
 * that collided used to be dropped silently and not retried for >= 10 s.
 *
 * Those figures are measurements, not estimates.  They were taken by dropping
 * GATT_WRITE_TIMEOUT_PERIODIC_MS below the real round trip on a bench build, so
 * that every periodic write logged its own completion latency, over a 180 s
 * window against two live cameras.  Earlier revisions of this comment claimed
 * "~40 ms round trips", ">95% idle" and "one connection interval, ~30-50 ms";
 * all three were guesses, and the round trip was understated 2-4x.  If you
 * change the cadence or the deadlines, re-measure rather than reusing these.
 *
 * Threading: every queue mutation runs on the NimBLE host task — public entry
 * points post an npl event, and both the completion callback and the watchdog
 * callout already run there.  So the queue needs no lock.
 * -------------------------------------------------------------------------*/

/*
 * How long one request may stay in flight before the link is declared stuck.
 * Must stay well under NimBLE's 30 s proc expiry so we react first.
 *
 * On expiry the bearer stays blocked: NimBLE offers no way to cancel the
 * orphaned proc, so transmitting again would recreate exactly the pipelining
 * this file exists to prevent.  That part is forced on us.  What we do about
 * it is not — see GATT_WRITE_ORPHAN_WINDOW_MS, which is why a periodic
 * deadline no longer ends the link.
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
 *
 * The priority also decides what happens AT the deadline: a command ends the
 * link, a periodic does not.  See GATT_WRITE_ORPHAN_WINDOW_MS.
 */
#define GATT_WRITE_TIMEOUT_CMD_MS       5000
#define GATT_WRITE_TIMEOUT_PERIODIC_MS 12000

/*
 * How long the bearer stays blocked after a PERIODIC write passed its deadline
 * unanswered — the "orphan" window.
 *
 * Raising the periodic deadline to 12 s was not enough.  Over a 4.5 h soak the
 * Hero9 went unanswered past 12 s three times, roughly once every 90 minutes,
 * and every one of those was a link the controller still considered up: we hung
 * up on a healthy camera (reason 0x16) and paid ~70 s of outage for it, which
 * is precisely the periodic drop this was supposed to stop.  Nothing in the log
 * says the camera would not have answered, because we never let it.
 *
 * So at a periodic deadline the write is failed back to its caller — cam_core
 * must not believe it landed — but the link is left alone and the bearer is
 * held against a late answer.  The entry is gone; the proc is not.  Holding the
 * bearer is the whole point: freeing it would let the next keepalive transmit
 * into a bearer the orphaned proc still owns, wedging the link harder than a
 * terminate does.
 *
 * NimBLE resolves the proc itself at BLE_GATTC_UNRESPONSIVE_TIMEOUT_MS = 30 s
 * (ble_gattc.c): ble_gattc_timer() calls the write callback with
 * BLE_HS_ETIMEOUT and then terminates the connection.  So the normal end of an
 * orphan that never clears is NimBLE's, arriving through on_write_done like any
 * other completion.  This callout is only the backstop for an orphan that
 * NimBLE somehow does not resolve, which would otherwise block the bearer for
 * good — deliberately armed a second past NimBLE's deadline so the two do not
 * race, and so the log attributes the outcome to whoever really caused it.
 */
#define GATT_WRITE_ORPHAN_WINDOW_MS    31000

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
    /*
     * Set when a PERIODIC request passed its deadline unanswered: its entry has
     * been failed back to the caller, but NimBLE's proc still owns the bearer,
     * so nothing may be transmitted until that proc resolves.  Mutually
     * exclusive with in_flight — while this is set, in_flight is NULL and
     * pump_locked() declines to send.
     */
    bool                     orphan;
    uint16_t                 orphan_attr;    /* what went unanswered */
    uint32_t                 orphan_since;   /* when it went on the wire */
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

/* gatt_wq_push puts a COMMAND at the head, so the head's priority is the whole
 * answer to "is a command waiting on this bearer". */
static bool command_waiting(const gatt_wq_t *q)
{
    return q->head && q->head->prio == GATT_WQ_PRIO_COMMAND;
}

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
    lk->orphan      = false;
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

    /* Stale: the slot was torn down or rebound under us. */
    if (lk->generation != WDONE_GEN(arg) ||
        lk->conn_handle != conn_handle) {
        return 0;
    }

    /*
     * Nothing in flight, but the bearer is held: this is the answer to a write
     * the watchdog already gave up on.  The status is what tells the cases
     * apart, and the log must not guess between them:
     *
     *   status 0         — the camera answered, late.  The link was healthy all
     *                      along and terminating it would have been wrong.
     *                      This is the whole reason the orphan window exists.
     *   ATT error        — the camera answered, late, with a rejection.  An
     *                      error RESPONSE is still a response: the request was
     *                      received and the proc completed normally, so this is
     *                      a late answer too, not a failure of the link.  (A
     *                      Hero7 refusing setting 178 is a real example.)
     *   BLE_HS_ETIMEOUT  — NimBLE reached its own 30 s proc expiry and failed
     *                      the write for us; it terminates the connection
     *                      immediately after this returns.  This is the only
     *                      case in which NimBLE is the one hanging up.
     *   BLE_HS_ENOTCONN  — the link is already going away and NimBLE is failing
     *                      the outstanding proc on the way out.  Usually that
     *                      is OUR terminate, from the command collision below;
     *                      on the bench every one of these landed 50-170 ms
     *                      after it.  A remote hang-up or a supervision timeout
     *                      arrives the same way.
     *
     * Every case leaves the proc finished, so the bearer is free.  The two
     * answers earn a pump — the camera responded, so queued work can go out
     * immediately rather than waiting for the next push to move it.  The other
     * two do not: the link is already going away and another write would just
     * be flushed again.
     *
     * An unrecognised status is reported without attributing a cause.  Guessing
     * is what this split exists to stop.
     */
    if (!lk->in_flight) {
        if (lk->orphan) {
            uint32_t waited    = npl_now_ms() - lk->orphan_since;
            uint16_t late_attr = lk->orphan_attr;

            ble_npl_callout_stop(&lk->wdog);
            lk->orphan = false;

            uint16_t st = error->status;

            if (st == 0) {
                ESP_LOGW(TAG, "gatt write answered late after %u ms: conn=%u "
                              "attr=%u — camera was alive, the link was worth keeping",
                         (unsigned)waited, conn_handle, late_attr);
                pump_locked(lk);
            } else if (st >= BLE_HS_ERR_ATT_BASE && st < BLE_HS_ERR_HCI_BASE) {
                ESP_LOGW(TAG, "gatt write rejected late after %u ms: conn=%u "
                              "attr=%u status=0x%04x — camera answered with an ATT "
                              "error, so the link was worth keeping",
                         (unsigned)waited, conn_handle, late_attr, st);
                pump_locked(lk);
            } else if (st == BLE_HS_ETIMEOUT) {
                ESP_LOGW(TAG, "gatt write orphan expired after %u ms: conn=%u "
                              "attr=%u — nimble hit its own 30 s proc timeout and "
                              "is terminating the link",
                         (unsigned)waited, conn_handle, late_attr);
            } else if (st == BLE_HS_ENOTCONN) {
                ESP_LOGW(TAG, "gatt write orphan released after %u ms: conn=%u "
                              "attr=%u — the link is going away, so nimble failed "
                              "the proc on the way out",
                         (unsigned)waited, conn_handle, late_attr);
            } else {
                ESP_LOGW(TAG, "gatt write orphan ended after %u ms: conn=%u "
                              "attr=%u status=0x%04x — unrecognised status, cause "
                              "not attributed",
                         (unsigned)waited, conn_handle, late_attr, st);
            }
        }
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
 * Arm the callout to fire `budget` ms after `since`.
 *
 * Clamped to a whole tick: ble_npl_time_ms_to_ticks32() truncates, so a
 * sub-tick value becomes a 0-tick callout, which is not reliably armed.
 */
static void wdog_arm_at(gatt_write_link_t *lk, uint32_t since, uint32_t budget)
{
    uint32_t elapsed = npl_now_ms() - since;
    uint32_t remain  = (elapsed >= budget) ? 0u : (budget - elapsed);
    if (remain < WDOG_MIN_ARM_MS) {
        remain = WDOG_MIN_ARM_MS;
    }

    ble_npl_callout_stop(&lk->wdog);
    ble_npl_callout_reset(&lk->wdog, ble_npl_time_ms_to_ticks32(remain));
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

    wdog_arm_at(lk, lk->in_flight_since, budget);
}

static void wdog_fire(struct ble_npl_event *ev)
{
    gatt_write_link_t *lk = ble_npl_event_get_arg(ev);
    if (!lk) return;

    uint16_t                 conn = lk->conn_handle;
    struct ble_gap_conn_desc desc;

    /*
     * Backstop: an orphan outlived even NimBLE's own proc expiry, which should
     * have come back through on_write_done.  Nothing is going to free this
     * bearer, so the link really is finished — end it rather than leave the
     * camera permanently mute.
     */
    if (!lk->in_flight) {
        if (lk->orphan) {
            uint32_t waited = npl_now_ms() - lk->orphan_since;
            ESP_LOGW(TAG, "gatt write orphan never resolved after %u ms: conn=%u "
                          "attr=%u — nimble did not expire it; terminating link",
                     (unsigned)waited, conn, lk->orphan_attr);
            lk->orphan = false;
            if (ble_gap_conn_find(conn, &desc) == 0) {
                ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
            }
        }
        return;
    }

    uint32_t elapsed     = npl_now_ms() - lk->in_flight_since;
    uint16_t attr        = lk->in_flight->attr_handle;
    bool     is_command  = (lk->in_flight->prio == GATT_WQ_PRIO_COMMAND);
    bool     cmd_waiting = command_waiting(&lk->q);

    /*
     * A deaf link is dropped by the controller after the supervision timeout
     * and cleaned up by the DISCONNECT handler, so a connection still present
     * here is one whose peer is answering at the link layer: alive, and simply
     * not answering this request.  Record which it was — the two have
     * different causes and the ring is all a field reader gets.
     */
    bool link_up = (ble_gap_conn_find(conn, &desc) == 0);

    /*
     * Nothing is waiting on a periodic write and the camera is demonstrably
     * still there, so there is nothing to be gained by hanging up on it.  Fail
     * the write back to its caller and hold the bearer instead: if the answer
     * turns up late, on_write_done says so and the link was never in trouble.
     */
    if (!is_command && !cmd_waiting && link_up) {
        gatt_wq_entry_t *e = lk->in_flight;

        ESP_LOGW(TAG,
                 "gatt write unanswered after %u ms: conn=%u attr=%u prio=periodic "
                 "(link still up — camera alive but unresponsive at ATT) — failing the "
                 "write, holding the bearer for a late answer",
                 (unsigned)elapsed, conn, attr);

        /* Set the blocked state before running the caller's callback: it may
         * queue another write, and that must not find a free bearer. */
        lk->in_flight    = NULL;
        lk->orphan       = true;
        lk->orphan_attr  = attr;
        lk->orphan_since = lk->in_flight_since;

        entry_finish(e, BLE_HS_ETIMEOUT);

        /* Queued periodics stay queued, and they do accumulate: only a
         * COMMAND push discards them.  Across a blocked window the keepalive
         * (3 s, and it self-skips when other traffic went out) and the status
         * poll (5 s) fill the queue to GATT_WQ_DEPTH, after which the excess
         * sheds as overflow with a warning apiece.  Harmless: both payloads
         * are fixed and repeat, so a dropped copy costs nothing.  Whatever is
         * still queued drains when the bearer frees. */
        wdog_arm_at(lk, lk->orphan_since, GATT_WRITE_ORPHAN_WINDOW_MS);
        return;
    }

    ESP_LOGW(TAG,
             "gatt write unanswered after %u ms: conn=%u attr=%u prio=%s (%s) — terminating link",
             (unsigned)elapsed, conn, attr,
             is_command ? "command" : "periodic",
             !link_up    ? "link already gone"
             : is_command ? "link still up — a late shutter is worthless"
                          : "link still up — but a command is waiting and the bearer is stuck");

    gatt_wq_entry_t *e = lk->in_flight;
    lk->in_flight = NULL;
    entry_finish(e, BLE_HS_ETIMEOUT);

    /* Fail everything still queued so callers (cam_core) retry instead of
     * believing the writes landed. */
    ble_core_gatt_write_flush(conn);

    /* The orphaned NimBLE proc cannot be cancelled and the link is going away
     * anyway, so dropping it now hands the slot back to the background scan
     * sooner than NimBLE's own 30 s would. */
    ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
}

/* Send the head of the queue if the bearer is free. */
static void pump_locked(gatt_write_link_t *lk)
{
    /* Held by an orphaned proc that NimBLE will not let us cancel.  The bearer
     * is not ours to use until that proc resolves; transmitting now would put
     * two requests on one bearer, which is what this file exists to prevent. */
    if (lk->orphan) {
        return;
    }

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

    /*
     * Bearer is held by an orphaned write and a command now needs it.  There is
     * one bearer and the orphan cannot be cancelled, so the command cannot be
     * served on this link at all; waiting out the orphan window would blow the
     * latency contract for a shutter that is worthless late.  End the link —
     * the caller gets ENOTCONN from the flush and retries on the reconnect.
     *
     * The orphan state is deliberately left set here, rather than cleared with
     * the terminate.  The invariant it protects is "never transmit while a proc
     * is outstanding" — NOT "never transmit before the flush".  Nothing on this
     * path can know the proc has finished, so the bearer must stay blocked
     * until something does: either the DISCONNECT flush, or a late answer.
     *
     * A late answer landing between this terminate and the DISCONNECT event is
     * therefore allowed to clear the orphan and pump, and on the bench it does.
     * That is correct, not a leak: the proc completing is precisely what frees
     * the bearer, so the queued command goes onto a free bearer and nothing is
     * pipelined.  It is also the better outcome for the shutter — the write is
     * attempted instead of being failed on principle.  If the link is already
     * gone the stack answers ENOTCONN and the caller is told, exactly as it
     * would be from the flush; if the terminate has not landed yet the write
     * can still succeed.  Enforcing the stricter reading would buy nothing and
     * would suppress a shutter that can actually work.
     */
    if (pushed_prio == GATT_WQ_PRIO_COMMAND && lk->orphan) {
        ESP_LOGW(TAG, "command queued while the bearer is held by an unanswered "
                      "write (attr=%u, %u ms): conn=%u — terminating link",
                 lk->orphan_attr, (unsigned)(npl_now_ms() - lk->orphan_since), conn);
        ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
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

    /* The link is gone, so the proc behind any orphan is gone with it. */
    lk->orphan = false;

    lk->conn_handle = BLE_HS_CONN_HANDLE_NONE;
    lk->generation++;   /* invalidate any completion still in flight */
}
