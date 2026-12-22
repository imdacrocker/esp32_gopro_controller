/*
 * pair_complete.c — Legacy WiFi pair-complete orchestration (Hero6/7/8).
 *
 * After BLE pair + readiness, the camera bonds but does not register the
 * controller in its paired-apps list.  Without that registration the BLE
 * bond is volatile: commands work in real time but the camera UI shows
 * "no connection" and the bond is invalidated on power-cycle.  Registration
 * happens over HTTP on the camera's own WiFi AP at the legacy endpoint
 *
 *   GET http://10.5.5.9/gp/gpControl/command/wireless/pair/complete
 *       ?success=1&deviceName=<CONFIG_DEVICE_IDENTITY_NAME>
 *
 * Orchestration sequence (single one-shot task per pair):
 *
 *   READ_SSID       (BLE encrypted read GP-0002)
 *   READ_PASSWORD   (BLE encrypted read GP-0003)
 *   SET_WIFI_ON     (BLE TLV write cmd 0x17 = 1)
 *   WAIT_CAM_AP     (sleep to let the camera bring up its AP)
 *   STA_JOIN        (pause our SoftAP, switch to STA, connect to camera AP)
 *   HTTP_GET        (issue the wireless/pair/complete URL)
 *   STA_LEAVE       (always — leave radio back in AP mode)
 *   SET_WIFI_OFF    (BLE TLV write cmd 0x17 = 0; best-effort)
 *   COMPLETE        (mark first_pair_complete + advance pair_attempt)
 *
 * Any failure → terminate the BLE connection, fail the pair attempt with
 * PAIR_ERROR_PAIR_COMPLETE_FAIL, and remove the slot if it was registered
 * during this attempt (mirrors the frozen-model cleanup path in readiness.c).
 * No automatic retry — the user must re-initiate pairing.
 *
 * Concurrency: BLE reads/writes are issued from this task but their
 * callbacks fire on the NimBLE host task; we bridge via a single
 * binary-semaphore + scratch buffer.  Only one pair-complete may run at a
 * time (guarded by s_busy under s_gate_lock).  Callers arriving while a
 * task is running are queued via s_pending[]; the dying task drains
 * the queue before exiting, so deferred slots eventually run rather than
 * being dropped.
 */

#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_netif_ip_addr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "host/ble_hs.h"
#include "host/ble_gatt.h"
#include "host/ble_gap.h"
#include "os/os_mbuf.h"

#include "sdkconfig.h"
#include "wifi_manager.h"
#include "open_gopro_ble_internal.h"
#include "open_gopro_ble.h"
#include "camera_manager.h"
#include "gopro_model.h"

static const char *TAG = "gopro_ble/pc";

#define PC_READ_TIMEOUT_MS       3000
/* Time we let the camera spend bringing up its WiFi AP after SetWifi(ON).
 * On a real Hero7 the AP takes ~6–10 s to start beaconing. */
#define PC_CAM_AP_SETTLE_MS      8000
#define PC_STA_JOIN_TIMEOUT_MS   15000
#define PC_STA_RETRY_COUNT       3
#define PC_STA_RETRY_DELAY_MS    3000
#define PC_HTTP_TIMEOUT_MS       5000

/* Time we let the camera spend reconfiguring its AP after a WirelessBand
 * setting change.  Changing the band forces the camera to tear down and
 * re-advertise its AP on the new band; 5 s is enough on Hero7 in our
 * testing.  If the camera silently rejects the setting (e.g. the model
 * doesn't support 178) the delay is just wasted time, not harmful. */
#define PC_BAND_SETTLE_MS        5000

/* ---- BLE-read bridge ---------------------------------------------------- *
 *
 * Bridges ble_gattc_read (asynchronous, callback on NimBLE host task) to the
 * synchronous pair_complete_task with a semaphore + scratch buffer.  Single-
 * flight by design (pair_complete is gated to one task at a time), so a
 * single set of globals suffices.
 *
 * Generation tag: NimBLE has no public "cancel a pending read" API.  If our
 * timeout elapses before the callback fires (e.g. transient RF loss), the
 * BLE-stack-side read is still in flight — the callback WILL eventually run.
 * Without a tag, that late callback would overwrite our globals and signal
 * the semaphore, poisoning the next read_handle_blocking call (which would
 * then read stale data from the previous read as if it were its own result).
 *
 * Each call to read_handle_blocking atomically increments s_read_gen and
 * passes the post-increment value through ble_gattc_read's cb_arg.  The
 * callback compares its tag against the current generation; on mismatch
 * (i.e. it's the callback for a previous, now-abandoned read) it drops
 * itself unconditionally — no write to globals, no signal.  Combined with
 * the defensive drain at entry, this makes the bridge correct under all
 * timing interleavings, including cross-task interleaving introduced by
 * the pair_complete queue.
 */

static SemaphoreHandle_t        s_read_done;
static int                      s_read_status;   /* 0 = OK, !=0 = ATT status */
static char                     s_read_buf[33];
static uint16_t                 s_read_len;
static atomic_uint_least32_t    s_read_gen;      /* bumped per read */

static int on_ble_read(uint16_t conn_handle,
                        const struct ble_gatt_error *error,
                        struct ble_gatt_attr *attr, void *arg)
{
    (void)conn_handle;

    uint32_t my_gen  = (uint32_t)(uintptr_t)arg;
    uint32_t cur_gen = (uint32_t)atomic_load(&s_read_gen);
    if (my_gen != cur_gen) {
        ESP_LOGW(TAG, "stale BLE-read callback dropped (gen=%u, current=%u)",
                 (unsigned)my_gen, (unsigned)cur_gen);
        return 0;
    }

    s_read_status = error->status;
    if (s_read_status == 0 && attr && attr->om) {
        uint16_t len  = OS_MBUF_PKTLEN(attr->om);
        uint16_t copy = len < sizeof(s_read_buf) - 1 ? len : sizeof(s_read_buf) - 1;
        memset(s_read_buf, 0, sizeof(s_read_buf));
        os_mbuf_copydata(attr->om, 0, copy, s_read_buf);
        s_read_len = copy;
    } else {
        s_read_len = 0;
        s_read_buf[0] = '\0';
    }
    xSemaphoreGive(s_read_done);
    return 0;
}

static esp_err_t read_handle_blocking(uint16_t conn_handle, uint16_t att_handle,
                                       char *out, size_t out_sz, const char *name)
{
    /* Bump generation atomically.  Any in-flight callback from a previous
     * read carries an older tag and will drop itself in on_ble_read. */
    uint32_t my_gen = (uint32_t)(atomic_fetch_add(&s_read_gen, 1) + 1);

    /* Defensive drain: removes any signal a stale callback raised between
     * our last cycle and the gen bump above.  With the gen tag in place a
     * stale signal can no longer happen (the callback short-circuits before
     * touching the semaphore) but the drain is essentially free and closes
     * the window for any future code path that signals without tagging. */
    (void)xSemaphoreTake(s_read_done, 0);

    int rc = ble_gattc_read(conn_handle, att_handle, on_ble_read,
                             (void *)(uintptr_t)my_gen);
    if (rc != 0) {
        ESP_LOGE(TAG, "%s read enqueue rc=%d", name, rc);
        return ESP_FAIL;
    }
    if (xSemaphoreTake(s_read_done, pdMS_TO_TICKS(PC_READ_TIMEOUT_MS)) != pdTRUE) {
        /* The pending callback (if it ever fires) will see its tag mismatch
         * the next read's tag and drop itself.  Nothing to clean up here. */
        ESP_LOGE(TAG, "%s read timed out", name);
        return ESP_ERR_TIMEOUT;
    }
    if (s_read_status != 0) {
        ESP_LOGE(TAG, "%s read failed status=0x%04x", name, s_read_status);
        return ESP_FAIL;
    }
    if (s_read_len == 0) {
        ESP_LOGE(TAG, "%s read returned 0 bytes", name);
        return ESP_FAIL;
    }
    strlcpy(out, s_read_buf, out_sz);
    return ESP_OK;
}

/* ---- URL encoding ------------------------------------------------------- */

/*
 * Percent-encode anything that isn't unreserved per RFC 3986 (ALPHA / DIGIT /
 * "-" / "." / "_" / "~").  Defensive — CONFIG_DEVICE_IDENTITY_NAME currently contains
 * a space which absolutely needs escaping; future identities might include
 * other punctuation.
 */
static void urlencode(const char *in, char *out, size_t out_sz)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t oi = 0;
    for (size_t i = 0; in[i] != '\0' && oi + 3 < out_sz; i++) {
        unsigned char c = (unsigned char)in[i];
        bool unreserved = (c >= 'A' && c <= 'Z') ||
                          (c >= 'a' && c <= 'z') ||
                          (c >= '0' && c <= '9') ||
                          c == '-' || c == '.' || c == '_' || c == '~';
        if (unreserved) {
            out[oi++] = (char)c;
        } else {
            out[oi++] = '%';
            out[oi++] = hex[(c >> 4) & 0x0F];
            out[oi++] = hex[c & 0x0F];
        }
    }
    out[oi] = '\0';
}

/* ---- Orchestration task ------------------------------------------------- */

/*
 * Single-flight gate.  Only one pair_complete_task may run at a time — the
 * STA-join step would otherwise contend on the single WiFi radio, and many
 * pieces of state in this module (s_read_done bridge, status.c band-query
 * bridge) are not slot-keyed for the same reason.
 *
 * Cross-slot serialisation is enforced by s_gate_lock + s_busy.  If a second
 * caller arrives while a task is running, we mark it in s_pending[] and
 * return; when the running task ends, release_busy_and_drain() spawns the
 * deferred slot's task before the dying task exits.  This replaces an
 * earlier "drop on the floor with a warning" path that left the second
 * camera permanently half-paired on first-pair of two cameras booted
 * together.
 *
 * The lock is acquired by both readiness.c (NimBLE host task) and
 * release_busy_and_drain (the dying pair_complete_task on its own FreeRTOS
 * task), so it's not optional even though the original single-caller code
 * could get away without it.
 */
static bool             s_busy;
static SemaphoreHandle_t s_gate_lock;
static bool             s_pending[CAMERA_MAX_SLOTS];   /* by gopro_ctx_index */

typedef struct {
    gopro_ble_ctx_t *ctx;
    uint16_t         conn_handle;
} pc_args_t;

/*
 * Called from every exit point of pair_complete_task (and from the spawn-
 * failure cleanup in gopro_pair_complete_run) in place of the bare
 * s_busy = false write.  Clears the busy flag and, if a slot was deferred
 * while we were running, spawns its pair_complete next.
 */
static void release_busy_and_drain(void)
{
    int drain_idx = -1;

    xSemaphoreTake(s_gate_lock, portMAX_DELAY);
    s_busy = false;
    for (int i = 0; i < CAMERA_MAX_SLOTS; i++) {
        if (s_pending[i]) {
            s_pending[i] = false;
            drain_idx = i;
            break;
        }
    }
    xSemaphoreGive(s_gate_lock);

    gopro_ble_ctx_t *ctx = gopro_ctx_by_index(drain_idx);
    if (!ctx) return;

    if (ctx->conn_handle == GOPRO_CONN_NONE) {
        ESP_LOGW(TAG, "slot %d: deferred pair-complete dropped (link gone "
                      "before its turn)", ctx->slot);
        return;
    }
    ESP_LOGI(TAG, "slot %d: draining deferred pair-complete", ctx->slot);
    gopro_pair_complete_run(ctx);
}

static void fail_and_cleanup(int slot, uint16_t conn_handle, const char *reason)
{
    ESP_LOGE(TAG, "slot %d: pair-complete failed: %s", slot, reason);

    /* No SetWifi(OFF) cleanup — we never turned the camera AP on. */

    /*
     * pair_attempt_fail() queues rollback_cb on the esp_timer task, and that
     * is the single owner of slot removal: it re-resolves the slot by MAC and
     * removes it only when this attempt created it and it never finished its
     * first pair.
     *
     * This function used to also call camera_manager_remove_slot(slot)
     * directly.  Two bugs came out of that.  The removals raced -- rollback_cb
     * looked the slot up while this one was still mid-teardown, so both ran
     * and the second decrement destroyed an unrelated camera.  And the direct
     * call was unconditional, so a pair-complete failure while re-pairing an
     * already-working camera deleted it, which rollback_cb is specifically
     * written not to do.  Leave removal to rollback_cb. */
    pair_attempt_fail(PAIR_ERROR_PAIR_COMPLETE_FAIL, reason);
    if (conn_handle != GOPRO_CONN_NONE) {
        ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    }
}

static void pair_complete_task(void *arg)
{
    pc_args_t *args = (pc_args_t *)arg;
    gopro_ble_ctx_t *ctx         = args->ctx;
    uint16_t         conn_handle = args->conn_handle;
    free(args);

    /* `slot` is for the log.  This task runs for up to a minute, and removing
     * another camera meanwhile renumbers this one, so anything that acts on a
     * slot looks it up again by MAC. */
    int     slot = ctx->slot;
    uint8_t mac[6];
    memcpy(mac, ctx->mac, sizeof(mac));

    ESP_LOGI(TAG, "slot %d: pair-complete orchestration starting", slot);

    /* The pair_attempt watchdog defaults to 20 s from begin().  By the time
     * we're invoked the BLE setup has already consumed ~15 s of that budget
     * and the full pair-complete path (band settle + STA join + HTTP + AP
     * restore) takes another ~25 s.  Hand the watchdog a fresh 60 s so it
     * still catches genuine hangs without tripping on normal operation. */
    pair_attempt_reset_watchdog(60000);

    if (ctx->conn_handle != conn_handle) {
        ESP_LOGW(TAG, "slot %d: BLE link gone before pair-complete started", slot);
        release_busy_and_drain();
        vTaskDelete(NULL);
        return;
    }
    if (ctx->gatt.wifi_ap_ssid == 0 || ctx->gatt.wifi_ap_password == 0) {
        fail_and_cleanup(slot, conn_handle, "missing WiFi AP creds handles");
        release_busy_and_drain();
        vTaskDelete(NULL);
        return;
    }

    /* 1. Read SSID */
    char ssid[33];
    if (read_handle_blocking(conn_handle, ctx->gatt.wifi_ap_ssid,
                              ssid, sizeof(ssid), "SSID") != ESP_OK) {
        fail_and_cleanup(slot, conn_handle, "SSID read failed");
        release_busy_and_drain();
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG, "slot %d: read SSID=\"%s\"", slot, ssid);

    /* 2. Read password */
    char password[33];
    if (read_handle_blocking(conn_handle, ctx->gatt.wifi_ap_password,
                              password, sizeof(password), "password") != ESP_OK) {
        fail_and_cleanup(slot, conn_handle, "password read failed");
        release_busy_and_drain();
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG, "slot %d: read password=\"%s\" (%d bytes)",
             slot, password, (int)strlen(password));

    /* 3. SetWifi(ON) skipped — the camera's AP is already up after the BLE
     * session is established, and explicitly toggling it appears to push the
     * radio onto 5 GHz, which our ESP32 STA can't join.  Leaving the camera's
     * AP in whatever state it negotiated for itself. */

    /* 3a. Query status 76 (WirelessBand) and fail fast if the camera is on
     * 5 GHz.  The ESP32-S3 radio is 2.4 GHz only — if the camera is beaconing
     * on a 5 GHz channel we cannot scan it and 3 × 8 s of failed STA attempts
     * end with a generic error.  Asking up-front lets us tell the user the
     * exact knob to change.  Older firmware may not include the entry in its
     * response (out_known=false) — in that case proceed and let the STA join
     * either succeed or fail with the existing message. */
    bool band_known = false, band_5ghz = false;
    (void)gopro_status_query_band_blocking(ctx, 2000, &band_known, &band_5ghz);
    if (band_known && band_5ghz) {
        ESP_LOGE(TAG, "slot %d: camera reports 5 GHz — set Preferences -> "
                      "Connections -> Wi-Fi Band -> 2.4 GHz on the camera "
                      "and re-pair", slot);
        fail_and_cleanup(slot, conn_handle,
                         "Camera on 5 GHz; set Wi-Fi Band to 2.4 GHz, re-pair");
        release_busy_and_drain();
        vTaskDelete(NULL);
        return;
    }

    /* 3b. Force the camera's WiFi band to 2.4 GHz via setting 178.  Hero7's
     * firmware rejects this with INVALID_PARAM (settings_resp id=0xB2
     * status=0x02 — verified on HD7.01.01.90.71), so for legacy-BLE cameras
     * we skip the write and the matching settle wait entirely.  Hero9+ accepts
     * it; Hero6/Hero8 status unverified, so we try and let the camera answer.
     *
     * Either way the band-status check above is the authoritative pre-flight;
     * this is just a best-effort nudge for cameras that haven't been manually
     * configured to 2.4 GHz. */
    camera_model_t model = camera_manager_get_model(camera_manager_find_by_mac(mac));
    if (!gopro_model_uses_legacy_ble(model)) {
        if (gopro_control_send_set_wifi_band(ctx, GOPRO_WIFI_BAND_2_4GHZ) == 0) {
            vTaskDelay(pdMS_TO_TICKS(PC_BAND_SETTLE_MS));
        }
    }

    /* 4. Pause our SoftAP, switch to STA, join the camera.  Retried — the
     * camera may not be beaconing yet on the first attempt even after the
     * settle delay above; each retry gives it another 15 s window.  If all
     * attempts miss, the camera is most likely still advertising on 5 GHz
     * (the ESP32-S3 radio is 2.4 GHz only) and the user may need to set the
     * camera's Wi-Fi band manually under Preferences -> Connections. */
    uint32_t gw_ip = 0;
    wifi_mgr_err_t we = WIFI_MGR_ERR_INTERNAL;
    for (int attempt = 1; attempt <= PC_STA_RETRY_COUNT; attempt++) {
        we = wifi_manager_sta_join(ssid, password, &gw_ip,
                                    PC_STA_JOIN_TIMEOUT_MS);
        if (we == WIFI_MGR_OK && gw_ip != 0) {
            break;
        }
        ESP_LOGW(TAG, "slot %d: STA join attempt %d/%d failed (err=%d)",
                 slot, attempt, PC_STA_RETRY_COUNT, (int)we);
        if (attempt < PC_STA_RETRY_COUNT) {
            vTaskDelay(pdMS_TO_TICKS(PC_STA_RETRY_DELAY_MS));
        }
    }
    if (we != WIFI_MGR_OK || gw_ip == 0) {
        ESP_LOGE(TAG, "slot %d: STA join failed after %d attempts (last err=%d) — "
                       "check Hero7 Preferences -> Connections -> Wi-Fi Band is 2.4 GHz",
                 slot, PC_STA_RETRY_COUNT, (int)we);
        fail_and_cleanup(slot, conn_handle, "STA join failed (check Wi-Fi band on camera)");
        release_busy_and_drain();
        vTaskDelete(NULL);
        return;
    }

    /* 5. Issue HTTP GET wireless/pair/complete?success=1&deviceName=... */
    char encoded_name[3 * sizeof(CONFIG_DEVICE_IDENTITY_NAME) + 1];
    urlencode(CONFIG_DEVICE_IDENTITY_NAME, encoded_name, sizeof(encoded_name));

    esp_ip4_addr_t gw = { .addr = gw_ip };
    char url[192];
    snprintf(url, sizeof(url),
             "http://" IPSTR "/gp/gpControl/command/wireless/pair/complete"
             "?success=1&deviceName=%s",
             IP2STR(&gw), encoded_name);
    ESP_LOGI(TAG, "slot %d: GET %s", slot, url);

    esp_http_client_config_t http_cfg = {
        .url             = url,
        .timeout_ms      = PC_HTTP_TIMEOUT_MS,
        .disable_auto_redirect = true,
    };
    esp_http_client_handle_t client = esp_http_client_init(&http_cfg);
    if (!client) {
        /* OOM — esp_http_client_get_status_code() would deref a NULL handle.
         * Restore the radio to AP mode and fail the attempt cleanly. */
        ESP_LOGE(TAG, "slot %d: esp_http_client_init failed (OOM)", slot);
        wifi_manager_sta_leave();
        fail_and_cleanup(slot, conn_handle, "HTTP client init failed");
        release_busy_and_drain();
        vTaskDelete(NULL);
        return;
    }
    esp_err_t herr = esp_http_client_perform(client);
    /* Status is set as soon as headers parse, even if a later body error
     * fires.  Grab it unconditionally so partial-response cases (e.g.
     * GoPro's non-RFC-compliant chunked encoding) still tell us whether the
     * camera processed the request. */
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    /* 6. Leave STA, restore AP — regardless of HTTP outcome. */
    wifi_manager_sta_leave();

    /* Hero7's HTTP server returns malformed chunked responses that trip
     * esp_http_client once the body starts streaming.  By then the camera has
     * already processed the request and registered the controller — whether we
     * can parse the reply doesn't change camera-side state.
     *
     * So a 2xx status is success no matter what herr says.  This used to
     * whitelist ESP_ERR_HTTP_INCOMPLETE_DATA specifically, but a Hero7
     * (HD7.01.01.90.71) answers 200 and then simply closes the socket, which
     * surfaces as ESP_ERR_HTTP_CONNECTION_CLOSED instead:
     *
     *   E HTTP_CLIENT: Incomplete chunked data received -1
     *   E pair-complete HTTP failed err=ESP_ERR_HTTP_CONNECTION_CLOSED status=200
     *
     * That rejected a pairing the camera had in fact completed.  Keying on the
     * status we did parse, rather than on which body error fired, covers both
     * spellings and any future one.  status == 0 (no status line we recognise)
     * stays limited to the partial-data case, so a genuine connect failure or
     * timeout — which also reports status 0 — still fails. */
    bool http_ok = (status >= 200 && status < 300) ||
                   (herr == ESP_ERR_HTTP_INCOMPLETE_DATA && status == 0);

    if (!http_ok) {
        ESP_LOGE(TAG, "slot %d: pair-complete HTTP failed err=%s status=%d",
                 slot, esp_err_to_name(herr), status);
        fail_and_cleanup(slot, conn_handle, "wireless/pair/complete HTTP failed");
        release_busy_and_drain();
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG, "slot %d: wireless/pair/complete OK (err=%s status=%d)",
             slot, esp_err_to_name(herr), status);

    /* SetWifi(OFF) cleanup skipped — we never turned the camera AP on (it
     * was already up), so we leave it in whatever state we found it. */

    /* 8. Persist + advance.  Mirrors the tail of complete_connection_sequence. */
    camera_manager_mark_first_pair_complete(camera_manager_find_by_mac(mac));
    pair_attempt_advance(PAIR_ATTEMPT_SUCCESS);

    ESP_LOGI(TAG, "slot %d: pair-complete orchestration done", slot);
    release_busy_and_drain();
    vTaskDelete(NULL);
}

/* ---- Public entry point ------------------------------------------------- */

void gopro_pair_complete_run(gopro_ble_ctx_t *ctx)
{
    if (!ctx || ctx->conn_handle == GOPRO_CONN_NONE) {
        ESP_LOGW(TAG, "pair_complete_run called without an active link");
        return;
    }

    /* Lazy-init.  The very first call always lands on the NimBLE host task
     * (readiness completion of the first slot), and at that point no other
     * thread can be entering this function — so initialising here without
     * its own lock is safe.  Subsequent calls observe the initialised
     * primitives and use s_gate_lock for mutual exclusion. */
    if (s_gate_lock == NULL) {
        s_gate_lock = xSemaphoreCreateMutex();
        if (s_gate_lock == NULL) {
            ESP_LOGE(TAG, "slot %d: gate lock alloc failed", ctx->slot);
            fail_and_cleanup(ctx->slot, ctx->conn_handle, "gate lock OOM");
            return;
        }
    }
    if (s_read_done == NULL) {
        s_read_done = xSemaphoreCreateBinary();
    }

    /* Atomic test-and-set on s_busy under the lock.  If another task is
     * already running, defer this slot's pair-complete; the running task
     * will drain s_pending[] on exit and spawn the next one. */
    xSemaphoreTake(s_gate_lock, portMAX_DELAY);
    if (s_busy) {
        s_pending[gopro_ctx_index(ctx)] = true;
        xSemaphoreGive(s_gate_lock);
        ESP_LOGI(TAG, "slot %d: pair-complete deferred (another in flight)",
                 ctx->slot);
        return;
    }
    s_busy = true;
    xSemaphoreGive(s_gate_lock);

    pc_args_t *args = malloc(sizeof(*args));
    if (!args) {
        ESP_LOGE(TAG, "slot %d: pair-complete malloc failed", ctx->slot);
        release_busy_and_drain();
        fail_and_cleanup(ctx->slot, ctx->conn_handle, "OOM");
        return;
    }
    args->ctx         = ctx;
    args->conn_handle = ctx->conn_handle;

    BaseType_t ok = xTaskCreate(pair_complete_task, "gopro_pc", 5120,
                                 args, tskIDLE_PRIORITY + 4, NULL);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "slot %d: pair-complete task create failed", ctx->slot);
        free(args);
        release_busy_and_drain();
        fail_and_cleanup(ctx->slot, ctx->conn_handle, "task create failed");
    }
}
