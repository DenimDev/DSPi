// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include "hardware/pio.h"
#include "hardware/gpio.h"
#include "link_tx.pio.h"
#include "link_tx.h"
#include "amp32_proto.h"

#define BUFFERS 8          // kernel DMA buffers, one block each: 4 ms

static PIO pio;
static int sm = -1;

int link_tx_open(float clkdiv) {
    if (pio_init() < 0) { fprintf(stderr, "PIO not available: is /dev/pio0 there?\n"); return -1; }
    pio = pio0;
    sm = pio_claim_unused_sm(pio, true);
    if (sm < 0) return -1;
    if (pio_sm_config_xfer(pio, sm, PIO_DIR_TO_SM, AMP32_TX_WORDS * 4, BUFFERS)) { perror("pio_sm_config_xfer"); return -1; }
    uint off = pio_add_program(pio, &link_tx_program);
    pio_sm_config c = link_tx_program_get_default_config(off);
    sm_config_set_out_pins(&c, PI_LINK_D0, 4);
    sm_config_set_sideset_pins(&c, PI_LINK_CLK);
    sm_config_set_in_pins(&c, PI_LINK_RDY);
    sm_config_set_out_shift(&c, true, true, 32);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);
    sm_config_set_clkdiv(&c, clkdiv);
    for (int i = 0; i < 4; i++) pio_gpio_init(pio, PI_LINK_D0 + i);
    pio_gpio_init(pio, PI_LINK_CLK);
    pio_gpio_init(pio, PI_LINK_RDY);
    gpio_pull_down(PI_LINK_RDY);
    pio_sm_set_consecutive_pindirs(pio, sm, PI_LINK_D0, 4, true);
    pio_sm_set_consecutive_pindirs(pio, sm, PI_LINK_CLK, 1, true);
    pio_sm_set_consecutive_pindirs(pio, sm, PI_LINK_RDY, 1, false);
    pio_sm_init(pio, sm, off, &c);
    pio_sm_set_enabled(pio, sm, true);
    return 0;
}

int link_tx_write(uint32_t *blocks, unsigned count) {
    for (unsigned i = 0; i < count; i++) {
        int r = pio_sm_xfer_data(pio, sm, PIO_DIR_TO_SM, AMP32_TX_WORDS * 4, blocks + i * AMP32_TX_WORDS);
        if (r) { perror("pio_sm_xfer_data"); return -1; }
    }
    return 0;
}

void link_tx_close(void) {
    if (sm >= 0) { pio_sm_set_enabled(pio, sm, false); pio_sm_unclaim(pio, sm); sm = -1; }
}
