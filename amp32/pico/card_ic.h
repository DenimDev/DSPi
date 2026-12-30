// Start-up and supervision of cards whose amplifier chip needs I2C settings (TAS6884).
// The driver for them is not in this repository, see README.md. card_ic_none.c keeps such cards off.
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef AMP32_CARD_IC_H
#define AMP32_CARD_IC_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    bool (*write)(uint8_t addr, uint8_t reg, uint8_t val);
    bool (*read)(uint8_t addr, uint8_t reg, uint8_t *val);
} card_ic_bus_t;

// The driver must set the card up so that TDM slot n plays on channel n.
// slot: 0 to 7
void card_ic_init(void);
// Every ms for each card. on: the card should run. fault: its fault pin is active. turn: the card may use the bus now.
// no_test: channels (bit 0 = channel 1) that may play although the test found no speaker. A short circuit still keeps them off.
// The card takes no_test over when it starts.
void card_ic_tick(unsigned slot, const card_ic_bus_t *bus, bool on, bool fault, bool turn, uint8_t no_test, uint32_t now_ms);
bool card_ic_run(unsigned slot);            // the RUN line that the card needs now
bool card_ic_busy(unsigned slot);           // the card is still starting: the music waits for it
bool card_ic_failed(unsigned slot);         // true: switch the card off
// "tas slot=<1-8> state=off|...|run play=<hex, bit 0 = channel 1> load_ok=<hex: channels that passed the test>
//  short=<hex: channels with a short circuit> stuck=<hex: channels in no_test that do not start> ..." and a line end
void card_ic_text(char *s, size_t n, unsigned slot);
#endif
