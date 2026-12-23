#include "ble_core_internal.h"

#include "sdkconfig.h"
#include "nimble/nimble_port.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/util/util.h"
#include "os/os_mbuf.h"
#include "esp_log.h"
#include <stdlib.h>
#include <string.h>

static const char *TAG = "ble_core";

/* ATT MTU ceiling that matches CONFIG_BT_NIMBLE_ATT_PREFERRED_MTU=517.
   Sized to hold the largest known GoPro response (~88 bytes for GetHardwareInfoRsp)
   with headroom to spare. */
#define NOTIFY_BUF_SIZE 517

/* How long a reconnect to a bonded peer may stay unencrypted before it is
   reported as BLE_CORE_BOND_FAIL_NO_RESPONSE and dropped. */
#define BLE_CORE_ENC_TIMEOUT_MS 15000

/* ---------------------------------------------------------------------------
 * Helpers
 * -------------------------------------------------------------------------*/

/*
 * Human-readable HCI disconnect reason.
 *
 * NimBLE reports event->disconnect.reason as a host error code
 * (BLE_HS_HCI_ERR(x) == 0x200 + x), so the raw value printed as a decimal —
 * "reason=574" — told a field reader nothing.  Which code it is matters a lot
 * when diagnosing flakiness, and 0x13 vs 0x16 in particular says WHO hung up:
 *
 *   0x3E  the link-layer connection never established.
 *   0x08  we lost an established link: it went deaf and the supervision
 *         timeout expired (range, radio coexistence, camera crash/battery).
 *   0x13  BLE_ERR_REM_USER_CONN_TERM — the REMOTE side terminated.  The peer
 *         sent LL_TERMINATE_IND; the camera chose to hang up (power-off,
 *         sleep, its own policy).  This code never comes from our own stack.
 *   0x16  BLE_ERR_CONN_TERM_LOCAL — our host terminated a live link, and the
 *         peer acknowledged it.
 *
 * The 0x13 label used to read "remote user or local host", which conflated the
 * two and cost a real diagnosis: a capture showing a camera hanging up on us
 * read as "could have been either".  The distinction is not a guess — it was
 * measured on hardware.  Our own ble_gap_terminate() passes 0x13 as the reason
 * sent TO the peer, but what the LOCAL controller reports for our own
 * termination is 0x16 (observed: a watchdog terminate on a live link reported
 * 0x16 30 ms later).  When we terminate a link the controller has already
 * lost, it reports the real cause instead — 0x08, not 0x16.
 */
static const char *hci_reason_str(uint8_t reason)
{
    switch (reason) {
    case BLE_ERR_UNK_CONN_ID:        return "unknown conn id / cancelled";
    case BLE_ERR_AUTH_FAIL:          return "authentication failure";
    case BLE_ERR_PINKEY_MISSING:     return "PIN or key missing";
    case BLE_ERR_MEM_CAPACITY:       return "memory capacity exceeded";
    case BLE_ERR_CONN_SPVN_TMO:      return "supervision timeout";
    case BLE_ERR_CONN_ESTABLISHMENT: return "connection failed to be established";
    case BLE_ERR_REM_USER_CONN_TERM: return "terminated by remote (the camera hung up)";
    case BLE_ERR_RD_CONN_TERM_RESRCS:return "remote terminated: low resources";
    case BLE_ERR_RD_CONN_TERM_PWROFF:return "remote terminated: powering off";
    case BLE_ERR_CONN_TERM_LOCAL:    return "terminated by local host";
    case BLE_ERR_LMP_LL_RSP_TMO:     return "LL response timeout";
    case BLE_ERR_INSTANT_PASSED:     return "instant passed";
    case BLE_ERR_UNIT_KEY_PAIRING:   return "pairing with unit key unsupported";
    case BLE_ERR_CONN_PARMS:         return "unacceptable connection parameters";
    default:                         return "?";
    }
}

/* Encryption-failure statuses that definitively mean the local LTK is bad.
   Anything else preserves the bond — deleting an LTK requires the user to
   put the camera physically back into pair-mode to recover, so we err on
   "keep" and let the reconnect scan retry on the subsequent disconnect. */
static bool is_bond_invalid_error(int status)
{
    return status == BLE_HS_HCI_ERR(BLE_ERR_AUTH_FAIL)   ||
           status == BLE_HS_HCI_ERR(BLE_ERR_PINKEY_MISSING);
}

/* ---------------------------------------------------------------------------
 * Encryption-timeout guard
 *
 * When a bonded camera reconnects, ble_gap_security_initiate() asks it to
 * resume encryption with the stored key.  If the camera never answers, no
 * ENC_CHANGE event ever arrives and the link would sit unencrypted
 * indefinitely.  One callout per connection catches that: it is armed on
 * CONNECT for peers with a stored bond and stopped on ENC_CHANGE or
 * DISCONNECT.  If it fires, the failure is reported and the link dropped.
 * First-time pairing (no bond yet) is not guarded here — pair_attempt has
 * its own watchdog for that.
 * -------------------------------------------------------------------------*/
typedef struct {
    struct ble_npl_callout co;
    uint16_t               conn_handle;
    ble_addr_t             addr;
    bool                   armed;
} enc_guard_t;

static enc_guard_t s_enc_guards[CONFIG_BT_NIMBLE_MAX_CONNECTIONS];

static void report_bond_failed(ble_addr_t addr, ble_core_bond_fail_reason_t reason)
{
    ESP_LOGW(TAG, "bond failed for %02x:%02x:%02x:%02x:%02x:%02x: %s",
             addr.val[5], addr.val[4], addr.val[3],
             addr.val[2], addr.val[1], addr.val[0],
             reason == BLE_CORE_BOND_FAIL_KEY_REJECTED ? "key rejected"
                                                       : "no response");
    if (g_cbs.on_bond_failed) {
        g_cbs.on_bond_failed(addr, reason);
    }
}

static void enc_guard_fire(struct ble_npl_event *ev)
{
    enc_guard_t *g = ble_npl_event_get_arg(ev);
    if (!g->armed) return;
    g->armed = false;

    struct ble_gap_conn_desc desc;
    if (ble_gap_conn_find(g->conn_handle, &desc) != 0 || desc.sec_state.encrypted) {
        return;   /* link already gone, or encrypted after all */
    }
    ESP_LOGW(TAG, "encryption not established within %d ms: handle=%u — terminating",
             BLE_CORE_ENC_TIMEOUT_MS, g->conn_handle);
    report_bond_failed(g->addr, BLE_CORE_BOND_FAIL_NO_RESPONSE);
    ble_gap_terminate(g->conn_handle, BLE_ERR_REM_USER_CONN_TERM);
}

void ble_core_enc_guard_init(void)
{
    for (int i = 0; i < (int)ARRAY_SIZE(s_enc_guards); i++) {
        s_enc_guards[i].armed = false;
        ble_npl_callout_init(&s_enc_guards[i].co, nimble_port_get_dflt_eventq(),
                             enc_guard_fire, &s_enc_guards[i]);
    }
}

static void enc_guard_arm(uint16_t conn_handle, ble_addr_t addr)
{
    for (int i = 0; i < (int)ARRAY_SIZE(s_enc_guards); i++) {
        enc_guard_t *g = &s_enc_guards[i];
        if (g->armed) continue;
        g->conn_handle = conn_handle;
        g->addr        = addr;
        g->armed       = true;
        ble_npl_callout_reset(&g->co, ble_npl_time_ms_to_ticks32(BLE_CORE_ENC_TIMEOUT_MS));
        return;
    }
    ESP_LOGW(TAG, "no free encryption guard for handle=%u", conn_handle);
}

static void enc_guard_stop(uint16_t conn_handle)
{
    for (int i = 0; i < (int)ARRAY_SIZE(s_enc_guards); i++) {
        enc_guard_t *g = &s_enc_guards[i];
        if (g->armed && g->conn_handle == conn_handle) {
            g->armed = false;
            ble_npl_callout_stop(&g->co);
        }
    }
}

static bool peer_has_bond(const ble_addr_t *peer)
{
    struct ble_store_key_sec   key = { 0 };
    struct ble_store_value_sec val;
    key.peer_addr = *peer;
    return ble_store_read_peer_sec(&key, &val) == 0;
}

/* ---------------------------------------------------------------------------
 * connection_event_cb — handles all GAP lifecycle events for connected peers.
 * Registered as the event_fn argument to ble_gap_connect().
 * Runs on the NimBLE host task.
 * -------------------------------------------------------------------------*/
int connection_event_cb(struct ble_gap_event *event, void *arg)
{
    struct ble_gap_conn_desc desc;

    switch (event->type) {

    /* ---------------------------------------------------------------------- */
    case BLE_GAP_EVENT_CONNECT:
        s_connecting = false;
        if (event->connect.status == 0) {
            ESP_LOGI(TAG, "connected: handle=%u", event->connect.conn_handle);
            /* Only deliver the callback if we can resolve the descriptor —
               guards against a garbage peer_id_addr if the conn vanished. */
            if (ble_gap_conn_find(event->connect.conn_handle, &desc) == 0) {
                /* This peer is reachable again, so retire any BLE_HS_EDONE
                   streak recorded against it. */
                ble_core_edone_streak_reset(&desc.peer_id_addr);
                /* Reconnect to a bonded peer: guard against the camera never
                   answering the encryption request. */
                if (peer_has_bond(&desc.peer_id_addr)) {
                    enc_guard_arm(event->connect.conn_handle, desc.peer_id_addr);
                }
                if (g_cbs.on_connected) {
                    g_cbs.on_connected(event->connect.conn_handle, desc.peer_id_addr);
                }
            } else {
                ESP_LOGW(TAG, "conn_find failed for handle=%u",
                         event->connect.conn_handle);
            }
            /* Immediately attempt to resume encryption using stored LTK,
               or begin first-time SMP pairing if no bond exists. */
            int sec_rc = ble_gap_security_initiate(event->connect.conn_handle);
            if (sec_rc != 0 && sec_rc != BLE_HS_EALREADY) {
                /* No ENC_CHANGE event follows a failed initiate, so the link
                   would sit unencrypted until something times out.  Drop it
                   now so the failure surfaces immediately. */
                ESP_LOGW(TAG, "security initiate failed: handle=%u rc=%d — terminating",
                         event->connect.conn_handle, sec_rc);
                ble_gap_terminate(event->connect.conn_handle,
                                  BLE_ERR_REM_USER_CONN_TERM);
            }
        } else {
            ESP_LOGW(TAG, "connect failed: status=%d", event->connect.status);
            start_scan_if_needed();
        }
        break;

    /* ---------------------------------------------------------------------- */
    case BLE_GAP_EVENT_DISCONNECT: {
        /* reason is BLE_HS_HCI_ERR(hci_code) for controller-reported drops;
           mask to the HCI code for the lookup, and print both. */
        uint8_t hci_reason = (uint8_t)event->disconnect.reason;
        ESP_LOGI(TAG, "disconnected: handle=%u reason=0x%02x (%s) [raw %d]",
                 event->disconnect.conn.conn_handle,
                 hci_reason, hci_reason_str(hci_reason),
                 event->disconnect.reason);
        enc_guard_stop(event->disconnect.conn.conn_handle);
        /* Fail any writes still queued for this link before the higher layer
           tears down its slot, so callers learn the commands never landed. */
        ble_core_gatt_write_flush(event->disconnect.conn.conn_handle);
        /* Fire callback while conn_handle is still valid so the higher layer
           can look up the slot by handle before clearing it. */
        if (g_cbs.on_disconnected) {
            g_cbs.on_disconnected(event->disconnect.conn.conn_handle,
                                  event->disconnect.conn.peer_id_addr,
                                  (uint8_t)event->disconnect.reason);
        }
        s_connecting = false;
        start_scan_if_needed();
        break;
    }

    /* ---------------------------------------------------------------------- */
    case BLE_GAP_EVENT_ENC_CHANGE:
        enc_guard_stop(event->enc_change.conn_handle);
        if (event->enc_change.status == 0) {
            ESP_LOGI(TAG, "encrypted: handle=%u", event->enc_change.conn_handle);
            if (ble_gap_conn_find(event->enc_change.conn_handle, &desc) == 0) {
                if (g_cbs.on_encrypted) {
                    g_cbs.on_encrypted(event->enc_change.conn_handle, desc.peer_id_addr);
                }
            } else {
                ESP_LOGW(TAG, "conn_find failed for handle=%u",
                         event->enc_change.conn_handle);
            }
        } else {
            ESP_LOGW(TAG, "encryption failed: handle=%u status=%d",
                     event->enc_change.conn_handle, event->enc_change.status);
            if (is_bond_invalid_error(event->enc_change.status)) {
                /* Key mismatch — purge bond so the next connection performs
                   fresh SMP pairing rather than re-failing with stale keys. */
                if (ble_gap_conn_find(event->enc_change.conn_handle, &desc) == 0) {
                    ble_addr_t peer = desc.peer_id_addr;
                    ble_gap_unpair(&peer);
                    ESP_LOGW(TAG, "stale bond deleted (key mismatch)");
                    /* Tell the app so it can flag the camera for re-pair.
                       The camera slot itself is never removed here. */
                    report_bond_failed(peer, BLE_CORE_BOND_FAIL_KEY_REJECTED);
                }
            }
            /* Otherwise: bond preserved; the subsequent
               BLE_GAP_EVENT_DISCONNECT will call start_scan_if_needed. */
        }
        break;

    /* ---------------------------------------------------------------------- */
    case BLE_GAP_EVENT_REPEAT_PAIRING:
        /* The ESP32 still has a bond for this peer, but the camera is asking
           to pair again (it lost its keys, e.g. after a camera-side reset).
           Delete our stale bond so NimBLE retries with fresh pairing. */
        if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0) {
            ble_gap_unpair(&desc.peer_id_addr);
        }
        return BLE_GAP_REPEAT_PAIRING_RETRY;

    /* ---------------------------------------------------------------------- */
    case BLE_GAP_EVENT_NOTIFY_RX: {
        uint16_t len = OS_MBUF_PKTLEN(event->notify_rx.om);
        if (len > NOTIFY_BUF_SIZE) {
            ESP_LOGW(TAG, "notify truncated: %u → %u bytes", len, NOTIFY_BUF_SIZE);
            len = NOTIFY_BUF_SIZE;
        }
        uint8_t buf[NOTIFY_BUF_SIZE];
        os_mbuf_copydata(event->notify_rx.om, 0, len, buf);
        if (g_cbs.on_notify_rx) {
            g_cbs.on_notify_rx(event->notify_rx.conn_handle,
                               event->notify_rx.attr_handle, buf, len);
        }
        break;
    }

    default:
        break;
    }
    return 0;
}

/* ---------------------------------------------------------------------------
 * ble_core_purge_unknown_bonds — runs on the NimBLE host task
 *
 * Deletes every bond whose peer is_known_addr() does not recognise.  Matching
 * is by address value (is_known_addr ignores the address type), so no
 * address type needs to be persisted alongside the camera record.
 * -------------------------------------------------------------------------*/
void ble_core_purge_unknown_bonds_now(void)
{
    if (!g_cbs.is_known_addr) {
        return;   /* no way to tell known from stale — keep everything */
    }

    ble_addr_t bonded[CONFIG_BT_NIMBLE_MAX_BONDS];
    int        bond_count = 0;

    int rc = ble_store_util_bonded_peers(bonded, &bond_count,
                                         (int)ARRAY_SIZE(bonded));
    if (rc != 0) {
        ESP_LOGE(TAG, "purge: failed to enumerate bonds rc=%d", rc);
        return;
    }

    int purged = 0;
    for (int i = 0; i < bond_count; i++) {
        if (g_cbs.is_known_addr(bonded[i])) {
            continue;
        }
        ESP_LOGI(TAG, "purging bond for unknown peer %02x:%02x:%02x:%02x:%02x:%02x",
                 bonded[i].val[5], bonded[i].val[4], bonded[i].val[3],
                 bonded[i].val[2], bonded[i].val[1], bonded[i].val[0]);
        /* Also terminates the link if this peer happens to be connected. */
        ble_gap_unpair(&bonded[i]);
        purged++;
    }

    ESP_LOGI(TAG, "bond store: %d bond(s), %d purged, capacity %d",
             bond_count, purged, CONFIG_BT_NIMBLE_MAX_BONDS);
}

static void do_purge_unknown_bonds(struct ble_npl_event *ev)
{
    ble_core_purge_unknown_bonds_now();
    ble_npl_event_deinit(ev);
    free(ev);
}

void ble_core_purge_unknown_bonds(void)
{
    /* Before init there is no event queue — and nothing to purge yet: the
     * store is loaded during init and on_sync purges it then. */
    if (!g_port_initialized) {
        return;
    }
    struct ble_npl_event *ev = calloc(1, sizeof(*ev));
    if (!ev) {
        ESP_LOGW(TAG, "purge: event alloc failed");
        return;
    }
    ble_npl_event_init(ev, do_purge_unknown_bonds, NULL);
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), ev);
}

/* ---------------------------------------------------------------------------
 * ble_core_remove_bond — posted to the NimBLE event queue (thread-safe)
 * -------------------------------------------------------------------------*/
static void do_remove_bond(struct ble_npl_event *ev)
{
    ble_addr_t *addr = ble_npl_event_get_arg(ev);

    struct ble_gap_conn_desc desc;
    if (ble_gap_conn_find_by_addr(addr, &desc) == 0) {
        ble_gap_terminate(desc.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    }
    ble_gap_unpair(addr);
    ESP_LOGI(TAG, "bond removed");

    free(addr);
    ble_npl_event_deinit(ev);
    free(ev);
}

void ble_core_remove_bond(const ble_addr_t *addr)
{
    struct ble_npl_event *ev        = calloc(1, sizeof(*ev));
    ble_addr_t           *addr_copy = malloc(sizeof(*addr_copy));
    if (!ev || !addr_copy) {
        free(ev);
        free(addr_copy);
        return;
    }
    *addr_copy = *addr;
    ble_npl_event_init(ev, do_remove_bond, addr_copy);
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), ev);
}
