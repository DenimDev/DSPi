// Power, mute and fault sequence. No hardware access; runs once per ms.
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef AMP32_POWER_H
#define AMP32_POWER_H
#include <stdbool.h>
#include <stdint.h>

enum { PWR_WAIT_SUPPLY, PWR_CLOCK_SETTLE, PWR_RUN, PWR_MUTING, PWR_CLOCK_OFF, PWR_WAIT_PI, PWR_OFF };

#define PWR_CLOCK_SETTLE_MS   50u     // clocks run before a card may be released (DAC needs 2 ms)
#define PWR_MUTE_MS           50u     // all cards are off for this long before the clocks stop
#define PWR_CLOCK_OFF_MS     100u     // clocks stopped before power-off
#define PWR_PI_TIMEOUT_MS  30000u     // wait for the Pi to shut down
#define PWR_PRESS_MS          30u
#define PWR_FAULT_BLANK_MS   200u     // ignore FAULT_N after a card is released
#define PWR_RETRY_MS        2000u
#define PWR_MAX_TRIES          3u
#define PWR_ORDER_MS         100u     // older audio has left the queue (32 ms)

#define PWR_RAIL_MS            5u     // the backplane's 3V3 is steady
#define PWR_RAIL_GONE_MS    1000u     // standby: be ready for the next switch-on

// Switch-on by the Pi. In standby the backplane turns a rising edge on PS_ON into a press of the
// power switch. The power latch then needs a second rising edge within 30 s to stay on.
#define PWR_WAKE_MS          200u
#define PWR_WAKE_LOW_MS       20u
#define PWR_WAKE_RETRY_MS   2500u     // from one press to the next
#define PWR_WAKE_TRIES         3u
#define PWR_WAKE_WAIT_MS   30000u     // for the standby to begin, after a request while switching off
enum { WAKE_NONE, WAKE_BUSY, WAKE_FAILED };

typedef struct {
    bool rail;                // the backplane has its 3V3. Its inputs must not be driven high without it
    bool pvdd_ok, crowbar_n, switch_low;
    bool clocks_ok;           // TDM output is moving
    bool i2c_ok;
    bool pi_done;             // the Pi said it has shut down
    bool req_ok;              // commands are coming in
    bool req_on, req_off;     // power requests from the Pi, see AMP32_FLAG_POWER_ON
    uint8_t want;             // cards the Pi wants on, bit 0 = slot 1
    uint8_t present, fault, as2;  // from the expanders
    uint8_t tas;              // TAS6884 cards: slot n is channel n, see pack.h
    uint8_t order;            // cards that the audio is packed for as TAS6884
    bool order_ok;            // audio has arrived, so `order` is known
} pwr_in_t;

typedef struct {
    uint8_t state;
    bool bus_on;              // data lines and FSYNC may be driven
    bool ps_on, reset_n, as2_run, ask_pi_shutdown;
    uint8_t enable;           // ENABLE per slot
    uint8_t mismatch;         // cards kept off because the audio has the wrong channel order
    uint8_t wake;             // WAKE_...
    uint8_t latched;          // cards that failed PWR_MAX_TRIES times
    // internal
    uint32_t timer, wake_ms;
    bool seen_on, seen_off, wake_wait, off_req;
    uint8_t wake_try, low_ms;
    uint16_t rail_on, rail_off;
    uint16_t press;
    bool armed;               // switch seen released since start
    uint8_t last_want;
    uint8_t tries[8];
    uint16_t on_ms[8], hold_ms[8], order_ms[8];
} pwr_t;

void pwr_init(pwr_t *p);
void pwr_tick(pwr_t *p, const pwr_in_t *in);
const char *pwr_state_name(uint8_t s);
const char *pwr_wake_name(uint8_t w);
#endif
