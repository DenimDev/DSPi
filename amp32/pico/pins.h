// Pico 2 pin map. Agreed with the backplane design, connectors approved 2026-12-30.
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef AMP32_PINS_H
#define AMP32_PINS_H
// Fixed order: the PIO programs need consecutive pins.
#define PIN_D1         0    // GP0..GP7 = D1..D8, one TDM line per card
#define PIN_FSYNC      8
#define PIN_BCLK       9    // input, 12.288 MHz from the backplane oscillator
#define PIN_LINK_D0   10    // GP10..GP13, from the Pi
#define PIN_LINK_CLK  14    // from the Pi
#define PIN_LINK_RDY  15    // to the Pi
// Free to swap.
#define PIN_SDA       16
#define PIN_SCL       17
#define PIN_STATUS_TX 18    // UART to the Pi's header pin 10, 115200 baud
#define PIN_RESET_N   19    // low = cards in reset and clock buffer off. 1k pull-down on the backplane
#define PIN_PWR_SW    20    // input, low = pressed
#define PIN_PS_ON     21    // high = keep the unit on
#define PIN_AS2_RUN   22
#define PIN_PVDD_OK   26
#define PIN_T_ALARM   27    // high = alarm
#define PIN_CROWBAR_N 28    // low = tripped
// Bench build only: 12.5 MHz test clock. Connect GP22 to GP9.
#define PIN_BENCH_CLK 22
#endif
