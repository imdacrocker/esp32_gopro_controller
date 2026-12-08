/*
 * gopro_usb.c — wired (USB) GoPro camera driver.  See gopro_usb.h and
 * docs/design/wired-connection-workflow.md.
 *
 * Threading model (mirrors gopro_wifi_rc):
 *   - Driver vtable start/stop/get_status are invoked under the cam_core lock
 *     and MUST NOT block: start/stop post to s_queue; get_status reads a cached
 *     enum.  All blocking HTTP runs on s_worker.
 *   - gopro_usb_on_link_up/down and sync_time_all post to s_queue too, so the
 *     worker is the single owner of the camera HTTP session and of
 *     cam_core_slot_set_ready (which must not run from a vtable callback).
 *
 * Command routing: every per-session request goes through issue_cmd(), which
 * consults the per-model command map (gopro_usb_cmdmap) to pick the OpenGoPro
 * (:8080) or legacy gpControl (:80) path for that (model, command).  Identify is
 * the one exception — the model isn't known yet, so it uses a fixed probe order
 * (workflow §5.1).  A model absent from the map is UNSUPPORTED (workflow §4).
 */

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "esp_http_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "cJSON.h"

#include "cam_core.h"
#include "camera_types.h"
#include "can_manager.h"
#include "opengopro_http_api.h"
#include "gpcontrol_http_api.h"
#include "gopro_usb_cmdmap.h"
#include "gopro_usb.h"

static const char *TAG = "gopro_usb";

/* ---- Tunables ------------------------------------------------------------ */

#define GOPRO_USB_SLOT            0
#define HTTP_TIMEOUT_MS           5000
#define STATUS_POLL_INTERVAL_MS   3000   /* also serves as the keep-alive tick */
#define STATE_BUF_BYTES           12288  /* full Open GoPro state JSON is several KB */
#define INFO_BUF_BYTES            1024
#define WORKER_STACK_BYTES        6144
#define WORKER_PRIORITY           5
#define WORKER_CORE               0
#define QUEUE_DEPTH               8

/* First-contact window: the camera boots its HTTP app a beat after the USB
 * gadget enumerates, so identify retries until it answers or this elapses
 * (workflow §5.5).  Tunable. */
#define GOPRO_USB_FIRST_CONTACT_TIMEOUT_MS  10000
#define GOPRO_USB_FIRST_CONTACT_RETRY_MS    500

/* Path buffer for the HTTP path builders (longest path is set_date_time). */
#define PATH_BUF_BYTES            96

/* ---- Command queue ------------------------------------------------------- */

typedef enum {
    CMD_LINK_UP = 0,
    CMD_LINK_DOWN,
    CMD_START,
    CMD_STOP,
    CMD_STATUS_POLL,
    CMD_SYNC_TIME,
} cmd_type_t;

typedef struct {
    cmd_type_t type;
    uint32_t   ip;     /* CMD_LINK_UP only (network byte order) */
} usb_cmd_t;

/* ---- Per-slot context ---------------------------------------------------- */

typedef struct {
    volatile uint32_t                  camera_ip;   /* 0 when link down */
    volatile camera_recording_status_t cached;      /* read by drv_get_recording_status */
    volatile bool                      unsupported; /* identified but not in the cmd map */
    camera_model_t                     model;       /* from the info endpoint */
    char                               model_name[40]; /* camera-reported, from info */
} gopro_usb_ctx_t;

static gopro_usb_ctx_t s_ctx;
static cam_core_slot_t s_slot;                       /* embedded, zero-init at .bss */
static QueueHandle_t   s_queue;

static void handle_sync_time(void);   /* fwd: called from handle_link_up */

/* ---- HTTP helper --------------------------------------------------------- *
 * Blocking GET against the camera.  Returns the HTTP status code, or -1 on a
 * transport failure.  If resp != NULL, up to resp_sz-1 body bytes are captured
 * and NUL-terminated. */
static int http_get(uint32_t ip_be, uint16_t port, const char *path,
                    char *resp, size_t resp_sz)
{
    /* ip_be is in network byte order; its 4 bytes are the dotted-quad octets. */
    const uint8_t *o = (const uint8_t *)&ip_be;
    char url[192];
    snprintf(url, sizeof(url), "http://%u.%u.%u.%u:%u%s",
             o[0], o[1], o[2], o[3], port, path);

    esp_http_client_config_t cfg = {
        .url        = url,
        .timeout_ms = HTTP_TIMEOUT_MS,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        ESP_LOGE(TAG, "http init failed");
        return -1;
    }

    int status = -1;
    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "GET %s open failed: %s", path, esp_err_to_name(err));
        goto out;
    }

    esp_http_client_fetch_headers(client);
    status = esp_http_client_get_status_code(client);

    if (resp && resp_sz) {
        int total = 0;
        while (total < (int)resp_sz - 1) {
            int r = esp_http_client_read(client, resp + total,
                                         (int)resp_sz - 1 - total);
            if (r <= 0) break;
            total += r;
        }
        resp[total] = '\0';
    }

out:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return status;
}

/* TCP port for an API family, or 0 if the command is unavailable on this model. */
static uint16_t family_port(gopro_api_family_t fam)
{
    switch (fam) {
    case GP_API_OG: return OPENGOPRO_HTTP_PORT;
    case GP_API_GP: return GPCONTROL_HTTP_PORT;
    default:        return 0;
    }
}

/* ---- Command dispatch over the per-model map ----------------------------- *
 * Resolve (s_ctx.model, cmd) -> API family via the map, build the path with the
 * matching component's builder, and issue the GET.  Returns the HTTP status
 * code, -1 on a transport/build failure, or -2 when the command has no mapped
 * path for this model (GP_API_NONE) — the caller decides whether that is fatal.
 * `start` applies to GP_CMD_SHUTTER; `tm` to GP_CMD_DATE_TIME. */
static int issue_cmd(gopro_usb_cmd_t cmd, bool start, const struct tm *tm,
                     char *resp, size_t resp_sz)
{
    gopro_api_family_t fam  = gopro_usb_cmd_family(s_ctx.model, cmd);
    uint16_t           port = family_port(fam);
    if (!port) {
        return -2;   /* GP_API_NONE — not mapped for this model */
    }

    char path[PATH_BUF_BYTES];
    int  n = -1;
    switch (cmd) {
    case GP_CMD_TAKE_CONTROL:
        /* gpControl has no wired-USB control concept; only OG builds a path. */
        if (fam == GP_API_OG) n = opengopro_http_control_wired_usb(path, sizeof(path), true);
        break;
    case GP_CMD_SHUTTER:
        n = (fam == GP_API_OG) ? opengopro_http_control_shutter(path, sizeof(path), start)
                               : gpcontrol_http_control_shutter(path, sizeof(path), start);
        break;
    case GP_CMD_STATUS:
        n = (fam == GP_API_OG) ? opengopro_http_query_state(path, sizeof(path))
                               : gpcontrol_http_query_status(path, sizeof(path));
        break;
    case GP_CMD_KEEP_ALIVE:
        if (fam == GP_API_OG) n = opengopro_http_control_keep_alive(path, sizeof(path));
        break;
    case GP_CMD_DATE_TIME:
        n = (fam == GP_API_OG) ? opengopro_http_settings_date_time(path, sizeof(path), tm)
                               : gpcontrol_http_settings_date_time(path, sizeof(path), tm);
        break;
    case GP_CMD_INFO:
        n = (fam == GP_API_OG) ? opengopro_http_query_info(path, sizeof(path))
                               : gpcontrol_http_query_info(path, sizeof(path));
        break;
    default:
        break;
    }
    if (n < 0) {
        ESP_LOGW(TAG, "cmd %d: no builder / path too small (fam=%d)", (int)cmd, (int)fam);
        return -1;
    }
    return http_get(s_ctx.camera_ip, port, path, resp, resp_sz);
}

/* ---- Response parsing ---------------------------------------------------- */

static camera_recording_status_t parse_recording(const char *json)
{
    camera_recording_status_t out = CAMERA_RECORDING_UNKNOWN;
    cJSON *root = cJSON_Parse(json);
    if (!root) return out;
    cJSON *st = cJSON_GetObjectItemCaseSensitive(root, "status");
    if (cJSON_IsObject(st)) {
        cJSON *enc = cJSON_GetObjectItemCaseSensitive(st, OPENGOPRO_STATUS_ENCODING);
        if (cJSON_IsNumber(enc)) {
            out = enc->valueint ? CAMERA_RECORDING_ACTIVE : CAMERA_RECORDING_IDLE;
        }
    }
    cJSON_Delete(root);
    return out;
}

/* Parse model_number / model_name from an info response, into s_ctx.  Handles
 * both the legacy gpControl shape ({"info":{...}}) and the modern flat shape;
 * model_number may arrive as a JSON number or string. */
static bool parse_info(const char *json)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;

    cJSON *info = cJSON_GetObjectItemCaseSensitive(root, "info");
    cJSON *src  = cJSON_IsObject(info) ? info : root;   /* legacy wraps; modern flat */
    cJSON *mn   = cJSON_GetObjectItemCaseSensitive(src, "model_number");
    cJSON *nm   = cJSON_GetObjectItemCaseSensitive(src, "model_name");

    bool ok = false;
    if (cJSON_IsNumber(mn)) {
        s_ctx.model = (camera_model_t)mn->valueint;
        ok = true;
    } else if (cJSON_IsString(mn) && mn->valuestring) {
        s_ctx.model = (camera_model_t)atoi(mn->valuestring);
        ok = true;
    }
    if (nm && cJSON_IsString(nm) && nm->valuestring) {
        strlcpy(s_ctx.model_name, nm->valuestring, sizeof(s_ctx.model_name));
    }
    cJSON_Delete(root);
    return ok;
}

/* One identify attempt (workflow §5.1): legacy gpControl/info FIRST (Hero9 only
 * answers here; Hero12/13 expected to still answer it), modern OpenGoPro info as
 * fallback.  Sets s_ctx.model / model_name on success. */
static bool identify_once(uint32_t ip)
{
    char *info = malloc(INFO_BUF_BYTES);
    if (!info) return false;

    char path[PATH_BUF_BYTES];
    gpcontrol_http_query_info(path, sizeof(path));
    int sc = http_get(ip, GPCONTROL_HTTP_PORT, path, info, INFO_BUF_BYTES);
    if (sc != 200) {
        opengopro_http_query_info(path, sizeof(path));
        sc = http_get(ip, OPENGOPRO_HTTP_PORT, path, info, INFO_BUF_BYTES);
    }

    bool ok = (sc == 200) && parse_info(info);
    free(info);
    return ok;
}

/* ---- Worker command handlers (all run on s_worker) ----------------------- */

static void refresh_status(void)
{
    if (!s_ctx.camera_ip || s_ctx.unsupported) return;
    char *buf = malloc(STATE_BUF_BYTES);
    if (!buf) return;
    if (issue_cmd(GP_CMD_STATUS, false, NULL, buf, STATE_BUF_BYTES) == 200) {
        camera_recording_status_t rs = parse_recording(buf);
        if (rs != CAMERA_RECORDING_UNKNOWN) {
            s_ctx.cached = rs;
        }
    }
    free(buf);
}

static void handle_link_up(uint32_t ip)
{
    s_ctx.camera_ip     = ip;
    s_ctx.cached        = CAMERA_RECORDING_UNKNOWN;
    s_ctx.unsupported   = false;
    s_ctx.model         = CAMERA_MODEL_UNKNOWN;
    s_ctx.model_name[0] = '\0';

    /* 1. Identify, retrying across the first-contact window (workflow §5.1/§5.5). */
    int64_t deadline = esp_timer_get_time()
                     + (int64_t)GOPRO_USB_FIRST_CONTACT_TIMEOUT_MS * 1000;
    bool identified = false;
    do {
        if (identify_once(ip)) { identified = true; break; }
        vTaskDelay(pdMS_TO_TICKS(GOPRO_USB_FIRST_CONTACT_RETRY_MS));
    } while (esp_timer_get_time() < deadline);

    if (!identified) {
        ESP_LOGW(TAG, "no identify within %d ms — slot stays not ready "
                      "(usb_host_net recovery will re-enumerate)",
                 GOPRO_USB_FIRST_CONTACT_TIMEOUT_MS);
        return;
    }
    ESP_LOGI(TAG, "identified model=%d (%s)", (int)s_ctx.model,
             s_ctx.model_name[0] ? s_ctx.model_name : "?");

    /* 2. Classify (workflow §4): no row in the command map => UNSUPPORTED.
     *    Name it for the user, but never take control. */
    if (!gopro_usb_model_supported(s_ctx.model)) {
        s_ctx.unsupported = true;
        ESP_LOGW(TAG, "model %d (%s) is not supported by the controller",
                 (int)s_ctx.model, s_ctx.model_name[0] ? s_ctx.model_name : "?");
        return;
    }

    /* 3. Take control of the wired link (a model with no such step returns -2). */
    int rc = issue_cmd(GP_CMD_TAKE_CONTROL, false, NULL, NULL, 0);
    if (rc == -2) {
        ESP_LOGI(TAG, "no take-control step for this model");
    } else {
        ESP_LOGI(TAG, "take control -> %d", rc);
    }

    /* 4. Seed the recording-status cache. */
    refresh_status();

    /* 5. Mark ready: cam_core dispatches recording intent + the 0x601 status TX. */
    cam_core_slot_set_ready(GOPRO_USB_SLOT, true);
    ESP_LOGI(TAG, "slot %d ready", GOPRO_USB_SLOT);

    /* 6. If a UTC anchor already exists, set the clock now (a camera connected
     *    after the GPS fix still gets its time without waiting for 0x602). */
    handle_sync_time();
}

static void handle_link_down(void)
{
    cam_core_slot_set_ready(GOPRO_USB_SLOT, false);
    s_ctx.camera_ip     = 0;
    s_ctx.cached        = CAMERA_RECORDING_UNKNOWN;
    s_ctx.unsupported   = false;
    s_ctx.model         = CAMERA_MODEL_UNKNOWN;
    s_ctx.model_name[0] = '\0';
    ESP_LOGI(TAG, "slot %d not ready (link down)", GOPRO_USB_SLOT);
}

static void handle_shutter(bool start)
{
    if (!s_ctx.camera_ip || s_ctx.unsupported) return;
    int rc = issue_cmd(GP_CMD_SHUTTER, start, NULL, NULL, 0);
    ESP_LOGI(TAG, "shutter %s -> %d", start ? "start" : "stop", rc);
    /* Confirm/correct the optimistic cache the vtable set. */
    refresh_status();
}

static void handle_sync_time(void)
{
    if (!s_ctx.camera_ip || s_ctx.unsupported) {
        ESP_LOGI(TAG, "sync_time skipped — link down / unsupported");
        return;
    }
    /* Only push time the controller actually trusts: a UTC that was live-synced
     * this session by a 0x602 CAN frame or a web-UI set. An NVS-restored anchor
     * is stale (the controller may have been powered off for days), so don't
     * overwrite the camera's own clock with it. */
    if (!can_manager_utc_is_session_synced()) {
        ESP_LOGI(TAG, "sync_time skipped — no live UTC sync this session");
        return;
    }
    uint64_t utc_ms;
    if (!can_manager_get_utc_ms(&utc_ms)) {
        ESP_LOGI(TAG, "sync_time skipped — no UTC anchor");
        return;
    }
    time_t   local = (time_t)(utc_ms / 1000) + (time_t)can_manager_get_tz_offset() * 3600;
    struct tm tmv;
    gmtime_r(&local, &tmv);

    int rc = issue_cmd(GP_CMD_DATE_TIME, false, &tmv, NULL, 0);
    ESP_LOGI(TAG, "set_date_time -> %d", rc);
}

static void worker_task(void *arg)
{
    (void)arg;
    usb_cmd_t cmd;
    while (1) {
        if (xQueueReceive(s_queue, &cmd, portMAX_DELAY) != pdTRUE) continue;
        switch (cmd.type) {
        case CMD_LINK_UP:     handle_link_up(cmd.ip);  break;
        case CMD_LINK_DOWN:   handle_link_down();      break;
        case CMD_START:       handle_shutter(true);    break;
        case CMD_STOP:        handle_shutter(false);   break;
        case CMD_SYNC_TIME:   handle_sync_time();      break;
        case CMD_STATUS_POLL:
            if (s_ctx.camera_ip && !s_ctx.unsupported) {
                issue_cmd(GP_CMD_KEEP_ALIVE, false, NULL, NULL, 0);
                refresh_status();
            }
            break;
        }
    }
}

static void post(cmd_type_t type, uint32_t ip)
{
    usb_cmd_t cmd = { .type = type, .ip = ip };
    if (s_queue) xQueueSend(s_queue, &cmd, 0);
}

/* ---- Periodic status poll ------------------------------------------------ */

static void status_poll_timer_cb(void *arg)
{
    (void)arg;
    post(CMD_STATUS_POLL, 0);
}

/* ---- Driver vtable (invoked under the cam_core lock — never block) -------- */

static esp_err_t drv_start_recording(void *arg)
{
    gopro_usb_ctx_t *ctx = (gopro_usb_ctx_t *)arg;
    if (!ctx->camera_ip || ctx->unsupported) return ESP_ERR_INVALID_STATE;
    ctx->cached = CAMERA_RECORDING_ACTIVE;   /* optimistic; refreshed by worker */
    post(CMD_START, 0);
    return ESP_OK;
}

static esp_err_t drv_stop_recording(void *arg)
{
    gopro_usb_ctx_t *ctx = (gopro_usb_ctx_t *)arg;
    if (!ctx->camera_ip || ctx->unsupported) return ESP_ERR_INVALID_STATE;
    ctx->cached = CAMERA_RECORDING_IDLE;
    post(CMD_STOP, 0);
    return ESP_OK;
}

static camera_recording_status_t drv_get_recording_status(void *arg)
{
    gopro_usb_ctx_t *ctx = (gopro_usb_ctx_t *)arg;
    return ctx->cached;
}

static void drv_teardown(void *arg)
{
    gopro_usb_ctx_t *ctx = (gopro_usb_ctx_t *)arg;
    ctx->cached = CAMERA_RECORDING_UNKNOWN;
}

/* sleep: Open GoPro's HTTP API has no reliable power-off; the camera is bus-
 * powered and loses power at system shutdown anyway.  Report NOT_SUPPORTED so
 * shutdown_manager budgets it as a no-op.  terminate_link is NULL — the USB
 * netif is owned by CherryUSB, not this driver. */

static const camera_driver_t k_gopro_usb_driver = {
    .start_recording      = drv_start_recording,
    .stop_recording       = drv_stop_recording,
    .get_recording_status = drv_get_recording_status,
    .teardown             = drv_teardown,
    .update_slot_index    = NULL,   /* fixed single slot */
    .on_wifi_disconnected = NULL,
    .broadcasts_to_all    = false,
    .start_recording_all  = NULL,
    .stop_recording_all   = NULL,
    .sleep                = NULL,
    .terminate_link       = NULL,
};

/* ---- Public API ---------------------------------------------------------- */

void gopro_usb_init(void)
{
    s_queue = xQueueCreate(QUEUE_DEPTH, sizeof(usb_cmd_t));
    configASSERT(s_queue);

    memset(&s_ctx, 0, sizeof(s_ctx));
    s_ctx.cached = CAMERA_RECORDING_UNKNOWN;
    s_ctx.model  = CAMERA_MODEL_UNKNOWN;

    /* Register the single slot with cam_core and attach our driver.  The slot
     * starts not-ready; handle_link_up flips it ready once the camera answers. */
    ESP_ERROR_CHECK(cam_core_register_slot(GOPRO_USB_SLOT, &s_slot));
    ESP_ERROR_CHECK(cam_core_slot_attach_driver(GOPRO_USB_SLOT, &k_gopro_usb_driver,
                                                &s_ctx, false /* not BLE */));

    BaseType_t ok = xTaskCreatePinnedToCore(
        worker_task, "gopro_usb",
        WORKER_STACK_BYTES / sizeof(StackType_t),
        NULL, WORKER_PRIORITY, NULL, WORKER_CORE);
    configASSERT(ok == pdPASS);

    esp_timer_handle_t poll_timer;
    const esp_timer_create_args_t poll_args = {
        .callback = status_poll_timer_cb,
        .name     = "gopro_usb_poll",
    };
    ESP_ERROR_CHECK(esp_timer_create(&poll_args, &poll_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(poll_timer,
                                             (uint64_t)STATUS_POLL_INTERVAL_MS * 1000));

    ESP_LOGI(TAG, "init OK (slot %d registered)", GOPRO_USB_SLOT);
}

void gopro_usb_on_link_up(uint32_t camera_ip)
{
    post(CMD_LINK_UP, camera_ip);
}

void gopro_usb_on_link_down(void)
{
    post(CMD_LINK_DOWN, 0);
}

void gopro_usb_sync_time_all(void)
{
    post(CMD_SYNC_TIME, 0);
}

void gopro_usb_get_model_name(char *out, size_t out_len)
{
    if (!out || !out_len) return;
    /* Single writer (worker task); a cosmetic torn read is acceptable. */
    strlcpy(out, s_ctx.model_name, out_len);
}

bool gopro_usb_is_unsupported(void)
{
    return s_ctx.unsupported;
}
