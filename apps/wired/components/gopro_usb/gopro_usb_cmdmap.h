/*
 * gopro_usb_cmdmap.h — per-model command → HTTP API family map for the wired
 * (USB) GoPro driver.
 *
 * The wired driver reaches the camera over two different HTTP API generations
 * on the same USB-netif IP:
 *   - OpenGoPro (modern, /gopro/...,        :8080) -> opengopro_http_api builders
 *   - gpControl (legacy,  /gp/gpControl/..., :80)   -> gpcontrol_http_api builders
 *
 * Which generation drives which function differs per camera model (Hero9–11 are
 * a mix). This table is the single source that resolves
 *     (camera_model_t, command) -> api family
 * so the request code carries NO per-model branching. It is the 1:1 code mirror
 * of the matrix in docs/design/wired-connection-workflow.md §5.2 — keep the two
 * in lockstep.
 *
 * Policy (workflow §4, §5.2):
 *   - A model with NO row here is UNSUPPORTED: the driver still identifies it
 *     and names it to the user, but never takes control.
 *   - A command left GP_API_NONE in an otherwise-present row is a function that
 *     model cannot perform over USB.
 *   - There is NO runtime OG/GP fallback per command — each cell is the one
 *     chosen path. (Fallback exists only during identify, where the model is not
 *     yet known; see workflow §5.1.)
 *
 * Intentionally ESP-IDF-free (depends only on camera_types.h via cam_core) so
 * it is host-testable like gopro_model / the *_http_api components.
 */
#pragma once

#include <stdbool.h>

#include "camera_types.h"   /* camera_model_t */

/* Which HTTP API generation services a command on a given model. */
typedef enum {
    GP_API_NONE = 0,   /* command not available on this model            */
    GP_API_OG,         /* OpenGoPro   /gopro/...        on :8080          */
    GP_API_GP,         /* gpControl   /gp/gpControl/... on :80            */
} gopro_api_family_t;

/* The functions the wired driver routes per model. API-version probing is not
 * here: it is OpenGoPro-only and runs at identify, not per session command. */
typedef enum {
    GP_CMD_TAKE_CONTROL = 0,  /* claim the wired link (OG wired_usb?p=1)        */
    GP_CMD_SHUTTER,           /* record start & stop (same family)             */
    GP_CMD_STATUS,            /* recording-status read                         */
    GP_CMD_KEEP_ALIVE,        /* session keep-alive tick                       */
    GP_CMD_DATE_TIME,         /* set the camera clock                          */
    GP_CMD_INFO,              /* hardware info (post-identify; rarely re-read)  */
    GP_CMD__COUNT,
} gopro_usb_cmd_t;

/* One row per SUPPORTED model. Indexed by gopro_usb_cmd_t. */
typedef struct {
    camera_model_t     model;
    gopro_api_family_t family[GP_CMD__COUNT];
} gopro_usb_cmd_map_t;

/*
 * Resolve the API family for (model, cmd). Returns GP_API_NONE when the model
 * is unsupported (no row) or the command is unavailable on that model.
 */
gopro_api_family_t gopro_usb_cmd_family(camera_model_t model, gopro_usb_cmd_t cmd);

/*
 * True if the model has a row in the map — i.e. the controller can drive it.
 * False => UNSUPPORTED (workflow §4): identify + report, but no control.
 */
bool gopro_usb_model_supported(camera_model_t model);
