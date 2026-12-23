/*
 * open_gopro_ble_internal.h — Private shared types and declarations.
 *
 * Not part of the public include path.  Only included by the .c files inside
 * this component.
 */
#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include "esp_timer.h"
#include "host/ble_hs.h"
#include "open_gopro_ble.h"
#include "open_gopro_ble_spec.h"
#include "camera_manager.h"
#include "ble_core.h"

/* ---- GATT handle table (one per connected slot) -------------------------- */

typedef struct {
    uint16_t cmd_write;
    uint16_t cmd_resp_notify;
    uint16_t settings_write;
    uint16_t settings_resp_notify;
    uint16_t query_write;
    uint16_t query_resp_notify;
    uint16_t nw_mgmt_write;
    uint16_t nw_mgmt_resp_notify;
    uint16_t wifi_ap_state_indicate;  /* GP-0005, separate GP-0001 service */
    uint16_t wifi_ap_ssid;            /* GP-0002, encryption-required Read */
    uint16_t wifi_ap_password;        /* GP-0003, encryption-required Read */
} gopro_gatt_handles_t;

/* ---- Per-camera driver context (§15.4) ----------------------------------- */

typedef struct {
    uint16_t             conn_handle;
    uint8_t              mac[6];   /* the camera this context belongs to */
    int                  slot;     /* its current slot number; changes when
                                      cameras are removed or reordered */
    gopro_gatt_handles_t gatt;
    uint16_t             negotiated_mtu;

    /* Readiness poll (GetHardwareInfo until status=0).
     *
     * readiness_polling, cam_ctrl_pending, and third_party_pending below are
     * atomic_bool because each is read+cleared by two tasks racing each other:
     * the response handler runs on the NimBLE host task (core 1) when a notify
     * arrives, while the corresponding timeout callback runs on the esp_timer
     * task (core 0).  Without atomic exchange both can pass the gate and both
     * call the completion path, producing duplicate state transitions.
     * Callers use atomic_exchange(&flag, false) at the claim point — exactly
     * one caller observes a true→false transition and proceeds. */
    atomic_bool        readiness_polling;
    uint8_t            readiness_retry_count;
    esp_timer_handle_t readiness_timer;

    /* SetCameraControlStatus(EXTERNAL) handshake — arms after readiness,
     * gates the rest of the connection sequence on the response or timeout. */
    atomic_bool        cam_ctrl_pending;
    esp_timer_handle_t cam_ctrl_timer;

    /* SetThirdPartyClient handshake — arms before cam_ctrl, gates the rest
     * of the sequence on a TLV response (cmd 0x50) or timeout. */
    atomic_bool        third_party_pending;
    esp_timer_handle_t third_party_timer;

    /* SetDateTime deferred-send flag — set when readiness completes but UTC
     * is not yet session-synced.  open_gopro_ble_sync_time_all() consumes
     * this flag and sends SetDateTime when UTC arrives. */
    bool datetime_pending_utc;

    /* BLE keepalive timer (3 s) */
    esp_timer_handle_t keepalive_timer;

    /*
     * Link-health accounting for the keepalive stream.  Individual acks are
     * logged at VERBOSE (they were flooding the diagnostic ring); instead the
     * keepalive timer emits one summary line per
     * GOPRO_KEEPALIVE_SUMMARY_PERIOD fires, and query.c warns immediately on a
     * non-zero ack status.  ka_sent/ka_acked are reset at each summary;
     * Written from the esp_timer task (sent) and the NimBLE host task (acked);
     * both are single-writer per field, and the summary is diagnostic only, so
     * no lock is taken.
     */
    uint16_t ka_sent;
    uint16_t ka_acked;
    uint16_t ka_summary_tick;

    /*
     * esp_timer_get_time() of the most recent completed write on this link.
     * Any command resets the camera's inactivity timer, so the keepalive is
     * skipped when a write landed within the last keepalive period.  See
     * gopro_keepalive_note_write().
     */
    int64_t  last_write_us;

    /* Recording-status poll (GetStatusValue every GOPRO_STATUS_POLL_INTERVAL_MS).
     * Armed as a one-shot with a per-slot skew first, then promoted to periodic
     * on its first fire — see gopro_status_poll_start(). */
    esp_timer_handle_t status_poll_timer;
    bool               status_poll_periodic;

    /* Cached recording status — updated by status response handler;
     * read by driver vtable get_recording_status (no lock — single
     * 4-byte enum write on Xtensa LX7 is atomic). */
    camera_recording_status_t cached_status;

    /* ---- Cached telemetry (camera-telemetry.md §7) ----------------------
     *
     * Written by gopro_status_handle_response() on the NimBLE host task;
     * read by drv_get_telemetry from whichever task is packing a CAN frame
     * (can_manager's TX timer) or serving the web UI.  Genuinely
     * cross-task, hence _Atomic per field rather than the bare enum write
     * cached_status gets away with.
     *
     * Each field is independent and relaxed with respect to the others: a
     * reader can see a battery percentage from one poll beside a remaining
     * time from the next.  That is accepted deliberately — these are
     * 5 s-cadence environmental readings, not a transaction, and the
     * alternative is a lock on the BLE notify path.
     *
     * MUST be initialised to the unknown sentinels, not zeroed: zero means
     * "0% battery, 0 minutes left, card OK", which reads as an emergency
     * rather than as absent data.  Three places do this — open_gopro_ble_init,
     * ctx_create and drv_teardown — and all three must stay in step.
     */
    _Atomic uint8_t  tele_batt_pct;    /* status 70, or CAMERA_BATT_PCT_UNKNOWN */
    _Atomic uint8_t  tele_batt_bars;   /* status 2 level, or CAMERA_BATT_BARS_UNKNOWN */
    atomic_bool      tele_charging;    /* status 2 == 4 */
    atomic_bool      tele_no_battery;  /* status 1 == 0; false if never reported */
    atomic_bool      tele_overheating; /* status 6 */
    atomic_bool      tele_cold;        /* status 85 */
    _Atomic uint8_t  tele_sd_state;    /* camera_sd_state_t from status 33 */
    _Atomic uint16_t tele_rec_min;     /* status 35, or CAMERA_REC_MIN_UNKNOWN */
    _Atomic uint8_t  tele_gps;         /* camera_gps_state_t from status 68 */

    /*
     * Bitmask of which telemetry statuses this camera has ever reported, for
     * bring-up diagnostics: generations differ in what they answer, and the
     * cheapest way to find out is to log what actually arrived.  Logged once
     * per newly-seen status, so the log ends up with one line per camera
     * naming its real telemetry surface.  Diagnostic only — nothing branches
     * on it.
     */
    _Atomic uint8_t  tele_seen_mask;

    /*
     * Link epoch — tags every NimBLE GATT callback this component issues.
     *
     * NimBLE has no public "cancel a pending proc" API, and conn handles are
     * reused aggressively (the same handle comes back on nearly every
     * reconnect), so a callback issued for a link that has since dropped is
     * indistinguishable from a live one by conn_handle alone.  Such a
     * callback used to drive the discovery chain in gatt.c forward against
     * the *new* link's freshly reset state: it advanced the per-slot
     * cursors, reached "all CCCDs subscribed (0)" with an empty handle
     * table, started readiness polling and resumed the background scan
     * early, and put a second ATT request on a bearer that already had one
     * outstanding — which the camera answered with "invalid handle", after
     * which we terminated the link ourselves.  Seen on a Hero9 whose
     * battery was pulled and reinserted: it cost one extra ~20 s reconnect
     * cycle.
     *
     * Every ble_gattc_* call here passes GOPRO_GATT_TOKEN(ctx) as its
     * cb_arg instead of ctx, and the callback resolves it through
     * gopro_gatt_ctx_from_token(), which drops anything whose epoch or
     * conn_handle no longer matches.  Bumped on disconnect and at the start
     * of each discovery run.  Same idea as the generation tag in
     * ble_gatt_write.c and the one in pair_complete.c.
     */
    uint32_t link_epoch;
} gopro_ble_ctx_t;

/* Bits for tele_seen_mask.  All eight are now in use: widen the mask before
 * adding another status. */
#define GOPRO_TELE_SEEN_BARS        0x01u
#define GOPRO_TELE_SEEN_OVERHEAT    0x02u
#define GOPRO_TELE_SEEN_SD          0x04u
#define GOPRO_TELE_SEEN_REMAINING   0x08u
#define GOPRO_TELE_SEEN_BATT_PCT    0x10u
#define GOPRO_TELE_SEEN_COLD        0x20u
#define GOPRO_TELE_SEEN_PRESENT     0x40u
#define GOPRO_TELE_SEEN_GPS         0x80u

/* Sentinel for "no connection" */
#define GOPRO_CONN_NONE  BLE_HS_CONN_HANDLE_NONE

/* ---- GATT callback token (see link_epoch above) -------------------------- */

/*
 * A NimBLE callback carries one void* of context, so pack (index, epoch) into
 * it rather than handing out the context pointer itself.  4 bits of index
 * covers CAMERA_MAX_SLOTS many times over; the rest is the epoch.
 *
 * The s_ctx[] index, not ctx->slot: slot numbers are rewritten under us when
 * cam_core compacts or reorders its slots, and a token naming a renumbered
 * slot would resolve to a different camera's context.  gopro_ctx_index()
 * returns -1 for a pointer outside the table, which packs as 0x0F and
 * resolves back to NULL — i.e. the callback is dropped, which is the safe
 * direction.
 */
#define GOPRO_GATT_TOKEN(ctx) \
    ((void *)(uintptr_t)(((uint32_t)(ctx)->link_epoch << 4) | \
                         ((uint32_t)gopro_ctx_index(ctx) & 0x0Fu)))

/*
 * Resolve a cb_arg token back to its context, or NULL when the callback
 * belongs to a link that has since gone away.  conn_handle is the one NimBLE
 * handed the callback.  Implemented in gatt.c.
 */
gopro_ble_ctx_t *gopro_gatt_ctx_from_token(uint16_t conn_handle, void *token);

/*
 * True when a callback status means the bearer itself is gone, so continuing
 * a callback chain would only queue requests this link cannot carry — and,
 * worse, could leave one pending for the next link to transmit.  Callers
 * abandon the chain; the GAP disconnect handler right behind it does the
 * teardown.
 */
static inline bool gopro_gatt_link_is_gone(int status)
{
    return status == BLE_HS_ENOTCONN || status == BLE_HS_ETIMEOUT;
}

/* ---- Context management (driver.c) --------------------------------------- */

/*
 * Returns the context of the camera with this MAC, giving it an unused one if
 * it has none yet.  A camera keeps the same context until it is removed.
 * Returns NULL if other cameras are using them all.  There is deliberately no
 * lookup by slot number: slots are renumbered, contexts are not.
 */
gopro_ble_ctx_t *gopro_ctx_for_mac(const uint8_t mac[6]);

/* Returns ctx whose conn_handle matches, or NULL. */
gopro_ble_ctx_t *gopro_ctx_by_conn(uint16_t conn_handle);

/*
 * Position of ctx in the driver's context table, and the reverse lookup.
 * Stable across slot renumbering, unlike ctx->slot — see GOPRO_GATT_TOKEN.
 * gopro_ctx_index returns -1 for a pointer that is not in the table;
 * gopro_ctx_by_index returns NULL for an out-of-range index.
 */
int              gopro_ctx_index(const gopro_ble_ctx_t *ctx);
gopro_ble_ctx_t *gopro_ctx_by_index(int idx);

/*
 * Look up the advertised name captured during discovery for a given MAC.
 * Copies into `out` (NUL-terminated, truncated if needed) and returns true on
 * hit; returns false if no matching discovery record is cached.
 */
bool open_gopro_ble_lookup_disc_name(const uint8_t mac[6], char *out, size_t out_len);

/* ---- GATT discovery (gatt.c) --------------------------------------------- */

/* Start MTU exchange + characteristic discovery.  Called from pairing.c. */
void gopro_gatt_start_discovery(gopro_ble_ctx_t *ctx);

/* ---- Readiness poll (readiness.c) ---------------------------------------- */

/* Begin sending GetHardwareInfo; arms readiness_timer. */
void gopro_readiness_start(gopro_ble_ctx_t *ctx);

/* Stop and delete the readiness timer.  Safe if timer was never started. */
void gopro_readiness_cancel(gopro_ble_ctx_t *ctx);

/* ---- Keepalive bookkeeping (control.c) ----------------------------------- */

/*
 * Record that a write to this link completed, so the next keepalive can be
 * skipped as redundant.  Safe to call from any task.
 */
void gopro_keepalive_note_write(gopro_ble_ctx_t *ctx);

/* Record a keepalive ack (status 0 = ok).  Called from query.c. */
void gopro_keepalive_note_ack(gopro_ble_ctx_t *ctx, uint8_t status);

/*
 * Called by query.c when the SetCameraControlStatus response arrives
 * (Feature 0xF1, Action 0xE9).  Also called by the timeout timer.
 * Advances to camera-ready state.
 */
void gopro_readiness_handle_cam_ctrl_acked(gopro_ble_ctx_t *ctx, uint8_t result);

/*
 * Called by query.c when the SetThirdPartyClient TLV response arrives
 * (cmd_id 0x50).  Stops the wait timer and advances the connection sequence:
 *  - legacy-BLE cameras skip SetCameraControlStatus and go straight to ready
 *  - other cameras proceed into the SetCameraControlStatus handshake
 */
void gopro_readiness_handle_third_party_acked(gopro_ble_ctx_t *ctx, uint8_t status);

/* ---- Control (control.c) ------------------------------------------------- */

/* Send SetDateTime to a connected slot.  Best-effort, no retry on failure. */
void gopro_control_set_datetime(gopro_ble_ctx_t *ctx);

/* Send SetCameraControlStatus(EXTERNAL).  Returns 0 on enqueue success. */
int  gopro_control_send_set_cam_ctrl(gopro_ble_ctx_t *ctx);

/* Send SetShutter (TLV 0x01). on=true starts recording, on=false stops. */
int  gopro_control_send_shutter(gopro_ble_ctx_t *ctx, bool on);

/*
 * Send Sleep (TLV cmd 0x05) on cmd_write.  Fire-and-forget — does not wait
 * for the cmd_resp_notify response.  Returns 0 on enqueue success, -1 if
 * the slot is not connected or has no cmd_write handle.
 */
int  gopro_control_send_sleep(gopro_ble_ctx_t *ctx);

/*
 * Send RequestPairingFinish (Feature 0x03 / Action 0x01) on the Network
 * Management channel.  Tells the camera the initial pairing flow is complete,
 * which clears the on-screen pairing prompt on supported models.  Best-effort:
 * silently skips if the slot has no nw_mgmt_write handle (older firmware).
 * Officially supported on Hero11 Mini / Hero12 / Hero13 / Max 2 / Lit Hero.
 */
int  gopro_control_send_pairing_finish(gopro_ble_ctx_t *ctx);

/*
 * Send SetThirdPartyClient (TLV cmd 0x50).  Sent to every BLE camera after
 * GetHardwareInfo — legacy Hero5/6/7 require it to complete app pairing,
 * newer cameras accept it harmlessly.
 */
int  gopro_control_send_third_party_client(gopro_ble_ctx_t *ctx);

/*
 * Send legacy SetMode (TLV cmd 0x02) with mode = video.  Used only for
 * legacy-BLE cameras (gopro_model_uses_legacy_ble); newer cameras use Load
 * Preset Group (cmd 0x3E) instead, which is not implemented in V2 yet.
 */
int  gopro_control_send_set_mode_video(gopro_ble_ctx_t *ctx);

/*
 * Send SetWifi (TLV cmd 0x17) to toggle the camera's WiFi AP.  Used by the
 * legacy pair-complete orchestration in pair_complete.c.
 */
int  gopro_control_send_set_wifi(gopro_ble_ctx_t *ctx, bool on);

/*
 * Send Wireless Band setting (ID 178) to force the camera AP onto 2.4 GHz
 * (band=GOPRO_WIFI_BAND_2_4GHZ) or 5 GHz (band=GOPRO_WIFI_BAND_5GHZ).
 * Fire-and-forget — response on settings_resp_notify is not awaited by
 * this call.  Returns 0 on enqueue success, -1 on no-link.
 */
int  gopro_control_send_set_wifi_band(gopro_ble_ctx_t *ctx, uint8_t band);

/* Start the 3-second periodic BLE keepalive timer. */
void gopro_keepalive_start(gopro_ble_ctx_t *ctx);

/* ---- Legacy WiFi pair-complete (pair_complete.c) ------------------------ */

/*
 * Run the legacy wireless/pair/complete handshake for cameras that need it
 * (Hero6/7/8 — see gopro_model_needs_wifi_pair_complete).  Spawns a one-shot
 * task that reads SSID + password over BLE, briefly switches the radio to
 * STA mode to issue the HTTP call on the camera's AP, then returns to AP.
 * On success: marks first_pair_complete and advances pair_attempt to
 * SUCCESS.  On any failure: terminates the BLE link, fails the pair attempt
 * with PAIR_ERROR_PAIR_COMPLETE_FAIL, and removes the slot.
 */
void gopro_pair_complete_run(gopro_ble_ctx_t *ctx);

/* Stop and delete the keepalive timer.  Safe if never started. */
void gopro_keepalive_stop(gopro_ble_ctx_t *ctx);

/* ---- Recording-status poll (status.c) ------------------------------------ */

/* Start the 5 s periodic GetStatusValue poll. */
/*
 * Reset the cached telemetry fields to their unknown sentinels.  The ONLY
 * correct way to initialise or clear them — see the warning on the fields
 * themselves.  Called from open_gopro_ble_init, ctx_create and drv_teardown
 * so none of those can drift from the others.
 */
void gopro_telemetry_reset(gopro_ble_ctx_t *ctx);

void gopro_status_poll_start(gopro_ble_ctx_t *ctx);

/* Stop and delete the status poll timer. */
void gopro_status_poll_stop(gopro_ble_ctx_t *ctx);

/*
 * Parse a GetStatusValue response (cmd_id=0x13 already stripped) and
 * update ctx->cached_status.  Body is a sequence of (id, len, value) tuples.
 */
void gopro_status_handle_response(gopro_ble_ctx_t *ctx,
                                   const uint8_t *body, uint16_t body_len);

/*
 * One-shot blocking query of status ID 76 (WirelessBand).  Sends
 * GetStatusValue(76) on the Query channel and waits up to timeout_ms for the
 * response to be parsed by gopro_status_handle_response.
 *
 *   *out_known   = true if the camera included a WirelessBand entry,
 *                  false on timeout / camera silently dropped the ID.
 *   *out_is_5ghz = true if the byte was 0x01 (5 GHz), false otherwise.
 *
 * Must be called from a real FreeRTOS task (it blocks on a semaphore).
 * Only one query may be in flight at a time.  Returns ESP_OK whether the
 * camera answered or not — check *out_known to disambiguate.
 */
esp_err_t gopro_status_query_band_blocking(gopro_ble_ctx_t *ctx,
                                            uint32_t  timeout_ms,
                                            bool     *out_known,
                                            bool     *out_is_5ghz);

/* ---- Response reassembly (query.c) --------------------------------------- */

typedef enum {
    GOPRO_CHAN_CMD,       /* cmd_resp_notify  (GP-0073) */
    GOPRO_CHAN_SETTINGS,  /* settings_resp_notify (GP-0075) */
    GOPRO_CHAN_QUERY,     /* query_resp_notify (GP-0077) */
    GOPRO_CHAN_NW_MGMT,   /* nw_mgmt_resp_notify (GP-0092) */
} gopro_channel_t;

/*
 * Feed an incoming ATT notification into the per-slot reassembler for the
 * given channel.  Calls the appropriate handler when a complete response
 * has been accumulated.
 */
void gopro_query_feed(gopro_ble_ctx_t *ctx, gopro_channel_t chan,
                      const uint8_t *data, uint16_t len);

/* Free reassembly state for a slot (called on disconnect). */
void gopro_query_free(gopro_ble_ctx_t *ctx);

/* ---- Notification routing (notify.c) ------------------------------------- */

/* Called by ble_core's on_notify_rx callback. */
void gopro_notify_rx(uint16_t conn_handle, uint16_t attr_handle,
                     const uint8_t *data, uint16_t len);

/* ---- GPBS packet helpers ------------------------------------------------- */

/*
 * Encode a GPBS general header for payload_len bytes.
 * payload_len must be <= GPBS_HDR_GENERAL_MAX (31).
 * Returns header byte count (1).
 */
static inline int gpbs_write_hdr(uint8_t *buf, uint8_t payload_len)
{
    buf[0] = payload_len & GPBS_HDR_GENERAL_MAX;
    return 1;
}

/*
 * Encode a GPBS extended-13 header for payload_len bytes (32–8191).
 * Returns header byte count (2).
 */
static inline int gpbs_write_hdr13(uint8_t *buf, uint16_t payload_len)
{
    buf[0] = GPBS_HDR_EXT13 | ((payload_len >> 8) & 0x1Fu);
    buf[1] = payload_len & 0xFFu;
    return 2;
}
