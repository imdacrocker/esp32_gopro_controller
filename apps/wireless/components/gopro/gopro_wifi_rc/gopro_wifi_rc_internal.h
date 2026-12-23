/*
 * gopro_wifi_rc_internal.h — Private types, globals, and forward declarations
 * shared across the gopro_wifi_rc source files.
 */
#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "camera_manager.h"
#include "gopro_wifi_rc_spec.h"

/* ---- Per-camera driver context (§17.3) ----------------------------------- */

typedef struct {
    int                        slot;             /* current slot number; changes when
                                                    cameras are removed or reordered */
    uint8_t                    mac[6];           /* the camera this context belongs to;
                                                    also the WoL target MAC */
    uint32_t                   last_ip;          /* network byte order */
    camera_recording_status_t  recording_status; /* cache updated by RX task */
    bool                       wifi_ready;
    bool                       identify_attempted; /* set true once cv has been parsed
                                                      and applied; gates cv-retry on tick */
    /* Populated by the UDP RX task on receipt of a `cv` response.  Read by
     * the work task (handle_apply_cv / handle_promote) to map the model_name
     * string to a camera_model_t enum and persist it.  Empty (length 0)
     * until cv arrives.  Note: parsed_model_name is the model identity
     * string (e.g. "HERO7 Black"), not a user-set device name — it is NOT
     * written into the slot's name field. */
    char                       parsed_model_name[32];   /* e.g. "HERO7 Black" */
    char                       parsed_firmware[40];     /* e.g. "HD7.01.01.90.00" */
    /* Updated by the UDP RX task on every datagram from the slot's IP
     * (keepalive ACK, `st` response, `SH` echo, `cv` response).  Compared by
     * keepalive_tick to drive the WoL retry watchdog. */
    TickType_t                 last_response_tick;
    esp_timer_handle_t         keepalive_timer;  /* 3 s periodic, armed per slot */
    esp_timer_handle_t         wol_retry_timer;  /* 2 s periodic, armed on silence */

    /* ---- gpControl HTTP telemetry cache (http_status.c) ------------------
     *
     * Written by the HTTP status task, read by drv_get_telemetry under the
     * cam_core lock.  Atomics rather than a mutex because the vtable contract
     * requires the read to be non-blocking, and each field is independently
     * meaningful — a reader that catches a half-updated set sees one stale
     * field, not an inconsistent camera.
     *
     * Reset to the unknown encoding on disconnect and at ctx_create, so a
     * camera that drops off never leaves a stale battery reading behind. */
    _Atomic uint8_t            tele_batt_pct;
    _Atomic uint8_t            tele_batt_bars;
    _Atomic bool               tele_charging;
    _Atomic bool               tele_overheating;
    _Atomic uint8_t            tele_sd_state;     /* camera_sd_state_t      */
    _Atomic uint16_t           tele_rec_min;
    _Atomic uint8_t            tele_seen_mask;    /* GPCONTROL_SEEN_* bits  */
    _Atomic bool               tele_body_logged;  /* raw-capture dump done  */
    _Atomic bool               tele_parse_failed; /* last parse failed      */
} gopro_wifi_rc_ctx_t;

/* ---- Work queue message (§17.4) ------------------------------------------ */

typedef enum {
    RC_CMD_STATION_ASSOCIATED,
    RC_CMD_STATION_DHCP,
    RC_CMD_STATION_DISCONNECTED,
    RC_CMD_KEEPALIVE_TICK,
    RC_CMD_WOL_RETRY,
    RC_CMD_STATUS_POLL_ALL,
    RC_CMD_PROMOTE,                    /* RX task → flip wifi_ready, fire datetime */
    RC_CMD_APPLY_CV,                   /* RX task → apply parsed cv data on work task */
    RC_CMD_SYNC_TIME_ALL,
    /* RC_CMD_PROBE is removed — the old HTTP probe loop is gone; readiness is
     * driven by the first UDP response (see rc_handle_promote). */
} rc_work_cmd_type_t;

typedef struct {
    rc_work_cmd_type_t type;
    union {
        struct { uint8_t mac[6]; }              mac_only; /* ASSOCIATED, DISCONNECTED */
        struct { uint8_t mac[6]; uint32_t ip; } mac_ip;   /* DHCP */
        gopro_wifi_rc_ctx_t                    *ctx;      /* KEEPALIVE_TICK, WOL_RETRY,
                                                             PROMOTE, APPLY_CV */
    };
} rc_work_cmd_t;

/* ---- Shutter queue message ---- *
 *
 * `ip` is the destination address: a slot's last_ip for unicast (used by the
 * mismatch poll and per-slot web-UI shutter), or 0xFFFFFFFFu for the broadcast
 * fan-out (used by set_desired_recording_all).  `repeat` controls how many
 * times the same SH packet is re-sent back-to-back; broadcasts use
 * RC_SHUTTER_BROADCAST_REPEAT to compensate for unacknowledged 802.11 frames,
 * unicasts use 1.
 */
typedef struct {
    bool     start;     /* false = stop */
    uint32_t ip;        /* network byte order; 0xFFFFFFFFu for broadcast */
    uint8_t  repeat;
} rc_shutter_cmd_t;

/* ---- Globals (defined in driver.c) --------------------------------------- */

extern gopro_wifi_rc_ctx_t s_ctx[CAMERA_MAX_SLOTS]; /* NOT indexed by slot number —
                                                       see rc_ctx_for_mac */
extern QueueHandle_t       s_work_queue;
extern QueueHandle_t       s_shutter_queue;
extern int                 s_udp_sock; /* shared UDP socket bound to RC_UDP_RX_PORT;
                                          -1 if not open */

/*
 * Returns the context of the camera with this MAC, or an unused one if it has
 * none yet.  A camera keeps the same context until it is removed.  Slots are
 * renumbered and contexts are not, so never index s_ctx[] by slot number.
 */
gopro_wifi_rc_ctx_t *rc_ctx_for_mac(const uint8_t mac[6]);

/* ---- connection.c -------------------------------------------------------- */

void rc_handle_station_associated(const uint8_t mac[6]);
void rc_handle_station_dhcp(const uint8_t mac[6], uint32_t ip);
void rc_handle_station_disconnected(const uint8_t mac[6]);
void rc_handle_promote(gopro_wifi_rc_ctx_t *ctx);  /* replaces rc_handle_probe */
void rc_handle_apply_cv(gopro_wifi_rc_ctx_t *ctx); /* apply ctx->parsed_model_name / firmware */
void rc_handle_keepalive_tick(gopro_wifi_rc_ctx_t *ctx);
void rc_handle_wol_retry(gopro_wifi_rc_ctx_t *ctx);
void rc_arm_keepalive_timer(gopro_wifi_rc_ctx_t *ctx);
void rc_disarm_keepalive_timer(gopro_wifi_rc_ctx_t *ctx);
void rc_arm_wol_retry_timer(gopro_wifi_rc_ctx_t *ctx);
void rc_disarm_wol_retry_timer(gopro_wifi_rc_ctx_t *ctx);

/* ---- command.c ----------------------------------------------------------- */

void rc_shutter_task(void *arg);
void rc_handle_sync_time_all(void);
void rc_send_datetime(gopro_wifi_rc_ctx_t *ctx);

/*
 * Issue HTTP GET /gp/gpControl/command/system/sleep to the slot's camera.
 * Sent unconditionally for any RC-driven slot during system shutdown.
 * Returns ESP_OK on any 2xx response or transport failure (best-effort —
 * the camera is going away regardless); ESP_ERR_INVALID_STATE if the slot
 * has no last_ip.  See docs/design/shutdown.md §5.
 */
esp_err_t rc_send_sleep(gopro_wifi_rc_ctx_t *ctx);

/*
 * Issue a plain HTTP/1.0 GET to camera at ip:RC_HTTP_PORT.  Used by
 * rc_send_datetime, rc_send_sleep and the telemetry status poll —
 * identification went over UDP `cv` instead.
 *
 * timeout_ms applies independently to connect (via O_NONBLOCK + select),
 * send, and recv.  Returns HTTP status code (200 / 4xx / 5xx) or -1 on
 * transport failure.  resp_buf, if non-NULL and buf_len > 0, receives the
 * body (NUL-terminated, silently truncated on overflow).
 *
 * `quiet` demotes the per-stage transaction trace from INFO to DEBUG; pass
 * true from any periodic caller so the trace does not flood the log ring.
 */
int rc_http_get(uint32_t ip, const char *path, int timeout_ms,
                char *resp_buf, size_t buf_len, bool quiet);

/* ---- status.c ------------------------------------------------------------ */

void rc_handle_status_poll_all(void);

/*
 * Decode a 20-byte `st` response: bytes 13/14/15 → recording_status.
 * Called by the UDP RX task when an opcode-`st` datagram arrives from a
 * known slot; updates ctx->recording_status in place.
 */
void rc_parse_st_response(gopro_wifi_rc_ctx_t *ctx, const uint8_t *buf, int len);

/*
 * Decode a `cv` response into ctx->parsed_model_name and ctx->parsed_firmware,
 * then post RC_CMD_APPLY_CV so the work task applies the result.  Called by
 * the UDP RX task on receipt of an opcode-`cv` datagram from a known slot.
 */
void rc_parse_cv_response(gopro_wifi_rc_ctx_t *ctx, const uint8_t *buf, int len);

/* ---- http_status.c ------------------------------------------------------ */

/*
 * Periodic `GET /gp/gpControl/status` poll.  Runs on a task of its own — NOT
 * the work task, which also services the keepalive tick and must not block on
 * HTTP.  Polls one eligible camera per wake, round-robin.
 */
void rc_http_status_task(void *arg);

/* Return the slot's cached telemetry.  Non-blocking atomic reads only: called
 * from the camera_driver_t.get_telemetry vtable entry with the cam_core lock
 * held.  Leaves `cold` and `overheat_latched` as the caller initialised them. */
void rc_get_telemetry(gopro_wifi_rc_ctx_t *ctx, camera_telemetry_t *out);

/* Reset the telemetry cache to the all-unknown encoding.  Called at
 * ctx_create and on station disconnect. */
void rc_telemetry_reset(gopro_wifi_rc_ctx_t *ctx);

/* ---- udp.c --------------------------------------------------------------- */

esp_err_t rc_udp_init(void);
void      rc_send_keepalive(uint32_t ip);
void      rc_send_st(uint32_t ip);                       /* status request */
void      rc_send_sh(uint32_t ip, bool start);           /* shutter start/stop */
void      rc_send_cv(uint32_t ip);                       /* camera version probe */
void      rc_send_wol(uint32_t ip, const uint8_t mac[6]);
void      rc_udp_rx_task(void *arg);
