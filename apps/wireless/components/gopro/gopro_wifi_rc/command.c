/*
 * command.c — Shutter task (UDP), the minimal HTTP/1.0 GET helper shared by
 * every HTTP caller in this component (date/time, sleep, the telemetry status
 * poll in http_status.c), and the date/time setter itself.
 *
 * §17.2.5 (identify), §17.2.6 (date/time), §17.7 (shutter), §17.8 (sync time).
 */

#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "esp_log.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "lwip/ip4_addr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "camera_manager.h"
#include "can_manager.h"
#include "gopro_model.h"
#include "gopro_wifi_rc_internal.h"
#include "http_framing.h"

static const char *TAG = "gopro_rc/cmd";

/* ---- Plain HTTP/1.0 GET helper ------------------------------------------- */

/*
 * Minimal HTTP/1.0 GET via raw lwIP BSD sockets.  HTTP/1.0 closes the
 * connection after the response, so we read until EOF (or buf_len-1).
 *
 * Returns the HTTP status code (e.g. 200) on success, or -1 on transport
 * failure (connect / send / empty recv).  resp_buf, if non-NULL, receives the
 * body (after stripping the response headers) NUL-terminated; silently
 * truncated if buf_len-1 is exceeded.
 *
 * `quiet` demotes the per-stage trace below from INFO to VERBOSE.  Pass true
 * from anything that calls this on a timer: the trace is five lines per
 * request, which at the telemetry poll's cadence would fill the 64 kB log ring
 * with HTTP chatter and bury everything else.  One-shot callers (date/time,
 * sleep) pass false and keep the trace, which is what makes a camera-specific
 * failure legible.  Warnings are not affected by this flag.
 *
 * VERBOSE rather than DEBUG, because DEBUG did not actually achieve the
 * paragraph above: log_ring_init() raises "*" to ESP_LOG_DEBUG so the
 * diagnostic ring captures DEBUG, and this component is not on its denylist of
 * silenced tags.  The quiet path therefore still landed in every field
 * capture — 14% of a real 64 kB report, next to under 1% for the BLE cameras
 * the report was pulled to diagnose.  Anything demoted for volume has to clear
 * the ring's floor, not just INFO.
 */
#define HTTP_TRACE(fmt, ...)                                   \
    do {                                                       \
        if (quiet) { ESP_LOGV(TAG, fmt, ##__VA_ARGS__); }      \
        else       { ESP_LOGI(TAG, fmt, ##__VA_ARGS__); }      \
    } while (0)

/*
 * Log a bounded, escaped prefix of a response whose headers we could not find
 * the end of.  CR and LF are spelled out, since they are the whole question.
 */
static void log_framing_sample(const char *buf, int len)
{
    char   sample[160];
    size_t o    = 0;
    int    take = (len < 48) ? len : 48;

    for (int i = 0; i < take && o + 5u < sizeof(sample); i++) {
        unsigned char c = (unsigned char)buf[i];
        if (c == '\r') {
            sample[o++] = '\\';
            sample[o++] = 'r';
        } else if (c == '\n') {
            sample[o++] = '\\';
            sample[o++] = 'n';
        } else if (c >= 0x20u && c < 0x7fu) {
            sample[o++] = (char)c;
        } else {
            o += (size_t)snprintf(sample + o, sizeof(sample) - o, "\\x%02x", c);
        }
    }
    sample[o] = '\0';

    ESP_LOGW(TAG, "  └ no header/body separator in %d bytes, first %d: \"%s\"",
             len, take, sample);
}

int rc_http_get(uint32_t ip, const char *path, int timeout_ms,
                char *resp_buf, size_t buf_len, bool quiet)
{
    /* Format IP for logs and Host header (ip is in network byte order). */
    char ip_str[16];
    ip4_addr_t a = { .addr = ip };
    ip4addr_ntoa_r(&a, ip_str, sizeof(ip_str));

    /* Each HTTP transaction stage is traced so we can see exactly where a
     * camera-specific failure (RST, slow recv, etc.) lands.  See `quiet`. */
    HTTP_TRACE("HTTP GET http://%s%s (timeout %d ms)",
             ip_str, path, timeout_ms);

    int sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock < 0) {
        ESP_LOGW(TAG, "  └ socket() failed: errno=%d", errno);
        return -1;
    }

    /*
     * Close this socket with an RST rather than a FIN.
     *
     * We speak HTTP/1.0, so the CAMERA closes the connection when it has sent
     * its response — which makes the camera the active closer, and leaves the
     * TIME_WAIT on the camera rather than on us.  A GoPro from 2014 polled on
     * a timer accumulates one per poll and holds each for its stack's 2×MSL;
     * when that outruns its socket pool, new SYNs are answered with RST and
     * its UDP responder stops with them.  Observed on a Hero 4 Silver: dead
     * within 30-45 s of every promote, and solid on the build before this
     * telemetry poll existed (§8.1 of the design doc has the evidence).
     *
     * SO_LINGER with a zero timeout makes close() abort instead, so the
     * camera's PCB is destroyed on the spot and nothing is held.  Safe at
     * every close() below: we are done reading in all of them, either at EOF
     * or because we have all we can hold, so an RST discards nothing we
     * wanted.  Set here, once, so every exit path gets it — including the
     * timeout paths, where releasing the camera's socket early matters most.
     *
     * Needs CONFIG_LWIP_SO_LINGER, set in the app's sdkconfig.defaults.  A
     * failure here is not fatal: it costs politeness, not correctness, so it
     * is logged at DEBUG and the request proceeds.
     */
    struct linger lg = { .l_onoff = 1, .l_linger = 0 };
    if (setsockopt(sock, SOL_SOCKET, SO_LINGER, &lg, sizeof(lg)) != 0) {
        ESP_LOGD(TAG, "  └ SO_LINGER unavailable: errno=%d — close will FIN, "
                      "leaving a TIME_WAIT on the camera", errno);
    }

    /* Non-blocking connect + select-based timeout.
     *
     * ESP-IDF lwIP's blocking connect() does NOT honor SO_SNDTIMEO — observed
     * 18 s waits with a 2 s SO_SNDTIMEO when the camera silently drops the
     * SYN (Hero3/Hero7 in RC mode have no HTTP server on their STA interface
     * and exhaust the full TCP SYN-retry window before failing with errno=113
     * EHOSTUNREACH).
     *
     * Using O_NONBLOCK + select() bounds the wait to exactly timeout_ms,
     * which keeps the work task responsive (≤ 2 s blocked on the identify
     * probe instead of ≤ 18 s — short enough that keepalive ticks for ready
     * slots aren't starved). */
    int flags = fcntl(sock, F_GETFL, 0);
    if (fcntl(sock, F_SETFL, flags | O_NONBLOCK) < 0) {
        ESP_LOGW(TAG, "  └ fcntl O_NONBLOCK failed: errno=%d", errno);
        close(sock);
        return -1;
    }

    struct sockaddr_in addr = {
        .sin_family      = AF_INET,
        .sin_port        = htons(RC_HTTP_PORT),
        .sin_addr.s_addr = ip,
    };

    TickType_t t0 = xTaskGetTickCount();
    int rc = connect(sock, (struct sockaddr *)&addr, sizeof(addr));
    if (rc < 0 && errno != EINPROGRESS) {
        HTTP_TRACE("  └ connect failed immediately: errno=%d", errno);
        close(sock);
        return -1;
    }

    if (rc != 0) {
        /* Wait for socket to become writable = connect resolved (success or
         * fail).  select() respects timeout_ms exactly. */
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(sock, &wfds);
        struct timeval ctv = {
            .tv_sec  = timeout_ms / 1000,
            .tv_usec = (timeout_ms % 1000) * 1000,
        };
        int sel = select(sock + 1, NULL, &wfds, NULL, &ctv);
        if (sel <= 0) {
            HTTP_TRACE("  └ connect timed out after %lu ms (sel=%d errno=%d) "
                          "— camera has no HTTP server on STA",
                     (unsigned long)((xTaskGetTickCount() - t0) * portTICK_PERIOD_MS),
                     sel, errno);
            close(sock);
            return -1;
        }

        /* Connect resolved — check whether it succeeded. */
        int conn_err = 0;
        socklen_t conn_err_len = sizeof(conn_err);
        if (getsockopt(sock, SOL_SOCKET, SO_ERROR, &conn_err, &conn_err_len) < 0
            || conn_err != 0) {
            HTTP_TRACE("  └ connect failed after %lu ms: errno=%d (%s)",
                     (unsigned long)((xTaskGetTickCount() - t0) * portTICK_PERIOD_MS),
                     conn_err,
                     conn_err == 104 ? "ECONNRESET — no HTTP server on STA" :
                     conn_err == 110 ? "ETIMEDOUT" :
                     conn_err == 111 ? "ECONNREFUSED" :
                     conn_err == 113 ? "EHOSTUNREACH — SYN retries exhausted" : "?");
            close(sock);
            return -1;
        }
    }
    HTTP_TRACE("  └ connected in %lu ms",
             (unsigned long)((xTaskGetTickCount() - t0) * portTICK_PERIOD_MS));

    /* Restore blocking mode for send/recv (driven by SO_RCVTIMEO/SO_SNDTIMEO,
     * which DO apply correctly outside of connect). */
    fcntl(sock, F_SETFL, flags);

    struct timeval tv = {
        .tv_sec  = timeout_ms / 1000,
        .tv_usec = (timeout_ms % 1000) * 1000,
    };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    /* Minimal HTTP/1.0 request — no extra headers that confuse Hero4. */
    char req[256];
    int  req_len = snprintf(req, sizeof(req),
                            "GET %s HTTP/1.0\r\nHost: %s\r\n\r\n",
                            path, ip_str);
    TickType_t t1 = xTaskGetTickCount();
    int sent = send(sock, req, req_len, 0);
    if (sent < 0) {
        HTTP_TRACE("  └ send failed: errno=%d", errno);
        close(sock);
        return -1;
    }
    HTTP_TRACE("  └ sent %d/%d bytes in %lu ms",
             sent, req_len,
             (unsigned long)((xTaskGetTickCount() - t1) * portTICK_PERIOD_MS));

    /* If the caller didn't supply a buffer, drain into a tiny scratch just
     * long enough to parse the status line. */
    char  scratch[RC_HTTP_CMD_RESP_MAX];
    char *rbuf;
    int   rbuf_size;
    if (resp_buf && buf_len > 0) {
        rbuf      = resp_buf;
        rbuf_size = (int)buf_len;
    } else {
        rbuf      = scratch;
        rbuf_size = (int)sizeof(scratch);
    }

    TickType_t t2 = xTaskGetTickCount();
    int total = 0;
    int n;
    while ((n = recv(sock, rbuf + total, rbuf_size - 1 - total, 0)) > 0) {
        total += n;
        if (total >= rbuf_size - 1) break;
    }
    int recv_errno = (n < 0) ? errno : 0;
    rbuf[total] = '\0';
    close(sock);

    HTTP_TRACE("  └ recv: %d bytes in %lu ms (last n=%d errno=%d)",
             total,
             (unsigned long)((xTaskGetTickCount() - t2) * portTICK_PERIOD_MS),
             n, recv_errno);

    if (total == 0) return -1;

    /* Parse "HTTP/1.x NNN ..." status line. */
    int status = -1;
    if (strncmp(rbuf, "HTTP/", 5) == 0) {
        const char *sp = strchr(rbuf, ' ');
        if (sp) status = atoi(sp + 1);
    }
    HTTP_TRACE("  └ HTTP status=%d", status);

    /* If the caller asked for the body, strip headers in-place. */
    if (resp_buf && buf_len > 0) {
        int off = rc_http_body_offset(rbuf, (size_t)total);
        if (off >= 0) {
            size_t body_len = (size_t)total - (size_t)off;
            memmove(rbuf, rbuf + off, body_len);
            rbuf[body_len] = '\0';
        } else {
            /*
             * No header/body separator in any accepted framing.  Loud and
             * unconditional: the caller sees an empty body and cannot tell
             * this apart from a camera that genuinely sent none, so the only
             * place the difference can be recorded is here.  The escaped
             * prefix is what identifies the framing of a camera we have not
             * seen before, and it is bounded so a wedged camera cannot flood
             * the ring.
             */
            log_framing_sample(rbuf, total);
            rbuf[0] = '\0';
        }
    }

    return status;
}

#undef HTTP_TRACE

/* ---- Shutter task (priority 7) ------------------------------------------- */

/*
 * Loop forever on s_shutter_queue.  Each enqueued command carries its own
 * destination IP and repeat count, so the task is transport-agnostic:
 *   - Broadcast (set_desired_recording_all)  → ip = 0xFFFFFFFFu, repeat = 3
 *   - Unicast   (per-slot / mismatch poll)   → ip = slot's last_ip, repeat = 1
 *
 * Repeats are sent back-to-back with no delay; at 54 Mbps a 14-byte SH frame
 * is sub-millisecond of airtime, so three sends complete in well under 1 ms.
 */
void rc_shutter_task(void *arg)
{
    (void)arg;
    rc_shutter_cmd_t cmd;
    while (1) {
        xQueueReceive(s_shutter_queue, &cmd, portMAX_DELAY);
        for (int i = 0; i < cmd.repeat; i++) {
            rc_send_sh(cmd.ip, cmd.start);
        }
        ESP_LOGI(TAG, "SH %s %s x%u",
                 cmd.start ? "start" : "stop",
                 cmd.ip == 0xFFFFFFFFu ? "broadcast" : "unicast",
                 (unsigned)cmd.repeat);
    }
}

/* ---- Date/time sync (§17.2.6) -------------------------------------------- */

/*
 * Send the current local time to a single slot's camera over HTTP/1.0.
 *
 * Gated by:
 *   - gopro_model_supports_http_datetime() — false for HERO_LEGACY_RC, so
 *     Hero3-class slots silently skip without a noisy log.
 *   - can_manager_utc_is_session_synced() — true only after a live UTC source
 *     has won this session (CAN GPS frame or web-UI manual set).  An NVS-
 *     restored UTC at boot does NOT unlock this path; we'd rather leave the
 *     camera's clock untouched than overwrite it with a stale value.
 *
 * URL format follows the Lua-verified template: each of the six time fields
 * (year mod 100, month, day, hour, minute, second) is URL-encoded as %XX hex.
 *
 * Local time is computed by shifting the UTC epoch by the user-set timezone
 * offset (`can_manager_get_tz_offset()`, whole hours) before breaking it down
 * with gmtime_r — same pattern as api_system.c's /api/utc handler.
 */
void rc_send_datetime(gopro_wifi_rc_ctx_t *ctx)
{
    int slot = ctx->slot;
    if (!ctx->last_ip) {
        ESP_LOGI(TAG, "slot %d: datetime (HTTP) skipped — no IP (not promoted)",
                 slot);
        return;
    }

    camera_model_t model = camera_manager_get_model(slot);
    if (!gopro_model_supports_http_datetime(model)) {
        ESP_LOGI(TAG, "slot %d: datetime (HTTP) skipped — model %d has no HTTP datetime path",
                 slot, (int)model);
        return;
    }

    if (!can_manager_utc_is_session_synced()) {
        ESP_LOGI(TAG, "slot %d: datetime (HTTP) skipped — UTC not session-synced",
                 slot);
        return;
    }

    int8_t tz = can_manager_get_tz_offset();
    time_t  t;
    struct tm now;
    time(&t);
    t += (time_t)tz * 3600;
    gmtime_r(&t, &now);

    char path[80];
    snprintf(path, sizeof(path), RC_HTTP_PATH_DATETIME_FMT,
             (now.tm_year + 1900) % 100,
             now.tm_mon + 1,
             now.tm_mday,
             now.tm_hour,
             now.tm_min,
             now.tm_sec);

    ESP_LOGI(TAG, "slot %d: datetime (HTTP) sending %04d-%02d-%02d %02d:%02d:%02d (tz=UTC%+d)",
             slot, now.tm_year + 1900, now.tm_mon + 1, now.tm_mday,
             now.tm_hour, now.tm_min, now.tm_sec, (int)tz);

    int code = rc_http_get(ctx->last_ip, path, RC_HTTP_TIMEOUT_MS, NULL, 0,
                           false /* one-shot: keep the trace */);
    if (code == 200) {
        ESP_LOGI(TAG, "slot %d: datetime (HTTP) set OK", slot);
    } else {
        ESP_LOGW(TAG, "slot %d: datetime (HTTP) set FAILED → HTTP %d", slot, code);
    }
}

/* ---- Sleep (camera power off) ------------------------------------------- *
 *
 * Issued by shutdown_manager via the camera_driver_t.sleep vtable entry.
 * Path /gp/gpControl/command/system/sleep is documented for Hero4 and
 * verified on Hero5; the rest of the RC-emulation family is best-effort.
 * Models that silently 404 will simply auto-sleep once their keepalive
 * times out — we don't care about the response code beyond logging it.
 */
esp_err_t rc_send_sleep(gopro_wifi_rc_ctx_t *ctx)
{
    int slot = ctx->slot;
    if (!ctx->last_ip) {
        ESP_LOGI(TAG, "slot %d: sleep (HTTP) skipped — no IP", slot);
        return ESP_ERR_INVALID_STATE;
    }

    ESP_LOGI(TAG, "slot %d: sleep (HTTP) → %s", slot, RC_HTTP_PATH_SLEEP);
    int code = rc_http_get(ctx->last_ip, RC_HTTP_PATH_SLEEP,
                           RC_HTTP_TIMEOUT_MS, NULL, 0,
                           false /* one-shot: keep the trace */);
    if (code >= 200 && code < 300) {
        ESP_LOGI(TAG, "slot %d: sleep (HTTP) OK (status %d)", slot, code);
    } else {
        ESP_LOGI(TAG, "slot %d: sleep (HTTP) non-2xx (status %d) — relying on auto-sleep",
                 slot, code);
    }
    return ESP_OK;
}

/* ---- Sync time all handler (called from work task on RC_CMD_SYNC_TIME_ALL) */

/* Single-flight guard so repeated time-sets don't spawn stacking tasks. */
static atomic_bool s_datetime_busy = false;

/*
 * Datetime sync runs on its OWN short-lived task, not the work task, because
 * each rc_send_datetime() makes a blocking HTTP call (up to RC_HTTP_TIMEOUT_MS).
 * Doing that on the work task would stall the per-slot UDP keepalives the entire
 * RC fleet depends on — one slow/unreachable Hero4 during a time-sync could
 * starve keepalives to every other camera and drop healthy ones. (Mirrors the
 * shutdown-sleep HTTP path, which is on its own task for the same reason.)
 */
static void datetime_sync_task(void *arg)
{
    (void)arg;
    int considered = 0;
    int skipped_not_ready = 0;
    for (int i = 0; i < CAMERA_MAX_SLOTS; i++) {
        gopro_wifi_rc_ctx_t *ctx = &s_ctx[i];
        int slot = camera_manager_find_by_mac(ctx->mac);
        if (!gopro_model_uses_rc_emulation(camera_manager_get_model(slot))) continue;
        considered++;
        if (ctx->wifi_ready) {
            rc_send_datetime(ctx);
        } else {
            ESP_LOGI(TAG, "slot %d: datetime (HTTP) skipped — slot not wifi_ready",
                     slot);
            skipped_not_ready++;
        }
    }
    ESP_LOGI(TAG, "sync_time_all (HTTP): %d RC slot(s) considered, %d not ready",
             considered, skipped_not_ready);
    atomic_store(&s_datetime_busy, false);
    vTaskDelete(NULL);
}

/*
 * Called on the work task (RC_CMD_SYNC_TIME_ALL).  Spawns datetime_sync_task and
 * returns immediately so the work task is never blocked on HTTP — keepalives
 * keep flowing to the whole fleet while the (slower) HTTP datetime sends run on
 * the dedicated task.  Runs one level below the work task priority so it can't
 * preempt keepalive dispatch.
 */
void rc_handle_sync_time_all(void)
{
    if (atomic_exchange(&s_datetime_busy, true)) {
        ESP_LOGI(TAG, "sync_time_all: datetime sync already running — skipping");
        return;
    }
    BaseType_t ok = xTaskCreate(datetime_sync_task, "rc_datetime",
                                RC_WORK_TASK_STACK_BYTES / sizeof(StackType_t),
                                NULL, RC_WORK_TASK_PRIORITY - 1, NULL);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "sync_time_all: datetime task create failed");
        atomic_store(&s_datetime_busy, false);
    }
}
