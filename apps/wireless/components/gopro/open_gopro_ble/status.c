/*
 * status.c — GetStatusValue periodic poll for recording state.
 *
 * After camera-ready, a per-slot 5 s timer issues a GetStatusValue (TLV 0x13)
 * on the Query channel asking for status ID 10 (Encoding).
 * The response arrives on query_resp_notify (GP-0077) and is dispatched to
 * gopro_status_handle_response() by query.c.
 *
 * The cached enum lives directly on the gopro_ble_ctx_t — read non-blocking
 * by the camera_driver_t.get_recording_status() vtable entry.
 *
 * Spec: https://gopro.github.io/OpenGoPro/ble/features/query.html#get-status-value
 */

#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "open_gopro_ble_internal.h"

static const char *TAG = "gopro_ble/status";

/* Forward declaration — defined below, called from the status-response parser. */
static void band_bridge_signal(uint8_t value);

/*
 * GetStatusValue request payload (11 bytes):
 *   [0] 0x0A     GPBS header (general, len=10)
 *   [1] 0x13     cmd_id = GetStatusValue
 *   [2] 0x0A     Encoding            — recording flag (pre-existing)
 *   [3] 0x01     InternalBatteryPresent
 *   [4] 0x02     InternalBatteryBars — level, or charging (§4.4)
 *   [5] 0x06     Overheating
 *   [6] 0x21     PrimaryStorage      — SD health
 *   [7] 0x23     RemainingVideoTime  — 4 B BE seconds
 *   [8] 0x44     GpsStatus           — the camera's own GPS lock
 *   [9] 0x46     InternalBatteryPct
 *   [10] 0x55    Cold
 *
 * One request for all nine rather than nine requests: the camera answers
 * with whichever entries it knows, so this costs no extra round trips and
 * degrades by omission on older generations.
 *
 * The request fits the 20-byte payload of even an unnegotiated 23-byte MTU.
 * The *response* does not — nine entries plus the TLV header run to about
 * 32 bytes — so unlike the single-status response this one may arrive
 * fragmented across GPBS continuation packets.  query.c already reassembles
 * those, which is why the parser below sees one contiguous body.
 */
static const uint8_t k_get_status_pkt[11] = {
    0x0Au,
    GOPRO_QUERY_GET_STATUS_VALUE,
    GOPRO_STATUS_ID_ENCODING_ACTIVE,
    GOPRO_STATUS_ID_BATTERY_PRESENT,
    GOPRO_STATUS_ID_BATTERY_BARS,
    GOPRO_STATUS_ID_OVERHEATING,
    GOPRO_STATUS_ID_PRIMARY_STORAGE,
    GOPRO_STATUS_ID_REMAINING_VIDEO,
    GOPRO_STATUS_ID_GPS_LOCK,
    GOPRO_STATUS_ID_BATTERY_PERCENT,
    GOPRO_STATUS_ID_COLD,
};

static void on_status_poll_timer(void *arg)
{
    gopro_ble_ctx_t *ctx = (gopro_ble_ctx_t *)arg;

    /* The first fire is the one-shot skew timer; promote it to periodic now
     * that this slot's phase is established.  Legal here: a one-shot is no
     * longer running by the time its own callback executes. */
    if (!ctx->status_poll_periodic) {
        ctx->status_poll_periodic = true;
        esp_timer_start_periodic(ctx->status_poll_timer,
                                 GOPRO_STATUS_POLL_INTERVAL_MS * 1000ULL);
    }

    if (ctx->conn_handle == GOPRO_CONN_NONE || ctx->gatt.query_write == 0) {
        return;
    }
    /* PERIODIC: never delays a shutter, and is discarded outright if one is
     * waiting — a status poll repeats in 5 s anyway. */
    ble_core_gatt_write_ex(ctx->conn_handle, ctx->gatt.query_write,
                           k_get_status_pkt, sizeof(k_get_status_pkt),
                           BLE_CORE_GATT_PRIO_PERIODIC, NULL, NULL);
}

void gopro_status_poll_start(gopro_ble_ctx_t *ctx)
{
    if (ctx->status_poll_timer) {
        return;  /* already running */
    }

    esp_timer_create_args_t args = {
        .callback        = on_status_poll_timer,
        .arg             = ctx,
        .dispatch_method = ESP_TIMER_TASK,
        .name            = "gopro_status",
    };
    ESP_ERROR_CHECK(esp_timer_create(&args, &ctx->status_poll_timer));

    /*
     * Arm as a one-shot offset by a per-slot skew, promoted to periodic on the
     * first fire.  Without it this 5 s poll and the slot's 3 s keepalive, both
     * started at camera-ready, stay phase-locked and come due on the same
     * esp_timer tick every 15 s — two writes dispatched back-to-back at the
     * same ATT bearer.  The write queue now handles that safely, but not
     * creating the contention is cheaper than resolving it.
     */
    ctx->status_poll_periodic = false;
    ESP_ERROR_CHECK(esp_timer_start_once(
        ctx->status_poll_timer,
        (uint64_t)(GOPRO_STATUS_POLL_INTERVAL_MS +
                   (uint32_t)ctx->slot * GOPRO_STATUS_POLL_SLOT_SKEW_MS) * 1000ULL));
    ESP_LOGD(TAG, "slot %d: status poll started", ctx->slot);

    /* Fire one query immediately so we don't wait the full interval for the
     * first cached_status update.  Sent directly, not through the timer
     * callback, so it does not consume the skew one-shot. */
    if (ctx->conn_handle != GOPRO_CONN_NONE && ctx->gatt.query_write != 0) {
        ble_core_gatt_write_ex(ctx->conn_handle, ctx->gatt.query_write,
                               k_get_status_pkt, sizeof(k_get_status_pkt),
                               BLE_CORE_GATT_PRIO_PERIODIC, NULL, NULL);
    }
}

void gopro_status_poll_stop(gopro_ble_ctx_t *ctx)
{
    if (!ctx->status_poll_timer) {
        return;
    }
    esp_timer_stop(ctx->status_poll_timer);
    esp_timer_delete(ctx->status_poll_timer);
    ctx->status_poll_timer    = NULL;
    ctx->status_poll_periodic = false;
    ESP_LOGD(TAG, "slot %d: status poll stopped", ctx->slot);
}

void gopro_telemetry_reset(gopro_ble_ctx_t *ctx)
{
    if (!ctx) return;
    atomic_store(&ctx->tele_batt_pct,    (uint8_t)CAMERA_BATT_PCT_UNKNOWN);
    atomic_store(&ctx->tele_batt_bars,   (uint8_t)CAMERA_BATT_BARS_UNKNOWN);
    atomic_store(&ctx->tele_charging,    false);
    atomic_store(&ctx->tele_no_battery,  false);
    atomic_store(&ctx->tele_overheating, false);
    atomic_store(&ctx->tele_cold,        false);
    atomic_store(&ctx->tele_sd_state,    (uint8_t)CAMERA_SD_UNKNOWN);
    atomic_store(&ctx->tele_rec_min,     (uint16_t)CAMERA_REC_MIN_UNKNOWN);
    atomic_store(&ctx->tele_gps,         (uint8_t)CAMERA_GPS_UNKNOWN);
    atomic_store(&ctx->tele_seen_mask,   (uint8_t)0u);
}

/*
 * Assemble a big-endian integer from a status entry's value bytes.
 *
 * Spec widths are in open_gopro_ble_spec.h, but the parser trusts the
 * camera's own length byte instead (§4.1): a generation that reports
 * RemainingVideoTime in two bytes is then still read correctly, and one that
 * reports it in eight is rejected rather than silently truncated.
 */
static bool be_value(const uint8_t *p, uint8_t len, uint32_t *out)
{
    if (len == 0 || len > 4) return false;
    uint32_t v = 0;
    for (uint8_t i = 0; i < len; i++) {
        v = (v << 8) | p[i];
    }
    *out = v;
    return true;
}

/* Log each telemetry status the first time this camera reports it, so the
 * log shows the real per-generation telemetry surface after bring-up. */
static void note_seen(gopro_ble_ctx_t *ctx, uint8_t bit, const char *name)
{
    uint8_t prev = atomic_fetch_or(&ctx->tele_seen_mask, bit);
    if (!(prev & bit)) {
        ESP_LOGI(TAG, "slot %d: telemetry status reported: %s", ctx->slot, name);
    }
}

/*
 * Response body layout (after the [cmd_id, status] TLV header has been
 * stripped by the caller):
 *
 *   for each requested status:
 *     [id (1B), len (1B), value (len B)]
 *
 * Entries arrive only for statuses the camera actually knows, in no
 * guaranteed order, so this is a walk rather than a fixed decode.  A status
 * the camera omits leaves its cached value untouched — which for a camera
 * that never reports it means the unknown sentinel stays, exactly as wanted.
 */
void gopro_status_handle_response(gopro_ble_ctx_t *ctx,
                                   const uint8_t *body, uint16_t body_len)
{
    uint16_t pos = 0;
    while (pos + 2 <= body_len) {
        uint8_t id  = body[pos++];
        uint8_t len = body[pos++];
        if (pos + len > body_len) {
            break;
        }
        if (id == GOPRO_STATUS_ID_ENCODING_ACTIVE && len >= 1) {
            uint8_t v = body[pos];
            camera_recording_status_t new_status =
                (v == 0) ? CAMERA_RECORDING_IDLE : CAMERA_RECORDING_ACTIVE;
            if (new_status != ctx->cached_status) {
                ESP_LOGI(TAG, "slot %d: recording → %s",
                         ctx->slot,
                         new_status == CAMERA_RECORDING_ACTIVE ? "ACTIVE" : "IDLE");
                ctx->cached_status = new_status;
            }
        } else if (id == GOPRO_STATUS_ID_WIRELESS_BAND && len >= 1) {
            band_bridge_signal(body[pos]);

        /* ---- Telemetry (§7.3) ---------------------------------------- */

        } else if (id == GOPRO_STATUS_ID_BATTERY_PERCENT && len >= 1) {
            note_seen(ctx, GOPRO_TELE_SEEN_BATT_PCT, "battery %");
            uint8_t pct = body[pos];
            /*
             * Anything outside 0-100 is not a percentage, so report it as
             * unknown rather than clamping to 100 — clamping would claim a
             * full battery on exactly the reading we cannot interpret, and
             * 0xFF would land on the unknown sentinel anyway.
             */
            if (pct > 100u) {
                ESP_LOGW(TAG, "slot %d: battery %% out of range (%u) → unknown",
                         ctx->slot, (unsigned)pct);
                pct = (uint8_t)CAMERA_BATT_PCT_UNKNOWN;
            }
            atomic_store(&ctx->tele_batt_pct, pct);

        } else if (id == GOPRO_STATUS_ID_BATTERY_PRESENT && len >= 1) {
            note_seen(ctx, GOPRO_TELE_SEEN_PRESENT, "battery present");
            /* Only an explicit 0 counts.  A Hero 10 Bones reports 1 with no
             * battery at all (can-channel-states.md §2), so a 1 proves
             * nothing. */
            bool missing = (body[pos] == 0);
            if (missing != atomic_exchange(&ctx->tele_no_battery, missing)) {
                ESP_LOGI(TAG, "slot %d: battery → %s",
                         ctx->slot, missing ? "missing" : "fitted");
            }

        } else if (id == GOPRO_STATUS_ID_BATTERY_BARS && len >= 1) {
            note_seen(ctx, GOPRO_TELE_SEEN_BARS, "battery bars/charging");
            /*
             * One field doing two jobs: 0-3 is a level, and 4 means charging
             * INSTEAD of a level rather than in addition to one.  So a
             * charging camera reports no bar count, and bars go to the
             * sentinel — the percentage from status 70 is unaffected by
             * charging state and is the field to read then (§4.4).
             *
             * The level used to be discarded outright here.  It is carried now
             * because `batt_bars` gives it somewhere honest to go, and because
             * the RC-emulation path has nothing else: a Hero 4 has no status
             * 70 at all (docs/design/gopro-http-status.md).  Keeping both
             * transports on the same shape is what lets the UI and the CAN
             * frame stay transport-agnostic.
             */
            uint8_t raw      = body[pos];
            bool    charging = (raw == GOPRO_BATTERY_BARS_CHARGING);
            atomic_store(&ctx->tele_batt_bars,
                         (raw <= CAMERA_BATT_BARS_MAX)
                             ? raw
                             : (uint8_t)CAMERA_BATT_BARS_UNKNOWN);
            if (charging != atomic_exchange(&ctx->tele_charging, charging)) {
                ESP_LOGI(TAG, "slot %d: charging → %s",
                         ctx->slot, charging ? "yes" : "no");
            }

        } else if (id == GOPRO_STATUS_ID_PRIMARY_STORAGE && len >= 1) {
            note_seen(ctx, GOPRO_TELE_SEEN_SD, "SD state");
            camera_sd_state_t sd = telemetry_sd_state_from_gopro(body[pos]);
            uint8_t prev = atomic_exchange(&ctx->tele_sd_state, (uint8_t)sd);
            if ((uint8_t)sd != prev) {
                ESP_LOGI(TAG, "slot %d: SD state → %d (raw 0x%02X)",
                         ctx->slot, (int)sd, body[pos]);
            }

        } else if (id == GOPRO_STATUS_ID_REMAINING_VIDEO && len >= 1) {
            note_seen(ctx, GOPRO_TELE_SEEN_REMAINING, "remaining video time");
            uint32_t secs = 0;
            if (be_value(&body[pos], len, &secs)) {
                atomic_store(&ctx->tele_rec_min,
                             telemetry_minutes_from_seconds(secs));
            } else {
                ESP_LOGW(TAG, "slot %d: RemainingVideoTime len=%u unusable",
                         ctx->slot, (unsigned)len);
            }

        } else if (id == GOPRO_STATUS_ID_GPS_LOCK && len >= 1) {
            note_seen(ctx, GOPRO_TELE_SEEN_GPS, "GPS lock");
            uint8_t gps = (body[pos] != 0) ? (uint8_t)CAMERA_GPS_LOCKED
                                           : (uint8_t)CAMERA_GPS_NO_LOCK;
            if (gps != atomic_exchange(&ctx->tele_gps, gps)) {
                ESP_LOGI(TAG, "slot %d: GPS → %s", ctx->slot,
                         gps == (uint8_t)CAMERA_GPS_LOCKED ? "locked" : "no lock");
            }

        } else if (id == GOPRO_STATUS_ID_OVERHEATING && len >= 1) {
            note_seen(ctx, GOPRO_TELE_SEEN_OVERHEAT, "overheating");
            bool hot = (body[pos] != 0);
            if (hot != atomic_exchange(&ctx->tele_overheating, hot)) {
                /* The transition that explains a camera stopping, so it is
                 * logged loudly in both directions (§4.5). */
                if (hot) {
                    ESP_LOGW(TAG, "slot %d: OVERHEATING asserted", ctx->slot);
                } else {
                    ESP_LOGI(TAG, "slot %d: overheating cleared", ctx->slot);
                }
            }

        } else if (id == GOPRO_STATUS_ID_COLD && len >= 1) {
            note_seen(ctx, GOPRO_TELE_SEEN_COLD, "cold");
            bool cold = (body[pos] != 0);
            if (cold != atomic_exchange(&ctx->tele_cold, cold)) {
                ESP_LOGI(TAG, "slot %d: cold → %s",
                         ctx->slot, cold ? "yes" : "no");
            }
        }
        pos += len;
    }
}

/* ---- One-shot wireless-band query --------------------------------------- *
 *
 * Issues a GetStatusValue request for status ID 76 (WirelessBand) and blocks
 * the caller until either the camera responds (handled above) or the timeout
 * elapses.  Only one query may be in flight at a time — gated by s_busy.
 *
 * Camera firmwares older than Hero9 may not include the id=0x4C entry in
 * their response (the request returns OK but the requested status is just
 * omitted).  In that case we time out and report unknown — the caller falls
 * back to the optimistic "try STA join, see what happens" path.
 *
 * Lives in this file because the response handler above is what dispatches
 * incoming status entries.  Keeping the bridge co-located avoids spilling
 * status-id knowledge into a separate compilation unit.
 *
 * LOAD-BEARING SINGLE-FLIGHT ASSUMPTION: these globals have no slot dimension
 * because the only caller is pair_complete.c's pair_complete_task, and the
 * gate there (s_busy under s_gate_lock, with deferred slots queued in
 * s_pending[]) guarantees exactly one such task runs at a time.  If a
 * non-pair_complete caller is ever added — e.g. a UI-initiated "re-check
 * WiFi band" action, or any code that issues a status query from a different
 * orchestration task — these MUST become per-slot arrays keyed by ctx->slot,
 * and band_bridge_signal() must take a ctx/slot argument routed through
 * gopro_status_handle_response.  See refactor-plan.md (Phase 2, band-query).
 */

static SemaphoreHandle_t s_band_done;
static bool              s_band_busy;
static uint8_t           s_band_value;
static bool              s_band_known;

static void band_bridge_signal(uint8_t value)
{
    if (!s_band_busy) return;
    s_band_value = value;
    s_band_known = true;
    if (s_band_done) xSemaphoreGive(s_band_done);
}

esp_err_t gopro_status_query_band_blocking(gopro_ble_ctx_t *ctx,
                                            uint32_t  timeout_ms,
                                            bool     *out_known,
                                            bool     *out_is_5ghz)
{
    if (!ctx || !out_known || !out_is_5ghz) return ESP_ERR_INVALID_ARG;
    *out_known   = false;
    *out_is_5ghz = false;

    if (ctx->conn_handle == GOPRO_CONN_NONE || ctx->gatt.query_write == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_band_busy) return ESP_ERR_INVALID_STATE;

    if (s_band_done == NULL) {
        s_band_done = xSemaphoreCreateBinary();
        if (s_band_done == NULL) return ESP_ERR_NO_MEM;
    }
    /* Drain any stale signal so we wait fresh. */
    (void)xSemaphoreTake(s_band_done, 0);

    s_band_known = false;
    s_band_value = 0;
    s_band_busy  = true;

    /* GetStatusValue(76): [hdr=2, cmd=0x13, status_id=0x4C] */
    const uint8_t pkt[3] = {
        0x02u,
        GOPRO_QUERY_GET_STATUS_VALUE,
        GOPRO_STATUS_ID_WIRELESS_BAND,
    };
    ESP_LOGI(TAG, "slot %d: -> GetStatusValue(WirelessBand)", ctx->slot);
    int rc = ble_core_gatt_write(ctx->conn_handle, ctx->gatt.query_write,
                                  pkt, sizeof(pkt));
    if (rc != 0) {
        s_band_busy = false;
        ESP_LOGW(TAG, "slot %d: band query enqueue rc=%d", ctx->slot, rc);
        return ESP_FAIL;
    }

    (void)xSemaphoreTake(s_band_done, pdMS_TO_TICKS(timeout_ms));
    s_band_busy = false;

    if (s_band_known) {
        *out_known   = true;
        *out_is_5ghz = (s_band_value == GOPRO_WIRELESS_BAND_5GHZ);
        ESP_LOGI(TAG, "slot %d: WirelessBand = %s",
                 ctx->slot, *out_is_5ghz ? "5 GHz" : "2.4 GHz");
    } else {
        ESP_LOGI(TAG, "slot %d: WirelessBand not reported (camera too old or busy)",
                 ctx->slot);
    }
    return ESP_OK;
}
