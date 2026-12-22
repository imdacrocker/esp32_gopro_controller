/*
 * driver_ctx_pick.c — see driver_ctx_pick.h.
 */
#include "driver_ctx_pick.h"

#include <string.h>

int driver_ctx_pick(const driver_ctx_owner_t *owners, int count,
                    const uint8_t mac[6])
{
    for (int i = 0; i < count; i++) {
        if (memcmp(owners[i].mac, mac, 6) == 0) return i;
    }
    for (int i = 0; i < count; i++) {
        if (!owners[i].in_use) return i;
    }
    return -1;
}
