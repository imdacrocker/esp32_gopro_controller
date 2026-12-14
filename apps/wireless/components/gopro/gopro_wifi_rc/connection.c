/*
 * connection.c — Station lifecycle handlers, slot promotion, UDP `cv`
 * identify apply, keepalive watchdog, and per-slot keepalive / WoL-retry
 * timer management.  All functions here run on the work task unless
 * otherwise noted.
 *
 * §17.4, §17.5, §17.6 of docs/design/camera-manager.md.
 */

#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "camera_manager.h"
#include "gopro_model.h"
#include "gopro_wifi_rc_internal.h"

static const char *TAG = "gopro_rc/conn";

/* ---- Internal helpers ---------------------------------------------------- */

static int find_managed_slot(const uint8_t mac[6])
{
    int slot = camera_manager_find_by_mac(mac);
    if (slot < 0) return -1;
    if (!gopro_model_uses_rc_emulation(camera_manager_get_model(slot))) return -1;
    return slot;
}

/* ---- Per-slot keepalive timer -------------------------------------------- */

static void keepalive_timer_cb(void *arg)
{
    int slot = (int)(intptr_t)arg;
    rc_work_cmd_t cmd = { .type = RC_CMD_KEEPALIVE_TICK,
                          .slot_cmd = { .slot = slot } };
    xQueueSend(s_work_queue, &cmd, 0);
}

void rc_arm_keepalive_timer(gopro_wifi_rc_ctx_t *ctx)
{
    if (ctx->keepalive_timer == NULL) {
        esp_timer_create_args_t args = {
            .callback = keepalive_timer_cb,
            .arg      = (void *)(intptr_t)ctx->slot,
            .name     = "rc_keepalive",
        };
        ESP_ERROR_CHECK(esp_timer_create(&args, &ctx->keepalive_timer));
    }
    /* Stop first so we can call start even if already running. */
    esp_timer_stop(ctx->keepalive_timer);
    ESP_ERROR_CHECK(esp_timer_start_periodic(ctx->keepalive_timer,
                                             (uint64_t)RC_KEEPALIVE_INTERVAL_MS * 1000));
}

void rc_disarm_keepalive_timer(gopro_wifi_rc_ctx_t *ctx)
{
    if (ctx->keepalive_timer) {
        /* stop() returns synchronously but does NOT wait for an already-
         * dispatched callback to drain — the callback could still post
         * RC_CMD_KEEPALIVE_TICK to the work queue against a torn-down slot.
         * delete() (on ESP_TIMER_TASK dispatch) blocks until any pending
         * callback finishes, so once we return no stale tick can land. */
        esp_timer_stop(ctx->keepalive_timer);
        esp_timer_delete(ctx->keepalive_timer);
        ctx->keepalive_timer = NULL;
    }
}

/* ---- Per-slot WoL retry timer -------------------------------------------- */

static void wol_retry_timer_cb(void *arg)
{
    int slot = (int)(intptr_t)arg;
    rc_work_cmd_t cmd = { .type = RC_CMD_WOL_RETRY,
                          .slot_cmd = { .slot = slot } };
    xQueueSend(s_work_queue, &cmd, 0);
}

void rc_arm_wol_retry_timer(gopro_wifi_rc_ctx_t *ctx)
{
    if (ctx->wol_retry_timer == NULL) {
        esp_timer_create_args_t args = {
            .callback = wol_retry_timer_cb,
            .arg      = (void *)(intptr_t)ctx->slot,
            .name     = "rc_wol_retry",
        };
        ESP_ERROR_CHECK(esp_timer_create(&args, &ctx->wol_retry_timer));
    }
    esp_timer_stop(ctx->wol_retry_timer);
    ESP_ERROR_CHECK(esp_timer_start_periodic(ctx->wol_retry_timer,
                                             (uint64_t)RC_WOL_RETRY_INTERVAL_MS * 1000));
}

void rc_disarm_wol_retry_timer(gopro_wifi_rc_ctx_t *ctx)
{
    if (ctx->wol_retry_timer) {
        /* See rc_disarm_keepalive_timer for the stop+delete rationale. */
        esp_timer_stop(ctx->wol_retry_timer);
        esp_timer_delete(ctx->wol_retry_timer);
        ctx->wol_retry_timer = NULL;
    }
}

/* ---- Station event handlers ---------------------------------------------- */

void rc_handle_station_associated(const uint8_t mac[6])
{
    int slot = find_managed_slot(mac);
    if (slot < 0) return; /* Unknown or non-RC MAC — ignore. */

    gopro_wifi_rc_ctx_t *ctx = &s_ctx[slot];

    uint32_t ip = camera_manager_get_last_ip(slot);
    if (ip == 0) {
        /* No DHCP lease yet; CMD_STATION_DHCP will follow when the camera wakes. */
        ESP_LOGD(TAG, "slot %d: associated with no cached IP — waiting for DHCP", slot);
        return;
    }

    /* Camera is associating with a known cached IP (reuse from previous session).
     * It may be asleep; send WoL, prime with a keepalive, and arm the timer.
     *
     * Seed ctx->last_ip from the NVS-cached value so the periodic keepalive
     * timer has a destination — ctx_create() zeroed it at boot, and on this
     * path station_dhcp won't fire to populate it (the camera kept its lease).
     * Seed last_response_tick to now so the keepalive_tick silence watchdog
     * has a reference point and can arm the WoL retry timer if the camera
     * stays unresponsive past RC_KEEPALIVE_SILENCE_MS. */
    ctx->last_ip            = ip;
    ctx->last_response_tick = xTaskGetTickCount();
    ESP_LOGI(TAG, "slot %d: associated (no DHCP), sending WoL burst", slot);
    rc_send_wol(ip, ctx->mac);
    rc_send_keepalive(ip);
    rc_arm_keepalive_timer(ctx);
}

void rc_handle_station_dhcp(const uint8_t mac[6], uint32_t ip)
{
    int slot = find_managed_slot(mac);
    if (slot < 0) return;

    gopro_wifi_rc_ctx_t *ctx = &s_ctx[slot];
    ctx->last_ip = ip;
    memcpy(ctx->mac, mac, 6); /* Keep MAC in sync (also set by driver add flow). */
    camera_manager_save_slot(slot);

    /* Prime the camera with keepalive + status + camera-version so it responds
     * within ms instead of waiting for the next scheduled timer tick.  The cv
     * response gives us model + firmware over UDP; the RX task posts
     * CMD_PROMOTE on the first received datagram and CMD_APPLY_CV when cv
     * specifically arrives. */
    rc_send_keepalive(ip);
    rc_send_st(ip);
    rc_send_cv(ip);

    rc_arm_keepalive_timer(ctx);

    ESP_LOGI(TAG, "slot %d: DHCP ip=%lu — primed, waiting for first response",
             slot, (unsigned long)ip);
}

void rc_handle_station_disconnected(const uint8_t mac[6])
{
    int slot = find_managed_slot(mac);
    if (slot < 0) return;

    gopro_wifi_rc_ctx_t *ctx = &s_ctx[slot];
    rc_disarm_keepalive_timer(ctx);
    rc_disarm_wol_retry_timer(ctx);
    ctx->wifi_ready       = false;
    ctx->recording_status = CAMERA_RECORDING_UNKNOWN;
    /* Telemetry back to unknown.  A camera that has gone away must not keep
     * reporting the battery and card state it had when it left — the whole
     * point of the sentinels is that absent data is distinguishable from a
     * reading (camera-telemetry.md §5.2).  The overheat latch is cam_core's
     * and deliberately survives this. */
    rc_telemetry_reset(ctx);
    /* Clear last_ip so a subsequent UDP datagram for that IP (e.g. the
     * SoftAP reassigned it to a different client) doesn't get attributed
     * to this slot by find_slot_by_ip in udp.c.  Re-populated on the next
     * station-associated / DHCP event. */
    ctx->last_ip          = 0;
    /* identify_attempted is intentionally NOT cleared — once a probe has run
     * this firmware session, the slot's model is settled (HERO4_* on success,
     * HERO_LEGACY_RC on failure).  Re-running the probe on every reconnect
     * adds no new information and risks misclassifying a transient HTTP
     * failure as a model downgrade. */
    camera_manager_on_wifi_disconnected(slot);

    ESP_LOGI(TAG, "slot %d: disassociated", slot);
}

/* ---- Promotion (replaces probe) ------------------------------------------ */

/*
 * Posted by the UDP RX task when the first datagram arrives from a slot's IP
 * (keepalive ACK, `st` response, `SH` echo, or `cv` response).  Idempotent —
 * duplicate posts are a no-op because the first one flips wifi_ready.
 *
 * Identification logic (UDP-only):
 *   - If a cv response has already been parsed into ctx->parsed_model_name,
 *     apply it directly.
 *   - Otherwise send another cv now.  The keepalive tick will keep retrying
 *     cv every 3 s until a response arrives (some cameras drop the very
 *     first cv on a fresh pair before the keepalive cycle is established).
 */
void rc_handle_promote(int slot)
{
    gopro_wifi_rc_ctx_t *ctx = &s_ctx[slot];
    if (ctx->wifi_ready) return;

    ctx->wifi_ready = true;
    camera_manager_on_camera_ready(slot);
    ESP_LOGI(TAG, "slot %d: promoted — camera ready", slot);

    bool active_pair = pair_attempt_addr_matches(ctx->mac);

    if (!ctx->identify_attempted && ctx->parsed_model_name[0] != '\0') {
        ctx->identify_attempted = true;
        camera_model_t mapped = gopro_model_from_name(ctx->parsed_model_name);
        if (!gopro_model_uses_rc_emulation(mapped)) {
            /* See clamp rationale in rc_handle_apply_cv comment block. */
            ESP_LOGW(TAG, "slot %d: cv-identified BLE-only model '%s' (fw='%s') "
                          "on RC slot — keeping LEGACY_RC",
                     slot, ctx->parsed_model_name, ctx->parsed_firmware);
        } else {
            ESP_LOGI(TAG, "slot %d: cv-identified at promote — model='%s' fw='%s'",
                     slot, ctx->parsed_model_name, ctx->parsed_firmware);
            camera_manager_set_model(slot, mapped);
            camera_manager_save_slot(slot);
            if (active_pair) pair_attempt_set_model(mapped);
        }
    } else if (!ctx->identify_attempted) {
        /* cv hasn't arrived yet — kick another one off; keepalive_tick will
         * keep retrying every 3 s until the camera answers.  No HTTP probe. */
        rc_send_cv(ctx->last_ip);
    }

    /* For the web-UI Add flow: any UDP response from the camera proves it's
     * a working RC GoPro, so promote = pair success.  If cv arrives later,
     * apply_cv will upgrade the model on the camera_manager side; the modal
     * is already closed by then, so set_model on the (terminal) pair_attempt
     * is a no-op — the home-screen card picks up the upgraded model on its
     * next refresh. */
    if (active_pair) {
        pair_attempt_advance(PAIR_ATTEMPT_SUCCESS);
    }

    /* Date/time is internally gated on gopro_model_supports_http_datetime() —
     * a no-op on every model except Hero4 Black/Silver. */
    rc_send_datetime(slot);
}

/* ---- Apply parsed cv data (work task) ------------------------------------ *
 *
 * Posted by the UDP RX task (rc_parse_cv_response) when a `cv` reply arrives
 * AFTER promote has already run — typically because the camera's keepalive
 * ACK reached us before the cv response.  Maps the parsed model_name string
 * to the camera_model_t enum and persists it (NVS-saved), then marks
 * identify_attempted so keepalive_tick stops re-sending `cv`.  The slot's
 * name field is intentionally left blank — there is no known WiFi RC
 * protocol path to retrieve the user-set camera name, and the model_name
 * string carried by `cv` is the model identity, not a user-set name.
 *
 * Defensive clamp: /api/rc/discovered is filtered MAC-only (GoPro OUI), so a
 * Hero6/7/8 incidentally on the SoftAP can be picked from the Hero3/Hero4 RC
 * list.  Stamping a BLE-only model (uses_ble_control) onto an RC slot would
 * orphan it on reboot — the BLE driver matches it via uses_ble_control and
 * claims the slot, but the camera has no BLE bond, so the slot is bricked.
 * In that case the cv-derived model is logged but NOT applied; the slot
 * stays at its current LEGACY_RC model and RC control keeps working.
 */
void rc_handle_apply_cv(int slot)
{
    if (slot < 0 || slot >= CAMERA_MAX_SLOTS) return;
    gopro_wifi_rc_ctx_t *ctx = &s_ctx[slot];
    if (ctx->parsed_model_name[0] == '\0') return;  /* nothing to apply */

    camera_model_t mapped = gopro_model_from_name(ctx->parsed_model_name);

    if (!gopro_model_uses_rc_emulation(mapped)) {
        ESP_LOGW(TAG, "slot %d: cv reports BLE-only model '%s' (fw='%s') on an "
                      "RC slot — keeping LEGACY_RC",
                 slot, ctx->parsed_model_name, ctx->parsed_firmware);
        ctx->identify_attempted = true;  /* stop the 3 s cv retries */
        if (pair_attempt_addr_matches(ctx->mac)) {
            pair_attempt_advance(PAIR_ATTEMPT_SUCCESS);
        }
        return;
    }

    ESP_LOGI(TAG, "slot %d: applying cv data — model='%s' (enum=%d) fw='%s'",
             slot, ctx->parsed_model_name, (int)mapped, ctx->parsed_firmware);

    camera_manager_set_model(slot, mapped);
    camera_manager_save_slot(slot);

    ctx->identify_attempted = true;

    /* If a pair attempt is in flight for this MAC, surface the resolved
     * model in the status before promote (or in addition to it).  set_model
     * is a no-op once the state is terminal (e.g. promote already advanced
     * to SUCCESS), so this is safe regardless of ordering. */
    if (pair_attempt_addr_matches(ctx->mac)) {
        pair_attempt_set_model(mapped);
        pair_attempt_advance(PAIR_ATTEMPT_SUCCESS);
    }
}

/* ---- Keepalive tick handler ---------------------------------------------- */

/*
 * Send a keepalive every RC_KEEPALIVE_INTERVAL_MS, then check the silence
 * window: if no UDP datagram (ACK or `st` response) has arrived from the camera
 * for RC_KEEPALIVE_SILENCE_MS, arm the WoL retry timer.  When traffic resumes
 * the RX task refreshes last_response_tick and the next tick disarms the timer.
 *
 * Also re-send `cv` on every tick until identify_attempted flips true — the
 * camera reliably ignores the very first cv on a fresh pair (it arrives
 * before the RC pairing has fully settled), so we keep nudging it once per
 * keepalive cycle.  apply_cv flips identify_attempted when a cv response
 * lands, terminating the retries.
 */
void rc_handle_keepalive_tick(int slot)
{
    gopro_wifi_rc_ctx_t *ctx = &s_ctx[slot];

    rc_send_keepalive(ctx->last_ip);

    if (!ctx->identify_attempted) {
        rc_send_cv(ctx->last_ip);
    }

    TickType_t now     = xTaskGetTickCount();
    TickType_t silence = now - ctx->last_response_tick;

    bool silent = (ctx->last_response_tick != 0 &&
                   silence > pdMS_TO_TICKS(RC_KEEPALIVE_SILENCE_MS));

    if (silent) {
        if (ctx->wol_retry_timer == NULL ||
            !esp_timer_is_active(ctx->wol_retry_timer)) {
            ESP_LOGW(TAG, "slot %d: silence %lu ms — arming WoL retry",
                     slot, (unsigned long)(silence * portTICK_PERIOD_MS));
            rc_arm_wol_retry_timer(ctx);

            /* Demote camera_manager state so the UI / CAN report the slot as
             * "connecting" (still associated to the SoftAP, just not answering)
             * instead of staying at "idle"/"recording".  Clearing wifi_ready
             * makes the next received UDP datagram re-trigger CMD_PROMOTE,
             * which calls camera_manager_on_camera_ready() to restore READY. */
            ctx->wifi_ready       = false;
            ctx->recording_status = CAMERA_RECORDING_UNKNOWN;
            camera_manager_on_camera_unresponsive(slot);
        }
    } else if (ctx->wol_retry_timer && esp_timer_is_active(ctx->wol_retry_timer)) {
        rc_disarm_wol_retry_timer(ctx);
    }
}

/* ---- WoL retry handler --------------------------------------------------- */

void rc_handle_wol_retry(int slot)
{
    gopro_wifi_rc_ctx_t *ctx = &s_ctx[slot];
    ESP_LOGD(TAG, "slot %d: WoL retry", slot);
    rc_send_wol(ctx->last_ip, ctx->mac);
    rc_send_keepalive(ctx->last_ip);
}
