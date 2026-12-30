// Local control socket for amp32_api.py. One request line, one answer, then the connection closes.
//   state           -> one line of JSON
//   reload          -> ok | restart | error <reason>
//   power on|off    -> ok
//   clear           -> ok    (cards that gave up after faults start again)
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef AMP32_CTL_H
#define AMP32_CTL_H
#include <stdbool.h>
#include "config.h"

// The audio thread shares this with the socket thread. It never waits for the lock.
typedef struct {
    double peak[AMP32_CHANNELS], limiting[AMP32_CHANNELS];         // linear: highest peak and lowest limiter gain since the last "state"
    int n_players;
    struct { bool running, playing; unsigned long underruns, starts; } player[CFG_MAX_PLAYERS];
    double uptime;
    bool blocked;                                                  // see autopower.h
} ctl_snap_t;

typedef struct { cfg_t cfg; dsp_t dsp; } settings_t;

int  ctl_start(const char *path, const char *conf, const cfg_t *running);   // 0 = ok
void ctl_stop(void);
void ctl_publish(const ctl_snap_t *s);                     // audio thread, peaks are merged
// Audio thread: new settings to change to, or NULL. Call ctl_settings_done() when they are in place.
const settings_t *ctl_settings(void);
void ctl_settings_done(void);
// Audio thread: request bits for the Pico at this time, and whether all cards must be off for a moment.
uint32_t ctl_flags(double now, bool *clear);
bool ctl_unblock(void);                                    // once after each "clear" and "power on"
void ctl_power(bool on);                                   // any thread
bool ctl_restart(void);                                    // the players have changed: end the program
#endif
