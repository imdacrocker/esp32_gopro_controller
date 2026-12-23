/*
 * camera_manager_ble.h — BLE-typed extensions to the camera_manager API.
 *
 * Split out of camera_manager.h so the main camera_manager header does not
 * pull in NimBLE — a step in the multi-variant restructure (docs/multi-
 * variant-restructure-plan.md §4) toward a BLE-free shared `cam_core`
 * component.  Callers that need the BLE-typed entry points include this
 * header; everything else keeps including `camera_manager.h`.
 */
#pragma once

#include "camera_manager.h"
#include "host/ble_hs.h"   /* ble_addr_t */

/* ----- Callback for ble_core (§12.9) -----
 *
 * Pass as a function pointer when constructing ble_core_callbacks_t in
 * open_gopro_ble_init().  Signature must match ble_core_is_known_addr_cb_t.
 */
bool camera_manager_is_known_ble_addr(ble_addr_t addr);

/*
 * ble_core on_bond_failed callback.  Counts the failure and, per
 * CAMERA_REPAIR_NO_RESPONSE_THRESHOLD, flags the slot as needing re-pair
 * (persisted).  Ignored for peers without a slot or whose first pairing has
 * not completed — the pair_attempt flow owns those.  Never removes a slot.
 */
#include "ble_core.h"
void camera_manager_on_ble_bond_failed(ble_addr_t addr,
                                       ble_core_bond_fail_reason_t reason);

/*
 * Call when a BLE link to a paired camera encrypts.  Resets the consecutive
 * failure count and clears a re-pair flag if one was set.
 */
void camera_manager_on_ble_bond_ok(const uint8_t mac[6]);

/* ble_core should_reconnect callback: false for slots flagged needs_repair. */
bool camera_manager_should_reconnect_ble_addr(ble_addr_t addr);

/*
 * ble_core is_peer_linked callback: true while the slot for this address holds
 * a live BLE link (CONNECTED or READY).  Keeps the background reconnect scan
 * from redialling a camera it is already talking to — see
 * ble_core_is_peer_linked_cb_t for why that mattered.
 */
bool camera_manager_is_ble_addr_linked(ble_addr_t addr);
