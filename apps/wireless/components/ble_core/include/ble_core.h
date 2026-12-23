#pragma once

#include "esp_err.h"
#include "host/ble_hs.h"

/*
 * Callback types — all fire on the NimBLE host task.
 * Implementations must not block indefinitely.
 */
typedef void (*ble_core_on_disc_cb_t)(ble_addr_t addr, int8_t rssi,
                                      const uint8_t *data, int len);
typedef void (*ble_core_on_connected_cb_t)(uint16_t conn_handle, ble_addr_t addr);
typedef void (*ble_core_on_encrypted_cb_t)(uint16_t conn_handle, ble_addr_t addr);
typedef void (*ble_core_on_disconnected_cb_t)(uint16_t conn_handle, ble_addr_t addr,
                                               uint8_t reason);
typedef void (*ble_core_on_notify_rx_cb_t)(uint16_t conn_handle, uint16_t attr_handle,
                                            const uint8_t *data, uint16_t len);

/* Returns true if addr belongs to a known (paired) camera — gates auto-reconnect. */
typedef bool (*ble_core_is_known_addr_cb_t)(ble_addr_t addr);

/* Returns true if any paired camera is currently disconnected — gates background scan. */
typedef bool (*ble_core_has_disconnected_cameras_cb_t)(void);

/*
 * Returns true if the system is in shutdown mode (SHUTTING_DOWN or COMPLETE).
 * When true, ble_core suppresses background reconnect scans and connection
 * attempts so cameras aren't redialed mid-shutdown.  Nullable — when NULL
 * the gate is treated as "not shutting down".  See docs/design/shutdown.md §7.
 */
typedef bool (*ble_core_is_shutdown_active_cb_t)(void);

/*
 * Why a reconnect to an already-bonded camera could not be encrypted.
 *   KEY_REJECTED — the camera refused our stored key (AUTH_FAIL /
 *                  PINKEY_MISSING).  Almost always means the camera forgot
 *                  us, e.g. after "Reset Connections".  ble_core deletes the
 *                  local bond in this case.
 *   NO_RESPONSE  — the link came up but encryption did not complete within
 *                  BLE_CORE_ENC_TIMEOUT_MS.  The bond is kept.
 */
typedef enum {
    BLE_CORE_BOND_FAIL_KEY_REJECTED = 1,
    BLE_CORE_BOND_FAIL_NO_RESPONSE  = 2,
} ble_core_bond_fail_reason_t;

/* Fires on the NimBLE host task, only for peers that had a stored bond when
 * the link came up (i.e. reconnects, never first-time pairing).  Nullable. */
typedef void (*ble_core_on_bond_failed_cb_t)(ble_addr_t addr,
                                              ble_core_bond_fail_reason_t reason);

/*
 * Returns false to stop the background scan from auto-connecting to a known
 * peer (e.g. one flagged as needing re-pair).  Nullable — NULL means every
 * known peer is reconnected.  Unlike is_known_addr this does not affect the
 * bond purge.
 */
typedef bool (*ble_core_should_reconnect_cb_t)(ble_addr_t addr);

/*
 * Returns true if the application already holds a working link to this peer:
 * its slot reads connected or ready, i.e. the camera is one we are talking to
 * right now, not one waiting to be redialled.  Nullable — NULL means ble_core
 * cannot tell, and falls back to NimBLE's own view of the host connection.
 *
 * Two things need this answer, both in the background-reconnect path:
 *
 *   1. A GoPro refreshes its BLE advertising when its recording state changes,
 *      so a camera that is connected and mid-command emits a short burst of
 *      advertisements.  Without this gate the scanner treats that burst as a
 *      camera asking to be reconnected and calls ble_gap_connect() on a link
 *      it is already using.
 *
 *   2. That connect is refused with BLE_HS_EDONE, and the EDONE recovery
 *      terminates the host connection object behind the refusal.  That is the
 *      right move for an orphaned link — the condition it was written for —
 *      and exactly the wrong one for a live link: observed on hardware as a
 *      self-inflicted disconnect about 1 s after every shutter command, each
 *      costing ~6 s of reconnect during which the camera reads DISCONNECTED on
 *      CAN while it is in fact still recording.
 *
 * NimBLE's own connection list cannot answer this: it holds an object in both
 * cases, which is what made the two indistinguishable.  Only the application
 * knows whether that object is still in service.
 */
typedef bool (*ble_core_is_peer_linked_cb_t)(ble_addr_t addr);

typedef struct {
    ble_core_on_disc_cb_t                   on_disc;
    ble_core_on_connected_cb_t              on_connected;
    ble_core_on_encrypted_cb_t              on_encrypted;
    ble_core_on_disconnected_cb_t           on_disconnected;
    ble_core_on_notify_rx_cb_t              on_notify_rx;
    ble_core_is_known_addr_cb_t             is_known_addr;
    ble_core_has_disconnected_cameras_cb_t  has_disconnected_cameras;
    ble_core_is_shutdown_active_cb_t        is_shutdown_active;
    ble_core_on_bond_failed_cb_t            on_bond_failed;
    ble_core_should_reconnect_cb_t          should_reconnect;
    ble_core_is_peer_linked_cb_t            is_peer_linked;
} ble_core_callbacks_t;

/*
 * Must be called before ble_core_init().
 * Callbacks are copied by value; caller does not need to keep the struct alive.
 * All fields are optional (NULL-safe).
 */
void ble_core_register_callbacks(const ble_core_callbacks_t *cbs);

/*
 * Initialises the NimBLE host and starts the BLE host task on core 1.
 * on_sync fires asynchronously once the stack is ready and triggers the
 * background reconnect scan automatically.
 */
void ble_core_init(void);

/*
 * Start a user-initiated discovery scan.
 * All advertisements are forwarded to on_disc for timeout_ms milliseconds.
 * Cancels any running background scan first.
 * Safe to call from any task — routed through the NimBLE event queue.
 */
void ble_core_start_discovery(int timeout_ms);

/*
 * Cancel a running discovery scan and resume the background scan if needed.
 * Safe to call from any task.
 */
void ble_core_stop_discovery(void);

/*
 * Initiate a connection to addr.
 * Cancels any running scan first.
 * Safe to call from any task — routed through the NimBLE event queue.
 */
esp_err_t ble_core_connect_by_addr(const ble_addr_t *addr);

/*
 * Relative urgency of a GATT write.  An ATT bearer carries one outstanding
 * request at a time, so writes to the same connection are serialized; this
 * says who goes first.
 *
 *   COMMAND  — control traffic the user or the CAN bus asked for (shutter
 *              above all).  Jumps ahead of anything queued, and discards
 *              queued PERIODIC writes for that connection.
 *   PERIODIC — housekeeping that repeats anyway (keepalive, status poll).
 *              Never delays a COMMAND, and is dropped rather than queued when
 *              a command is waiting.
 */
typedef enum {
    BLE_CORE_GATT_PRIO_PERIODIC = 0,
    BLE_CORE_GATT_PRIO_COMMAND  = 1,
} ble_core_gatt_prio_t;

/*
 * Write completion.  Fires on the NimBLE host task, exactly once per accepted
 * write.  att_status is 0 when the camera acked; non-zero covers both ATT
 * error responses and local failures (link gone, queue overflow, no response
 * within the write timeout).  A non-zero status means the bytes did NOT reach
 * the camera — callers must not treat the commanded state as applied.
 */
typedef void (*ble_core_gatt_done_cb_t)(void *arg, int att_status);

/*
 * ATT Write Request (write-WITH-response). The OpenGoPro command/settings/query
 * characteristics are declared "Write", and Hero13+ silently drop Write Commands
 * on those handles — so this issues a Write Request. GoPro responses still arrive
 * via notifications; the ATT write response only confirms receipt.
 *
 * Writes to one connection are serialized: at most one request is in flight,
 * the rest wait in a short per-connection queue.  An idle bearer — the normal
 * case — transmits immediately.
 *
 * Non-blocking from the caller's view — queued to the NimBLE host task, so it is
 * safe to call from any task. See ble_gatt_write.c.
 *
 * This short form is COMMAND priority with no completion callback, which is
 * what every control command wants.  Returning ESP_OK only means the write was
 * accepted for transmission; use ble_core_gatt_write_ex() when you need to
 * know whether it actually landed.
 */
esp_err_t ble_core_gatt_write(uint16_t conn_handle, uint16_t attr_handle,
                               const uint8_t *data, uint16_t len);

/*
 * As ble_core_gatt_write(), with explicit priority and an optional completion
 * callback (both NULL-safe).  cb_arg must stay valid until cb fires.
 */
esp_err_t ble_core_gatt_write_ex(uint16_t conn_handle, uint16_t attr_handle,
                                  const uint8_t *data, uint16_t len,
                                  ble_core_gatt_prio_t prio,
                                  ble_core_gatt_done_cb_t cb, void *cb_arg);

/*
 * Delete every NimBLE bond whose peer the is_known_addr callback does not
 * recognise (i.e. bonds left behind by cameras that are no longer in
 * camera_manager).  Matching is by address value, like is_known_addr.
 *
 * The bond store holds only CONFIG_BT_NIMBLE_MAX_BONDS entries, and NimBLE
 * refuses to start pairing with a new peer once it is full, so stale bonds
 * must not be allowed to accumulate.
 *
 * Runs automatically once the host syncs (the store is only loaded from NVS
 * during ble_core_init, so it cannot run earlier).  Call it again after a
 * camera is removed.  Safe to call from any task — posted to the NimBLE
 * event queue; a no-op before ble_core_init().  No-op if is_known_addr is
 * NULL.
 */
void ble_core_purge_unknown_bonds(void);

/*
 * Terminate the active connection to addr (if any) and delete its bond.
 * Safe to call from any task — posted to the NimBLE event queue.
 * Caller must remove the camera from camera_manager BEFORE calling this so
 * that is_known_addr returns false and the disconnect handler does not
 * trigger an automatic reconnect.
 */
void ble_core_remove_bond(const ble_addr_t *addr);

/*
 * Resume the background reconnect scan if any paired camera is still
 * disconnected.  No-op if a connect attempt is in progress, a discovery
 * scan is running, or has_disconnected_cameras() returns false.
 *
 * Intended call site: after a successful first-camera readiness milestone
 * (e.g. all CCCDs subscribed) so the controller can begin looking for
 * additional configured cameras without contending with the in-progress
 * pairing/discovery traffic.
 *
 * Must be called from the NimBLE host task (e.g. a NimBLE callback).
 */
void ble_core_resume_background_scan(void);
