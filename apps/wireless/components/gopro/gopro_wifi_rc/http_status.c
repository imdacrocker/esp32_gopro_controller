/*
 * http_status.c — Periodic `GET /gp/gpControl/status` telemetry poll.
 *
 * The ESP-IDF half of the gpControl status feature: the task, the cadence, the
 * heap buffer, the per-slot cache and the logging.  The JSON-to-telemetry
 * mapping itself is pure and lives in gpcontrol_status_parse.c so it can be
 * host-tested against captured camera payloads.
 *
 * WHY A TASK OF ITS OWN.  rc_http_get blocks for up to RC_HTTP_TIMEOUT_MS, and
 * the work task also services the 3 s per-slot keepalive tick — a periodic
 * blocking GET there would starve keepalives and drop cameras off the AP.  This
 * task runs below the work task's priority so a shutter or a connection event
 * always preempts a telemetry poll.
 *
 * WHY ROUND-ROBIN, ONE CAMERA PER WAKE.  There is then never more than a single
 * GET in flight no matter how many cameras are paired, so the load is bounded
 * by construction rather than by timeout arithmetic.  A lone camera refreshes
 * every RC_HTTP_STATUS_POLL_INTERVAL_MS; four cameras every 4x that.
 *
 * Protocol and per-model coverage: docs/design/gopro-http-status.md.
 * Telemetry contract: docs/design/camera-telemetry.md.
 */

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "camera_manager.h"
#include "gopro_model.h"
#include "gpcontrol_status.h"
#include "gopro_wifi_rc_internal.h"

static const char *TAG = "gopro_rc/http_status";

/* ---- Cache reset --------------------------------------------------------- */

void rc_telemetry_reset(gopro_wifi_rc_ctx_t *ctx)
{
    if (!ctx) return;
    atomic_store(&ctx->tele_batt_pct,    (uint8_t)CAMERA_BATT_PCT_UNKNOWN);
    atomic_store(&ctx->tele_batt_bars,   (uint8_t)CAMERA_BATT_BARS_UNKNOWN);
    atomic_store(&ctx->tele_charging,    false);
    atomic_store(&ctx->tele_overheating, false);
    atomic_store(&ctx->tele_sd_state,    (uint8_t)CAMERA_SD_UNKNOWN);
    atomic_store(&ctx->tele_rec_min,     (uint16_t)CAMERA_REC_MIN_UNKNOWN);
    atomic_store(&ctx->tele_seen_mask,   (uint8_t)0u);
    atomic_store(&ctx->tele_parse_failed, false);
    /*
     * tele_body_logged is deliberately NOT reset here.  It gates a full
     * raw-payload dump at INFO, and this function runs on every disconnect —
     * re-arming it would make a camera that flaps dump its whole status object
     * once per reconnect, which is exactly the log flooding the rest of this
     * file is careful to avoid.  Once per slot per boot is enough to capture
     * the payload; ctx_create's memset clears it for a fresh slot.
     */
}

/* ---- Driver vtable read -------------------------------------------------- */

void rc_get_telemetry(gopro_wifi_rc_ctx_t *ctx, camera_telemetry_t *out)
{
    if (!out) return;

    /* The caller (cam_core_get_telemetry) has already written the all-unknown
     * encoding and holds its lock, so this must only read and must not block. */
    if (!ctx) return;

    out->batt_pct          = atomic_load(&ctx->tele_batt_pct);
    out->batt_bars         = atomic_load(&ctx->tele_batt_bars);
    out->charging          = atomic_load(&ctx->tele_charging);
    out->overheating       = atomic_load(&ctx->tele_overheating);
    out->sd_state          = (camera_sd_state_t)atomic_load(&ctx->tele_sd_state);
    out->rec_min_remaining = atomic_load(&ctx->tele_rec_min);

    /* `cold` has no equivalent on this surface, and `overheat_latched` is
     * cam_core's to own (camera-telemetry.md §5.3) — both left as the caller
     * initialised them. */
}

/* ---- First-sighting logging ---------------------------------------------- */

/*
 * Log each telemetry status the first time a given camera reports it, so the
 * log states the real per-generation surface after bring-up rather than
 * leaving us to infer it from which values happen to be non-sentinel.  Same
 * device as the BLE driver's note_seen().
 */
static void note_seen(gopro_wifi_rc_ctx_t *ctx, uint8_t seen)
{
    static const struct { uint8_t bit; const char *name; } k_names[] = {
        { GPCONTROL_SEEN_BATT_PRESENT, "battery present"      },
        { GPCONTROL_SEEN_BATT_BARS,    "battery bars/charging"},
        { GPCONTROL_SEEN_BATT_PCT,     "battery %"            },
        { GPCONTROL_SEEN_SYSTEM_HOT,   "overheating"          },
        { GPCONTROL_SEEN_SD,           "SD state"             },
        { GPCONTROL_SEEN_REMAINING,    "remaining video time" },
    };

    uint8_t prev = atomic_fetch_or(&ctx->tele_seen_mask, seen);
    for (size_t i = 0; i < sizeof(k_names) / sizeof(k_names[0]); i++) {
        if ((seen & k_names[i].bit) && !(prev & k_names[i].bit)) {
            ESP_LOGI(TAG, "slot %d: telemetry status reported: %s",
                     ctx->slot, k_names[i].name);
        }
    }
}

/* ---- One camera's poll --------------------------------------------------- */

static bool ctx_is_eligible(const gopro_wifi_rc_ctx_t *ctx)
{
    if (ctx->last_ip == 0 || !ctx->wifi_ready) {
        return false;
    }
    /* Hero4 Black/Silver today.  Hero3-class has no gpControl endpoint at all
     * and must never be polled — a GET there exhausts the TCP SYN-retry window
     * for nothing.  See gopro_model_supports_http_status. */
    return gopro_model_supports_http_status(camera_manager_get_model(ctx->slot));
}

static void poll_camera(gopro_wifi_rc_ctx_t *ctx)
{
    int slot = ctx->slot;   /* for the log */

    /*
     * Sample the address once and carry it through, so the reply can be
     * matched back to the connection that asked for it (see the staleness
     * check after the GET).  The eligibility check already rejected a zero
     * address; re-check because the work task can clear last_ip between the
     * two, and a GET to 0.0.0.0 is a pointless SYN-retry window.
     */
    uint32_t ip = ctx->last_ip;
    if (ip == 0) {
        return;
    }

    char *body = malloc(RC_HTTP_STATUS_BUF_BYTES);
    if (!body) {
        ESP_LOGW(TAG, "slot %d: no heap for a %u-byte status buffer",
                 slot, (unsigned)RC_HTTP_STATUS_BUF_BYTES);
        return;
    }
    body[0] = '\0';

    int code = rc_http_get(ip, RC_HTTP_PATH_STATUS, RC_HTTP_TIMEOUT_MS,
                           body, RC_HTTP_STATUS_BUF_BYTES,
                           true /* periodic: keep the trace out of the ring */);
    if (code != 200) {
        /* Not escalated per-poll: a camera mid-disconnect fails this way every
         * couple of seconds, and the status frame already reports it as gone.
         * The first failure after a run of successes is the interesting one,
         * and that shows up as telemetry reverting to unknown. */
        ESP_LOGD(TAG, "slot %d: status poll → HTTP %d", slot, code);
        free(body);
        return;
    }

    size_t len = strlen(body);

    /*
     * Dump the body once per camera.  This is how a real capture comes back off
     * the device (via the web UI's log download) so the documented-but-
     * unverified field encodings can be checked against an actual payload, and
     * how an unrecognised generation's surface gets identified.  Once per
     * camera, not once per poll — see the cadence note at the top of the file.
     */
    if (len > 0u && !atomic_exchange(&ctx->tele_body_logged, true)) {
        ESP_LOGI(TAG, "slot %d: first gpControl status (%u bytes): %s",
                 slot, (unsigned)len, body);
    } else {
        /* Not "OK": an empty body is a failure, handled below. */
        ESP_LOGD(TAG, "slot %d: status poll → 200, %u body bytes",
                 slot, (unsigned)len);
    }

    /* A body that fills the buffer was almost certainly truncated: rc_http_get
     * stops at buf_len-1 and does not consult Content-Length, so the parse
     * below would fail for a reason that has nothing to do with the camera. */
    if (len >= RC_HTTP_STATUS_BUF_BYTES - 1) {
        ESP_LOGW(TAG, "slot %d: status body filled the %u-byte buffer — "
                      "probably truncated; raise RC_HTTP_STATUS_BUF_BYTES",
                 slot, (unsigned)RC_HTTP_STATUS_BUF_BYTES);
    }

    camera_telemetry_t       tele;
    uint8_t                  seen = 0u;
    gpcontrol_parse_result_t pr   = gpcontrol_status_parse(body, &tele, &seen);
    free(body);

    /*
     * Drop a reply that outlived the connection it was asked on.  The GET
     * blocks for up to RC_HTTP_TIMEOUT_MS, during which the work task may have
     * handled a disconnect for this slot and called rc_telemetry_reset — and
     * these stores would then put the pre-disconnect reading back, behind the
     * reset, where it would be served to cam_core the moment the camera
     * reconnects and the slot is marked ready again.
     *
     * cam_core's readiness gate hides it while the slot is down, so this is
     * about the reconnect window rather than the outage itself.  Cheap to be
     * exact about: same address, still ready, or the reading is not ours to
     * publish.
     */
    if (ctx->last_ip != ip || !ctx->wifi_ready) {
        ESP_LOGD(TAG, "slot %d: status reply discarded — connection changed "
                      "while it was in flight", slot);
        return;
    }

    /*
     * Report an unusable body loudly ONCE per run of failures, then quietly.
     * A camera that answers 200 with something we cannot read would otherwise
     * warn on every poll for as long as it stays up — and the signal worth
     * having is the transition, not the repetition.  A later successful parse
     * re-arms the warning, so a camera that starts failing again says so.
     */
    if (pr != GPCONTROL_PARSE_OK) {
        const char *why;
        if (len == 0u) {
            /*
             * Distinguished because it almost never means what the other two
             * mean.  A 200 with nothing in it is not the camera declining to
             * report; the likeliest cause by far is rc_http_get failing to
             * find the end of the headers and discarding the payload, which it
             * WARNs about with a sample of the framing.  Calling that "not
             * valid JSON" blames the camera for our own parsing, which is
             * exactly the wrong place to send whoever reads the log.
             */
            why = "HTTP 200 with an empty body";
        } else if (pr == GPCONTROL_PARSE_NO_STATUS) {
            why = "no \"status\" object";
        } else {
            why = "not valid JSON";
        }
        if (!atomic_exchange(&ctx->tele_parse_failed, true)) {
            ESP_LOGW(TAG, "slot %d: status body unusable (%s) — telemetry unknown",
                     slot, why);
        } else {
            ESP_LOGD(TAG, "slot %d: status body still unusable (%s)", slot, why);
        }
        /* The parser has already written all-unknown into `tele`; it is stored
         * below regardless, so a camera that starts answering with something we
         * cannot read reverts to "no data" instead of holding its last good
         * reading for ever. */
    } else if (atomic_exchange(&ctx->tele_parse_failed, false)) {
        ESP_LOGI(TAG, "slot %d: status body readable again", slot);
    }

    /* Overheating is the transition that explains a camera stopping, so it is
     * logged loudly in both directions (camera-telemetry.md §4.5). */
    if (tele.overheating != atomic_exchange(&ctx->tele_overheating,
                                             tele.overheating)) {
        if (tele.overheating) {
            ESP_LOGW(TAG, "slot %d: OVERHEATING asserted", slot);
        } else {
            ESP_LOGI(TAG, "slot %d: overheating cleared", slot);
        }
    }

    if (tele.charging != atomic_exchange(&ctx->tele_charging, tele.charging)) {
        ESP_LOGI(TAG, "slot %d: charging → %s",
                 slot, tele.charging ? "yes" : "no");
    }

    uint8_t prev_sd = atomic_exchange(&ctx->tele_sd_state,
                                       (uint8_t)tele.sd_state);
    if ((uint8_t)tele.sd_state != prev_sd) {
        ESP_LOGI(TAG, "slot %d: SD state → %d", slot, (int)tele.sd_state);
    }

    atomic_store(&ctx->tele_batt_pct,  tele.batt_pct);
    atomic_store(&ctx->tele_batt_bars, tele.batt_bars);
    atomic_store(&ctx->tele_rec_min,   tele.rec_min_remaining);

    if (pr == GPCONTROL_PARSE_OK) {
        note_seen(ctx, seen);
    }
}

/* ---- Task ---------------------------------------------------------------- */

void rc_http_status_task(void *arg)
{
    (void)arg;

    int next = 0;   /* round-robin cursor, persists across wakes */

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(RC_HTTP_STATUS_POLL_INTERVAL_MS));

        /*
         * Advance to the next eligible camera and poll exactly one.  The scan is
         * bounded by the table size, so a wake with nothing eligible costs one
         * pass and no network traffic at all — which is the common case, since
         * most installs run cameras this predicate does not cover.
         */
        for (int tried = 0; tried < CAMERA_MAX_SLOTS; tried++) {
            gopro_wifi_rc_ctx_t *ctx = &s_ctx[next];
            next = (next + 1) % CAMERA_MAX_SLOTS;

            if (ctx_is_eligible(ctx)) {
                poll_camera(ctx);
                break;
            }
        }
    }
}
