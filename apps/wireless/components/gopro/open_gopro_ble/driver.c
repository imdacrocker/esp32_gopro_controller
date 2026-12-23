/*
 * driver.c — Component init, per-camera context table, discovery list, and
 * the camera_driver_t vtable for BLE-control GoPro models.
 *
 * Threading:
 *   - drv_start_recording / drv_stop_recording / get_recording_status:
 *     called from camera_manager mismatch poll task / web UI / mismatch
 *     timer.  All forward to gopro_control_send_shutter() which posts a
 *     GATT write through ble_core (NimBLE host task).  cached_status is a
 *     single-enum atomic read.
 *   - on_wifi_disconnected vtable entry: NULL — BLE-control cameras never
 *     associate to the SoftAP.
 */

#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "host/ble_gap.h"
#include "open_gopro_ble_internal.h"
#include "camera_manager_ble.h"   /* camera_manager_is_known_ble_addr */
#include "driver_ctx_pick.h"
#include "ble_core.h"
#include "gopro_model.h"
#include "shutdown_manager.h"

static const char *TAG = "gopro_ble";

/* ---- Per-camera context table -------------------------------------------- */

static gopro_ble_ctx_t s_ctx[CAMERA_MAX_SLOTS];

/*
 * A context is in use while its camera is registered, and also while its link
 * is up: a camera removed while connected stays connected until the bond purge
 * hangs up, and its callbacks still land here.
 */
gopro_ble_ctx_t *gopro_ctx_for_mac(const uint8_t mac[6])
{
    driver_ctx_owner_t owners[CAMERA_MAX_SLOTS];
    for (int i = 0; i < CAMERA_MAX_SLOTS; i++) {
        memcpy(owners[i].mac, s_ctx[i].mac, sizeof(owners[i].mac));
        owners[i].in_use = s_ctx[i].conn_handle != GOPRO_CONN_NONE ||
                           camera_manager_find_by_mac(s_ctx[i].mac) >= 0;
    }
    int idx = driver_ctx_pick(owners, CAMERA_MAX_SLOTS, mac);
    if (idx < 0) {
        return NULL;
    }
    memcpy(s_ctx[idx].mac, mac, sizeof(s_ctx[idx].mac));
    return &s_ctx[idx];
}

/*
 * Index of a context within s_ctx[], and the reverse lookup.
 *
 * NOT the same as ctx->slot: cam_core renumbers slots on removal and on a
 * user reorder (camera_manager compacts s_slots[] and calls
 * update_slot_index), while s_ctx[] itself is never permuted — so ctx->slot
 * and the array index diverge from then on.  The index is what stays put, so
 * it is what GOPRO_GATT_TOKEN packs to name a context across a callback.
 */
int gopro_ctx_index(const gopro_ble_ctx_t *ctx)
{
    if (!ctx || ctx < s_ctx || ctx >= s_ctx + CAMERA_MAX_SLOTS) {
        return -1;
    }
    return (int)(ctx - s_ctx);
}

gopro_ble_ctx_t *gopro_ctx_by_index(int idx)
{
    if (idx < 0 || idx >= CAMERA_MAX_SLOTS) {
        return NULL;
    }
    return &s_ctx[idx];
}

gopro_ble_ctx_t *gopro_ctx_by_conn(uint16_t conn_handle)
{
    if (conn_handle == GOPRO_CONN_NONE) {
        return NULL;
    }
    for (int i = 0; i < CAMERA_MAX_SLOTS; i++) {
        if (s_ctx[i].conn_handle == conn_handle) {
            return &s_ctx[i];
        }
    }
    return NULL;
}

/* ---- Discovery list (§15.2) ---------------------------------------------- */

static SemaphoreHandle_t s_disc_mutex;
static gopro_device_t    s_disc_list[GOPRO_DISC_MAX];
static int               s_disc_count;

/* 16-bit GoPro service UUID, used to filter advertisements. */
static const ble_uuid16_t k_gopro_svc_uuid = BLE_UUID16_INIT(GOPRO_SVC_UUID16);

static void on_disc_cb(ble_addr_t addr, int8_t rssi,
                       const uint8_t *data, int len)
{
    /* Filter: advertisement must contain the GoPro 16-bit service UUID. */
    struct ble_hs_adv_fields fields;
    if (ble_hs_adv_parse_fields(&fields, data, len) != 0) {
        return;
    }

    bool found = false;
    for (int i = 0; i < fields.num_uuids16; i++) {
        if (ble_uuid_cmp(&fields.uuids16[i].u, &k_gopro_svc_uuid.u) == 0) {
            found = true;
            break;
        }
    }
    if (!found) {
        return;
    }

    /* Already known? Update RSSI. */
    xSemaphoreTake(s_disc_mutex, portMAX_DELAY);
    for (int i = 0; i < s_disc_count; i++) {
        if (memcmp(&s_disc_list[i].addr, &addr, sizeof(ble_addr_t)) == 0) {
            s_disc_list[i].rssi = rssi;
            xSemaphoreGive(s_disc_mutex);
            return;
        }
    }

    if (s_disc_count < GOPRO_DISC_MAX) {
        gopro_device_t *d = &s_disc_list[s_disc_count++];
        d->addr = addr;
        d->rssi = rssi;
        /* Best-effort name extraction from complete or shortened local name. */
        const uint8_t *name   = NULL;
        uint8_t        namelen = 0;
        if (fields.name_len > 0) {
            name    = fields.name;
            namelen = fields.name_len;
        }
        if (name && namelen > 0) {
            size_t copy = namelen < sizeof(d->name) - 1 ? namelen : sizeof(d->name) - 1;
            memcpy(d->name, name, copy);
            d->name[copy] = '\0';
        } else {
            snprintf(d->name, sizeof(d->name), "GoPro-%02X%02X",
                     addr.val[1], addr.val[0]);
        }
        ESP_LOGI(TAG, "disc: %s rssi=%d", d->name, rssi);
    }
    xSemaphoreGive(s_disc_mutex);
}

void open_gopro_ble_start_discovery(void)
{
    xSemaphoreTake(s_disc_mutex, portMAX_DELAY);
    s_disc_count = 0;
    memset(s_disc_list, 0, sizeof(s_disc_list));
    xSemaphoreGive(s_disc_mutex);

    ble_core_start_discovery(120000 /* 120 s */);
}

void open_gopro_ble_stop_discovery(void)
{
    ble_core_stop_discovery();
}

int open_gopro_ble_get_discovered(gopro_device_t *out, int max_count)
{
    xSemaphoreTake(s_disc_mutex, portMAX_DELAY);
    int n = s_disc_count < max_count ? s_disc_count : max_count;
    memcpy(out, s_disc_list, n * sizeof(gopro_device_t));
    xSemaphoreGive(s_disc_mutex);
    return n;
}

bool open_gopro_ble_lookup_disc_name(const uint8_t mac[6], char *out, size_t out_len)
{
    if (!out || out_len == 0) return false;
    bool found = false;
    xSemaphoreTake(s_disc_mutex, portMAX_DELAY);
    for (int i = 0; i < s_disc_count; i++) {
        if (memcmp(s_disc_list[i].addr.val, mac, 6) == 0) {
            snprintf(out, out_len, "%s", s_disc_list[i].name);
            found = true;
            break;
        }
    }
    xSemaphoreGive(s_disc_mutex);
    return found;
}

/* ---- Connection ---------------------------------------------------------- */

void open_gopro_ble_connect_by_addr(const ble_addr_t *addr)
{
    ble_core_connect_by_addr(addr);
}

/* ---- Shutdown helper (docs/design/shutdown.md) -------------------------- *
 *
 * Routed through cam_core's terminate_link vtable entry (see drv_terminate_link
 * below) so shutdown_manager depends only on cam_core, not on this
 * wireless-only component. */

/* ---- UTC sync (§15.5) ---------------------------------------------------- */

void open_gopro_ble_sync_time_all(void)
{
    ESP_LOGI(TAG, "time sync (BLE) requested for all connected slots");
    int considered = 0;
    int skipped_disconnected = 0;
    for (int i = 0; i < CAMERA_MAX_SLOTS; i++) {
        gopro_ble_ctx_t *ctx = &s_ctx[i];
        int slot = camera_manager_find_by_mac(ctx->mac);
        if (!gopro_model_uses_ble_control(camera_manager_get_model(slot))) continue;
        considered++;
        if (ctx->conn_handle == GOPRO_CONN_NONE) {
            ESP_LOGI(TAG, "slot %d: datetime (BLE) skipped — not connected", slot);
            skipped_disconnected++;
            continue;
        }
        gopro_control_set_datetime(ctx);
        ctx->datetime_pending_utc = false;
    }
    ESP_LOGI(TAG, "sync_time_all (BLE): %d BLE slot(s) considered, %d disconnected",
             considered, skipped_disconnected);
}

/* ---- camera_driver_t vtable --------------------------------------------- */

/*
 * NOTE: cached_status is deliberately NOT set here.
 *
 * It used to be: both of these latched the commanded state the instant the
 * write was handed to ble_core.  But ble_core_gatt_write() only queues — it
 * returns ESP_OK long before the ATT request is even transmitted — so a write
 * the camera never received still left cached_status claiming success.  The
 * mismatch reconciler reads exactly that field, so a dropped shutter became
 * invisible: desired == actual, nothing to correct, and the web UI showed the
 * commanded state the whole time.
 *
 * The latch now happens in on_shutter_write_done() (control.c) once the camera
 * has acked, and a failed write clears cam_core's grace so the next 2 s poll
 * retries.  Until the ack arrives cached_status holds the camera's last known
 * real state, which is the honest answer and keeps the reconciler armed.
 */
static esp_err_t drv_start_recording(void *arg)
{
    gopro_ble_ctx_t *ctx = (gopro_ble_ctx_t *)arg;
    if (gopro_control_send_shutter(ctx, true) != 0) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t drv_stop_recording(void *arg)
{
    gopro_ble_ctx_t *ctx = (gopro_ble_ctx_t *)arg;
    if (gopro_control_send_shutter(ctx, false) != 0) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

static camera_recording_status_t drv_get_recording_status(void *arg)
{
    gopro_ble_ctx_t *ctx = (gopro_ble_ctx_t *)arg;
    return ctx->cached_status;
}

static void drv_get_telemetry(void *arg, camera_telemetry_t *out)
{
    gopro_ble_ctx_t *ctx = (gopro_ble_ctx_t *)arg;
    if (!ctx || !out) return;

    /*
     * Independent atomic loads, no lock — this runs on can_manager's TX
     * timer and on the HTTP task, while the writer is the NimBLE host task.
     * Fields are not mutually consistent by design; see the note on the
     * cache fields in open_gopro_ble_internal.h.
     *
     * `overheat_latched` is deliberately not touched: cam_core owns it,
     * because it has to outlive this context.
     */
    out->batt_pct          = atomic_load(&ctx->tele_batt_pct);
    out->batt_bars         = atomic_load(&ctx->tele_batt_bars);
    out->charging          = atomic_load(&ctx->tele_charging);
    out->no_battery        = atomic_load(&ctx->tele_no_battery);
    out->overheating       = atomic_load(&ctx->tele_overheating);
    out->cold              = atomic_load(&ctx->tele_cold);
    out->sd_state          = (camera_sd_state_t)atomic_load(&ctx->tele_sd_state);
    out->rec_min_remaining = atomic_load(&ctx->tele_rec_min);
    out->gps               = (camera_gps_state_t)atomic_load(&ctx->tele_gps);
}

static esp_err_t drv_sleep(void *arg)
{
    gopro_ble_ctx_t *ctx = (gopro_ble_ctx_t *)arg;
    if (gopro_control_send_sleep(ctx) != 0) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

static void drv_teardown(void *arg)
{
    gopro_ble_ctx_t *ctx = (gopro_ble_ctx_t *)arg;
    gopro_status_poll_stop(ctx);
    gopro_keepalive_stop(ctx);
    gopro_readiness_cancel(ctx);
    ctx->cached_status = CAMERA_RECORDING_UNKNOWN;
    /* Back to sentinels, not stale readings — a torn-down slot must not keep
     * reporting the battery percentage it had when it dropped off. */
    gopro_telemetry_reset(ctx);
    ESP_LOGI(TAG, "slot %d: teardown complete", ctx->slot);
}

static void drv_update_slot_index(void *arg, int new_slot)
{
    gopro_ble_ctx_t *ctx = (gopro_ble_ctx_t *)arg;
    ctx->slot = new_slot;
}

static void drv_terminate_link(void *arg)
{
    gopro_ble_ctx_t *ctx = (gopro_ble_ctx_t *)arg;
    if (!ctx) return;
    if (ctx->conn_handle == GOPRO_CONN_NONE) {
        ESP_LOGI(TAG, "slot %d: terminate skipped — not connected", ctx->slot);
        return;
    }
    int rc = ble_gap_terminate(ctx->conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    ESP_LOGI(TAG, "slot %d: ble_gap_terminate rc=%d", ctx->slot, rc);
    /* gopro_on_disconnected will clear ctx->conn_handle when the controller
     * acknowledges the disconnect. */
}

static const camera_driver_t k_gopro_ble_driver = {
    .start_recording      = drv_start_recording,
    .stop_recording       = drv_stop_recording,
    .get_recording_status = drv_get_recording_status,
    .get_telemetry        = drv_get_telemetry,
    .teardown             = drv_teardown,
    .update_slot_index    = drv_update_slot_index,
    .on_wifi_disconnected = NULL,
    .sleep                = drv_sleep,
    .terminate_link       = drv_terminate_link,
};

static bool model_matches(camera_model_t model)
{
    return gopro_model_uses_ble_control(model);
}

static void *ctx_create(int slot)
{
    /* A camera being paired already has a context from gopro_on_encrypted, with
     * a live link in it, so only the fields below are reset.  There are as many
     * contexts as slots, so one loaded at boot always gets one too. */
    camera_slot_info_t info = { 0 };
    camera_manager_get_slot_info(slot, &info);
    gopro_ble_ctx_t *ctx = gopro_ctx_for_mac(info.mac);
    configASSERT(ctx);
    ctx->slot          = slot;
    ctx->cached_status = CAMERA_RECORDING_UNKNOWN;
    gopro_telemetry_reset(ctx);
    return ctx;
}

/* ---- Component init (§15.9) ---------------------------------------------- */

/* Forward declarations for callbacks defined in pairing.c and notify.c */
extern void gopro_on_connected(uint16_t conn_handle, ble_addr_t addr);
extern void gopro_on_encrypted(uint16_t conn_handle, ble_addr_t addr);
extern void gopro_on_disconnected(uint16_t conn_handle, ble_addr_t addr,
                                   uint8_t reason);

void open_gopro_ble_init(void)
{
    /* Initialise context table */
    for (int i = 0; i < CAMERA_MAX_SLOTS; i++) {
        memset(&s_ctx[i], 0, sizeof(gopro_ble_ctx_t));
        s_ctx[i].conn_handle   = GOPRO_CONN_NONE;
        s_ctx[i].slot          = i;
        s_ctx[i].cached_status = CAMERA_RECORDING_UNKNOWN;
        /* The memset above leaves telemetry reading 0% / 0 min / card OK,
         * which is a plausible-looking lie.  Sentinels instead. */
        gopro_telemetry_reset(&s_ctx[i]);
    }

    s_disc_mutex = xSemaphoreCreateMutex();
    configASSERT(s_disc_mutex);

    /* Register BLE event callbacks */
    ble_core_callbacks_t cbs = {
        .on_disc                   = on_disc_cb,
        .on_connected              = gopro_on_connected,
        .on_encrypted              = gopro_on_encrypted,
        .on_disconnected           = gopro_on_disconnected,
        .on_notify_rx              = gopro_notify_rx,
        .is_known_addr             = camera_manager_is_known_ble_addr,
        .has_disconnected_cameras  = camera_manager_has_disconnected_cameras,
        .is_shutdown_active        = shutdown_manager_is_active,
        .on_bond_failed            = camera_manager_on_ble_bond_failed,
        .should_reconnect          = camera_manager_should_reconnect_ble_addr,
        .is_peer_linked            = camera_manager_is_ble_addr_linked,
    };
    ble_core_register_callbacks(&cbs);

    /* Register the camera_driver_t with camera_manager.  requires_ble=true:
     * BLE is the sole control transport for these models, so a slot without
     * an active BLE connection counts as "disconnected" for ble_core's
     * background reconnect gate. */
    ESP_ERROR_CHECK(
        camera_manager_register_driver(&k_gopro_ble_driver,
                                        model_matches,
                                        ctx_create,
                                        true /* requires_ble */));

    ESP_LOGI(TAG, "init OK");
}
