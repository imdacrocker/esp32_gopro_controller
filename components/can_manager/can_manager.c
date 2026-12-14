/*
 * can_manager.c — CAN bus manager (§14).
 *
 * Hardware: 1 Mbps, TX=GPIO7, RX=GPIO6, standard 11-bit IDs.
 * Receives:  0x600 (RaceCapture logging command), 0x602 (GPS UTC timestamp).
 * Transmits: 0x601 (camera status) and 0x610..0x613 (per-camera telemetry) at
 *            5 Hz via esp_timer.  On shutdown-complete those frames carry a
 *            short all-off burst and then stop (shutdown.md §6.3).
 *
 * RX model: on_rx_done ISR callback reads the frame and enqueues it to a
 * FreeRTOS queue; the RX task (priority 5, core 1) dequeues and processes.
 */

#include "can_manager.h"
#include "cam_core.h"
#include "shutdown_manager.h"
#include "shutdown_tx_burst.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_twai.h"
#include "esp_twai_onchip.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include <string.h>
#include <sys/time.h>

static const char *TAG = "can_manager";

/* ---- Hardware constants (§14.1) ------------------------------------------ */

#define CAN_TX_GPIO          7
#define CAN_RX_GPIO          6
/*
 * One TX tick now enqueues 1 camera-status frame plus CAMERA_MAX_SLOTS
 * telemetry frames (5 at four slots), where it used to enqueue 1.  The
 * hardware drains that in well under 2 ms even at 250 kbit/s, so the deeper
 * queue is headroom for a transient stall rather than steady-state need —
 * but at depth 8 a single tick would have filled most of the queue.
 */
#define CAN_TX_QUEUE_DEPTH   16

/* ---- Protocol constants (§14.2) ------------------------------------------ *
 *
 * The four CAN identifiers (logging command, camera status, GPS UTC, shutdown
 * request) are no longer hard-coded — they're user-configurable per
 * docs/design/can-id-configuration.md.  Defaults still match the §14.2 values:
 * 0x600/0x601/0x602/0x603, all standard 11-bit.  See CHANNEL_DEFAULTS below. */

#define STATUS_TX_PERIOD_US  200000   /* 5 Hz */
#define WATCHDOG_TIMEOUT_US  5000000  /* 5 s  */

/* First valid 0x602 timestamp: 2020-01-01 00:00:00 UTC in ms */
#define UTC_MIN_VALID_MS     1577836800000ULL

/* ---- NVS ------------------------------------------------------------------ */

#define NVS_NAMESPACE        "can_mgr"
#define NVS_KEY_TZ_OFFSET    "tz_off"
#define NVS_KEY_LAST_UTC_MS  "last_utc"
#define NVS_KEY_BITRATE      "bitrate"

/* One packed u32 per channel: bit 31 = IDE flag (1 = extended), bits 28..0 =
 * the CAN identifier.  Bits 30..29 are reserved-zero; a read with either set
 * is treated as missing and the default is substituted (and a warning logged).
 * See docs/design/can-id-configuration.md §4.2. */
#define NVS_KEY_CH_LOGGING   "ch_logging"
#define NVS_KEY_CH_STATUS    "ch_status"
#define NVS_KEY_CH_UTC       "ch_utc"
#define NVS_KEY_CH_SHUT      "ch_shut"
#define NVS_KEY_CH_TELBASE   "ch_telbase"

#define CH_PACK_IDE_BIT      (1u << 31)
#define CH_PACK_RESERVED     (3u << 29)   /* bits 30..29 must read back zero */
#define CH_PACK_ID_MASK      0x1FFFFFFFu  /* 29 bits */

/* ---- Bitrate -------------------------------------------------------------- */

#define CAN_BITRATE_DEFAULT  1000000u

static const uint32_t CAN_BITRATES_ALLOWED[] = {
    50000u, 100000u, 125000u, 250000u, 500000u, 1000000u,
};

static bool bitrate_is_allowed(uint32_t bps)
{
    for (size_t i = 0; i < sizeof(CAN_BITRATES_ALLOWED) / sizeof(CAN_BITRATES_ALLOWED[0]); i++) {
        if (CAN_BITRATES_ALLOWED[i] == bps) return true;
    }
    return false;
}

/* Periodic UTC-to-NVS save once UTC is valid.  Coarse interval keeps flash
 * wear reasonable: at 5 min we never lose more than ~5 minutes of clock
 * advancement on power loss, while writing only ~288 records/day. */
#define UTC_SAVE_PERIOD_US   (5ULL * 60ULL * 1000000ULL)

/* ---- RX queue item -------------------------------------------------------- */

typedef struct {
    uint32_t id;
    bool     extended;   /* ide flag — must match s_channels[].extended */
    uint8_t  dlc;
    uint8_t  data[TWAI_FRAME_MAX_LEN];
} can_rx_item_t;

/* Depth matches the legacy RX queue depth from §14.1. */
#define RX_QUEUE_DEPTH       32

/* ---- State ---------------------------------------------------------------- */

static can_manager_callbacks_t s_cbs;
static twai_node_handle_t      s_node;
static QueueHandle_t           s_rx_queue;

/* Logging state: written only from RX task, read from any task.
 * Aligned 4-byte enum — single-word writes are atomic on Xtensa LX7. */
static volatile can_logging_state_t s_logging_state = LOGGING_STATE_UNKNOWN;

/* UTC timestamp state — multi-field, protected by mutex.
 *
 *   valid           — any anchor is available (NVS-restored, GPS, or manual)
 *   session_synced  — anchor came from a live source (GPS frame or manual web
 *                     set) THIS boot session.  An NVS-restored anchor does
 *                     not set this flag.  Used to gate camera SetDateTime.
 */
static SemaphoreHandle_t s_utc_mutex;
static struct {
    bool     valid;
    bool     session_synced;
    uint64_t last_utc_ms;
    int64_t  last_esp_us;   /* esp_timer_get_time() snapshot at anchor time */
} s_utc;

static int8_t s_tz_offset = 0; /* UTC by default; user-configurable via /api/settings/timezone, persisted in NVS. */

static uint32_t s_bitrate_bps = CAN_BITRATE_DEFAULT; /* loaded from NVS at init; applies on next boot. */

/* Per-channel CAN identifiers — frozen at can_manager_init() from NVS (with
 * defaults filled in) and treated as read-only for the boot session.  Writes
 * via can_manager_set_channel() touch NVS only; the running dispatch table
 * and TX header keep boot-time values.  See docs/design/can-id-configuration.md. */
static can_channel_t s_channels[CAN_CH_COUNT];

/* Compile-time defaults — kept in one place so the API reset-to-defaults path
 * and the NVS-not-found path read from the same source. */
static const can_channel_t CHANNEL_DEFAULTS[CAN_CH_COUNT] = {
    [CAN_CH_LOGGING_CMD]        = { .extended = false, .id = 0x600u },
    [CAN_CH_CAM_STATUS]         = { .extended = false, .id = 0x601u },
    [CAN_CH_GPS_UTC]            = { .extended = false, .id = 0x602u },
    [CAN_CH_SHUTDOWN_REQ]       = { .extended = false, .id = 0x603u },
    /* Base of the per-camera telemetry block.  0x610 rather than 0x604 to
     * leave the 0x604-0x60F run free for future single-frame channels, so
     * growing CAMERA_MAX_SLOTS never has to step over one (§6.2). */
    [CAN_CH_CAM_TELEMETRY_BASE] = { .extended = false, .id = 0x610u },
};

static const char *CHANNEL_NVS_KEYS[CAN_CH_COUNT] = {
    [CAN_CH_LOGGING_CMD]        = NVS_KEY_CH_LOGGING,
    [CAN_CH_CAM_STATUS]         = NVS_KEY_CH_STATUS,
    [CAN_CH_GPS_UTC]            = NVS_KEY_CH_UTC,
    [CAN_CH_SHUTDOWN_REQ]       = NVS_KEY_CH_SHUT,
    [CAN_CH_CAM_TELEMETRY_BASE] = NVS_KEY_CH_TELBASE,
};

static esp_timer_handle_t s_tx_timer;
static esp_timer_handle_t s_watchdog_timer;
static esp_timer_handle_t s_utc_save_timer;
static TaskHandle_t       s_rx_task_handle;
static TaskHandle_t       s_recovery_task_handle;

/* Forwards bus-state transitions from the on_state_change ISR to the
 * recovery task in task context.  Items are twai_state_change_event_data_t. */
static QueueHandle_t      s_state_queue;

/* TX gate: cleared while the node is in BUS_OFF (or recovering), set
 * otherwise.  Single-word writes are atomic on Xtensa LX7, so this is safe
 * without a lock.  Without this gate, the 5 Hz tx_timer_cb would log
 * ESP_ERR_INVALID_STATE on every tick once bus-off is entered. */
static volatile bool      s_can_tx_enabled = true;

/* ---- Watchdog ------------------------------------------------------------- */

static void watchdog_cb(void *arg)
{
    /* 5 s elapsed without a 0x600 frame — suppress mismatch correction. */
    s_logging_state = LOGGING_STATE_UNKNOWN;
    /* When auto-control is off, leave each slot's desired_recording alone so
     * manual /api/shutter intent (and the mismatch-correction safety net that
     * goes with it) survive a CAN bus dropout. */
    if (cam_core_get_auto_control()) {
        cam_core_set_desired_all(DESIRED_RECORDING_UNKNOWN);
    }
    /* Callback is NOT fired with UNKNOWN (§14.2). */
}

/* ---- 0x600 handler -------------------------------------------------------- */

static void handle_logging_cmd(const can_rx_item_t *item)
{
    /* During shutdown, drop logging-state frames silently — accepting them
     * would re-issue recording intent and undo the per-slot stop_recording
     * step.  See docs/design/shutdown.md §6.2. */
    if (shutdown_manager_is_active()) {
        return;
    }

    /* A zero-length frame would read uninitialised stack (the driver fills only
     * dlc bytes of item->data); ignore it rather than flip recording intent. */
    if (item->dlc < 1) {
        return;
    }

    can_logging_state_t state = item->data[0]
        ? LOGGING_STATE_LOGGING
        : LOGGING_STATE_NOT_LOGGING;

    s_logging_state = state;

    /* Reset 5 s watchdog. */
    esp_timer_stop(s_watchdog_timer);
    esp_timer_start_once(s_watchdog_timer, WATCHDOG_TIMEOUT_US);

    /* When auto-control is off, the bus reports its state but must not drive
     * camera recording intent — otherwise a 0x600 frame arriving right after a
     * manual /api/shutter would flip desired_recording straight back. */
    if (cam_core_get_auto_control()) {
        cam_core_set_desired_all(
            state == LOGGING_STATE_LOGGING
                ? DESIRED_RECORDING_START
                : DESIRED_RECORDING_STOP);
    }

    if (s_cbs.on_logging_state) {
        s_cbs.on_logging_state(state, s_cbs.on_logging_state_arg);
    }
}

/* ---- System clock + NVS persistence helpers ------------------------------ */

/* Push a UTC anchor into the libc system clock so gettimeofday()/time() in
 * other components return a useful value.  Caller must NOT hold s_utc_mutex. */
static void apply_utc_to_system_clock(uint64_t utc_ms)
{
    struct timeval tv = {
        .tv_sec  = (time_t)(utc_ms / 1000ULL),
        .tv_usec = (suseconds_t)((utc_ms % 1000ULL) * 1000ULL),
    };
    settimeofday(&tv, NULL);
}

/* Persist the current best estimate of UTC (extrapolated to "now") to NVS so
 * the next boot can come up with an approximately correct clock without a
 * GPS fix.  We can only get "close" — diff during power-off is unrecoverable. */
static void save_utc_to_nvs_now(void)
{
    uint64_t utc_ms;
    xSemaphoreTake(s_utc_mutex, portMAX_DELAY);
    if (!s_utc.valid) {
        xSemaphoreGive(s_utc_mutex);
        return;
    }
    int64_t elapsed_us = esp_timer_get_time() - s_utc.last_esp_us;
    utc_ms = s_utc.last_utc_ms + (uint64_t)(elapsed_us / 1000);
    xSemaphoreGive(s_utc_mutex);

    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "nvs_open(rw) failed; UTC not saved");
        return;
    }
    nvs_set_u64(h, NVS_KEY_LAST_UTC_MS, utc_ms);
    nvs_commit(h);
    nvs_close(h);
}

static void utc_save_timer_cb(void *arg)
{
    save_utc_to_nvs_now();
}

static void start_utc_save_timer_if_needed(void)
{
    if (!s_utc_save_timer) {
        return;   /* not yet created — init still running */
    }
    if (esp_timer_is_active(s_utc_save_timer)) {
        return;
    }
    esp_timer_start_periodic(s_utc_save_timer, UTC_SAVE_PERIOD_US);
}

/* Load the last saved UTC into the in-memory anchor.  Marks the anchor valid
 * but NOT session-synced — callers that distinguish the two (e.g. camera
 * SetDateTime gating) will still see "no live sync yet". */
static void load_utc_from_nvs(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    uint64_t saved_ms = 0;
    esp_err_t err = nvs_get_u64(h, NVS_KEY_LAST_UTC_MS, &saved_ms);
    nvs_close(h);

    if (err != ESP_OK || saved_ms < UTC_MIN_VALID_MS) {
        return;
    }

    xSemaphoreTake(s_utc_mutex, portMAX_DELAY);
    s_utc.valid          = true;
    s_utc.session_synced = false;
    s_utc.last_utc_ms    = saved_ms;
    s_utc.last_esp_us    = esp_timer_get_time();
    xSemaphoreGive(s_utc_mutex);

    apply_utc_to_system_clock(saved_ms);
    ESP_LOGI(TAG, "UTC restored from NVS: %llu ms (not session-synced)",
             (unsigned long long)saved_ms);
}

/* ---- 0x603 handler -------------------------------------------------------- *
 *
 * Byte 0 non-zero requests system shutdown.  shutdown_manager_request() is
 * idempotent so the callback fires unconditionally — repeated frames during
 * SHUTTING_DOWN / COMPLETE collapse into no-ops at the shutdown_manager
 * layer.  See docs/design/shutdown.md §6.1.
 */
static void handle_shutdown_request(const can_rx_item_t *item)
{
    if (item->dlc < 1 || item->data[0] == 0) {
        return;
    }
    if (s_cbs.on_shutdown_request) {
        s_cbs.on_shutdown_request(s_cbs.on_shutdown_request_arg);
    }
}

/* ---- 0x602 handler -------------------------------------------------------- */

static void handle_gps_utc(const can_rx_item_t *item)
{
    if (item->dlc < 8) {
        return;
    }

    uint64_t utc_ms;
    memcpy(&utc_ms, item->data, sizeof(utc_ms));   /* little-endian on-wire */

    if (utc_ms < UTC_MIN_VALID_MS) {
        return;   /* GPS not yet locked or stale */
    }

    xSemaphoreTake(s_utc_mutex, portMAX_DELAY);
    bool first           = !s_utc.session_synced;
    s_utc.valid          = true;
    s_utc.session_synced = true;
    s_utc.last_utc_ms    = utc_ms;
    s_utc.last_esp_us    = esp_timer_get_time();
    xSemaphoreGive(s_utc_mutex);

    apply_utc_to_system_clock(utc_ms);

    if (first) {
        save_utc_to_nvs_now();
        start_utc_save_timer_if_needed();
        if (s_cbs.on_utc_acquired) {
            s_cbs.on_utc_acquired(utc_ms, s_cbs.on_utc_acquired_arg);
        }
    }
}

/* ---- ISR: on_rx_done — reads frame and enqueues to RX task --------------- */

static bool IRAM_ATTR on_rx_done_isr(twai_node_handle_t handle,
                                      const twai_rx_done_event_data_t *edata,
                                      void *user_ctx)
{
    can_rx_item_t item;
    twai_frame_t frame = {
        .buffer     = item.data,
        .buffer_len = sizeof(item.data),
    };

    if (twai_node_receive_from_isr(handle, &frame) != ESP_OK) {
        return false;
    }

    item.id       = frame.header.id;
    item.extended = frame.header.ide != 0;
    item.dlc      = (uint8_t)frame.header.dlc;

    BaseType_t higher_prio_woken = pdFALSE;
    xQueueSendFromISR(s_rx_queue, &item, &higher_prio_woken);
    return higher_prio_woken == pdTRUE;
}

/* ---- ISR: on_state_change — bus error-state transitions ------------------ */

/* Fires on every error-FSM transition (ACTIVE/WARNING/PASSIVE/BUS_OFF).
 * We act on two transitions:
 *   - entering BUS_OFF: gate TX off and signal the recovery task.
 *   - leaving BUS_OFF:  re-open the TX gate (recovery completed in hardware).
 * Other transitions are forwarded to the recovery task for logging. */
static bool IRAM_ATTR on_state_change_isr(twai_node_handle_t handle,
                                           const twai_state_change_event_data_t *edata,
                                           void *user_ctx)
{
    if (edata->new_sta == TWAI_ERROR_BUS_OFF) {
        s_can_tx_enabled = false;
    } else if (edata->old_sta == TWAI_ERROR_BUS_OFF) {
        s_can_tx_enabled = true;
    }

    /* REVIEW[can_manager:R1]: if this enqueue silently fails (s_state_queue
     * full), the BUS_OFF-entry event is lost and recovery_task never calls
     * twai_node_recover() — the controller stays bus-off and s_can_tx_enabled
     * stays false permanently (only a *leaving*-BUS_OFF transition re-opens
     * the gate, and we never leave). The init-comment acknowledges this with
     * depth-8 headroom, but the failure is unmitigated: consider latching a
     * "recover pending" flag the recovery_task can poll, so a dropped event
     * can't strand the node. */
    BaseType_t higher_prio_woken = pdFALSE;
    xQueueSendFromISR(s_state_queue, edata, &higher_prio_woken);
    return higher_prio_woken == pdTRUE;
}

/* ---- Recovery task — initiates twai_node_recover() in task context ------- */

/* twai_node_recover() is documented as a kick-off (non-blocking); the
 * controller waits for 128*11 consecutive recessive bits before firing
 * on_state_change again with new_sta != BUS_OFF.  We must call it from a
 * task because it isn't documented as ISR-safe. */
static void recovery_task(void *arg)
{
    twai_state_change_event_data_t ev;
    for (;;) {
        if (!xQueueReceive(s_state_queue, &ev, portMAX_DELAY)) {
            continue;
        }

        if (ev.new_sta == TWAI_ERROR_BUS_OFF) {
            ESP_LOGW(TAG, "TWAI bus-off detected — initiating recovery");
            esp_err_t err = twai_node_recover(s_node);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "twai_node_recover: %s", esp_err_to_name(err));
            }
        } else if (ev.old_sta == TWAI_ERROR_BUS_OFF) {
            ESP_LOGI(TAG, "TWAI recovered from bus-off");
        }
    }
}

/* ---- RX dispatch table — keyed by can_channel_id_t ----------------------- */

typedef void (*rx_handler_fn)(const can_rx_item_t *);

/* NULL for CAN_CH_CAM_STATUS — it's TX-only.  We still need a slot so the
 * table lines up with can_channel_id_t for direct indexing. */
static const rx_handler_fn RX_HANDLERS[CAN_CH_COUNT] = {
    [CAN_CH_LOGGING_CMD]        = handle_logging_cmd,
    [CAN_CH_CAM_STATUS]         = NULL,
    [CAN_CH_GPS_UTC]            = handle_gps_utc,
    [CAN_CH_SHUTDOWN_REQ]       = handle_shutdown_request,
    [CAN_CH_CAM_TELEMETRY_BASE] = NULL,   /* TX-only, like CAN_CH_CAM_STATUS */
};

/* ---- RX task (§14.4 — priority 5, core 1) -------------------------------- */

static void rx_task(void *arg)
{
    can_rx_item_t item;

    for (;;) {
        if (!xQueueReceive(s_rx_queue, &item, portMAX_DELAY)) {
            continue;
        }

        if (s_cbs.on_rx_frame) {
            s_cbs.on_rx_frame(item.id, item.data, item.dlc,
                               s_cbs.on_rx_frame_arg);
        }

        /* Linear scan over four entries — branch-predicted hot path on the
         * configured ID, plus the (ide, id) tuple matches what the bus actually
         * delivers (standard 0x600 and extended 0x600 are distinct frames). */
        for (int i = 0; i < CAN_CH_COUNT; i++) {
            if (RX_HANDLERS[i] == NULL) continue;                /* TX-only */
            if (item.id == s_channels[i].id &&
                item.extended == s_channels[i].extended) {
                RX_HANDLERS[i](&item);
                break;
            }
        }
    }
}

/* ---- TX frame pool ------------------------------------------------------- */

/*
 * The frame and its payload MUST outlive the function that queues them.
 *
 * twai_node_transmit() is zero-copy: the driver keeps the caller's
 * `twai_frame_t *` (and the `buffer` pointer inside it) rather than copying
 * either.  When the hardware is idle it transmits synchronously from the
 * call — which is why a stack-local frame appeared to work — but when the
 * controller is busy, _node_queue_tx() pushes the POINTER onto its TX queue
 * and returns.  The TX-done ISR later pops it and dereferences it from
 * _node_start_tx_batch_from_isr(), by which time a stack-local frame is long
 * gone and the memory has been reused.  That read of a recycled stack frame
 * is what produced the crashes:
 *
 *   assert failed: twaifd_len2dlc (byte_len <= TWAIFD_FRAME_MAX_LEN)
 *   Guru Meditation Error: Core 0 panic'ed (LoadProhibited)
 *     twai_ll_format_frame_buffer <- _node_start_trans
 *     <- _node_start_tx_batch_from_isr <- _node_isr_main
 *
 * with a garbage buffer_len and a NULL buffer: the fields had been
 * overwritten between queueing and transmission.
 *
 * So the frames live in a static round-robin pool instead.
 *
 * Width is the widest payload any channel sends — the 8-byte telemetry
 * frames, not cam_status's 4 — because every frame draws from this one pool.
 *
 * Depth stays at TX_QUEUE_DEPTH + 2 even though a tick now queues
 * 1 + CAMERA_MAX_SLOTS frames rather than one.  What has to be bounded is how
 * many references the driver can hold at once — at most tx_queue_depth queued
 * plus one in flight — not how fast we hand slots out: reusing a slot requires
 * CAN_TX_POOL_DEPTH - 1 newer frames to have been taken after it, so at
 * depth + 2 any slot coming back round is already older than every reference
 * the driver could still be holding.  Raising CAN_TX_QUEUE_DEPTH keeps this
 * true; adding channels does not change it either.
 */
#define CAN_TX_POOL_DEPTH   (CAN_TX_QUEUE_DEPTH + 2)
#define CAN_TX_PAYLOAD_MAX  CAMERA_TELE_FRAME_LEN

_Static_assert(CAMERA_MAX_SLOTS <= CAN_TX_PAYLOAD_MAX,
               "cam_status payload no longer fits the shared TX pool");
_Static_assert(CAMERA_TELE_FRAME_LEN <= CAN_TX_PAYLOAD_MAX,
               "telemetry payload no longer fits the shared TX pool");

static twai_frame_t s_tx_pool[CAN_TX_POOL_DEPTH];
static uint8_t      s_tx_payload[CAN_TX_POOL_DEPTH][CAN_TX_PAYLOAD_MAX];
static unsigned     s_tx_slot;

/*
 * Hand out the next pool slot and its payload buffer.  tx_timer_cb is the
 * only caller and runs solely on the esp_timer task (esp_timer_create
 * defaults to ESP_TIMER_TASK dispatch), so the index needs no lock.
 */
static twai_frame_t *tx_pool_take(uint8_t **payload_out)
{
    unsigned slot = s_tx_slot++ % CAN_TX_POOL_DEPTH;
    *payload_out = s_tx_payload[slot];
    return &s_tx_pool[slot];
}

/* ---- 0x601 + telemetry-block TX timer (5 Hz) ----------------------------- */

static void tx_timer_cb(void *arg)
{
    /* Skip transmit while the node is in bus-off / recovery — every TX
     * attempt would otherwise return ESP_ERR_INVALID_STATE and spam the log
     * at 5 Hz.  Gate is re-opened by on_state_change_isr() once the
     * controller leaves BUS_OFF. */
    if (!s_can_tx_enabled) {
        return;
    }

    /*
     * Decide what this tick carries.  During IDLE and SHUTTING_DOWN it is the
     * live per-slot state, so the bus sees slots transition to DISCONNECTED
     * as their drivers tear down.  On reaching SHUTDOWN_COMPLETE the tick
     * instead carries a deliberate all-off frame, for a handful of ticks, and
     * then the bus goes quiet for good.
     *
     * The burst exists because a last-value observer (RaceCapture holds each
     * CAN channel at its most recent value) would otherwise freeze on
     * whatever the final live frame happened to carry, and that frame is not
     * reliably "all off": teardown is not synchronised to the 5 Hz tick, and
     * a slot whose shutdown step failed or timed out can still read IDLE or
     * RECORDING (shutdown.md §10).  Which slots those are varies per
     * shutdown, which is exactly the flakiness this fixes.
     *
     * Burst-then-quiet serves both kinds of observer: last-value consumers
     * end up on all-off, and anyone who configured a per-channel stale
     * timeout still sees the silence that follows.  See
     * docs/design/shutdown.md §6.3.
     *
     * The call sits below the bus-off gate on purpose — the burst counts
     * frames actually put on the wire, not ticks elapsed, so ticks that
     * transmit nothing must not consume it.
     */
    static can_shutdown_burst_t s_burst;

    const can_tx_tick_action_t action = can_shutdown_burst_tick(
        &s_burst, shutdown_manager_get_state() == SHUTDOWN_STATE_COMPLETE);

    if (action == CAN_TX_TICK_SILENT) {
        return;
    }
    const bool all_off = (action == CAN_TX_TICK_ALL_OFF);

    if (all_off && s_burst.remaining == CAN_SHUTDOWN_ALL_OFF_TICKS - 1u) {
        /* First tick of a burst.  One line, so a log pulled after a field
         * shutdown shows whether the all-off announcement actually went out. */
        ESP_LOGI(TAG, "shutdown complete — announcing all-off for %u ticks, then going quiet",
                 (unsigned)CAN_SHUTDOWN_ALL_OFF_TICKS);
    }

    /* Frame and payload come from the static pool above — they must outlive
     * this call, because twai_node_transmit() is zero-copy. */
    uint8_t      *data  = NULL;
    twai_frame_t *frame = tx_pool_take(&data);

    for (int i = 0; i < CAMERA_MAX_SLOTS; i++) {
        /* All-off reports DISCONNECTED for every slot rather than reading
         * cam_core: the point is to state that nothing is on the bus any
         * more, not to relay a final snapshot. */
        data[i] = all_off ? (uint8_t)CAMERA_CAN_STATE_DISCONNECTED
                          : (uint8_t)cam_core_get_can_state(i);
    }

    const can_channel_t status_ch = s_channels[CAN_CH_CAM_STATUS];
    *frame = (twai_frame_t){
        .header = {
            .id  = status_ch.id,
            .dlc = CAMERA_MAX_SLOTS,
            .ide = status_ch.extended ? 1 : 0,
            .rtr = 0,
            .fdf = 0,
        },
        .buffer     = data,
        .buffer_len = CAMERA_MAX_SLOTS,
    };

    /* Non-blocking — drop the frame if the TX queue is full. */
    esp_err_t err = twai_node_transmit(s_node, frame, 0);
    if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
        ESP_LOGW(TAG, "twai_node_transmit: %s", esp_err_to_name(err));
    }

    /*
     * ---- Per-camera telemetry block (camera-telemetry.md §6, §9.2) ----
     *
     * One 8-byte frame per slot at base + (N-1), transmitted unconditionally
     * for every slot including absent ones: a consumer should be able to tell
     * "camera 3 is not here" from the all-unknown encoding rather than from
     * the absence of a frame, which is indistinguishable from a wiring fault.
     *
     * Sent at the full 5 Hz tick even though the BLE source data only
     * refreshes every 5 s. The oversampling is deliberate — byte 3 carries
     * the live recording state, and a steady cadence is what a data logger
     * expects. Five 8-byte frames per tick is well under 1% bus load at
     * 250 kbit/s.
     */
    const can_channel_t tele_ch = s_channels[CAN_CH_CAM_TELEMETRY_BASE];
    for (int i = 0; i < CAMERA_MAX_SLOTS; i++) {
        camera_telemetry_t tele;
        if (!all_off) {
            cam_core_get_telemetry(i, &tele);
        }

        uint8_t      *tbuf   = NULL;
        twai_frame_t *tframe = tx_pool_take(&tbuf);
        /* NULL is the supported way to ask for the canonical absent-slot
         * encoding — every field at its unknown sentinel — so the all-off
         * burst needs no encoding of its own.  Without it the telemetry
         * channels freeze too, leaving a battery reading 2 bars forever on a
         * camera that is switched off. */
        telemetry_pack_camera(all_off ? NULL : &tele,
                              all_off ? CAMERA_CAN_STATE_DISCONNECTED
                                      : cam_core_get_can_state(i),
                              tbuf);

        *tframe = (twai_frame_t){
            .header = {
                .id  = tele_ch.id + (uint32_t)i,
                .dlc = CAMERA_TELE_FRAME_LEN,
                .ide = tele_ch.extended ? 1 : 0,
                .rtr = 0,
                .fdf = 0,
            },
            .buffer     = tbuf,
            .buffer_len = CAMERA_TELE_FRAME_LEN,
        };

        err = twai_node_transmit(s_node, tframe, 0);
        if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
            ESP_LOGW(TAG, "telemetry tx slot %d: %s", i, esp_err_to_name(err));
        }
    }
}

/* ---- NVS ------------------------------------------------------------------ */

static void load_tz_offset(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    int8_t val;
    if (nvs_get_i8(h, NVS_KEY_TZ_OFFSET, &val) == ESP_OK) {
        s_tz_offset = val;
    }
    nvs_close(h);
}

static void load_bitrate(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    uint32_t val;
    if (nvs_get_u32(h, NVS_KEY_BITRATE, &val) == ESP_OK && bitrate_is_allowed(val)) {
        s_bitrate_bps = val;
    }
    nvs_close(h);
}

static void save_tz_offset(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open failed");
        return;
    }
    nvs_set_i8(h, NVS_KEY_TZ_OFFSET, s_tz_offset);
    nvs_commit(h);
    nvs_close(h);
}

/* ---- Per-channel ID helpers ---------------------------------------------- */

static bool channel_value_is_valid(can_channel_t v)
{
    if (v.id < 0x008u) return false;                              /* reserved low */
    if (v.extended) {
        return v.id <= CH_PACK_ID_MASK;                           /* 29-bit */
    }
    return v.id <= 0x7FFu;                                        /* 11-bit */
}

uint8_t can_manager_channel_span(can_channel_id_t ch)
{
    if (ch >= CAN_CH_COUNT) return 0u;
    return (ch == CAN_CH_CAM_TELEMETRY_BASE) ? (uint8_t)CAMERA_MAX_SLOTS : 1u;
}

/*
 * Span-aware range check.  A single-id channel only has to be in range
 * itself; a block channel needs room for its whole block, so a telemetry
 * base of 0x7FF is invalid even though 0x7FF is a legal identifier — the
 * frames for cameras 2-4 would have nowhere to go.
 */
static bool channel_block_fits(can_channel_id_t ch, can_channel_t v)
{
    if (!channel_value_is_valid(v)) return false;
    uint8_t span = can_manager_channel_span(ch);
    if (span <= 1u) return true;
    uint32_t max = v.extended ? CH_PACK_ID_MASK : 0x7FFu;
    /* No overflow concern: max is at most 0x1FFFFFFF and span is small. */
    return (v.id + (uint32_t)span - 1u) <= max;
}

static uint32_t channel_pack(can_channel_t v)
{
    return (v.extended ? CH_PACK_IDE_BIT : 0u) | (v.id & CH_PACK_ID_MASK);
}

/* Returns false if the packed value's reserved bits are non-zero — caller
 * should fall back to the default and overwrite on next legitimate write. */
static bool channel_unpack(uint32_t packed, can_channel_t *out)
{
    if (packed & CH_PACK_RESERVED) return false;
    out->extended = (packed & CH_PACK_IDE_BIT) != 0;
    out->id       = packed & CH_PACK_ID_MASK;
    return channel_value_is_valid(*out);
}

static void load_channels(void)
{
    nvs_handle_t h;
    bool have_handle = (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK);

    for (int i = 0; i < CAN_CH_COUNT; i++) {
        s_channels[i] = CHANNEL_DEFAULTS[i];
        if (!have_handle) continue;

        uint32_t packed;
        if (nvs_get_u32(h, CHANNEL_NVS_KEYS[i], &packed) != ESP_OK) {
            continue;                                /* missing -> default */
        }
        can_channel_t v;
        if (!channel_unpack(packed, &v)) {
            ESP_LOGW(TAG, "%s NVS value 0x%08x malformed; using default",
                     CHANNEL_NVS_KEYS[i], (unsigned)packed);
            continue;                                /* keep default */
        }
        /*
         * Re-check the span here, not just in the setter.  A base stored
         * before CAMERA_MAX_SLOTS grew would still unpack cleanly while no
         * longer leaving room for its block, and a wrapped block would
         * transmit camera frames on identifiers belonging to something else.
         */
        if (!channel_block_fits((can_channel_id_t)i, v)) {
            ESP_LOGW(TAG, "%s NVS value %s 0x%x leaves no room for its "
                          "%u-id block; using default",
                     CHANNEL_NVS_KEYS[i], v.extended ? "ext" : "std",
                     (unsigned)v.id,
                     (unsigned)can_manager_channel_span((can_channel_id_t)i));
            continue;                                /* keep default */
        }
        s_channels[i] = v;
    }

    if (have_handle) nvs_close(h);
}

/* ---- Public API ----------------------------------------------------------- */

void can_manager_register_callbacks(const can_manager_callbacks_t *cbs)
{
    /* REVIEW[can_manager:C2]: no NULL guard (deref crash on bad caller), and
     * s_cbs is read unsynchronized by rx_task / the timer callbacks. Relies on
     * an unenforced "register before can_manager_init() starts the tasks"
     * ordering — a re-register after boot could be a torn read. Low risk;
     * document the ordering contract or assert(cbs). */
    s_cbs = *cbs;
}

void can_manager_init(void)
{
    load_tz_offset();
    load_bitrate();
    load_channels();

    s_utc_mutex = xSemaphoreCreateMutex();
    configASSERT(s_utc_mutex);

    /* Restore the last known UTC from NVS (sets system clock too).  Anchor
     * is marked valid but NOT session-synced — live sync flag flips only on
     * a real 0x602 frame or a manual web-UI set this session. */
    load_utc_from_nvs();

    s_rx_queue = xQueueCreate(RX_QUEUE_DEPTH, sizeof(can_rx_item_t));
    configASSERT(s_rx_queue);

    /* TWAI node (§14.1). */
    twai_onchip_node_config_t node_cfg = {
        .io_cfg = {
            .tx               = CAN_TX_GPIO,
            .rx               = CAN_RX_GPIO,
            .quanta_clk_out   = -1,
            .bus_off_indicator = -1,
        },
        .bit_timing = {
            .bitrate = s_bitrate_bps,
        },
        .tx_queue_depth = CAN_TX_QUEUE_DEPTH,
        .fail_retry_cnt = 0,      /* single attempt — drop on ACK error (no receiver connected) */
    };
    ESP_ERROR_CHECK(twai_new_node_onchip(&node_cfg, &s_node));

    /* Bus-state transition queue.  Depth 8 (was 4) so a burst of error-FSM
     * transitions during sustained bus errors can't drop a BUS_OFF event
     * the recovery task relies on.  The ISR enqueues every transition and
     * if xQueueSendFromISR silently fails (queue full), a BUS_OFF-entry
     * event could be lost — leaving twai_node_recover() un-called and the
     * TX gate clamped false until the next BUS_OFF cycle.  The TX gate
     * itself is set/cleared directly by the ISR (lines ~397-399) so it
     * recovers independently, but the queue-driven recover() call is the
     * sole path back to ACTIVE.  Depth 8 leaves headroom for ~2 full
     * ACTIVE→WARNING→PASSIVE→BUS_OFF cycles before drop. */
    s_state_queue = xQueueCreate(8, sizeof(twai_state_change_event_data_t));
    configASSERT(s_state_queue);

    twai_event_callbacks_t twai_cbs = {
        .on_rx_done      = on_rx_done_isr,
        .on_state_change = on_state_change_isr,
    };
    ESP_ERROR_CHECK(twai_node_register_event_callbacks(s_node, &twai_cbs, NULL));

    ESP_ERROR_CHECK(twai_node_enable(s_node));
    ESP_LOGI(TAG, "TWAI started at %u bps (TX=%d RX=%d)",
             (unsigned)s_bitrate_bps, CAN_TX_GPIO, CAN_RX_GPIO);

    /* 5 s watchdog — fires if no 0x600 frame arrives. */
    esp_timer_create_args_t wd_args = {
        .callback = watchdog_cb,
        .name     = "can_watchdog",
    };
    ESP_ERROR_CHECK(esp_timer_create(&wd_args, &s_watchdog_timer));

    /* 0x601 TX timer at 5 Hz. */
    esp_timer_create_args_t tx_args = {
        .callback = tx_timer_cb,
        .name     = "can_tx",
    };
    ESP_ERROR_CHECK(esp_timer_create(&tx_args, &s_tx_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(s_tx_timer, STATUS_TX_PERIOD_US));

    /* Periodic UTC-to-NVS save.  Created here but only armed once UTC becomes
     * valid (either by NVS restore above or by the first GPS / manual set). */
    esp_timer_create_args_t save_args = {
        .callback = utc_save_timer_cb,
        .name     = "can_utc_save",
    };
    ESP_ERROR_CHECK(esp_timer_create(&save_args, &s_utc_save_timer));
    if (s_utc.valid) {
        start_utc_save_timer_if_needed();
    }

    /* RX task on core 1, priority 5 (§14.4). */
    xTaskCreatePinnedToCore(rx_task, "can_rx", 4096, NULL, 5,
                             &s_rx_task_handle, 1);
    configASSERT(s_rx_task_handle);

    /* Recovery task on core 1, priority 4 — sits below RX so it can never
     * delay frame dispatch.  Wakes only on bus error-state transitions. */
    xTaskCreatePinnedToCore(recovery_task, "can_recov", 3072, NULL, 4,
                             &s_recovery_task_handle, 1);
    configASSERT(s_recovery_task_handle);
}

can_logging_state_t can_manager_get_logging_state(void)
{
    return s_logging_state;
}

bool can_manager_get_utc_ms(uint64_t *out_ms)
{
    /* Callable from other components (BLE readiness, etc.) that may run
     * before can_manager_init() has finished creating the mutex. */
    if (!s_utc_mutex) return false;

    xSemaphoreTake(s_utc_mutex, portMAX_DELAY);
    if (!s_utc.valid) {
        xSemaphoreGive(s_utc_mutex);
        return false;
    }
    int64_t elapsed_us = esp_timer_get_time() - s_utc.last_esp_us;
    *out_ms = s_utc.last_utc_ms + (uint64_t)(elapsed_us / 1000);
    xSemaphoreGive(s_utc_mutex);
    return true;
}

void can_manager_set_tz_offset(int8_t hours)
{
    if (hours < -12) hours = -12;
    if (hours >  14) hours =  14;
    s_tz_offset = hours;
    save_tz_offset();
}

int8_t can_manager_get_tz_offset(void)
{
    return s_tz_offset;
}

esp_err_t can_manager_set_manual_utc_ms(uint64_t utc_ms)
{
    if (utc_ms < UTC_MIN_VALID_MS) {
        return ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTake(s_utc_mutex, portMAX_DELAY);
    /* Reject only if a live source already won this session — an NVS-restored
     * value (valid && !session_synced) does not block the user from entering
     * a fresh time. */
    if (s_utc.session_synced) {
        xSemaphoreGive(s_utc_mutex);
        return ESP_ERR_INVALID_STATE;
    }
    s_utc.valid          = true;
    s_utc.session_synced = true;
    s_utc.last_utc_ms    = utc_ms;
    s_utc.last_esp_us    = esp_timer_get_time();
    xSemaphoreGive(s_utc_mutex);

    apply_utc_to_system_clock(utc_ms);
    save_utc_to_nvs_now();
    start_utc_save_timer_if_needed();

    /* Fire the one-time callback — same path as a real GPS acquisition. */
    if (s_cbs.on_utc_acquired) {
        s_cbs.on_utc_acquired(utc_ms, s_cbs.on_utc_acquired_arg);
    }

    ESP_LOGI(TAG, "manual UTC set: %llu ms", (unsigned long long)utc_ms);
    return ESP_OK;
}

bool can_manager_utc_is_session_synced(void)
{
    if (!s_utc_mutex) return false;

    xSemaphoreTake(s_utc_mutex, portMAX_DELAY);
    bool synced = s_utc.session_synced;
    xSemaphoreGive(s_utc_mutex);
    return synced;
}

uint32_t can_manager_get_bitrate(void)
{
    return s_bitrate_bps;
}

esp_err_t can_manager_set_bitrate(uint32_t bitrate_bps)
{
    if (!bitrate_is_allowed(bitrate_bps)) {
        return ESP_ERR_INVALID_ARG;
    }
    s_bitrate_bps = bitrate_bps;

    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open failed");
        return ESP_FAIL;
    }
    nvs_set_u32(h, NVS_KEY_BITRATE, bitrate_bps);
    nvs_commit(h);
    nvs_close(h);

    ESP_LOGI(TAG, "CAN bitrate set to %u bps (applies on reboot)",
             (unsigned)bitrate_bps);
    return ESP_OK;
}

esp_err_t can_manager_get_channel(can_channel_id_t ch, can_channel_t *out)
{
    if (ch >= CAN_CH_COUNT || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = s_channels[ch];
    return ESP_OK;
}

esp_err_t can_manager_set_channel(can_channel_id_t ch, can_channel_t value)
{
    if (ch >= CAN_CH_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    /* Span-aware: rejects a block base with no room for its block. */
    if (!channel_block_fits(ch, value)) {
        return ESP_ERR_INVALID_ARG;
    }

    /* REVIEW[can_manager:C1] (severity lowered — see note): no collision check
     * against the other channels at THIS layer. If a caller assigns one channel
     * the same (id, ide) tuple as another, the rx_task linear scan dispatches
     * only the first match (RX_HANDLERS order) and the later channel silently
     * never receives — e.g. shutdown frames swallowed by the logging handler.
     * MITIGATION: the sole production caller, http_server_core/api_settings.c
     * handler_post_can, runs a full cross-channel collision check on the merged
     * set before calling this. So the web path is safe; this is now a
     * defense-in-depth gap (a future/internal caller could still collide).
     * Consider rejecting a duplicate tuple here too, or document this as a
     * deliberately-unguarded internal setter. */
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open failed");
        return ESP_FAIL;
    }
    nvs_set_u32(h, CHANNEL_NVS_KEYS[ch], channel_pack(value));
    nvs_commit(h);
    nvs_close(h);

    ESP_LOGI(TAG, "%s set to %s 0x%x (applies on reboot)",
             CHANNEL_NVS_KEYS[ch],
             value.extended ? "ext" : "std",
             (unsigned)value.id);
    return ESP_OK;
}

can_channel_t can_manager_channel_default(can_channel_id_t ch)
{
    if (ch >= CAN_CH_COUNT) {
        return (can_channel_t){ .extended = false, .id = 0 };
    }
    return CHANNEL_DEFAULTS[ch];
}
