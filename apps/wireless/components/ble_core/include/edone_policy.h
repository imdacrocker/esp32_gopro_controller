#pragma once

/*
 * edone_policy — retry policy for ble_gap_connect() returning BLE_HS_EDONE.
 *
 * Pure logic, no NimBLE and no ESP-IDF, so the bounding behaviour can be
 * host-tested (tests/host/test_edone_policy.c).  ble_scan.c owns the parts that
 * need the stack: resolving the stale connection, terminating it, logging, and
 * arming the rescan callout.
 *
 * Why there is a policy at all: ble_gap_connect() returns BLE_HS_EDONE when
 * NimBLE's own ble_hs_conn_find_by_addr() still has a host connection object
 * for the peer.  ble_scan.c clears that object, which is the actual fix — but
 * if clearing it ever stops working, the old behaviour was a 3 s retry that
 * ran forever.  Measured on a bench board with a Hero10 in that state: 173
 * refusals in 639 s, surviving a reboot, 74% of the 64 KB diagnostic ring spent
 * on one camera, and a scan-cancel/connect cycle every 3 s on a radio shared
 * with the WiFi SoftAP and the other cameras.
 *
 * So: keep retrying (the peer is advertising, it may well come back), but once
 * a peer has been refused repeatedly, widen the gap and say so once.
 */

#include <stdbool.h>
#include <stdint.h>

/* Consecutive refusals for one peer before the retry gap widens. */
#define EDONE_STUCK_THRESHOLD        3u

/* Normal gap: short, because the common case is the teardown race this was
 * originally written for, which clears in a second or two. */
#define EDONE_RESCAN_DELAY_MS        3000u

/* Gap once a peer is declared stuck.  Ten times cheaper on the radio and in the
 * log, still frequent enough to pick the camera up within half a minute of it
 * becoming reachable. */
#define EDONE_STUCK_RESCAN_DELAY_MS  30000u

#define EDONE_ADDR_LEN 6

typedef struct {
    uint8_t addr[EDONE_ADDR_LEN];
    uint8_t addr_type;
    bool    tracking;   /* false until the first refusal is recorded */
    uint8_t streak;     /* consecutive refusals for addr; saturates */
} edone_policy_t;

typedef struct {
    uint8_t  streak;            /* which attempt this is, 1-based */
    uint32_t rescan_delay_ms;   /* how long to wait before scanning again */
    bool     announce_stuck;    /* true exactly once, on crossing the threshold */
} edone_decision_t;

/* Forget everything.  Not required before first use — a zeroed struct is a
 * valid empty policy — but makes re-initialisation explicit. */
void edone_policy_reset(edone_policy_t *p);

/*
 * Record one BLE_HS_EDONE refusal for this peer and decide how long to wait.
 *
 * A refusal for a different peer than the one being tracked restarts the count:
 * the policy follows one peer at a time, which is enough because the condition
 * is per-peer and only one connect attempt is ever in flight.
 */
edone_decision_t edone_policy_on_refusal(edone_policy_t *p,
                                          const uint8_t addr[EDONE_ADDR_LEN],
                                          uint8_t addr_type);

/*
 * Note that a link to this peer established.  Clears the streak if this is the
 * tracked peer, so that refusals which were resolved long ago cannot accumulate
 * across unrelated incidents into the stuck threshold.
 */
void edone_policy_on_connected(edone_policy_t *p,
                                const uint8_t addr[EDONE_ADDR_LEN],
                                uint8_t addr_type);
