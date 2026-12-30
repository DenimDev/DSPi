// SPDX-License-Identifier: GPL-3.0-or-later
#include "power.h"
#include <string.h>

static void go(pwr_t *p, uint8_t s) { p->state = s; p->timer = 0; }

void pwr_init(pwr_t *p) {
    memset(p, 0, sizeof *p);
    p->mismatch = 0xFF;
    p->seen_on = p->seen_off = true;                 // a request that is already there does not count
    go(p, PWR_WAIT_SUPPLY);
}

static void wake_start(pwr_t *p) { p->wake = WAKE_BUSY; p->wake_wait = true; p->wake_ms = 0; p->wake_try = 0; }

// The backplane has no 3V3 for a second or more: standby.
static void standby(pwr_t *p) {
    pwr_t old = *p;
    pwr_init(p);
    p->seen_on = old.seen_on; p->seen_off = old.seen_off;
    p->wake = old.wake; p->wake_ms = old.wake_ms; p->wake_try = old.wake_try; p->wake_wait = old.wake_wait;
    p->rail_off = PWR_RAIL_GONE_MS;
    if (p->wake != WAKE_BUSY) return;
    p->off_req = old.off_req;                        // the unit may still come up from the press before it
    if (p->wake_wait) { p->wake_wait = false; p->wake_ms = 0; }
    else p->wake_ms++;
    if (p->wake_ms >= PWR_WAKE_RETRY_MS) {
        p->wake_ms = 0;
        if (p->off_req) { p->off_req = false; p->wake = WAKE_NONE; return; }
        if (++p->wake_try >= PWR_WAKE_TRIES) { p->wake = WAKE_FAILED; return; }
    }
    p->ps_on = p->wake_ms < PWR_WAKE_MS;
}

static void all_off(pwr_t *p) {
    p->enable = 0; p->as2_run = false;
    memset(p->on_ms, 0, sizeof p->on_ms);
}

// A card with the wrong channel order would play a woofer signal on a tweeter.
static void check_order(pwr_t *p, const pwr_in_t *in) {
    for (int i = 0; i < 8; i++) {
        uint8_t m = (uint8_t)(1u << i);
        if (!in->order_ok || ((in->order ^ in->tas) & m)) { p->order_ms[i] = 0; p->mismatch |= m; }
        else if (p->order_ms[i] < PWR_ORDER_MS) p->order_ms[i]++;
        else p->mismatch &= (uint8_t)~m;
    }
}

static void run_cards(pwr_t *p, const pwr_in_t *in) {
    for (int i = 0; i < 8; i++) {
        uint8_t m = (uint8_t)(1u << i);
        if (!(in->want & m)) {                       // off; this also clears a latched fault
            p->enable &= (uint8_t)~m; p->latched &= (uint8_t)~m;
            p->tries[i] = 0; p->hold_ms[i] = 0; p->on_ms[i] = 0;
            continue;
        }
        if (!(in->present & m) || ((p->latched | p->mismatch) & m)) { p->enable &= (uint8_t)~m; p->on_ms[i] = 0; continue; }
        if (p->hold_ms[i]) { p->hold_ms[i]--; continue; }
        if (!(p->enable & m)) { p->enable |= m; p->on_ms[i] = 0; continue; }
        if (p->on_ms[i] < 60000u) p->on_ms[i]++;
        else p->tries[i] = 0;                        // a minute without a fault
        if ((in->fault & m) && p->on_ms[i] > PWR_FAULT_BLANK_MS) {
            p->enable &= (uint8_t)~m; p->on_ms[i] = 0;
            if (++p->tries[i] >= PWR_MAX_TRIES) p->latched |= m;
            else p->hold_ms[i] = PWR_RETRY_MS;
        }
    }
    p->as2_run = (p->enable & in->as2) != 0;
}

void pwr_tick(pwr_t *p, const pwr_in_t *in) {
    p->timer++;
    check_order(p, in);
    if (!in->req_ok) p->seen_on = p->seen_off = true;
    bool on = in->req_ok && in->req_on && !p->seen_on, off = in->req_ok && in->req_off && !p->seen_off;
    if (in->req_ok) { p->seen_on = in->req_on; p->seen_off = in->req_off; }
    if (off) p->off_req = true;
    if (on) {
        p->off_req = false;
        if (p->wake != WAKE_BUSY && (!in->rail || p->state > PWR_RUN)) wake_start(p);
    }
    if (!in->rail) {
        // Standby, a power failure or a stuck I2C bus. RESET_N low also frees a stuck expander.
        all_off(p); p->reset_n = p->bus_on = false; p->rail_on = 0;
        p->press = 0; p->armed = false;              // the switch line has no pull-up now, so it reads "pressed"
        if (p->state <= PWR_RUN) go(p, PWR_WAIT_SUPPLY);
        // The PVDD board needs a new rising edge on PS_ON at each switch-on.
        if (p->rail_off < PWR_RAIL_GONE_MS) p->rail_off++;
        if (p->rail_off >= PWR_RAIL_GONE_MS) standby(p);
        return;
    }
    p->rail_off = 0;
    bool waking = p->wake == WAKE_BUSY && !p->wake_wait;
    if (p->rail_on < PWR_RAIL_MS) { p->rail_on++; if (waking) { p->ps_on = false; p->low_ms = PWR_WAKE_LOW_MS; } return; }
    if (p->low_ms) { p->low_ms--; return; }
    if (waking || p->state <= PWR_RUN) p->wake = WAKE_NONE;    // it is on
    else if (p->wake == WAKE_BUSY) {                 // asked for while switching off
        if (p->off_req) { p->off_req = false; p->wake = WAKE_NONE; }
        else if (++p->wake_ms >= PWR_WAKE_WAIT_MS) p->wake = WAKE_FAILED;
    }
    p->bus_on = true;
    if (p->state != PWR_OFF) p->ps_on = true;        // hold the unit on; the PVDD board gives up after 30 s without it
    // The press that turned the unit on may still be held, so wait for a release first.
    if (in->switch_low) { if (p->press < 1000u) p->press++; }
    else { p->press = 0; p->armed = true; }
    bool supply = in->pvdd_ok && in->crowbar_n;
    bool pressed = p->armed && p->press >= PWR_PRESS_MS;

    if (p->state <= PWR_RUN && (pressed || p->off_req)) {
        all_off(p); p->off_req = false; p->ask_pi_shutdown = true; go(p, PWR_MUTING); return;
    }
    switch (p->state) {
    case PWR_WAIT_SUPPLY:
        all_off(p); p->reset_n = false;
        if (supply && p->timer >= 100u) { p->reset_n = true; go(p, PWR_CLOCK_SETTLE); }
        break;
    case PWR_CLOCK_SETTLE:
        if (!supply) { p->reset_n = false; go(p, PWR_WAIT_SUPPLY); break; }
        if (!in->clocks_ok || !in->i2c_ok) p->timer = 0;
        if (p->timer >= PWR_CLOCK_SETTLE_MS) go(p, PWR_RUN);
        break;
    case PWR_RUN:
        // RESET_N mutes without I2C, so it also covers a failed bus.
        if (!supply || !in->clocks_ok || !in->i2c_ok) {
            all_off(p); p->reset_n = false; go(p, PWR_WAIT_SUPPLY); break;
        }
        run_cards(p, in);
        break;
    case PWR_MUTING:
        all_off(p);
        if (p->timer >= PWR_MUTE_MS) { p->reset_n = false; go(p, PWR_CLOCK_OFF); }
        break;
    case PWR_CLOCK_OFF:
        if (p->timer >= PWR_CLOCK_OFF_MS) go(p, PWR_WAIT_PI);
        break;
    case PWR_WAIT_PI:
        if (in->pi_done || p->timer >= PWR_PI_TIMEOUT_MS) go(p, PWR_OFF);
        break;
    default:
        p->ps_on = false;
        break;
    }
}

const char *pwr_state_name(uint8_t s) {
    static const char *const n[] = { "wait-supply", "clock-settle", "run", "muting", "clock-off", "wait-pi", "off" };
    return s < sizeof n / sizeof n[0] ? n[s] : "?";
}
const char *pwr_wake_name(uint8_t w) {
    static const char *const n[] = { "none", "busy", "failed" };
    return w < 3 ? n[w] : "?";
}
