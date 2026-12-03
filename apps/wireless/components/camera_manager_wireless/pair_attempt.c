/*
 * pair_attempt.c — single in-flight pair-attempt state machine.
 *
 * Tracks the user-initiated BLE add-camera flow so the web UI can show
 * "Pairing…" and surface error reasons that prevent a camera from being
 * remembered.  Reconnects do NOT use this machine — it exists purely for
 * the initial-pair flow.
 *
 * Sticky terminal states: SUCCESS and FAILED remain set until the next
 * pair_attempt_begin() clears them.  This avoids polling races where a
 * client might miss the result if it auto-cleared on a timer.
 *
 * Forward-only transitions: advance() ignores any state at or behind the
 * current state.  fail() ignores calls when state is already terminal —
 * so the first cause set wins (e.g. HWINFO_TIMEOUT before the inevitable
 * BLE-disconnect that follows).
 */

#include "camera_manager.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include <string.h>

static const char *TAG = "pair_attempt";

/* Overall watchdog: if a pair attempt does not reach SUCCESS or FAILED
 * within this window, force it to FAILED+HANDSHAKE_TIMEOUT.  Covers the
 * classic "camera advertises but never bonds" hang (e.g. Hero7's broken
 * SMP) where NimBLE's own SMP timeout takes ~30 s. */
#define PAIR_ATTEMPT_WATCHDOG_MS  20000

static SemaphoreHandle_t   s_mutex;
static pair_attempt_info_t s_info;
static uint16_t            s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
static esp_timer_handle_t  s_watchdog;

/* True once gopro_on_encrypted() registered a brand-new slot for THIS
 * attempt.  Only such a slot is ever removed on failure — a known camera's
 * slot is never touched. */
static bool                s_slot_created;

/* Every failure (fail, cancel, watchdog) ends in one rollback, deferred to
 * the esp_timer task: fail() is often called from NimBLE host-task callbacks
 * where terminating links and removing slots (timer deletes, locks) is not
 * safe.  The snapshot is separate from s_info so a new begin() cannot race
 * it; begin() is refused while a rollback is pending. */
typedef struct {
    bool                     pending;
    pair_attempt_transport_t transport;
    pair_attempt_error_t     err;
    uint16_t                 conn_handle;
    uint8_t                  addr[6];
    bool                     slot_created;
} rollback_t;

static rollback_t          s_rb;
static esp_timer_handle_t  s_rb_timer;

static void rollback_cb(void *arg);

static inline void lock(void)   { xSemaphoreTake(s_mutex, portMAX_DELAY); }
static inline void unlock(void) { xSemaphoreGive(s_mutex); }

static void ensure_init(void)
{
    if (s_mutex) return;
    /* xSemaphoreCreateMutex is safe at first-use; pair_attempt_begin can only
     * be called from the http_server task after FreeRTOS is up. */
    s_mutex = xSemaphoreCreateMutex();
    memset(&s_info, 0, sizeof(s_info));
    s_info.state  = PAIR_ATTEMPT_IDLE;
    s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
}

static bool is_terminal(pair_attempt_state_t s)
{
    return s == PAIR_ATTEMPT_SUCCESS || s == PAIR_ATTEMPT_FAILED;
}

static void watchdog_cb(void *arg)
{
    (void)arg;
    if (!pair_attempt_in_flight()) return;

    ESP_LOGW(TAG, "watchdog fired — aborting stalled pair attempt");
    pair_attempt_fail(PAIR_ERROR_HANDSHAKE_TIMEOUT,
                      "Camera did not finish pairing in time");
}

static void watchdog_arm(void)
{
    if (!s_watchdog) {
        esp_timer_create_args_t args = {
            .callback        = watchdog_cb,
            .arg             = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name            = "pair_wdt",
        };
        if (esp_timer_create(&args, &s_watchdog) != ESP_OK) {
            ESP_LOGW(TAG, "watchdog timer create failed");
            return;
        }
    }
    esp_timer_stop(s_watchdog);  /* harmless if not started */
    esp_timer_start_once(s_watchdog,
                         (uint64_t)PAIR_ATTEMPT_WATCHDOG_MS * 1000ULL);
}

static void watchdog_disarm(void)
{
    if (s_watchdog) esp_timer_stop(s_watchdog);
}

void pair_attempt_reset_watchdog(uint32_t timeout_ms)
{
    if (!s_mutex || !s_watchdog) return;

    lock();
    bool in_flight = (s_info.state != PAIR_ATTEMPT_IDLE) && !is_terminal(s_info.state);
    unlock();
    if (!in_flight) return;

    esp_timer_stop(s_watchdog);  /* harmless if not running */
    esp_timer_start_once(s_watchdog, (uint64_t)timeout_ms * 1000ULL);
    ESP_LOGI(TAG, "watchdog reset: %lu ms", (unsigned long)timeout_ms);
}

esp_err_t pair_attempt_begin(const uint8_t addr[6], uint8_t addr_type,
                              pair_attempt_transport_t transport)
{
    if (!addr) return ESP_ERR_INVALID_ARG;
    ensure_init();

    lock();
    if ((s_info.state != PAIR_ATTEMPT_IDLE && !is_terminal(s_info.state)) ||
        s_rb.pending) {
        unlock();
        return ESP_ERR_INVALID_STATE;
    }

    memset(&s_info, 0, sizeof(s_info));
    s_slot_created = false;
    s_info.state      = PAIR_ATTEMPT_CONNECTING;
    s_info.transport  = transport;
    s_info.addr_type  = addr_type;
    s_info.model      = CAMERA_MODEL_UNKNOWN;
    s_info.error_code = PAIR_ERROR_NONE;
    memcpy(s_info.addr, addr, 6);
    s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
    unlock();

    watchdog_arm();

    ESP_LOGI(TAG, "begin (%s): %02x:%02x:%02x:%02x:%02x:%02x",
             transport == PAIR_TRANSPORT_WIFI_RC ? "wifi-rc" : "ble",
             addr[5], addr[4], addr[3], addr[2], addr[1], addr[0]);
    return ESP_OK;
}

bool pair_attempt_addr_matches(const uint8_t addr[6])
{
    if (!s_mutex || !addr) return false;
    bool match = false;
    lock();
    if (s_info.state != PAIR_ATTEMPT_IDLE && !is_terminal(s_info.state)) {
        match = (memcmp(s_info.addr, addr, 6) == 0);
    }
    unlock();
    return match;
}

void pair_attempt_advance(pair_attempt_state_t new_state)
{
    if (!s_mutex) return;
    lock();
    if (is_terminal(s_info.state)) {
        unlock();
        return;
    }
    if ((int)new_state <= (int)s_info.state) {
        unlock();
        return;
    }
    s_info.state = new_state;
    unlock();

    if (new_state == PAIR_ATTEMPT_SUCCESS) {
        watchdog_disarm();
    }

    ESP_LOGI(TAG, "advance → %d", (int)new_state);
}

/* Move a live attempt to FAILED and queue its rollback.  Returns false if
 * the attempt was already terminal or idle (first cause wins). */
static bool finish_failed(pair_attempt_error_t err, const char *message)
{
    lock();
    if (is_terminal(s_info.state) || s_info.state == PAIR_ATTEMPT_IDLE) {
        unlock();
        return false;
    }
    s_info.state      = PAIR_ATTEMPT_FAILED;
    s_info.error_code = err;
    if (message) {
        strncpy(s_info.error_message, message, sizeof(s_info.error_message) - 1);
        s_info.error_message[sizeof(s_info.error_message) - 1] = '\0';
    } else {
        s_info.error_message[0] = '\0';
    }

    s_rb.pending      = true;
    s_rb.transport    = s_info.transport;
    s_rb.err          = err;
    s_rb.conn_handle  = s_conn_handle;
    s_rb.slot_created = s_slot_created;
    memcpy(s_rb.addr, s_info.addr, 6);
    unlock();

    watchdog_disarm();

    if (!s_rb_timer) {
        esp_timer_create_args_t args = {
            .callback        = rollback_cb,
            .arg             = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name            = "pair_rb",
        };
        if (esp_timer_create(&args, &s_rb_timer) != ESP_OK) {
            ESP_LOGW(TAG, "rollback timer create failed — rolling back inline");
            rollback_cb(NULL);
            return true;
        }
    }
    esp_timer_start_once(s_rb_timer, 1000);   /* ~now, on the esp_timer task */
    return true;
}

/*
 * The single cleanup for every failed attempt.  Runs on the esp_timer task.
 *
 * BLE: drop the link (or abort the connect), then remove the slot only if
 * this attempt created it and it never completed its first pair.  Removing
 * the slot also purges its bond (camera_manager_remove_slot →
 * ble_core_purge_unknown_bonds).  Idempotent: if another path already
 * removed the slot, find_by_mac misses and nothing happens.
 *
 * WiFi RC: the slot is registered (first_pair_complete=true) up front, so
 * remove it on cancel/timeout — as before — but not on SLOTS_FULL, where
 * the MAC may belong to an existing slot.
 */
static void rollback_cb(void *arg)
{
    (void)arg;
    lock();
    rollback_t rb = s_rb;
    unlock();
    if (!rb.pending) return;

    if (rb.transport == PAIR_TRANSPORT_BLE) {
        if (rb.conn_handle == BLE_HS_CONN_HANDLE_NONE) {
            int rc = ble_gap_conn_cancel();
            if (rc != 0 && rc != BLE_HS_EALREADY && rc != BLE_HS_ENOTCONN) {
                ESP_LOGW(TAG, "rollback: ble_gap_conn_cancel rc=%d", rc);
            }
        } else {
            int rc = ble_gap_terminate(rb.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            if (rc != 0 && rc != BLE_HS_ENOTCONN) {
                ESP_LOGW(TAG, "rollback: ble_gap_terminate(%u) rc=%d",
                         (unsigned)rb.conn_handle, rc);
            }
        }

        if (rb.slot_created) {
            int slot = camera_manager_find_by_mac(rb.addr);
            camera_slot_info_t info;
            if (slot >= 0 &&
                camera_manager_get_slot_info(slot, &info) == ESP_OK &&
                !info.first_pair_complete) {
                ESP_LOGI(TAG, "rollback: removing unfinished slot %d", slot);
                camera_manager_remove_slot(slot);
            }
        }
    } else if (rb.transport == PAIR_TRANSPORT_WIFI_RC &&
               (rb.err == PAIR_ERROR_CANCELLED ||
                rb.err == PAIR_ERROR_HANDSHAKE_TIMEOUT)) {
        int slot = camera_manager_find_by_mac(rb.addr);
        if (slot >= 0) {
            ESP_LOGI(TAG, "rollback: removing RC slot %d", slot);
            camera_manager_remove_slot(slot);
        }
    }

    lock();
    s_rb.pending = false;
    unlock();
}

void pair_attempt_fail(pair_attempt_error_t err, const char *message)
{
    if (!s_mutex) return;
    if (finish_failed(err, message)) {
        ESP_LOGW(TAG, "fail: code=%d msg='%s'", (int)err, message ? message : "");
    }
}

void pair_attempt_mark_slot_created(void)
{
    if (!s_mutex) return;
    lock();
    if (s_info.state != PAIR_ATTEMPT_IDLE && !is_terminal(s_info.state)) {
        s_slot_created = true;
    }
    unlock();
}

void pair_attempt_set_model(camera_model_t model)
{
    if (!s_mutex) return;
    lock();
    if (s_info.state != PAIR_ATTEMPT_IDLE && !is_terminal(s_info.state)) {
        s_info.model = model;
    }
    unlock();
}

void pair_attempt_get(pair_attempt_info_t *out)
{
    if (!out) return;
    ensure_init();
    lock();
    *out = s_info;
    unlock();
}

bool pair_attempt_in_flight(void)
{
    if (!s_mutex) return false;
    lock();
    bool in_flight = (s_info.state != PAIR_ATTEMPT_IDLE) && !is_terminal(s_info.state);
    unlock();
    return in_flight;
}

void pair_attempt_set_conn_handle(uint16_t conn_handle)
{
    if (!s_mutex) return;
    lock();
    if (s_info.state != PAIR_ATTEMPT_IDLE && !is_terminal(s_info.state)) {
        s_conn_handle = conn_handle;
    }
    unlock();
}

esp_err_t pair_attempt_cancel(void)
{
    if (!s_mutex) return ESP_ERR_INVALID_STATE;
    if (!finish_failed(PAIR_ERROR_CANCELLED, "Pairing cancelled by user")) {
        return ESP_ERR_INVALID_STATE;
    }
    ESP_LOGI(TAG, "cancel: rollback queued");
    return ESP_OK;
}
