'use strict';

/* ---- State --------------------------------------------------------------- */

let autoControlEnabled   = true;
let shutterLocked        = {};      // slot -> { expectedStatus, timer }
let scanning             = false;
let cameraStatusLoaded   = false;
let pollTimer            = null;    // 1s BLE scan poll
let countdownTimer       = null;    // 1s scan countdown display
let scanSecondsLeft      = 0;
let modalPairedRefreshTimer = null;
let cameraStatusTimer    = null;    // 3s camera status poll (paused during BLE scan)
let topSectionTimer      = null;    // 2s top-section poll (paused during BLE scan)
let clockTickTimer       = null;    // 1s local clock display tick

/* Clock state: server epoch fetched at perf time. renderClock extrapolates
 * locally each second so the seconds tick smoothly without polling /api/utc
 * faster than the top-section rate. */
let clockServerEpochMs   = 0;
let clockFetchedAt       = 0;
let clockValid           = false;
let clockSessionSynced   = false;

/* Connection tracker: every apiFetch contributes a heartbeat. After
 * DISCONNECT_THRESHOLD consecutive failures we enter the disconnected
 * state, freeze the UI under an overlay, and probe /api/version for a
 * clean recovery → location.reload(). */
const DISCONNECT_THRESHOLD = 3;
let consecutiveFailures  = 0;
let disconnected         = false;
let reloading            = false;
let reconnectProbeTimer  = null;

/* ---- Helpers ------------------------------------------------------------- */

function setStatus(msg) {
    document.getElementById('status').textContent = msg;
}

async function apiFetch(method, path, body) {
    const opts = { method, headers: {} };
    if (body !== undefined) {
        opts.headers['Content-Type'] = 'application/json';
        opts.body = JSON.stringify(body);
    }
    try {
        const r = await fetch(path, opts);
        if (!r.ok) throw new Error(`${method} ${path} → ${r.status}`);
        const text = await r.text();
        consecutiveFailures = 0;
        return text ? JSON.parse(text) : {};
    } catch (err) {
        consecutiveFailures++;
        if (!disconnected && consecutiveFailures >= DISCONNECT_THRESHOLD) {
            enterDisconnected();
        }
        throw err;
    }
}

/* ---- Disconnect handling ------------------------------------------------- */

function enterDisconnected() {
    if (disconnected) return;
    disconnected = true;

    // Halt every UI timer so no further requests fire and no stale renders
    // happen while the overlay is up. The reconnect probe (below) uses raw
    // fetch and is the only thing talking to the device until we reload.
    clearInterval(topSectionTimer);       topSectionTimer       = null;
    clearInterval(cameraStatusTimer);     cameraStatusTimer     = null;
    clearInterval(modalPairedRefreshTimer); modalPairedRefreshTimer = null;
    clearInterval(pollTimer);             pollTimer             = null;
    clearInterval(countdownTimer);        countdownTimer        = null;
    clearInterval(pairStatusTimer);       pairStatusTimer       = null;
    clearTimeout(pairDismissTimer);       pairDismissTimer      = null;
    clearInterval(clockTickTimer);        clockTickTimer        = null;

    // Hide every visible modal/sheet. We're about to reload on recovery
    // anyway, so no teardown — just remove the visibility classes/attrs.
    document.querySelectorAll('.modal-overlay.open').forEach(el => el.classList.remove('open'));
    const pairOverlay = document.getElementById('pair-overlay');
    if (pairOverlay) pairOverlay.hidden = true;

    const overlay = document.getElementById('disconnect-overlay');
    if (overlay) overlay.hidden = false;

    reconnectProbeTimer = setInterval(reconnectProbe, 1000);
}

async function reconnectProbe() {
    if (reloading) return;
    try {
        const ctrl = new AbortController();
        const t    = setTimeout(() => ctrl.abort(), 1500);
        const r    = await fetch('/api/version', { signal: ctrl.signal });
        clearTimeout(t);
        if (r.ok) {
            reloading = true;
            clearInterval(reconnectProbeTimer);
            reconnectProbeTimer = null;
            location.reload();
        }
    } catch (_) { /* still down; keep probing */ }
}

/* ---- Escape-key modal dismiss -------------------------------------------- *
 *
 * The dismissible modals each own a Done/Back/Cancel button that already
 * encapsulates their close behaviour (including reopening the parent modal
 * for sub-modals like CAN-BUS → Settings).  Esc just dispatches a click to
 * the appropriate button on whichever modal is currently open.
 *
 * Click-outside-to-dismiss was removed — operators on a touchscreen often
 * tap outside by accident.  Done/Back/Cancel + Esc are the only ways to
 * close a modal now.  The disconnect, shutdown, and pair overlays are
 * intentionally excluded — none are user-dismissible.
 *
 * Ordering matters: sub-modals come first so an Esc tap closes only the
 * top-of-stack child (e.g. close CAN-BUS without also closing Settings —
 * not currently possible in this codebase since openers explicitly close
 * the parent, but cheap defence against a future change). */
const ESC_DISMISS_TARGETS = [
    /* Add-Camera's Back slides instructions → list when visible — handle
     * that before falling through to Cancel. */
    { overlayId: 'add-camera-overlay', buttonId: 'add-camera-back',   onlyIfVisible: true },
    { overlayId: 'add-camera-overlay', buttonId: 'add-camera-cancel' },
    { overlayId: 'can-bus-overlay',    buttonId: 'can-bus-done' },
    { overlayId: 'updates-overlay',    buttonId: 'updates-done' },
    { overlayId: 'advanced-overlay',   buttonId: 'advanced-done' },
    { overlayId: 'power-overlay',      buttonId: 'power-done' },
    { overlayId: 'modal-overlay',      buttonId: 'modal-done' },
    { overlayId: 'settings-overlay',   buttonId: 'settings-done' },
];

document.addEventListener('keydown', e => {
    if (e.key !== 'Escape') return;
    for (const { overlayId, buttonId, onlyIfVisible } of ESC_DISMISS_TARGETS) {
        const overlay = document.getElementById(overlayId);
        if (!overlay || !overlay.classList.contains('open')) continue;
        const btn = document.getElementById(buttonId);
        if (!btn) continue;
        if (onlyIfVisible && btn.hidden) continue;
        btn.click();
        e.preventDefault();
        return;
    }
});

/* ---- Timezone dropdown --------------------------------------------------- */

function formatTzLabel(h) {
    if (h === 0) return 'UTC';
    return h > 0 ? `UTC+${h}` : `UTC${h}`;
}

function updateSystemTimeLabel(h) {
    const el = document.getElementById('system-time-label');
    if (el) el.textContent = `System Time (${formatTzLabel(h)})`;
}

function buildTimezoneDropdown() {
    const sel = document.getElementById('tz-select');
    for (let h = -12; h <= 14; h++) {
        const opt = document.createElement('option');
        opt.value = h;
        opt.textContent = formatTzLabel(h);
        sel.appendChild(opt);
    }
    sel.addEventListener('change', () => {
        const h = parseInt(sel.value);
        apiFetch('POST', '/api/settings/timezone', { tz_offset_hours: h })
            .then(() => updateSystemTimeLabel(h))
            .catch(() => {});
    });
}

/* ---- CAN settings (bitrate + per-channel IDs) ---------------------------- *
 *
 * One combined model behind /api/settings/can — see
 * docs/design/can-id-configuration.md.  Each field posts on change/blur
 * independently, but a live collision check across every channel runs
 * before any channel post fires.  Apply-on-reboot, so we surface a hint
 * whenever any field differs from what the modal was opened with.
 *
 * One channel (cam_telemetry_base) is a BASE id owning a consecutive block,
 * so both the range check and the collision check compare id RANGES rather
 * than single ids — see camera-telemetry.md §6.4.
 */

const CAN_CHANNEL_KEYS = ['logging_cmd', 'gps_utc', 'shutdown_req',
                          'cam_telemetry_base'];

/* How many consecutive ids each channel claims, keyed as above.  Filled from
 * the server's reported `span` on every render — deliberately NOT hardcoded,
 * because the telemetry block's width is CAMERA_MAX_SLOTS and that lives in
 * the firmware.  Defaults to 1 for any channel the server didn't report a
 * span for, which is also what an older firmware looks like. */
let canChannelSpans = {};

function spanOf(key) {
    const n = canChannelSpans[key];
    return (Number.isInteger(n) && n >= 1) ? n : 1;
}

/* Inclusive id range a channel occupies: [id, id + span - 1]. */
function rangeOf(key, id) {
    return { lo: id, hi: id + spanOf(key) - 1 };
}

function formatRange(key, id) {
    const r = rangeOf(key, id);
    return r.lo === r.hi ? formatCanId(r.lo)
                         : `${formatCanId(r.lo)}–${formatCanId(r.hi)}`;
}

/* Human label for a channel, for error text — the row's own label, so the
 * message reads in the operator's terms ("Camera Telemetry Base") rather
 * than the wire key. */
function labelOf(key) {
    const row = document.querySelector(`.can-channel-row[data-channel="${key}"]`);
    const lbl = row && row.querySelector('.settings-row-label');
    return lbl ? lbl.textContent.trim() : key;
}

const CAN_ID_LIMITS = {
    /* Standard 11-bit and extended 29-bit upper bounds, with a shared lower
     * bound (the firmware reserves IDs below 0x008 for high-priority traffic). */
    std: { min: 0x008, max: 0x7FF },
    ext: { min: 0x008, max: 0x1FFFFFFF },
};

let canSettingsInitial = null;   // last server-confirmed snapshot, used by reboot-hint comparison

function formatCanId(n) {
    return '0x' + n.toString(16).toUpperCase();
}

/* Parse a user-entered hex string ("0x600" / "0x600 ") to a number, or null
 * on bad input.  Decimal entry is intentionally rejected — design §7.2. */
function parseCanIdHex(s) {
    if (typeof s !== 'string') return null;
    const trimmed = s.trim();
    if (!/^0x[0-9a-fA-F]+$/.test(trimmed)) return null;
    const n = parseInt(trimmed.slice(2), 16);
    if (!Number.isFinite(n) || n < 0) return null;
    return n;
}

function readChannelRow(key) {
    const row = document.querySelector(`.can-channel-row[data-channel="${key}"]`);
    const ide = row.querySelector('.can-ide-select').value;
    const id  = parseCanIdHex(row.querySelector('.can-id-input').value);
    return { row, ide, id };
}

/* Returns either {ok:true} or {ok:false, msg:string, badKeys:[key,...]}. */
function validateCanSet(set) {
    /* Per-channel range/IDE check. */
    for (const k of CAN_CHANNEL_KEYS) {
        const ch = set[k];
        if (ch.id === null) {
            return { ok: false, msg: `${k}: id must be 0x… hex`, badKeys: [k] };
        }
        const lim = CAN_ID_LIMITS[ch.ide];
        if (!lim) {
            return { ok: false, msg: `${k}: invalid ide`, badKeys: [k] };
        }
        if (ch.id < lim.min || ch.id > lim.max) {
            return {
                ok: false,
                msg: `${labelOf(k)}: ${formatCanId(ch.id)} out of range for ${ch.ide} (allowed ${formatCanId(lim.min)}–${formatCanId(lim.max)})`,
                badKeys: [k],
            };
        }
        /* §6.4 rule 1 — the whole block must fit, not just the base.  A base
         * of 0x7FE is a legal identifier but leaves cameras 3 and 4 nowhere
         * to go, and that is the check whose absence would put malformed
         * identifiers on a vehicle bus. */
        const span = spanOf(k);
        if (span > 1 && ch.id + span - 1 > lim.max) {
            return {
                ok: false,
                msg: `${labelOf(k)}: base ${formatCanId(ch.id)} leaves no room for its ${span}-id block (max base ${formatCanId(lim.max - span + 1)})`,
                badKeys: [k],
            };
        }
    }
    /* Cross-channel collision check.  Cross-IDE same-ID counts as a collision
     * even though the bus permits it (design §8.6).
     *
     * Compares RANGES rather than ids (camera-telemetry.md §6.4 rule 3): a
     * shutdown_req of 0x612 against a telemetry base of 0x610 is a real
     * collision that an id-equality test waves straight through, after which
     * two frames fight over one identifier on the bus. */
    for (let i = 0; i < CAN_CHANNEL_KEYS.length; i++) {
        for (let j = i + 1; j < CAN_CHANNEL_KEYS.length; j++) {
            const ka = CAN_CHANNEL_KEYS[i], kb = CAN_CHANNEL_KEYS[j];
            const a = set[ka], b = set[kb];
            if (a.ide !== b.ide) continue;
            const ra = rangeOf(ka, a.id), rb = rangeOf(kb, b.id);
            if (ra.lo <= rb.hi && rb.lo <= ra.hi) {
                /* §6.4 rule 4 — name both ranges concretely.  "id collision"
                 * is not actionable; "0x610–0x613 overlaps 0x612" is. */
                return {
                    ok: false,
                    msg: `${labelOf(ka)} ${formatRange(ka, a.id)} overlaps ${labelOf(kb)} ${formatRange(kb, b.id)}`,
                    badKeys: [ka, kb],
                };
            }
        }
    }
    return { ok: true };
}

/* Compare current visible state to canSettingsInitial. */
function canSettingsHasChanges() {
    if (!canSettingsInitial) return false;
    const bitrate = parseInt(document.getElementById('can-bitrate-select').value, 10);
    if (bitrate !== canSettingsInitial.bitrate_bps) return true;
    for (const k of CAN_CHANNEL_KEYS) {
        const cur = readChannelRow(k);
        const init = canSettingsInitial.channels[k];
        if (cur.ide !== init.ide || cur.id !== init.id) return true;
    }
    return false;
}

/* Render each base channel's occupied block beneath its row, recomputed from
 * what is currently typed.  This is what makes "place the base somewhere with
 * headroom" (§6.2) actionable instead of a line in a document — the operator
 * sees 0x610–0x613 move as they edit. */
function updateSpanHints() {
    for (const k of CAN_CHANNEL_KEYS) {
        const row  = document.querySelector(`.can-channel-row[data-channel="${k}"]`);
        const hint = row && row.querySelector('.can-span-hint');
        if (!hint) continue;                      /* scalar channel — no hint */
        const span = spanOf(k);
        const id   = parseCanIdHex(row.querySelector('.can-id-input').value);
        const ide  = row.querySelector('.can-ide-select').value;
        const lim  = CAN_ID_LIMITS[ide];
        if (id === null || span <= 1) {
            /* Unparseable mid-typing, or the firmware reports a scalar: say
             * nothing rather than guess at a range. */
            hint.textContent = '';
            hint.classList.remove('is-bad');
            continue;
        }
        const cameras = `${span} camera${span === 1 ? '' : 's'}`;
        if (lim && id + span - 1 > lim.max) {
            hint.textContent = `Needs ${span} ids from ${formatCanId(id)} — past ${formatCanId(lim.max)}`;
            hint.classList.add('is-bad');
        } else {
            hint.textContent = `Uses ${formatRange(k, id)} (${cameras})`;
            hint.classList.remove('is-bad');
        }
    }
}

function updateCanHint() {
    const hint = document.getElementById('can-settings-hint');
    if (hint) hint.hidden = !canSettingsHasChanges();
}

function clearCanError() {
    const errEl = document.getElementById('can-settings-error');
    errEl.hidden = true;
    errEl.textContent = '';
    document.querySelectorAll('.can-channel-row.has-error')
        .forEach(r => r.classList.remove('has-error'));
}

function showCanError(msg, badKeys) {
    const errEl = document.getElementById('can-settings-error');
    errEl.textContent = msg;
    errEl.hidden = false;
    document.querySelectorAll('.can-channel-row.has-error')
        .forEach(r => r.classList.remove('has-error'));
    for (const k of (badKeys || [])) {
        const row = document.querySelector(`.can-channel-row[data-channel="${k}"]`);
        if (row) row.classList.add('has-error');
    }
}

function readCanSet() {
    const set = {};
    for (const k of CAN_CHANNEL_KEYS) {
        const r = readChannelRow(k);
        set[k] = { ide: r.ide, id: r.id };
    }
    return set;
}

/* POST helper.  Updates the visible hint by comparing the new server state
 * against the modal-open-time snapshot (canSettingsInitial) — never updates
 * the snapshot itself, because the hint's job is to remind the user that the
 * running config still hasn't picked up changes saved this modal session. */
function postCanSettings(body) {
    return apiFetch('POST', '/api/settings/can', body).then(() => {
        updateCanHint();
        clearCanError();
    });
}

document.getElementById('can-bitrate-select').addEventListener('change', () => {
    const bps = parseInt(document.getElementById('can-bitrate-select').value, 10);
    postCanSettings({ bitrate_bps: bps }).catch(() => {});
});

/* Per-row blur handler — validate full set first, post one channel if OK. */
function onChannelChange(key) {
    /* Live validation reflects the current visible state (incl. the just-edited
     * row), so collisions surface immediately even before blur fires the post. */
    updateSpanHints();          /* keep the hint in step with what we validate */
    const set = readCanSet();
    const v = validateCanSet(set);
    if (!v.ok) {
        showCanError(v.msg, v.badKeys);
        return;                                          /* don't post */
    }
    clearCanError();
    postCanSettings({ channels: { [key]: set[key] } }).catch(() => {
        /* Server rejected — most likely a race where another tab edited the
         * same field, or our client-side validator drifted out of sync with
         * the server.  Re-render from current server state without disturbing
         * the modal-open-time snapshot. */
        apiFetch('GET', '/api/settings/can').then(renderCanSettings).catch(() => {});
    });
}

CAN_CHANNEL_KEYS.forEach(key => {
    const row = document.querySelector(`.can-channel-row[data-channel="${key}"]`);
    const ideSel = row.querySelector('.can-ide-select');
    const idInp  = row.querySelector('.can-id-input');
    /* IDE dropdown change re-runs validation (range may have flipped) and posts
     * if still valid.  Hex input posts on blur to avoid flapping mid-typing. */
    ideSel.addEventListener('change', () => onChannelChange(key));
    idInp.addEventListener('blur',   () => onChannelChange(key));
    /* onChannelChange refreshes the hint on both of those paths; this extra
     * listener is what makes it follow every keystroke, while the POST still
     * waits for blur so a half-typed id never reaches the server. */
    idInp.addEventListener('input',  updateSpanHints);
});

function renderCanSettings(d) {
    document.getElementById('can-bitrate-select').value = String(d.bitrate_bps);
    /* Spans first — validation and the range hints both read them. */
    canChannelSpans = {};
    for (const k of CAN_CHANNEL_KEYS) {
        if (d.channels[k] && d.channels[k].span !== undefined) {
            canChannelSpans[k] = d.channels[k].span;
        }
    }
    for (const k of CAN_CHANNEL_KEYS) {
        const row = document.querySelector(`.can-channel-row[data-channel="${k}"]`);
        if (!row || !d.channels[k]) continue;    /* channel absent on this build */
        row.querySelector('.can-ide-select').value = d.channels[k].ide;
        row.querySelector('.can-id-input').value   = formatCanId(d.channels[k].id);
    }
    updateSpanHints();
    updateCanHint();
    clearCanError();
}

document.getElementById('can-reset-btn').addEventListener('click', () => {
    if (!confirm('Restore default CAN identifiers? Reboot to apply.')) return;
    /* Defaults mirror the firmware's CHANNEL_DEFAULTS — see can_manager.c. */
    const body = {
        channels: {
            logging_cmd:  { ide: 'std', id: 0x600 },
            /* 0x601 is absent on purpose — the camera-status frame that
             * used it was removed (camera-telemetry.md §6.6). */
            gps_utc:      { ide: 'std', id: 0x602 },
            shutdown_req: { ide: 'std', id: 0x603 },
            /* 0x610, not 0x604 — leaves 0x604-0x60F free for future scalar
             * channels so the block can grow (§6.2). */
            cam_telemetry_base: { ide: 'std', id: 0x610 },
        },
    };
    postCanSettings(body).then(() => {
        /* Re-render inputs from the server's now-authoritative snapshot so
         * the channel rows show 0x600-0x603 and the 0x610 telemetry base.
         * Re-fetch rather than reuse canSettingsInitial — that snapshot may
         * be older than the server (e.g. another tab changed something). */
        apiFetch('GET', '/api/settings/can').then(renderCanSettings).catch(() => {});
    }).catch(() => {});
});

/* ---- Logging settings ---------------------------------------------------- */

const SUPPORT_EMAIL = 'imdacrocker@gmail.com';

function formatBytes(n) {
    if (n < 1024) return `${n} B`;
    if (n < 1024 * 1024) return `${(n / 1024).toFixed(1)} KB`;
    return `${(n / (1024 * 1024)).toFixed(2)} MB`;
}

function applyLogEnabled(enabled) {
    const track    = document.getElementById('log-toggle-track');
    const state    = document.getElementById('log-toggle-state');
    const controls = document.getElementById('log-controls');
    if (enabled) {
        track.classList.add('on');
        state.textContent = 'On';
        state.style.color = 'var(--green)';
        controls.hidden   = false;
        refreshLogStats();
    } else {
        track.classList.remove('on');
        state.textContent = 'Off';
        state.style.color = 'var(--gray-light)';
        controls.hidden   = true;
    }
}

function refreshLogStats() {
    apiFetch('GET', '/api/logs/stats').then(d => {
        const line = document.getElementById('log-stats-line');
        if (!line) return;
        const used = formatBytes(d.used);
        const cap  = formatBytes(d.capacity);
        let txt = `Ring: ${used} used / ${cap}`;
        if (d.lines_dropped_total > 0) {
            txt += ` · ${d.lines_dropped_total} dropped`;
            line.style.color = 'var(--orange-dark)';
        } else {
            line.style.color = 'var(--text-secondary, #555)';
        }
        line.textContent = txt;
    }).catch(() => {});
}

document.getElementById('log-toggle-wrap').addEventListener('click', () => {
    const track   = document.getElementById('log-toggle-track');
    const desired = !track.classList.contains('on');
    // Optimistic UI; revert on failure.
    applyLogEnabled(desired);
    apiFetch('POST', '/api/settings/logging-enabled', { enabled: desired })
        .then(d => applyLogEnabled(d.enabled))
        .catch(() => {
            applyLogEnabled(!desired);
            setStatus('Failed to update logging setting');
        });
});

document.getElementById('log-download-btn').addEventListener('click', () => {
    window.location = '/api/logs/download';
});

document.getElementById('log-email-btn').addEventListener('click', () => {
    const subject = 'GoPro Controller log';
    const body =
        'WHAT I WAS TRYING TO DO:\n\n\n' +
        'WHAT HAPPENED:\n\n\n' +
        'WHAT I EXPECTED INSTEAD:\n\n\n' +
        '------------------------------------------------------------\n' +
        'PLEASE ATTACH the log file that was just downloaded.\n' +
        'Look in your Downloads folder for a file named like\n' +
        'gopro-ctrl-XXXXXX-YYYYMMDD...txt\n' +
        '------------------------------------------------------------\n\n' +
        'PRIVACY NOTE: the attached log file contains device\n' +
        'identifiers (MAC addresses of cameras paired with this\n' +
        'controller, SSIDs of nearby GoPro WiFi networks, and the\n' +
        'controller’s own network name). It does not contain WiFi\n' +
        'passwords or location data. Please remove anything you\n' +
        'consider sensitive before sending.\n';
    const url = `mailto:${SUPPORT_EMAIL}` +
        `?subject=${encodeURIComponent(subject)}` +
        `&body=${encodeURIComponent(body)}`;
    window.location = '/api/logs/download';
    setTimeout(() => { window.location = url; }, 400);
});

document.getElementById('log-clear-btn').addEventListener('click', () => {
    apiFetch('GET', '/api/logs/stats').then(d => {
        if (!confirm(`Clear ${formatBytes(d.used)} of captured log data?`)) return;
        apiFetch('POST', '/api/logs/clear')
            .then(() => refreshLogStats())
            .catch(() => setStatus('Failed to clear log'));
    });
});

/* ---- Auto-control toggle ------------------------------------------------- */

function applyAutoControl(enabled) {
    autoControlEnabled = enabled;

    const track  = document.getElementById('toggle-track');
    const state  = document.getElementById('toggle-state');
    const bar    = document.getElementById('control-bar');

    if (enabled) {
        track.classList.add('on');
        state.textContent  = 'On';
        state.style.color  = 'var(--green)';
        bar.style.display  = 'none';
    } else {
        track.classList.remove('on');
        state.textContent  = 'Off';
        state.style.color  = 'var(--gray-light)';
        bar.style.display  = 'grid';
    }

    // Re-render camera cards so per-camera shutter buttons appear/disappear
    renderCameraCards(lastCameraList);
}

function setAutoControl(enabled) {
    apiFetch('POST', '/api/auto-control', { enabled })
        .then(d => applyAutoControl(d.enabled))
        .catch(() => {});
}

document.getElementById('toggle-wrap').addEventListener('click', () => {
    setAutoControl(!autoControlEnabled);
});

/* ---- Camera status ------------------------------------------------------- */

let lastCameraList = [];

const STATUS_LABEL = {
    disconnected: 'Not Connected',
    pairing:      'Pairing…',
    connecting:   'Connecting…',
    idle:         'Idle',
    recording:    'Recording',
    needs_repair: 'Needs Re-pair',
    /* Not a status the API reports — a card-level substitute for `idle`, see
     * badgeStatus().  A camera with no card is idle in the strict sense and
     * useless in every other, so the badge says the useful thing. */
    no_sd:        'No SD',
};

/* Shown on a card flagged needs_repair.  The camera is never removed
 * automatically — Remove is the only action offered. */
const REPAIR_REASON_TEXT = {
    key_rejected: 'Bonding failed: the camera no longer recognizes this controller.',
    no_response:  'Bonding failed: the camera stopped answering this controller’s reconnect requests.',
};
const REPAIR_HINT = 'This usually happens after "Reset Connections" on the camera. '
                  + 'Remove it here, then pair it again.';

function makeRepairNotice(cam) {
    if (!cam.needs_repair) return '';
    const why = REPAIR_REASON_TEXT[cam.repair_reason]
             || 'Bonding failed: this camera needs to be paired again.';
    const n = cam.bond_failures || 0;
    const count = n > 1 ? ` (${n} failed reconnects)` : '';
    return `<div class="cam-repair-notice">
        <div class="cam-repair-why">${why}${count}</div>
        <div class="cam-repair-hint">${REPAIR_HINT}</div>
        <button class="cam-repair-remove" data-slot="${cam.slot}">Remove camera</button>
    </div>`;
}

const STATUS_ICON = {
    disconnected: `<span class="status-icon"><svg width="14" height="14" viewBox="0 0 14 14" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round"><circle cx="7" cy="7" r="5.2"/><line x1="3.5" y1="10.5" x2="10.5" y2="3.5"/></svg></span>`,
    idle:         `<span class="status-icon"><svg width="14" height="14" viewBox="0 0 14 14" fill="none" stroke="currentColor" stroke-width="1.6"><circle cx="7" cy="7" r="5.2"/></svg></span>`,
    recording:    `<span class="status-icon recording-icon"><svg width="14" height="14" viewBox="0 0 14 14"><circle cx="7" cy="7" r="5" fill="currentColor"/></svg></span>`,
    connecting:   `<span class="status-icon connecting-icon"></span>`,
    pairing:      `<span class="status-icon connecting-icon"></span>`,
    needs_repair: `<span class="status-icon"><svg width="14" height="14" viewBox="0 0 14 14" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"><path d="M7 1.8 L12.8 12 H1.2 Z"/><line x1="7" y1="5.6" x2="7" y2="8.4"/><circle cx="7" cy="10.2" r="0.4" fill="currentColor"/></svg></span>`,
    /* Deliberately the same warning triangle as needs_repair: both mean "this
     * camera will not record until you do something to it", and a second
     * glyph for the same class of problem is a distinction without a
     * difference. The colour separates them. */
    no_sd:        `<span class="status-icon"><svg width="14" height="14" viewBox="0 0 14 14" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"><path d="M7 1.8 L12.8 12 H1.2 Z"/><line x1="7" y1="5.6" x2="7" y2="8.4"/><circle cx="7" cy="10.2" r="0.4" fill="currentColor"/></svg></span>`,
};

function makeBadge(status) {
    const icon = STATUS_ICON[status] || `<span class="status-icon"></span>`;
    return `<div class="status-badge ${status}">
        ${icon}
        <span>${STATUS_LABEL[status] || status}</span>
    </div>`;
}

function makeShutterBtn(cam) {
    if (autoControlEnabled) return '';
    if (cam.status !== 'idle' && cam.status !== 'recording') return '';
    const isRec = cam.status === 'recording';
    const lock  = shutterLocked[cam.slot];
    /*
     * No card, no command.  The firmware withholds the shutter for this
     * camera (camera-manager.md §13.3c), so a live button would promise
     * something the controller will not do, and the operator would be left
     * pressing it and watching nothing happen.
     *
     * Greyed out rather than hidden, on purpose: a button that vanishes reads
     * as a bug in the page, while a disabled one with a reason on hover reads
     * as a problem with the camera — which is what it is.
     *
     * Applied to Stop as well as Record, because the firmware gate does not
     * distinguish either.  A camera reporting `recording` with no card in it
     * is self-contradictory and should not happen (a GoPro stops when the
     * card leaves); if it ever does, a disabled Stop tells the truth about
     * what this controller will send, which a live one would not.
     */
    const noSd  = camShutterBlocked(cam);
    const dis   = (lock || noSd) ? 'disabled' : '';
    const title = noSd
        ? ' title="This camera reports no SD card, so the controller will not send it a shutter command."'
        : '';
    const cls   = isRec ? 'cam-shutter-stop' : 'cam-shutter-start';
    const label = isRec ? 'Stop' : 'Record';
    return `<button class="cam-shutter-btn ${cls}" ${dis}${title}
        data-slot="${cam.slot}" data-on="${isRec ? 'false' : 'true'}">${label}</button>`;
}

/* ---- Telemetry on the camera cards (camera-telemetry.md §10.2) ----------- *
 *
 * Every value here comes from a lookup table or a clamped number, never
 * straight from the device, so none of it can carry markup into innerHTML.
 */

/* Anything other than "ok" is shown INSTEAD of the remaining-time figure:
 * "SD card full" is the useful message and "0m left" beside it is noise.
 * "unknown" is absent on purpose — it means we have not heard yet, which is
 * not worth a pill. */
const SD_STATE_TEXT = {
    full:         'SD card full',
    removed:      'No SD card',
    format_error: 'SD needs formatting',
    busy:         'SD card busy',
    swapped:      'SD card changed',
};

/*
 * The subset of SD_STATE_TEXT that means the controller will NOT send this
 * camera a shutter command at all — telemetry_sd_blocks_recording() in
 * camera_types.h, mirrored here so the card's badge and its Record button say
 * what the firmware actually does.  Keep the two in step: a state added to
 * one and not the other leaves the UI telling the operator the opposite of
 * the truth.
 */
const SD_STATE_BLOCKS_SHUTTER = {
    removed: true,
};

/*
 * True when this camera positively reports an empty card slot, and the
 * firmware will therefore send it no shutter command.  The single question
 * both the card's badge and its Record button ask — defined here, beside the
 * table it reads, rather than twice at the two call sites above.
 *
 * False for a camera that has told us nothing about its card: a variant with
 * no telemetry object at all (wired), a Hero 3, a slot whose first poll has
 * not landed. That mirrors the firmware gate, which fails open on exactly the
 * same cases — the UI must not grey out a button the controller would honour.
 */
function camShutterBlocked(cam) {
    return !!(cam.telemetry && SD_STATE_BLOCKS_SHUTTER[cam.telemetry.sd_state]);
}

/*
 * The status the card's badge shows, which is not always the camera's own.
 *
 * A camera that is ready but has no card reads an orange "No SD" instead of a
 * green "Idle". "Idle" is strictly true and operationally useless: it is the
 * same word, in the same green, as a camera that will record the moment it is
 * asked. The badge is the first thing read on a card, so it should carry the
 * reason this one will not.
 *
 * ONLY `idle` is replaced. On any other status the camera's own state is the
 * more important message — "Not Connected" and "Needs Re-pair" are already
 * telling the operator something actionable, and a `recording` camera must
 * never have the fact that it is rolling hidden behind a card warning.
 */
function badgeStatus(cam) {
    return (cam.status === 'idle' && camShutterBlocked(cam)) ? 'no_sd' : cam.status;
}

/*
 * Inline SVG pill icons.  These are constants and contain no device-supplied
 * data, which is what makes them safe to interpolate into innerHTML below —
 * the same rule the rest of makeTelemetry follows.  They carry no fill or
 * stroke colour of their own: `currentColor` makes them inherit the pill's
 * text colour, so a low battery turns its icon red without a second rule.
 */
const ICON_SD =
    '<svg class="cam-icon cam-icon-sd" viewBox="0 0 12 16" aria-hidden="true">' +
    '<path d="M2 .6h5.2L10.4 3.8V14a1.4 1.4 0 0 1-1.4 1.4H2A1.4 1.4 0 0 1 .6 14V2A1.4 1.4 0 0 1 2 .6Z" ' +
    'fill="none" stroke="currentColor" stroke-width="1.1"/>' +
    '<rect x="2.5" y="4.8" width="1.1" height="3" rx=".5" fill="currentColor"/>' +
    '<rect x="4.5" y="4.8" width="1.1" height="3" rx=".5" fill="currentColor"/>' +
    '<rect x="6.5" y="4.8" width="1.1" height="3" rx=".5" fill="currentColor"/>' +
    '</svg>';

/* Highest bar level the camera reports; 4 means "charging", not a fifth bar.
 * Mirrors CAMERA_BATT_BARS_MAX in camera_types.h. */
const BATT_BARS_MAX = 3;

/*
 * Battery glyph whose fill tracks the reported level, so the pill is readable
 * at a glance and not only by reading the number.  `pct` is null when the
 * camera has not reported one: the cell is then drawn empty rather than at
 * zero, because unknown is not flat (camera-telemetry.md §5.2).
 * While charging the cell carries a bolt instead of a level — the camera's
 * own indicator hides the level while it charges, so a bar would be invented.
 *
 * A bars-only camera (a Hero 4 has no percentage field at all) passes the
 * bar fraction here purely to size the fill.  That is a graphic, not a
 * reading: the label beside it stays "2/3" and never a fabricated per cent.
 */
function batteryIcon(pct, charging) {
    const BODY_X = 2, BODY_W = 16;
    let inner = '';
    if (charging) {
        inner = '<path d="M11.5 2 7 6.6h2.6L8.5 10 13 5.4h-2.6Z" fill="currentColor"/>';
    } else if (Number.isFinite(pct)) {
        const w = Math.round(BODY_W * Math.max(0, Math.min(100, pct)) / 100);
        if (w > 0) {
            inner = '<rect x="' + BODY_X + '" y="2" width="' + w +
                    '" height="8" rx="1" fill="currentColor"/>';
        }
    }
    return '<svg class="cam-icon cam-icon-batt" viewBox="0 0 24 12" aria-hidden="true">' +
           '<rect x=".6" y=".6" width="18.8" height="10.8" rx="2.4" fill="none" ' +
           'stroke="currentColor" stroke-width="1.2"/>' +
           '<path d="M20.8 3.8h1.6a1.2 1.2 0 0 1 1.2 1.2v2a1.2 1.2 0 0 1-1.2 1.2h-1.6Z" ' +
           'fill="currentColor"/>' + inner + '</svg>';
}

/* The camera reports minutes; "2h 22m" saves the operator the division. */
function formatMinutes(min) {
    if (min < 60) return `${min}m`;
    const h = Math.floor(min / 60), m = min % 60;
    return m ? `${h}h ${m}m` : `${h}h`;
}

function makeTelemetry(cam) {
    const t = cam.telemetry;
    if (!t) return '';     /* variant with no telemetry source (e.g. wired) */

    const bits = [];

    /* Battery.  null means the camera has not reported one, which is not the
     * same as a flat battery — so render nothing rather than 0%. */
    if (Number.isFinite(t.battery_pct)) {
        const pct  = Math.max(0, Math.min(100, Math.round(t.battery_pct)));
        const low  = (pct <= 15 && !t.charging) ? ' is-low' : '';
        const title = t.charging ? ' title="Charging"' : '';
        bits.push(`<span class="cam-batt${low}"${title}>${batteryIcon(pct, t.charging)}${pct}%</span>`);
    } else if (Number.isFinite(t.battery_bars)) {
        /*
         * No percentage, but a coarse level.  Hero 4 and older report only
         * status 2 (0-3 bars) — see docs/design/gopro-http-status.md.  Shown
         * as "2/3" rather than converted to a percentage: the camera never
         * reported one, and inventing one here would put a precise-looking
         * number on a dash that no camera stands behind.
         */
        const bars = Math.max(0, Math.min(BATT_BARS_MAX, Math.round(t.battery_bars)));
        const low  = bars === 0 ? ' is-low' : '';
        bits.push(`<span class="cam-batt${low}" title="Camera reports a coarse battery level only (${bars} of ${BATT_BARS_MAX} bars)">` +
                  `${batteryIcon(bars * 100 / BATT_BARS_MAX, false)}${bars}/${BATT_BARS_MAX}</span>`);
    } else if (t.charging) {
        /* Charging can be known while the level is not — in fact that is the
         * normal case on this surface, because the camera reports charging
         * INSTEAD of a level rather than alongside one (§4.4). */
        bits.push(`<span class="cam-batt" title="Charging">${batteryIcon(null, true)}Charging</span>`);
    }

    /* One pill for the card: either what is wrong with it, or how much it can
     * still record.  Both carry the SD glyph because both are about the card —
     * "SD card full" replaces the time rather than sitting beside a useless
     * "0m left" (camera-telemetry.md §10.2). */
    const sdMsg = SD_STATE_TEXT[t.sd_state];
    if (sdMsg) {
        /* One amber for every card warning, "No SD card" included.  The
         * no-card case is the serious one — the firmware withholds the shutter
         * for it (camera-manager.md §13.3c) — but that is now said by the
         * badge at the top of the card and by the greyed-out Record button,
         * both in this same orange.  A third, louder colour down here would
         * make one condition look like two. */
        bits.push(`<span class="cam-sd-warn">${ICON_SD}${sdMsg}</span>`);
    } else if (Number.isFinite(t.minutes_remaining)) {
        /* A card with no minutes left records nothing, even while the camera
         * still calls the card OK — so zero carries the SD warning's amber
         * instead of sitting in the same neutral grey as "2h 22m left". */
        const empty = t.minutes_remaining <= 0 ? ' is-empty' : '';
        bits.push(`<span class="cam-rec-left${empty}">${ICON_SD}${formatMinutes(t.minutes_remaining)} left</span>`);
    }

    /* Thermal.  Live overheating and the latched flag render differently on
     * purpose: one is happening now, the other says this camera was last seen
     * overheating — which is the whole point of the latch, because it is what
     * explains a camera that stopped recording or dropped its link.  One
     * shared icon would throw that distinction away. */
    if (t.overheating) {
        bits.push('<span class="cam-thermal is-hot" title="Camera reports it is overheating">Overheating</span>');
    } else if (t.overheat_latched) {
        bits.push('<span class="cam-thermal was-hot" title="Reported overheating earlier — may explain a stopped recording or dropped link">Overheated earlier</span>');
    }
    if (t.cold) {
        bits.push('<span class="cam-thermal is-cold" title="Camera reports its battery is too cold">Cold</span>');
    }

    return bits.length ? `<div class="cam-telemetry">${bits.join('')}</div>` : '';
}

function renderCameraCards(cameras) {
    lastCameraList = cameras;

    const list    = document.getElementById('cam-status-list');
    const loading = document.getElementById('cam-status-loading');
    const empty   = document.getElementById('cam-status-empty');

    loading.style.display = 'none';

    if (!cameras.length) {
        empty.style.display = 'block';
        // Remove existing cards
        list.querySelectorAll('.camera-card').forEach(el => el.remove());
        return;
    }

    empty.style.display = 'none';

    cameras.forEach(cam => {
        const id   = `cam-card-${cam.slot}`;
        let   card = document.getElementById(id);

        const hasModel = cam.model_name && cam.model_name !== 'Unknown';
        const modelLine = hasModel
            ? `<div class="cam-model-name">${cam.model_name}</div>` : '';
        const nameLine = cam.name
            ? `<div class="cam-model-name">${cam.name}</div>` : '';

        const inner = `
            <div class="cam-meta">
                <span class="cam-number">Camera ${cam.index}</span>
                ${makeBadge(badgeStatus(cam))}
            </div>
            ${modelLine}
            ${nameLine}
            ${makeTelemetry(cam)}
            ${makeRepairNotice(cam)}
            <div class="cam-footer">
                ${makeShutterBtn(cam)}
            </div>`;

        if (!card) {
            card = document.createElement('div');
            card.className = 'camera-card';
            card.id = id;
            list.appendChild(card);
        }
        card.innerHTML = inner;
    });

    // Remove cards for slots no longer present
    list.querySelectorAll('.camera-card').forEach(el => {
        const slot = parseInt(el.id.replace('cam-card-', ''));
        if (!cameras.find(c => c.slot === slot)) el.remove();
    });
}

function refreshCameraStatus() {
    apiFetch('GET', '/api/paired-cameras')
        .then(cameras => {
            cameraStatusLoaded = true;

            // Resolve shutter locks early if camera reached expected state
            cameras.forEach(cam => {
                const lock = shutterLocked[cam.slot];
                if (lock && cam.status === lock.expectedStatus) {
                    clearTimeout(lock.timer);
                    delete shutterLocked[cam.slot];
                }
            });

            renderCameraCards(cameras);
        })
        .catch(() => {});
}

// Shutter button delegation
document.getElementById('cam-status-list').addEventListener('click', e => {
    const btn = e.target.closest('.cam-shutter-btn');
    if (!btn || btn.disabled) return;
    const slot = parseInt(btn.dataset.slot);
    const on   = btn.dataset.on === 'true';
    const expectedStatus = on ? 'recording' : 'idle';

    btn.disabled = true;
    shutterLocked[slot] = {
        expectedStatus,
        timer: setTimeout(() => { delete shutterLocked[slot]; renderCameraCards(lastCameraList); }, 5000),
    };

    apiFetch('POST', '/api/shutter', { slot, on })
        .then(d => setStatus(`Shutter command sent (${d.dispatched} camera${d.dispatched !== 1 ? 's' : ''}).`))
        .catch(() => setStatus('Shutter command failed.'));
});

// Record All / Stop All
document.getElementById('btn-record-all').addEventListener('click', function () {
    this.disabled = true;
    document.getElementById('btn-stop-all').disabled = true;
    apiFetch('POST', '/api/shutter', { on: true })
        .then(d => setStatus(`Record All sent (${d.dispatched} camera${d.dispatched !== 1 ? 's' : ''}).`))
        .catch(() => setStatus('Record All failed.'))
        .finally(() => {
            document.getElementById('btn-record-all').disabled = false;
            document.getElementById('btn-stop-all').disabled   = false;
        });
});

document.getElementById('btn-stop-all').addEventListener('click', function () {
    this.disabled = true;
    document.getElementById('btn-record-all').disabled = true;
    apiFetch('POST', '/api/shutter', { on: false })
        .then(d => setStatus(`Stop All sent (${d.dispatched} camera${d.dispatched !== 1 ? 's' : ''}).`))
        .catch(() => setStatus('Stop All failed.'))
        .finally(() => {
            document.getElementById('btn-record-all').disabled = false;
            document.getElementById('btn-stop-all').disabled   = false;
        });
});

/* ---- RC status + UTC + auto-control poll --------------------------------- */

const MONTH_NAMES = ['January', 'February', 'March', 'April', 'May', 'June',
                     'July', 'August', 'September', 'October', 'November', 'December'];

const RC_LABEL = { logging: 'Logging', not_logging: 'Not Logging', unknown: 'Disconnected' };
const RC_CAM_STATE = { logging: 'recording', not_logging: 'idle', unknown: 'disconnected' };

/* Update the per-fetch UTC state (validity, sync-button visibility, tooltip).
 * Display formatting happens in renderClock, which ticks locally every second
 * so the seconds digit advances smoothly between polls. */
function applyUtcResponse(d) {
    const display = document.getElementById('utc-display');
    const syncBtn = document.getElementById('datetime-btn');
    const infoBtn = document.getElementById('time-info-btn');
    const tip     = display.querySelector('.modal-info-tooltip');

    clockValid         = !!d.valid;
    clockSessionSynced = !!d.session_synced;
    if (clockValid) {
        clockServerEpochMs = d.epoch_ms;
        clockFetchedAt     = performance.now();
    }

    const stale = clockValid && !clockSessionSynced;
    display.classList.toggle('stale', !clockValid || stale);
    if (tip) {
        tip.textContent = clockValid
            ? 'System time was restored from memory but is stale and needs to be updated. Either wait for the RaceCapture to send UTC, or manually sync from this device.'
            : 'No time synced. Either wait for the RaceCapture to send UTC, or manually sync from this device.';
    }

    // Hide both the SYNC and the info button on the same condition. The
    // !dataset.busy gate keeps the buttons stable while a manual sync is
    // animating its "Set ✓" confirmation.
    const synced = clockSessionSynced;
    const busy   = syncBtn && syncBtn.dataset.busy;
    if (syncBtn && !busy) syncBtn.hidden = synced;
    if (infoBtn && !busy) {
        infoBtn.hidden = synced;
        if (synced && tip) tip.classList.remove('show');
    }

    renderClock();
}

function renderClock() {
    const dateLine = document.getElementById('utc-date-line');
    const timeLine = document.getElementById('utc-time-line');
    if (!clockValid) {
        dateLine.textContent = '';
        timeLine.textContent = '--:--:--';
        return;
    }
    const nowMs = clockServerEpochMs + (performance.now() - clockFetchedAt);
    const dt    = new Date(nowMs);
    const h24   = dt.getUTCHours();
    const ampm  = h24 >= 12 ? 'PM' : 'AM';
    const h12   = h24 % 12 || 12;
    dateLine.textContent = `${MONTH_NAMES[dt.getUTCMonth()]} ${dt.getUTCDate()}, ${dt.getUTCFullYear()}`;
    timeLine.textContent = `${String(h12).padStart(2,'0')}:${String(dt.getUTCMinutes()).padStart(2,'0')}:${String(dt.getUTCSeconds()).padStart(2,'0')} ${ampm}`;
}

function refreshTopSection() {
    apiFetch('GET', '/api/logging-state').then(d => {
        const pill   = document.getElementById('rc-logging-pill');
        const camSt  = RC_CAM_STATE[d.state] || 'disconnected';
        const label  = RC_LABEL[d.state] || d.state;
        pill.className = 'status-badge ' + camSt;
        pill.innerHTML = (STATUS_ICON[camSt] || '') + `<span>${label}</span>`;
    }).catch(() => {});

    apiFetch('GET', '/api/utc').then(applyUtcResponse).catch(() => {});

    apiFetch('GET', '/api/auto-control').then(d => {
        applyAutoControl(d.enabled);
    }).catch(() => {});
}

/* ---- Settings modal ------------------------------------------------------ */

const settingsOverlay = document.getElementById('settings-overlay');

document.getElementById('settings-btn').addEventListener('click', openSettings);
document.getElementById('settings-done').addEventListener('click', closeSettings);

function openSettings() {
    settingsOverlay.classList.add('open');

    // Load current timezone
    apiFetch('GET', '/api/settings/timezone').then(d => {
        document.getElementById('tz-select').value = d.tz_offset_hours;
        updateSystemTimeLabel(d.tz_offset_hours);
    }).catch(() => {});
}

function closeSettings() {
    settingsOverlay.classList.remove('open');
}

/* ---- CAN-BUS Settings modal --------------------------------------------- *
 * Opening dismisses Settings; closing reopens Settings (same pattern as the
 * Advanced sub-modal). */

const canBusOverlay = document.getElementById('can-bus-overlay');

document.getElementById('can-bus-btn').addEventListener('click', () => {
    closeSettings();
    openCanBus();
});
document.getElementById('can-bus-done').addEventListener('click', () => {
    closeCanBus();
    settingsOverlay.classList.add('open');
});

function openCanBus() {
    canBusOverlay.classList.add('open');
    apiFetch('GET', '/api/settings/can').then(d => {
        canSettingsInitial = d;
        renderCanSettings(d);
    }).catch(() => {});
}

function closeCanBus() {
    canBusOverlay.classList.remove('open');
}

/* ---- Updates modal ------------------------------------------------------- *
 * Same Settings→sub-modal→Settings pattern. The actual fetch of version /
 * channel / Check-for-updates wiring lives in updates.js. */

const updatesOverlay = document.getElementById('updates-overlay');

document.getElementById('updates-btn').addEventListener('click', () => {
    closeSettings();
    updatesOverlay.classList.add('open');
});
document.getElementById('updates-done').addEventListener('click', () => {
    updatesOverlay.classList.remove('open');
    settingsOverlay.classList.add('open');
});

/* ---- Power modal --------------------------------------------------------- */

const powerOverlay = document.getElementById('power-overlay');

document.getElementById('power-btn').addEventListener('click', () => {
    powerOverlay.classList.add('open');
});
document.getElementById('power-done').addEventListener('click', () => {
    powerOverlay.classList.remove('open');
});

/* ---- Advanced modal ------------------------------------------------------ *
 * Opening Advanced dismisses Settings so the two are never stacked. Closing
 * Advanced (Done or click-outside) reopens Settings so the user lands back
 * where they came from. */

const advancedOverlay = document.getElementById('advanced-overlay');

document.getElementById('advanced-btn').addEventListener('click', () => {
    closeSettings();
    openAdvanced();
});
document.getElementById('advanced-done').addEventListener('click', () => {
    closeAdvanced();
    settingsOverlay.classList.add('open');
});

function openAdvanced() {
    advancedOverlay.classList.add('open');
    apiFetch('GET', '/api/settings/logging-enabled').then(d => {
        applyLogEnabled(!!d.enabled);
    }).catch(() => {});
}

function closeAdvanced() {
    advancedOverlay.classList.remove('open');
}

/* ---- About dialog -------------------------------------------------------- *
 * Uses the browser's native alert() for a simple OK-only dialog. */

document.getElementById('about-btn').addEventListener('click', () => {
    apiFetch('GET', '/api/version').then(v => {
        const built = (v.build_date && v.build_time)
            ? `${v.build_date} ${v.build_time}` : '—';
        alert(
            `Main App:     ${v.app || 'unknown'}\n` +
            `Built:        ${built}\n` +
            `Recovery App: ${v.recovery || 'unknown'}`
        );
    }).catch(() => alert('Failed to load version info.'));
});

// Sync system time from browser
document.getElementById('datetime-btn').addEventListener('click', () => {
    const btn = document.getElementById('datetime-btn');
    btn.dataset.busy = '1';
    btn.disabled = true;
    btn.textContent = '…';
    apiFetch('POST', '/api/settings/datetime', { epoch_ms: Date.now() })
        .then(() => {
            btn.textContent = 'Set ✓';
            const display = document.getElementById('utc-display');
            const infoBtn = document.getElementById('time-info-btn');
            const tip     = display.querySelector('.modal-info-tooltip');
            display.classList.remove('stale');
            if (infoBtn) infoBtn.hidden = true;
            if (tip) tip.classList.remove('show');
            setTimeout(() => {
                delete btn.dataset.busy;
                btn.disabled = false;
                btn.textContent = 'Sync';
                btn.hidden = true;
            }, 3000);
        })
        .catch(() => {
            btn.textContent = 'Failed';
            setTimeout(() => {
                delete btn.dataset.busy;
                btn.disabled = false;
                btn.textContent = 'Sync';
            }, 3000);
        });
});

// Reboot
document.getElementById('reboot-btn').addEventListener('click', function () {
    if (!confirm('Reboot Controller?\n\nThe device will restart. Paired cameras and settings will be preserved.')) return;
    this.disabled = true;
    this.textContent = 'Rebooting…';
    apiFetch('POST', '/api/reboot').catch(() => {});
    setTimeout(() => location.reload(), 3000);
});

// Shutdown
let shutdownPollTimer = null;
let shutdownComplete  = false;

document.getElementById('shutdown-btn').addEventListener('click', function () {
    if (!confirm('Shut down controller?\n\nAll cameras will be put to sleep and disconnected. You MUST reboot to reconnect.')) return;
    this.disabled = true;
    this.textContent = 'Shutting down…';
    apiFetch('POST', '/api/shutdown').catch(() => {});
    startShutdownPoll();
});

function startShutdownPoll() {
    if (shutdownPollTimer || shutdownComplete) return;
    shutdownPollTimer = setInterval(checkShutdownState, 1000);
    checkShutdownState();
}

async function checkShutdownState() {
    try {
        const r = await apiFetch('GET', '/api/shutdown');
        if (r && r.state === 'complete') enterShutdownComplete();
    } catch (e) { /* retry on next tick */ }
}

function enterShutdownComplete() {
    if (shutdownComplete) return;
    shutdownComplete = true;

    // Halt every UI timer — nothing useful can run until the user reboots.
    clearInterval(shutdownPollTimer);       shutdownPollTimer       = null;
    clearInterval(topSectionTimer);         topSectionTimer         = null;
    clearInterval(cameraStatusTimer);       cameraStatusTimer       = null;
    clearInterval(modalPairedRefreshTimer); modalPairedRefreshTimer = null;
    clearInterval(pollTimer);               pollTimer               = null;
    clearInterval(countdownTimer);          countdownTimer          = null;
    clearInterval(pairStatusTimer);         pairStatusTimer         = null;
    clearTimeout(pairDismissTimer);         pairDismissTimer        = null;
    clearInterval(clockTickTimer);          clockTickTimer          = null;

    // Dismiss any open modals/sheets.
    document.querySelectorAll('.modal-overlay.open').forEach(el => el.classList.remove('open'));
    const pairOverlay = document.getElementById('pair-overlay');
    if (pairOverlay) pairOverlay.hidden = true;

    const overlay = document.getElementById('shutdown-overlay');
    if (overlay) overlay.hidden = false;
}

document.getElementById('shutdown-reboot-btn').addEventListener('click', function () {
    this.disabled = true;
    this.textContent = 'REBOOTING…';
    apiFetch('POST', '/api/reboot').catch(() => {});

    // location.reload() alone races the device — it fires while the ESP is
    // still rebooting, the browser hangs trying to fetch, and the page never
    // refreshes from the user's POV. Probe /api/version until it answers,
    // then reload. Same pattern as the disconnect overlay.
    setTimeout(() => {
        const probe = setInterval(async () => {
            try {
                const ctrl = new AbortController();
                const t    = setTimeout(() => ctrl.abort(), 1500);
                const r    = await fetch('/api/version', { signal: ctrl.signal, cache: 'no-store' });
                clearTimeout(t);
                if (r.ok) {
                    clearInterval(probe);
                    location.reload();
                }
            } catch (_) { /* still rebooting */ }
        }, 1000);
    }, 2000);
});

// On page load, surface any in-progress / completed shutdown so a refresh
// doesn't leave the user looking at a stale UI that's about to 503 everything.
(async function checkShutdownOnLoad() {
    try {
        const r = await apiFetch('GET', '/api/shutdown');
        if (!r) return;
        if (r.state === 'complete')           enterShutdownComplete();
        else if (r.state === 'shutting_down') startShutdownPoll();
    } catch (e) { /* device unreachable — disconnect overlay will take over */ }
})();

/* ---- Manage cameras modal ------------------------------------------------ */

const modalOverlay = document.getElementById('modal-overlay');

document.getElementById('manage-btn').addEventListener('click', openModal);
document.getElementById('modal-done').addEventListener('click', closeModal);

function openModal() {
    modalOverlay.classList.add('open');
    refreshModalPairedCameras();
    modalPairedRefreshTimer = setInterval(refreshModalPairedCameras, 3000);
}

function closeModal() {
    clearInterval(modalPairedRefreshTimer);
    modalPairedRefreshTimer = null;
    modalOverlay.classList.remove('open');
    /* Note: the pair-progress modal is a separate overlay with higher
     * z-index and manages its own lifecycle. */
}

/* ---- Add Camera modal ---------------------------------------------------- *
 * Two-pane slider: model picker → instructions. Hero3/Hero4 use the WiFi-RC
 * "discovered devices" flow; everything else uses BLE scan. Opening this
 * modal dismisses the Manage modal. Both Add (RC) and Pair (BLE) hand off
 * to the existing pair-progress overlay. */

const RC_MODELS         = new Set(['Hero3', 'Hero4']);
const addCameraOverlay  = document.getElementById('add-camera-overlay');
const addCameraTrack    = document.getElementById('add-camera-track');
let   addCameraRcPollTimer = null;

document.getElementById('add-camera-btn').addEventListener('click', () => {
    closeModal();
    openAddCameraModal();
});

document.getElementById('add-camera-cancel').addEventListener('click', closeAddCameraModal);
document.getElementById('add-camera-back').addEventListener('click', slideToList);

document.querySelectorAll('.camera-model-row').forEach(row => {
    row.addEventListener('click', () => selectCameraModel(row.dataset.model));
});

function openAddCameraModal() {
    resetAddCameraModal();
    addCameraOverlay.classList.add('open');
}

function closeAddCameraModal() {
    if (scanning) cancelScan();
    clearInterval(addCameraRcPollTimer);
    addCameraRcPollTimer = null;
    rcListActivated = false;
    addCameraOverlay.classList.remove('open');
    resetAddCameraModal();
}

function resetAddCameraModal() {
    addCameraTrack.classList.remove('step-instructions');
    document.getElementById('add-camera-back').hidden = true;
    document.getElementById('add-camera-ble-section').hidden = true;
    document.getElementById('add-camera-rc-section').hidden = true;
    document.getElementById('add-camera-ble-results').innerHTML = '';
    document.getElementById('add-camera-rc-results').innerHTML = '';
    document.getElementById('add-camera-status').textContent = '';
    document.getElementById('add-camera-instructions').textContent = '';
}

function instructionsForModel(model) {
    if (RC_MODELS.has(model)) {
        return 'Reset all wireless connections on the camera, and then choose to pair with a new WiFi RC.';
    }
    if (model === 'Hero7') {
        /* Hero7 forces the controller's STA to bounce while we negotiate the
         * AP/STA dance, which can drop the user's own browser if they're on
         * the same WiFi — call that out so they don't think it failed. */
        return 'Reset all wireless connections on the camera. After resetting you MUST update the camera Wifi to 2.4ghz manually. Then, choose to pair with the GoPro App. Once in Pairing mode, click Scan.<br><br>NOTE: The wireless connection to this browser may disconnect during this process. If this happens, reconnect to the controller\'s WiFi and refresh.';
    }
    return 'Reset all wireless connections on the camera, and then choose to pair with the GoPro App. Once in Pairing mode, click Scan.';
}

function selectCameraModel(model) {
    const instructionsEl = document.getElementById('add-camera-instructions');
    const bleSection     = document.getElementById('add-camera-ble-section');
    const rcSection      = document.getElementById('add-camera-rc-section');
    document.getElementById('add-camera-back').hidden = false;

    instructionsEl.innerHTML = instructionsForModel(model);

    if (RC_MODELS.has(model)) {
        bleSection.hidden = true;
        rcSection.hidden  = false;
        rcListActivated = true;
        refreshRcDiscovered();
        clearInterval(addCameraRcPollTimer);
        addCameraRcPollTimer = setInterval(refreshRcDiscovered, 3000);
    } else {
        bleSection.hidden = false;
        rcSection.hidden  = true;
        document.getElementById('add-camera-ble-results').innerHTML = '';
        setAddCameraStatus('');
        const scanBtn = document.getElementById('add-camera-scan-btn');
        scanBtn.textContent = 'Scan';
        scanBtn.classList.remove('scanning');
    }

    addCameraTrack.classList.add('step-instructions');
}

function slideToList() {
    if (scanning) cancelScan();
    clearInterval(addCameraRcPollTimer);
    addCameraRcPollTimer = null;
    rcListActivated = false;
    addCameraTrack.classList.remove('step-instructions');
    document.getElementById('add-camera-back').hidden = true;
    document.getElementById('add-camera-ble-results').innerHTML = '';
    document.getElementById('add-camera-rc-results').innerHTML = '';
    setAddCameraStatus('');
}

function setAddCameraStatus(msg) {
    document.getElementById('add-camera-status').textContent = msg;
}

/* ---- Info-button tooltips ----------------------------------------------- */

document.querySelectorAll('.modal-info-btn').forEach(btn => {
    btn.addEventListener('click', e => {
        e.stopPropagation();
        const tip = btn.parentElement.querySelector('.modal-info-tooltip');
        const wasOpen = tip.classList.contains('show');
        document.querySelectorAll('.modal-info-tooltip.show').forEach(t => t.classList.remove('show'));
        if (!wasOpen) tip.classList.add('show');
    });
});

document.addEventListener('click', e => {
    if (e.target.closest('.modal-info-tooltip') || e.target.closest('.modal-info-btn')) return;
    document.querySelectorAll('.modal-info-tooltip.show').forEach(t => t.classList.remove('show'));
});

/* ---- BLE Scan ------------------------------------------------------------ */

document.getElementById('add-camera-scan-btn').addEventListener('click', () => {
    if (scanning) {
        cancelScan();
    } else {
        startScan();
    }
});

function startScan() {
    scanning = true;
    scanSecondsLeft = 120;
    const btn = document.getElementById('add-camera-scan-btn');
    btn.textContent = 'Cancel Scan';
    btn.classList.add('scanning');
    setAddCameraStatus(`Scanning… ${scanSecondsLeft}s`);

    // Snapshot known-paired addrs so pollScanResults can filter without polling /api/paired-cameras
    lastPairedAddrs = new Set(lastCameraList.map(c => c.addr));

    // Pause all background polls — reduces concurrent TCP connections while NimBLE is active
    clearInterval(cameraStatusTimer);       cameraStatusTimer       = null;
    clearInterval(topSectionTimer);         topSectionTimer         = null;
    clearInterval(modalPairedRefreshTimer); modalPairedRefreshTimer = null;

    apiFetch('POST', '/api/scan').catch(() => {});

    pollTimer = setInterval(pollScanResults, 1000);
    countdownTimer = setInterval(() => {
        scanSecondsLeft--;
        if (scanSecondsLeft > 0) {
            setAddCameraStatus(`Scanning… ${scanSecondsLeft}s`);
        } else {
            stopScan(false);
        }
    }, 1000);
}

function cancelScan() {
    apiFetch('POST', '/api/scan-cancel').catch(() => {});
    stopScan(true);
}

function stopScan(cancelled) {
    scanning = false;
    clearInterval(pollTimer);
    clearInterval(countdownTimer);
    pollTimer = null;
    countdownTimer = null;

    const btn = document.getElementById('add-camera-scan-btn');
    btn.textContent = 'Scan';
    btn.classList.remove('scanning');
    setAddCameraStatus(cancelled ? 'Scan cancelled.' : 'Scan complete.');

    // Resume background polls (manage modal is closed while add-camera is open,
    // so its paired-list poll doesn't need restarting here)
    if (!cameraStatusTimer) cameraStatusTimer = setInterval(refreshCameraStatus, 3000);
    if (!topSectionTimer)   topSectionTimer   = setInterval(refreshTopSection, 2000);
}

let lastPairedAddrs = new Set();

function pollScanResults() {
    return apiFetch('GET', '/api/cameras')
        .then(found => {
            const unpaired = found.filter(c => !lastPairedAddrs.has(c.addr));
            renderFoundCameras(unpaired);
        }).catch(() => {});
}

function renderFoundCameras(cameras) {
    const results = document.getElementById('add-camera-ble-results');
    results.innerHTML = '';
    cameras.forEach(cam => {
        const row = document.createElement('div');
        row.className = 'found-camera-row';
        row.innerHTML = `
            <div class="found-cam-info">
                <div class="found-cam-name">${cam.name}</div>
                <div class="found-cam-meta">${cam.addr} &nbsp;·&nbsp; RSSI ${cam.rssi}</div>
            </div>
            <button class="pair-this-btn" data-addr="${cam.addr}" data-addr-type="${cam.addr_type}">Pair</button>`;
        results.appendChild(row);
    });
}

document.getElementById('add-camera-ble-results').addEventListener('click', async e => {
    const btn = e.target.closest('.pair-this-btn');
    if (!btn) return;
    const addr      = btn.dataset.addr;
    const addr_type = parseInt(btn.dataset.addrType, 10);

    // Stop scan timers first so no more poll requests fire, then resume background polls
    if (scanning) {
        scanning = false;
        clearInterval(pollTimer);
        clearInterval(countdownTimer);
        pollTimer = null;
        countdownTimer = null;
        const scanBtn = document.getElementById('add-camera-scan-btn');
        scanBtn.textContent = 'Scan';
        scanBtn.classList.remove('scanning');

        if (!cameraStatusTimer) cameraStatusTimer = setInterval(refreshCameraStatus, 3000);
        if (!topSectionTimer)   topSectionTimer   = setInterval(refreshTopSection, 2000);
    }

    document.getElementById('add-camera-ble-results').innerHTML = '';

    // Cancel the BLE scan first, then pair — avoids 4 concurrent requests to the ESP32
    await apiFetch('POST', '/api/scan-cancel').catch(() => {});

    openPairModal();
    try {
        await apiFetch('POST', '/api/pair', { addr, addr_type });
    } catch (err) {
        showPairModalFailure(err.message || 'Pair request failed.');
        return;
    }
    startPairStatusPoll();
});

/* ---- Pair-progress modal ------------------------------------------------- */

const pairOverlay   = document.getElementById('pair-overlay');
const pairThrobber  = document.getElementById('pair-throbber');
const pairStatusEl  = document.getElementById('pair-status');
const pairCancelBtn = document.getElementById('pair-cancel-btn');

let pairStatusTimer = null;
let pairDismissTimer = null;
let pairCancelInFlight = false;

const PAIR_STATE_LABEL = {
    connecting:   'Connecting to camera…',
    bonding:      'Bonding…',
    provisioning: 'Configuring camera…',
};

const PAIR_ERROR_LABEL = {
    none:               '',
    slots_full:         'All camera slots are in use. Remove a camera first.',
    ble_connect_failed: 'Could not connect to the camera. Move it closer and try again.',
    bond_failed:        'Bonding failed. Reset connections on the camera and retry.',
    hwinfo_timeout:     'Camera did not respond. Check that it is powered on and in pairing mode.',
    model_unsupported:  'This camera model is not supported.',
    handshake_timeout:  'Camera setup timed out. Try again.',
    disconnected:       'Camera disconnected during pairing.',
    cancelled:          'Pairing cancelled.',
    internal:           'Internal error during pairing.',
};

function openPairModal() {
    /* Dismiss any visible camera-management sheet first so the pair sheet is
     * the only thing on screen — on terminate, the home screen takes focus. */
    if (modalOverlay.classList.contains('open')) {
        closeModal();
    }
    if (addCameraOverlay.classList.contains('open')) {
        closeAddCameraModal();
    }
    pairCancelInFlight = false;
    pairThrobber.className = 'pair-throbber';
    pairStatusEl.textContent = 'Connecting to camera…';
    pairCancelBtn.textContent = 'Cancel';
    pairCancelBtn.disabled = false;
    pairOverlay.hidden = false;
    pairOverlay.setAttribute('aria-hidden', 'false');
    pairOverlay.classList.add('open');
}

function closePairModal() {
    pairOverlay.classList.remove('open');
    pairOverlay.hidden = true;
    pairOverlay.setAttribute('aria-hidden', 'true');
    stopPairStatusPoll();
    clearTimeout(pairDismissTimer);
    pairDismissTimer = null;
}

function showPairModalFailure(message) {
    stopPairStatusPoll();
    pairThrobber.className = 'pair-throbber failed';
    pairStatusEl.textContent = message;
    pairCancelBtn.textContent = 'OK';
    pairCancelBtn.disabled = false;
    pairCancelInFlight = false;
}

function showPairModalSuccess() {
    stopPairStatusPoll();
    pairThrobber.className = 'pair-throbber success';
    pairStatusEl.textContent = 'Success!';
    pairCancelBtn.disabled = true;

    /* Hold for 2s, then dismiss the pair sheet — manage modal is already
     * closed (closed when the pair sheet opened), so the home screen takes
     * focus directly. */
    clearTimeout(pairDismissTimer);
    pairDismissTimer = setTimeout(() => {
        closePairModal();
        refreshCameraStatus();
    }, 2000);
}

function setPairProgress(state, modelName) {
    let label = PAIR_STATE_LABEL[state] || 'Pairing…';
    if (state === 'provisioning' && modelName && modelName !== 'Unknown') {
        label = `Configuring camera (${modelName})…`;
    }
    pairStatusEl.textContent = label;
}

function startPairStatusPoll() {
    clearInterval(pairStatusTimer);
    pairStatusTimer = setInterval(pollPairStatus, 1000);
    pollPairStatus();
}

function stopPairStatusPoll() {
    clearInterval(pairStatusTimer);
    pairStatusTimer = null;
}

function pollPairStatus() {
    apiFetch('GET', '/api/pair/status')
        .then(info => {
            /* If the user already clicked Cancel, the local UI state takes
             * precedence — don't let a late "connecting" poll overwrite the
             * cancel feedback. */
            if (pairCancelInFlight && info.state !== 'failed') return;

            switch (info.state) {
                case 'connecting':
                case 'bonding':
                case 'provisioning':
                    setPairProgress(info.state, info.model_name);
                    break;
                case 'success':
                    showPairModalSuccess();
                    break;
                case 'failed': {
                    const label = PAIR_ERROR_LABEL[info.error_code]
                        || info.error_message
                        || 'Pairing failed.';
                    showPairModalFailure(label);
                    break;
                }
                case 'idle':
                default:
                    /* No attempt in flight (e.g. server forgot or never started). */
                    stopPairStatusPoll();
                    break;
            }
        })
        .catch(() => {
            /* Transient fetch failure — interval will retry. */
        });
}

pairCancelBtn.addEventListener('click', () => {
    /* Three roles for the same button:
     *   - Active pairing: "Cancel" → server-side abort, then close modal
     *     when the FAILED state arrives.
     *   - Failure shown: "OK" → just close.
     *   - Success shown: disabled (handled above). */
    if (pairThrobber.classList.contains('failed')) {
        closePairModal();
        return;
    }
    if (pairThrobber.classList.contains('success')) {
        return;  /* shouldn't happen — button is disabled */
    }

    pairCancelInFlight = true;
    pairCancelBtn.disabled = true;
    pairStatusEl.textContent = 'Cancelling…';
    apiFetch('POST', '/api/pair/cancel', {}).catch(() => {});
    /* Polling will pick up the FAILED+cancelled state and call
     * showPairModalFailure(), which re-enables the button as "OK". */
});

/* ---- RC Emulation discovered --------------------------------------------- *
 * Activated when the user picks a Hero3 / Hero4 in the Add Camera picker;
 * polled every 3 s from there. Click "Add" on a row → pair-progress modal. */

let rcListActivated = false;

function refreshRcDiscovered() {
    if (!rcListActivated) return;
    apiFetch('GET', '/api/rc/discovered')
        .then(renderRcDiscovered)
        .catch(() => {});
}

function renderRcDiscovered(devices) {
    const container = document.getElementById('add-camera-rc-results');
    container.innerHTML = '';

    if (!devices.length) {
        const p = document.createElement('p');
        p.className = 'modal-empty';
        p.textContent = 'No unidentified devices connected.';
        container.appendChild(p);
        return;
    }

    const msg = document.createElement('p');
    msg.className = 'modal-empty';
    msg.textContent = `${devices.length} device${devices.length !== 1 ? 's' : ''} connected — click Add to probe:`;
    container.appendChild(msg);

    devices.forEach(dev => {
        const row = document.createElement('div');
        row.className = 'found-camera-row';
        const ip = dev.ip || null;
        row.innerHTML = `
            <div class="found-cam-info">
                <div class="found-cam-name">Unknown Device</div>
                <div class="found-cam-meta">${dev.addr} &nbsp;·&nbsp; ${ip || 'IP pending'}</div>
            </div>
            <button class="pair-this-btn" data-addr="${dev.addr}" data-ip="${ip || ''}">Add</button>`;
        container.appendChild(row);
    });
}

document.getElementById('add-camera-rc-results').addEventListener('click', async e => {
    const btn = e.target.closest('.pair-this-btn');
    if (!btn) return;
    const addr = btn.dataset.addr;
    const ip   = btn.dataset.ip;

    if (!ip) {
        setAddCameraStatus('Cannot add — IP address not yet assigned. Wait a moment and try again.');
        return;
    }

    /* Same UX as the BLE pair flow — open the pair-progress modal, kick off
     * the add, then poll /api/pair/status for the shared state machine.
     * Success auto-dismisses; failure shows the error and an OK button. */
    document.getElementById('add-camera-rc-results').innerHTML = '';

    openPairModal();
    try {
        await apiFetch('POST', '/api/rc/add', { addr, ip });
    } catch (err) {
        showPairModalFailure(err.message || 'Add request failed.');
        return;
    }
    startPairStatusPoll();
});

/* ---- Paired cameras list in modal ---------------------------------------- */

function refreshModalPairedCameras() {
    apiFetch('GET', '/api/paired-cameras')
        .then(renderModalPairedCameras)
        .catch(() => {});
}

function renderModalPairedCameras(cameras) {
    const list  = document.getElementById('paired-list');
    const badge = document.getElementById('paired-count');
    list.innerHTML = '';

    if (!cameras.length) {
        badge.classList.remove('visible');
        const p = document.createElement('p');
        p.className = 'modal-empty';
        p.textContent = 'No cameras paired.';
        list.appendChild(p);
        return;
    }

    badge.textContent = cameras.length;
    badge.classList.add('visible');

    cameras.forEach(cam => {
        const isRc     = cam.type === 'rc_emulation';
        const isBle    = cam.type === 'ble';
        const typeBadge = isRc ? '<span class="cam-type-badge">WiFi RC</span>'
                        : isBle ? '<span class="cam-type-badge">Bluetooth</span>' : '';

        const hasModel = cam.model_name && cam.model_name !== 'Unknown';
        const nameLine  = cam.name
            ? `<div class="modal-paired-meta">${cam.name}</div>` : '';
        const modelLine = hasModel
            ? `<div class="modal-paired-meta">${cam.model_name}</div>` : '';

        const addrParts = [];
        if (cam.ip)   addrParts.push(cam.ip);
        if (cam.addr) addrParts.push(cam.addr);
        const addrLine = addrParts.length
            ? `<div class="modal-paired-meta">${addrParts.join(' · ')}</div>` : '';

        const row = document.createElement('div');
        row.className = 'modal-paired-row';
        row.innerHTML = `
            <div class="modal-paired-info">
                <div class="modal-paired-name">Camera ${cam.index} ${typeBadge}</div>
                ${nameLine}
                ${modelLine}
                ${addrLine}
                ${cam.needs_repair ? '<div class="modal-paired-meta cam-repair-why">Bonding failed — remove and pair again</div>' : ''}
            </div>
            <button class="remove-btn" data-slot="${cam.slot}" data-rc="${isRc}">Remove</button>`;
        list.appendChild(row);
    });
}

document.getElementById('paired-list').addEventListener('click', e => {
    const btn = e.target.closest('.remove-btn');
    if (!btn) return;
    const slot = parseInt(btn.dataset.slot);

    if (!confirm('Remove this camera?')) return;

    apiFetch('POST', '/api/remove-camera', { slot })
        .then(refreshModalPairedCameras)
        .catch(() => {});
});

// Remove button on a camera card flagged needs_repair.  Same confirm-then-
// remove path as the paired-cameras list; nothing is removed without it.
document.getElementById('cam-status-list').addEventListener('click', e => {
    const btn = e.target.closest('.cam-repair-remove');
    if (!btn) return;
    const slot = parseInt(btn.dataset.slot);
    if (!confirm('Remove this camera? You can pair it again afterwards.')) return;
    btn.disabled = true;
    apiFetch('POST', '/api/remove-camera', { slot })
        .then(() => { refreshCameraStatus(); refreshModalPairedCameras(); })
        .catch(() => { btn.disabled = false; });
});

/* ---- Startup ------------------------------------------------------------- */

buildTimezoneDropdown();
apiFetch('GET', '/api/settings/timezone')
    .then(d => updateSystemTimeLabel(d.tz_offset_hours))
    .catch(() => {});
refreshTopSection();
refreshCameraStatus();

cameraStatusTimer = setInterval(refreshCameraStatus, 3000);
topSectionTimer   = setInterval(refreshTopSection, 2000);
clockTickTimer    = setInterval(renderClock, 1000);

document.getElementById('disconnect-reload-btn').addEventListener('click', () => {
    reloading = true;
    location.reload();
});
