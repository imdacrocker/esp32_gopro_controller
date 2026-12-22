/*
 * control.c — TLV / protobuf control commands and BLE keepalive.
 *
 *   - SetDateTime (0x0D, TLV)
 *   - SetCameraControlStatus(EXTERNAL) (Feature 0xF1, Action 0x69, protobuf)
 *   - SetShutter (0x01, TLV)
 *   - Keepalive (cmd 0x5B with value 0x42 to settings_write GP-0074, every 3 s)
 *
 * Spec: https://gopro.github.io/OpenGoPro/ble/features/control.html
 */

#include <string.h>
#include <sys/time.h>
#include <time.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "open_gopro_ble_internal.h"
#include "cam_core.h"
#include "camera_manager.h"
#include "can_manager.h"
#include "gopro_model.h"
#include "sdkconfig.h"

static const char *TAG = "gopro_ble/ctrl";

/* ---- SetDateTime (§15.5) ------------------------------------------------- */

void gopro_control_set_datetime(gopro_ble_ctx_t *ctx)
{
    if (ctx->conn_handle == GOPRO_CONN_NONE || ctx->gatt.cmd_write == 0) {
        ESP_LOGI(TAG, "slot %d: SetDateTime (BLE) skipped — not connected or no cmd_write",
                 ctx->slot);
        return;
    }

    /* Only push time to the camera when UTC has been live-synced this session
     * (CAN GPS frame or web-UI manual set).  An NVS-restored value at boot
     * is "close" but not authoritative — we'd rather let the camera keep its
     * own clock than push a stale value. */
    if (!can_manager_utc_is_session_synced()) {
        ESP_LOGI(TAG, "slot %d: SetDateTime (BLE) deferred — UTC not session-synced",
                 ctx->slot);
        return;
    }

    int8_t tz = can_manager_get_tz_offset();
    struct timeval tv;
    gettimeofday(&tv, NULL);
    tv.tv_sec += (time_t)tz * 3600;
    struct tm t;
    gmtime_r(&tv.tv_sec, &t);

    int year = t.tm_year + 1900;

    uint8_t pkt[1 + GOPRO_SET_DATETIME_PAYLOAD_LEN] = {
        GOPRO_SET_DATETIME_PAYLOAD_LEN,   /* GPBS header: general, len=9 */
        GOPRO_CMD_SET_DATE_TIME,          /* command ID */
        GOPRO_DT_PARAM_LEN,               /* param length = 7 */
        (uint8_t)(year >> 8),             /* year high byte */
        (uint8_t)(year & 0xFF),           /* year low byte */
        (uint8_t)(t.tm_mon + 1),          /* month 1-12 */
        (uint8_t)(t.tm_mday),             /* day 1-31 */
        (uint8_t)(t.tm_hour),             /* hour 0-23 */
        (uint8_t)(t.tm_min),              /* minute 0-59 */
        (uint8_t)(t.tm_sec),              /* second 0-59 */
    };

    ESP_LOGI(TAG, "slot %d: SetDateTime (BLE) sending %04d-%02d-%02d %02d:%02d:%02d (tz=UTC%+d)",
             ctx->slot, year, t.tm_mon + 1, t.tm_mday,
             t.tm_hour, t.tm_min, t.tm_sec, (int)tz);

    ble_core_gatt_write(ctx->conn_handle, ctx->gatt.cmd_write,
                        pkt, sizeof(pkt));
}

/* ---- SetCameraControlStatus(EXTERNAL) ------------------------------------ */

/*
 * Packet layout (5 bytes total):
 *   [0] 0x04             GPBS header (general, len=4)
 *   [1] 0xF1             Feature ID (COMMAND)
 *   [2] 0x69             Action ID  (RequestSetCameraControlStatus)
 *   [3] 0x08             Protobuf field 1 tag (varint)
 *   [4] 0x02             EnumCameraControlStatus.EXTERNAL
 *
 * Response (Feature 0xF1, Action 0xE9, ResponseGeneric) arrives on
 * cmd_resp_notify and is dispatched by query.c.
 */
static const uint8_t k_set_cam_ctrl_pkt[5] = {
    0x04u,
    GOPRO_PROTO_FEATURE_COMMAND,
    GOPRO_CMD_ACTION_SET_CAM_CTRL,
    GOPRO_CAM_CTRL_PB_STATUS_TAG,
    GOPRO_CAM_CTRL_EXTERNAL,
};

int gopro_control_send_set_cam_ctrl(gopro_ble_ctx_t *ctx)
{
    if (ctx->conn_handle == GOPRO_CONN_NONE || ctx->gatt.cmd_write == 0) {
        ESP_LOGW(TAG, "slot %d: SetCameraControlStatus skipped — not connected",
                 ctx->slot);
        return -1;
    }
    ESP_LOGI(TAG, "slot %d: → SetCameraControlStatus(EXTERNAL)", ctx->slot);
    return ble_core_gatt_write(ctx->conn_handle, ctx->gatt.cmd_write,
                                k_set_cam_ctrl_pkt, sizeof(k_set_cam_ctrl_pkt));
}

/* ---- RequestPairingFinish (Network Management) -------------------------- */

/*
 * Packet layout (variable length, fits in a single GPBS general header):
 *   [0]   GPBS header (general, len = N)
 *   [1]   Feature ID 0x03 (NETWORK_MANAGEMENT)
 *   [2]   Action ID  0x01 (RequestPairingFinish)
 *   [3]   PB tag 0x08 (field 1 varint)
 *   [4]   EnumPairingFinishState.SUCCESS = 0x01
 *   [5]   PB tag 0x12 (field 2 length-delimited)
 *   [6]   phoneName length L
 *   [7..] phoneName bytes
 *
 * Spec requires phoneName non-empty but states the value has no effect.
 * phoneName comes from CONFIG_DEVICE_IDENTITY_NAME so it stays in sync with
 * the NimBLE GAP device name and the legacy wireless/pair/complete deviceName.
 */

int gopro_control_send_pairing_finish(gopro_ble_ctx_t *ctx)
{
    if (ctx->conn_handle == GOPRO_CONN_NONE) {
        ESP_LOGW(TAG, "slot %d: PairingFinish skipped — not connected", ctx->slot);
        return -1;
    }
    if (ctx->gatt.nw_mgmt_write == 0) {
        ESP_LOGI(TAG, "slot %d: PairingFinish skipped — camera has no GP-0091 (older model)",
                 ctx->slot);
        return -1;
    }

    const char *name      = CONFIG_DEVICE_IDENTITY_NAME;
    uint8_t     name_len  = (uint8_t)strlen(name);
    uint8_t     payload   = (uint8_t)(2u    /* feature + action */
                                    + 2u    /* tag + value (result) */
                                    + 2u    /* tag + len (phoneName) */
                                    + name_len);
    if (payload > GPBS_HDR_GENERAL_MAX) {
        ESP_LOGW(TAG, "slot %d: PairingFinish payload too long (%u)", ctx->slot, payload);
        return -1;
    }

    uint8_t pkt[1 + GPBS_HDR_GENERAL_MAX];
    uint8_t i = 0;
    pkt[i++] = payload;
    pkt[i++] = GOPRO_PROTO_FEATURE_NW_MGMT;
    pkt[i++] = GOPRO_NW_MGMT_ACTION_PAIRING_FINISH;
    pkt[i++] = GOPRO_PAIRING_FINISH_PB_RESULT_TAG;
    pkt[i++] = GOPRO_PAIRING_FINISH_STATE_SUCCESS;
    pkt[i++] = GOPRO_PAIRING_FINISH_PB_NAME_TAG;
    pkt[i++] = name_len;
    memcpy(&pkt[i], name, name_len);
    i = (uint8_t)(i + name_len);

    ESP_LOGI(TAG, "slot %d: -> RequestPairingFinish(SUCCESS, \"%s\")", ctx->slot, name);
    return ble_core_gatt_write(ctx->conn_handle, ctx->gatt.nw_mgmt_write, pkt, i);
}

/* ---- SetThirdPartyClient (legacy app-pairing handshake) ----------------- */

int gopro_control_send_third_party_client(gopro_ble_ctx_t *ctx)
{
    if (ctx->conn_handle == GOPRO_CONN_NONE || ctx->gatt.cmd_write == 0) {
        ESP_LOGW(TAG, "slot %d: SetThirdPartyClient skipped — not connected", ctx->slot);
        return -1;
    }

    /* TLV: [GPBS hdr=1, cmd=0x50] — no parameters */
    uint8_t pkt[2] = {
        0x01u,
        GOPRO_CMD_SET_THIRD_PARTY_CLIENT,
    };

    ESP_LOGI(TAG, "slot %d: -> SetThirdPartyClient", ctx->slot);
    return ble_core_gatt_write(ctx->conn_handle, ctx->gatt.cmd_write,
                                pkt, sizeof(pkt));
}

/* ---- SetMode (legacy mode selection) ------------------------------------ */

int gopro_control_send_set_mode_video(gopro_ble_ctx_t *ctx)
{
    if (ctx->conn_handle == GOPRO_CONN_NONE || ctx->gatt.cmd_write == 0) {
        ESP_LOGW(TAG, "slot %d: SetMode skipped — not connected", ctx->slot);
        return -1;
    }

    /* TLV: [GPBS hdr=3, cmd=0x02, param_len=1, value=0x00 (Video)] */
    uint8_t pkt[4] = {
        0x03u,
        GOPRO_CMD_SET_MODE,
        0x01u,
        GOPRO_MODE_VIDEO,
    };

    ESP_LOGI(TAG, "slot %d: -> SetMode(Video)", ctx->slot);
    return ble_core_gatt_write(ctx->conn_handle, ctx->gatt.cmd_write,
                                pkt, sizeof(pkt));
}

/* ---- Wireless Band setting (force camera AP to 2.4 / 5 GHz) ------------- */

int gopro_control_send_set_wifi_band(gopro_ble_ctx_t *ctx, uint8_t band)
{
    if (ctx->conn_handle == GOPRO_CONN_NONE || ctx->gatt.settings_write == 0) {
        ESP_LOGW(TAG, "slot %d: SetWifiBand skipped — not connected", ctx->slot);
        return -1;
    }

    /* TLV: [GPBS hdr=3, setting_id=0xB2, param_len=1, value=0|1]
     * Same wire format as keepalive — settings IDs share the cmd byte slot. */
    uint8_t pkt[4] = {
        0x03u,
        GOPRO_SETTING_WIRELESS_BAND,
        0x01u,
        band,
    };

    ESP_LOGI(TAG, "slot %d: -> SetWifiBand(%s)",
             ctx->slot,
             band == GOPRO_WIFI_BAND_2_4GHZ ? "2.4 GHz" :
             band == GOPRO_WIFI_BAND_5GHZ   ? "5 GHz"   : "?");
    return ble_core_gatt_write(ctx->conn_handle, ctx->gatt.settings_write,
                                pkt, sizeof(pkt));
}

/* ---- SetWifi (camera AP on/off) ----------------------------------------- */

int gopro_control_send_set_wifi(gopro_ble_ctx_t *ctx, bool on)
{
    if (ctx->conn_handle == GOPRO_CONN_NONE || ctx->gatt.cmd_write == 0) {
        ESP_LOGW(TAG, "slot %d: SetWifi skipped — not connected", ctx->slot);
        return -1;
    }

    /* TLV: [GPBS hdr=3, cmd=0x17, param_len=1, value=0|1] */
    uint8_t pkt[4] = {
        0x03u,
        GOPRO_CMD_SET_WIFI,
        0x01u,
        on ? GOPRO_WIFI_ON : GOPRO_WIFI_OFF,
    };

    ESP_LOGI(TAG, "slot %d: -> SetWifi(%s)", ctx->slot, on ? "ON" : "OFF");
    return ble_core_gatt_write(ctx->conn_handle, ctx->gatt.cmd_write,
                                pkt, sizeof(pkt));
}

/* ---- SetShutter (start/stop recording) ----------------------------------- */

/*
 * SetShutter write completion.  Runs on the NimBLE host task.
 *
 * This is the one command whose delivery we must not assume: the device's job
 * is to start recording the moment RaceCapture says it is logging, and a
 * silently dropped shutter used to leave the firmware believing the camera had
 * obeyed (see drv_start_recording in driver.c).  On success, latch the state we
 * commanded so the mismatch poll sees it.  On failure, say so loudly and clear
 * cam_core's grace window so the next 2 s poll retries immediately instead of
 * waiting the full 10 s.
 *
 * arg packs the context index and the commanded state.  Not the slot number:
 * removing a camera while the write is in flight renumbers the slots.
 */
#define SHUTTER_ARG(ctx, on)    ((void *)(intptr_t)((gopro_ctx_index(ctx) << 1) | ((on) ? 1 : 0)))
#define SHUTTER_ARG_CTX(a)      gopro_ctx_by_index((int)((intptr_t)(a) >> 1))
#define SHUTTER_ARG_ON(a)       (((intptr_t)(a) & 1) != 0)

static void on_shutter_write_done(void *arg, int att_status)
{
    gopro_ble_ctx_t *ctx = SHUTTER_ARG_CTX(arg);
    bool on = SHUTTER_ARG_ON(arg);
    if (!ctx) {
        return;
    }

    if (att_status == 0) {
        ESP_LOGI(TAG, "slot %d: SetShutter(%s) acked", ctx->slot, on ? "ON" : "OFF");
        ctx->cached_status = on ? CAMERA_RECORDING_ACTIVE
                                : CAMERA_RECORDING_IDLE;
        gopro_keepalive_note_write(ctx);
        return;
    }

    ESP_LOGW(TAG, "slot %d: SetShutter(%s) FAILED status=0x%04x — "
                  "camera did not receive it",
             ctx->slot, on ? "ON" : "OFF", att_status);
    /* Leave cached_status alone: the camera's real state is whatever it was,
     * and the next status poll will report it.  Clearing the grace makes the
     * reconciler act on that in ~2 s.  Looked up by MAC so that a camera
     * removed in the meantime (-1, ignored) does not clear another's. */
    cam_core_clear_grace(camera_manager_find_by_mac(ctx->mac));
}

int gopro_control_send_shutter(gopro_ble_ctx_t *ctx, bool on)
{
    if (ctx->conn_handle == GOPRO_CONN_NONE || ctx->gatt.cmd_write == 0) {
        ESP_LOGW(TAG, "slot %d: SetShutter skipped — not connected", ctx->slot);
        return -1;
    }

    /* TLV: [GPBS hdr=3, cmd=0x01, param_len=0x01, value=0|1] */
    uint8_t pkt[4] = {
        0x03u,                       /* GPBS header: general, len=3 */
        GOPRO_CMD_SET_SHUTTER,
        0x01u,                       /* param length = 1 */
        on ? 0x01u : 0x00u,
    };

    ESP_LOGI(TAG, "slot %d: → SetShutter(%s)", ctx->slot, on ? "ON" : "OFF");
    /* COMMAND priority: jumps any queued keepalive / status poll, and discards
     * them.  On an idle bearer — the normal case — this goes out immediately. */
    return ble_core_gatt_write_ex(ctx->conn_handle, ctx->gatt.cmd_write,
                                   pkt, sizeof(pkt),
                                   BLE_CORE_GATT_PRIO_COMMAND,
                                   on_shutter_write_done,
                                   SHUTTER_ARG(ctx, on));
}

/* ---- Sleep (camera power off) ------------------------------------------- */

int gopro_control_send_sleep(gopro_ble_ctx_t *ctx)
{
    if (ctx->conn_handle == GOPRO_CONN_NONE || ctx->gatt.cmd_write == 0) {
        ESP_LOGW(TAG, "slot %d: Sleep skipped — not connected", ctx->slot);
        return -1;
    }

    /* TLV: [GPBS hdr=1, cmd=0x05] — no parameters. */
    uint8_t pkt[2] = {
        0x01u,
        GOPRO_CMD_SLEEP,
    };

    ESP_LOGI(TAG, "slot %d: → Sleep", ctx->slot);
    return ble_core_gatt_write(ctx->conn_handle, ctx->gatt.cmd_write,
                                pkt, sizeof(pkt));
}

/* ---- BLE keepalive (§15.1) ----------------------------------------------- */

void gopro_keepalive_note_write(gopro_ble_ctx_t *ctx)
{
    if (ctx) {
        ctx->last_write_us = esp_timer_get_time();
    }
}

void gopro_keepalive_note_ack(gopro_ble_ctx_t *ctx, uint8_t status)
{
    if (!ctx) return;
    if (status == 0) {
        ctx->ka_acked++;
        /* Deliberately NOT gopro_keepalive_note_write(): a keepalive's own ack
         * must not make the next keepalive look redundant, or the cadence
         * decays to every other period.  Only other traffic counts. */
    } else {
        ESP_LOGW(TAG, "slot %d: keepalive rejected by camera (status=0x%02x)",
                 ctx->slot, status);
    }
}

/*
 * Emit one link-health line per GOPRO_KEEPALIVE_SUMMARY_PERIOD fires.
 *
 * The per-ack DEBUG lines this replaces were, with two cameras, 98% of the
 * 64 KB diagnostic ring — it saturated in under nine minutes, so a log
 * downloaded after a field glitch contained nothing but keepalive chatter.
 * One summary a minute per camera keeps the same information (are acks coming
 * back?) at ~1/40th the volume.
 */
static void keepalive_summary(gopro_ble_ctx_t *ctx)
{
    uint16_t sent  = ctx->ka_sent;
    uint16_t acked = ctx->ka_acked;

    ctx->ka_sent  = 0;
    ctx->ka_acked = 0;

    if (sent == 0) {
        return;
    }
    if (acked >= sent) {
        ESP_LOGI(TAG, "slot %d: link ok — keepalive %u/%u acked",
                 ctx->slot, acked, sent);
    } else {
        ESP_LOGW(TAG, "slot %d: link degraded — keepalive %u/%u acked",
                 ctx->slot, acked, sent);
    }
}

static void on_keepalive_timer(void *arg)
{
    gopro_ble_ctx_t *ctx = (gopro_ble_ctx_t *)arg;

    if (ctx->conn_handle == GOPRO_CONN_NONE || ctx->gatt.settings_write == 0) {
        return;
    }

    if (++ctx->ka_summary_tick >= GOPRO_KEEPALIVE_SUMMARY_PERIOD) {
        ctx->ka_summary_tick = 0;
        keepalive_summary(ctx);
    }

    /*
     * Any write resets the camera's inactivity timer, so a keepalive is only
     * needed on an otherwise idle link.  Skipping the redundant ones keeps the
     * ATT bearer free for commands instead of competing with them.
     */
    int64_t idle_us = esp_timer_get_time() - ctx->last_write_us;
    if (ctx->last_write_us != 0 &&
        idle_us < (int64_t)GOPRO_KEEPALIVE_PERIOD_MS * 1000) {
        return;
    }

    ctx->ka_sent++;
    ble_core_gatt_write_ex(ctx->conn_handle, ctx->gatt.settings_write,
                           k_gopro_keepalive_pkt, sizeof(k_gopro_keepalive_pkt),
                           BLE_CORE_GATT_PRIO_PERIODIC, NULL, NULL);
}

void gopro_keepalive_start(gopro_ble_ctx_t *ctx)
{
    /*
     * Setting 0x5B is an OpenGoPro-era pseudo-setting.  Pre-spec cameras do
     * not implement it and answer every write with status 0x01, so on a Hero7
     * this timer produced nothing but one rejection every 3 s:
     *
     *   W slot 1: keepalive rejected by camera (status=0x01)
     *   W slot 1: link degraded — keepalive 0/18 acked
     *
     * 20 useless WARN lines a minute per legacy camera, plus an ATT write
     * competing with shutter commands for the bearer, in exchange for nothing.
     * Don't send it.  The 5 s GetStatusValue poll that complete_connection_
     * sequence starts for every model answers fine on these cameras, so the
     * link still sees regular accepted traffic and the camera's inactivity
     * timer still gets reset. */
    camera_model_t model = camera_manager_get_model(ctx->slot);
    if (gopro_model_uses_legacy_ble(model)) {
        ESP_LOGI(TAG, "slot %d: keepalive not supported on this model — "
                      "relying on the status poll to keep the link warm",
                 ctx->slot);
        return;
    }

    if (ctx->keepalive_timer) {
        return;  /* already running */
    }

    ctx->ka_sent         = 0;
    ctx->ka_acked        = 0;
    ctx->ka_summary_tick = 0;
    ctx->last_write_us   = 0;   /* 0 = "no write yet", never skip the first */

    esp_timer_create_args_t args = {
        .callback        = on_keepalive_timer,
        .arg             = ctx,
        .dispatch_method = ESP_TIMER_TASK,
        .name            = "gopro_ka",
    };
    ESP_ERROR_CHECK(esp_timer_create(&args, &ctx->keepalive_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(ctx->keepalive_timer,
                                              GOPRO_KEEPALIVE_PERIOD_MS * 1000ULL));
    ESP_LOGD(TAG, "slot %d: keepalive started", ctx->slot);
}

void gopro_keepalive_stop(gopro_ble_ctx_t *ctx)
{
    if (!ctx->keepalive_timer) {
        return;
    }
    esp_timer_stop(ctx->keepalive_timer);
    esp_timer_delete(ctx->keepalive_timer);
    ctx->keepalive_timer = NULL;
    ESP_LOGD(TAG, "slot %d: keepalive stopped", ctx->slot);
}
