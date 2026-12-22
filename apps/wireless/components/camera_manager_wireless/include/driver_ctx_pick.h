/*
 * driver_ctx_pick.h — Which driver context belongs to which camera.
 *
 * A camera driver keeps a fixed table of contexts and gives cam_core a pointer
 * to one of them.  That pointer is kept for as long as the camera is
 * registered, but the camera's slot number is not: removing or reordering
 * cameras renumbers slots.  So the table is keyed by the camera's MAC, and a
 * slot number must never be used as an index into it.
 *
 * Free of ESP-IDF includes so it can be tested on the host
 * (tests/host/test_driver_ctx_pick.c).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t mac[6];   /* camera this context was last given to; zero if none */
    bool    in_use;   /* that camera is still registered, or still connected */
} driver_ctx_owner_t;

/*
 * Index of the context for camera `mac`: the one it already has, otherwise the
 * first that is not in use.  Returns -1 if other cameras are using them all.
 */
int driver_ctx_pick(const driver_ctx_owner_t *owners, int count,
                    const uint8_t mac[6]);
