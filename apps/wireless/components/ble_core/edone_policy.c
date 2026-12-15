/*
 * edone_policy — see edone_policy.h for what this is and why.
 *
 * Pure logic: no NimBLE, no ESP-IDF, no logging.  Everything here is decided
 * from the struct and the peer address alone, which is what lets
 * tests/host/test_edone_policy.c cover the stuck path — four consecutive
 * refusals from one camera is not a state that can be staged on demand against
 * real hardware.
 */

#include <string.h>
#include "edone_policy.h"

/* Saturate rather than wrap: once a peer is far past the threshold the exact
 * count stops mattering, and wrapping to 0 would silently drop it back to the
 * short retry gap. */
#define EDONE_STREAK_MAX 250u

static bool same_peer(const edone_policy_t *p,
                       const uint8_t addr[EDONE_ADDR_LEN],
                       uint8_t addr_type)
{
    return p->tracking &&
           p->addr_type == addr_type &&
           memcmp(p->addr, addr, EDONE_ADDR_LEN) == 0;
}

void edone_policy_reset(edone_policy_t *p)
{
    if (!p) return;
    memset(p, 0, sizeof(*p));
}

edone_decision_t edone_policy_on_refusal(edone_policy_t *p,
                                          const uint8_t addr[EDONE_ADDR_LEN],
                                          uint8_t addr_type)
{
    edone_decision_t d = { 0 };

    if (!p || !addr) {
        d.streak          = 1;
        d.rescan_delay_ms = EDONE_RESCAN_DELAY_MS;
        return d;
    }

    if (same_peer(p, addr, addr_type)) {
        if (p->streak < EDONE_STREAK_MAX) {
            p->streak++;
        }
    } else {
        memcpy(p->addr, addr, EDONE_ADDR_LEN);
        p->addr_type = addr_type;
        p->tracking  = true;
        p->streak    = 1;
    }

    d.streak = p->streak;

    if (p->streak > EDONE_STUCK_THRESHOLD) {
        d.rescan_delay_ms = EDONE_STUCK_RESCAN_DELAY_MS;
        /* Exactly once, on the attempt that crosses the threshold.  Repeating
         * it every attempt would refill the ring this same investigation just
         * cleared out. */
        d.announce_stuck  = (p->streak == EDONE_STUCK_THRESHOLD + 1u);
    } else {
        d.rescan_delay_ms = EDONE_RESCAN_DELAY_MS;
        d.announce_stuck  = false;
    }

    return d;
}

void edone_policy_on_connected(edone_policy_t *p,
                                const uint8_t addr[EDONE_ADDR_LEN],
                                uint8_t addr_type)
{
    if (!p || !addr) return;
    if (same_peer(p, addr, addr_type)) {
        edone_policy_reset(p);
    }
}
