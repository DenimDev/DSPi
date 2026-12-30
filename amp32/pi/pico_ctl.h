// Reads the Pico's status, over the ribbon (UART) or USB, and handles the power switch.
// Commands go to the Pico in the audio blocks.
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef AMP32_PICO_CTL_H
#define AMP32_PICO_CTL_H
#include <stdbool.h>
#include "autopower.h"
// Starts a thread. off_cmd runs once when the power switch is pressed. Empty = the Pi stays on.
int  pico_ctl_start(const char *tty, const char *off_cmd);
bool pico_ctl_bye(void);           // the Pi stays on, so the Pico may cut the power now
void pico_ctl_stop(void);

// The Pico's last words, as it sent them.
typedef struct { double at; char status[400], tas[8][160]; } pico_words_t;    // at: 0 = nothing yet
void pico_ctl_words(pico_words_t *w);
double pico_ctl_now(void);
ap_amp_t pico_ctl_amp(void);       // for the audio thread, never waits
#endif
