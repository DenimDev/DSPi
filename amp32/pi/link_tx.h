// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef AMP32_LINK_TX_H
#define AMP32_LINK_TX_H
#include <stdint.h>
// Pi 5 GPIO numbers. Data pins must be consecutive.
#define PI_LINK_D0   22    // GPIO22..25 = header pins 15, 16, 18, 22
#define PI_LINK_CLK  27    // header pin 13
#define PI_LINK_RDY  17    // header pin 11
int  link_tx_open(float clkdiv);                         // 1.0 = 25 MHz. 0 = ok
int  link_tx_write(uint32_t *blocks, unsigned count);    // waits for a free buffer
void link_tx_close(void);
#endif
