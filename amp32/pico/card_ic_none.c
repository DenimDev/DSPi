// Used when there is no driver: these cards stay off and report a fault.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include "card_ic.h"

static bool failed[8];
void card_ic_init(void) { }
void card_ic_tick(unsigned i, const card_ic_bus_t *bus, bool on, bool fault, bool turn, uint8_t no_test, uint32_t now) { (void)bus; (void)fault; (void)turn; (void)no_test; (void)now; failed[i] = on; }
bool card_ic_run(unsigned i) { (void)i; return false; }
bool card_ic_busy(unsigned i) { (void)i; return false; }
bool card_ic_failed(unsigned i) { return failed[i]; }
void card_ic_text(char *s, size_t n, unsigned i) { snprintf(s, n, "tas slot=%u state=no-driver play=0 load_ok=0 short=0 stuck=0\n", i + 1); }
