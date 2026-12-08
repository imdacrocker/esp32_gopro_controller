/*
 * gopro_usb_cmdmap.c — the per-model command→API-family table (see header).
 *
 * 1:1 mirror of docs/design/wired-connection-workflow.md §5.2. Only the Hero9
 * row is hardware-verified (apps/wired/HERO9_HTTP_SUPPORT.md); the Hero10+ rows
 * are the doc's best-guess starting points (marked '?' there) and must be
 * confirmed on hardware, then have any cell corrected to the one working path.
 */

#include <stddef.h>

#include "gopro_usb_cmdmap.h"

/* Add a row to make a model controllable; omit a model to leave it UNSUPPORTED.
 * Add an older camera = one new row; change a chosen path = one cell edit. */
static const gopro_usb_cmd_map_t k_cmd_map[] = {
    /* HERO9 Black — HW-verified. Modern control verbs work, but the modern USB
     * shutter is firmware-unreliable, so shutter uses the legacy gpControl
     * command (/gp/gpControl/command/shutter?p=1|0). Modern /gopro/camera/info
     * also 404s, so identity/info uses legacy gpControl too. */
    { CAMERA_MODEL_GOPRO_HERO9_BLACK, {
        [GP_CMD_TAKE_CONTROL] = GP_API_OG,
        [GP_CMD_SHUTTER]      = GP_API_GP,
        [GP_CMD_STATUS]       = GP_API_OG,
        [GP_CMD_KEEP_ALIVE]   = GP_API_OG,
        [GP_CMD_DATE_TIME]    = GP_API_OG,
        [GP_CMD_INFO]         = GP_API_GP,
    }},

    /* HERO10 Black — best-guess (all OpenGoPro); confirm on hardware. */
    { CAMERA_MODEL_GOPRO_HERO10_BLACK, {
        [GP_CMD_TAKE_CONTROL] = GP_API_OG,
        [GP_CMD_SHUTTER]      = GP_API_OG,
        [GP_CMD_STATUS]       = GP_API_OG,
        [GP_CMD_KEEP_ALIVE]   = GP_API_OG,
        [GP_CMD_DATE_TIME]    = GP_API_OG,
        [GP_CMD_INFO]         = GP_API_GP,
    }},

    /* HERO11 / HERO12 / HERO13: add rows once confirmed on hardware. */
};

static const gopro_usb_cmd_map_t *find_row(camera_model_t model)
{
    for (size_t i = 0; i < sizeof(k_cmd_map) / sizeof(k_cmd_map[0]); i++) {
        if (k_cmd_map[i].model == model) {
            return &k_cmd_map[i];
        }
    }
    return NULL;
}

gopro_api_family_t gopro_usb_cmd_family(camera_model_t model, gopro_usb_cmd_t cmd)
{
    if (cmd < 0 || cmd >= GP_CMD__COUNT) {
        return GP_API_NONE;
    }
    const gopro_usb_cmd_map_t *row = find_row(model);
    return row ? row->family[cmd] : GP_API_NONE;
}

bool gopro_usb_model_supported(camera_model_t model)
{
    return find_row(model) != NULL;
}
