// AMP32 Pico 2 firmware: receives audio blocks from the Pi 5, plays them on eight
// TDM lines from an external BCLK, and controls the amplifier power sequence.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/i2c.h"
#include "hardware/irq.h"
#include "hardware/pio.h"
#include "hardware/pwm.h"
#include "hardware/sync.h"
#include "hardware/uart.h"
#include "hardware/watchdog.h"
#include "amp32_proto.h"
#include "amp32_crc32.h"
#include "card_ic.h"
#include "pins.h"
#include "power.h"
#include "ring.h"
#include "tdm8x4.pio.h"
#include "link_rx.pio.h"

#ifndef AMP32_BENCH
#define AMP32_BENCH 0
#endif

static ring_t ring;
static uint32_t silence[AMP32_PAYLOAD_WORDS];
static const uint32_t *play[RING_BLOCKS] __attribute__((aligned(RING_BLOCKS * 4)));
static volatile uint32_t done_blocks;

#define TDM_PIO  pio0
#define LINK_PIO pio1
static uint sm_tdm, sm_cap, sm_link, off_link;
static int ch_data, ch_ctrl, ch_link, ch_cap;

// ---------------------------------------------------------------- TDM output
static void __isr tdm_dma_irq(void) {
    dma_channel_acknowledge_irq0(ch_data);
    ring_slot_done(play, silence, done_blocks);
    done_blocks++;
}

// Off = the pins are held low by the processor, whatever the PIO does. The PIO keeps its
// last level when BCLK stops, and a high level would feed the unpowered backplane.
static void bus_pins(bool on) {
    static int8_t state = -1;
    if (state == on) return;
    state = on;
    for (uint p = PIN_D1; p <= PIN_FSYNC; p++) {
        if (on) pio_gpio_init(TDM_PIO, p);
        else { gpio_put(p, 0); gpio_set_dir(p, GPIO_OUT); gpio_set_function(p, GPIO_FUNC_SIO); }
    }
}

static void tdm_start(void) {
    for (unsigned i = 0; i < RING_BLOCKS; i++) play[i] = silence;

    uint off = pio_add_program(TDM_PIO, &tdm8x4_program);
    sm_tdm = pio_claim_unused_sm(TDM_PIO, true);
    pio_sm_config c = tdm8x4_program_get_default_config(off);
    sm_config_set_out_pins(&c, PIN_D1, AMP32_CARDS);
    sm_config_set_sideset_pins(&c, PIN_FSYNC);
    sm_config_set_in_pins(&c, PIN_BCLK);
    sm_config_set_out_shift(&c, true, true, 32);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);
    for (uint p = PIN_D1; p <= PIN_FSYNC; p++) {
        gpio_set_drive_strength(p, GPIO_DRIVE_STRENGTH_12MA);
        gpio_set_slew_rate(p, GPIO_SLEW_RATE_FAST);
    }
    gpio_init(PIN_BCLK);
    gpio_disable_pulls(PIN_BCLK);
    pio_sm_set_pins_with_mask(TDM_PIO, sm_tdm, 0, 0x1FFu << PIN_D1);
    pio_sm_set_consecutive_pindirs(TDM_PIO, sm_tdm, PIN_D1, AMP32_CARDS + 1, true);
    pio_sm_init(TDM_PIO, sm_tdm, off, &c);

    ch_data = dma_claim_unused_channel(true);
    ch_ctrl = dma_claim_unused_channel(true);
    // Control channel: next play[] entry into the data channel's read address, which starts it.
    dma_channel_config cc = dma_channel_get_default_config(ch_ctrl);
    channel_config_set_transfer_data_size(&cc, DMA_SIZE_32);
    channel_config_set_read_increment(&cc, true);
    channel_config_set_write_increment(&cc, false);
    channel_config_set_ring(&cc, false, __builtin_ctz(RING_BLOCKS * 4));
    dma_channel_configure(ch_ctrl, &cc, &dma_hw->ch[ch_data].al3_read_addr_trig, play, 1, false);

    dma_channel_config dc = dma_channel_get_default_config(ch_data);
    channel_config_set_transfer_data_size(&dc, DMA_SIZE_32);
    channel_config_set_read_increment(&dc, true);
    channel_config_set_write_increment(&dc, false);
    channel_config_set_dreq(&dc, pio_get_dreq(TDM_PIO, sm_tdm, true));
    channel_config_set_chain_to(&dc, ch_ctrl);
    channel_config_set_high_priority(&dc, true);
    dma_channel_configure(ch_data, &dc, &TDM_PIO->txf[sm_tdm], silence, AMP32_PAYLOAD_WORDS, false);

    dma_channel_set_irq0_enabled(ch_data, true);
    irq_set_exclusive_handler(DMA_IRQ_0, tdm_dma_irq);
    irq_set_priority(DMA_IRQ_0, 0);
    irq_set_enabled(DMA_IRQ_0, true);
    dma_channel_start(ch_ctrl);
    pio_sm_set_enabled(TDM_PIO, sm_tdm, true);
}

// ---------------------------------------------------------------- Pi link
static void link_arm(void) {
    dma_channel_set_write_addr(ch_link, ring_rx_buffer(&ring), false);
    dma_channel_set_trans_count(ch_link, AMP32_BLOCK_WORDS, true);
    gpio_put(PIN_LINK_RDY, 1);
}

static void link_flush(void) {               // READY must be low
    dma_channel_abort(ch_link);
    pio_sm_set_enabled(LINK_PIO, sm_link, false);
    pio_sm_clear_fifos(LINK_PIO, sm_link);
    pio_sm_restart(LINK_PIO, sm_link);
    pio_sm_exec(LINK_PIO, sm_link, pio_encode_jmp(off_link));
    pio_sm_set_enabled(LINK_PIO, sm_link, true);
}

static void link_start(void) {
    off_link = pio_add_program(LINK_PIO, &link_rx_program);
    sm_link = pio_claim_unused_sm(LINK_PIO, true);
    pio_sm_config c = link_rx_program_get_default_config(off_link);
    sm_config_set_in_pins(&c, PIN_LINK_D0);
    sm_config_set_in_shift(&c, true, true, 32);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_RX);
    for (uint p = PIN_LINK_D0; p <= PIN_LINK_CLK; p++) { gpio_init(p); gpio_disable_pulls(p); }
    pio_sm_init(LINK_PIO, sm_link, off_link, &c);
    gpio_init(PIN_LINK_RDY);
    gpio_put(PIN_LINK_RDY, 0);
    gpio_set_dir(PIN_LINK_RDY, GPIO_OUT);

    ch_link = dma_claim_unused_channel(true);
    dma_channel_config dc = dma_channel_get_default_config(ch_link);
    channel_config_set_transfer_data_size(&dc, DMA_SIZE_32);
    channel_config_set_read_increment(&dc, false);
    channel_config_set_write_increment(&dc, true);
    channel_config_set_dreq(&dc, pio_get_dreq(LINK_PIO, sm_link, false));
    dma_channel_configure(ch_link, &dc, NULL, &LINK_PIO->rxf[sm_link], AMP32_BLOCK_WORDS, false);
    pio_sm_set_enabled(LINK_PIO, sm_link, true);
}

// Polled from the main loop. A block takes about 0.4 ms on the wire and the queue
// holds many blocks, so the poll time does not matter.
enum { L_FLUSH, L_WAIT, L_FULL };
static uint8_t link_state = L_FLUSH;
static uint64_t link_t;
static uint32_t link_resyncs;
static uint8_t rx_order;                     // see AMP32_FLAG_TAS
static bool rx_order_ok;
static uint32_t rx_no_test;
static uint32_t rx_ctl, rx_ctl_ms;           // last block with commands, and when it came
static volatile bool clocks_run;

static void link_poll(void) {
    uint64_t now = time_us_64();
    switch (link_state) {
    case L_FLUSH:                            // READY low for longer than one block
        if (now - link_t < 2000) return;
        link_flush();
        link_state = L_FULL;
        return;
    case L_WAIT:
        if (!dma_channel_is_busy(ch_link)) {
            gpio_put(PIN_LINK_RDY, 0);
            link_t = now;
            const amp32_block_t *b = ring_rx_buffer(&ring);
            bool ok = amp32_crc32((const uint32_t *)b, AMP32_CRC_WORDS) == b->crc;
            // Without BCLK the queue does not empty. Then only the commands in a block count.
            if (clocks_run || !ok || ring_has_room(&ring, done_blocks)) ring_accept(&ring, play, silence, done_blocks, ok);
            if (ok && b->magic == AMP32_MAGIC && (b->flags & AMP32_FLAG_CTL)) { rx_ctl = b->flags; rx_no_test = b->no_test; rx_ctl_ms = to_ms_since_boot(get_absolute_time()); }
            if (ok && b->magic == AMP32_MAGIC) { rx_order = AMP32_FLAG_TAS_MASK(b->flags); rx_order_ok = true; }
            // After a bad block the nibble count may be off: start again on a block boundary.
            if (ok) link_state = L_FULL;
            else { link_resyncs++; link_state = L_FLUSH; }
        } else if (now - link_t > 10000) {   // no complete block for 10 ms
            // Nothing received at all means that the Pi is idle. Only resync a part block
            // or a Pi that may be waiting for READY to go low.
            gpio_put(PIN_LINK_RDY, 0);
            link_t = now;
            link_resyncs += dma_channel_hw_addr(ch_link)->transfer_count != AMP32_BLOCK_WORDS;
            link_state = L_FLUSH;
        }
        return;
    default:                                 // READY low at least 2 us, then wait for room
        ring_check_underrun(&ring, done_blocks);
        if (now - link_t >= 2 && (ring_has_room(&ring, done_blocks) || (!clocks_run && now - link_t >= 500))) {
            link_arm();
            link_t = now;
            link_state = L_WAIT;
        }
        return;
    }
}

// ---------------------------------------------------------------- I2C expanders (TCA9539)
// Expander k: port 0 = slot 2k+1, port 1 = slot 2k+2.
// Bits: 0 FAULT_N, 1 INT_N, 2 PRSNT_N, 3-5 CARD_ID, 6 ENABLE, 7 RUN.
// CARD_ID bit 0 = TAS6884, bit 2 = AS2.
#define EXP_ADDR(k) (0x74 + (k))
#define I2C_TIMEOUT_US 2000

static bool exp_write(int k, uint8_t reg, uint8_t a, uint8_t b) {
    uint8_t m[3] = { reg, a, b };
    return i2c_write_timeout_us(i2c0, EXP_ADDR(k), m, 3, false, I2C_TIMEOUT_US) == 3;
}
static bool exp_read(int k, uint8_t in[2]) {
    uint8_t reg = 0;
    return i2c_write_timeout_us(i2c0, EXP_ADDR(k), &reg, 1, true, I2C_TIMEOUT_US) == 1 &&
           i2c_read_timeout_us(i2c0, EXP_ADDR(k), in, 2, false, I2C_TIMEOUT_US) == 2;
}
// SDA and SCL are pulled up to the backplane's 3V3, so both are high between transfers when
// it is there. EXP_INT may be low for a normal interrupt. A transfer that has just ended may
// need a moment, so only a line that stays low counts.
static bool rail_present(void) {
    uint32_t t = time_us_32();
    do { if (gpio_get(PIN_SDA) && gpio_get(PIN_SCL)) return true; } while (time_us_32() - t < 50);
    return false;
}
static bool exp_setup(void) {
    bool ok = true;
    for (int k = 0; k < 4; k++) ok = ok && exp_write(k, 2, 0, 0) && exp_write(k, 6, 0x3F, 0x3F);
    return ok;
}
static uint8_t exp_bits(uint8_t en, uint8_t run, int slot) {
    return (uint8_t)(((en >> slot) & 1) << 6 | ((run >> slot) & 1) << 7);
}
static bool exp_enable(uint8_t en, uint8_t run) {
    bool ok = true;
    for (int k = 0; k < 4; k++)              // try all of them, also after an error
        ok = exp_write(k, 2, exp_bits(en, run, 2 * k), exp_bits(en, run, 2 * k + 1)) && ok;
    return ok;
}
static bool exp_status(pwr_in_t *in) {
    uint8_t pres = 0, flt = 0, as2 = 0, tas = 0;
    for (int k = 0; k < 4; k++) {
        uint8_t v[2];
        if (!exp_read(k, v)) return false;
        for (int j = 0; j < 2; j++) {
            uint8_t m = (uint8_t)(1u << (2 * k + j));
            if (!(v[j] & 0x04)) { pres |= m; if (v[j] & 0x08) tas |= m; }
            if (!(v[j] & 0x01)) flt |= m;
            if (v[j] & 0x20) as2 |= m;
        }
    }
    in->present = pres; in->fault = flt; in->as2 = as2; in->tas = tas;
    return true;
}

// ---------------------------------------------------------------- cards with an amplifier chip on I2C (TAS6884)
static bool tas_wr(uint8_t a, uint8_t reg, uint8_t v) {
    uint8_t m[2] = { reg, v };
    return i2c_write_timeout_us(i2c0, a, m, 2, false, I2C_TIMEOUT_US) == 2;
}
static bool tas_rd(uint8_t a, uint8_t reg, uint8_t *v) {
    return i2c_write_timeout_us(i2c0, a, &reg, 1, true, I2C_TIMEOUT_US) == 1 &&
           i2c_read_timeout_us(i2c0, a, v, 1, false, I2C_TIMEOUT_US) == 1;
}
static const card_ic_bus_t ic_bus = { tas_wr, tas_rd };

// Returns the TAS6884 cards that want RUN high, and adds failed cards to in->fault.
static uint8_t busy_cards;                   // TAS6884 cards that are still starting
static uint8_t tas_cards_tick(pwr_in_t *in, uint8_t enable, uint32_t now) {
    uint8_t run = 0, busy = 0;
    for (unsigned i = 0; i < 8; i++) {
        uint8_t m = (uint8_t)(1u << i);
        card_ic_tick(i, &ic_bus, enable & in->tas & m, in->fault & m, now % 8 == i, (uint8_t)(rx_no_test >> 4 * i & 0xF), now);
        if (card_ic_run(i)) run |= m;
        if (card_ic_busy(i)) busy |= m;
        if (card_ic_failed(i)) in->fault |= m;
    }
    busy_cards = busy;
    return run;
}

// ---------------------------------------------------------------- TDM self-test
// Reads two frames back from the pins and checks them against the test pattern.
static uint32_t cap[128];
static void selftest(void) {
    static bool loaded;
    if (!loaded) {
        uint off = pio_add_program(TDM_PIO, &tdm_capture_program);
        sm_cap = pio_claim_unused_sm(TDM_PIO, true);
        pio_sm_config c = tdm_capture_program_get_default_config(off);
        sm_config_set_in_pins(&c, PIN_D1);
        sm_config_set_in_shift(&c, true, true, 32);
        sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_RX);
        pio_sm_init(TDM_PIO, sm_cap, off, &c);
        ch_cap = dma_claim_unused_channel(true);
        loaded = true;
    }
    pio_sm_clear_fifos(TDM_PIO, sm_cap);
    dma_channel_config dc = dma_channel_get_default_config(ch_cap);
    channel_config_set_read_increment(&dc, false);
    channel_config_set_write_increment(&dc, true);
    channel_config_set_dreq(&dc, pio_get_dreq(TDM_PIO, sm_cap, false));
    dma_channel_configure(ch_cap, &dc, cap, &TDM_PIO->rxf[sm_cap], 128, true);
    pio_sm_set_enabled(TDM_PIO, sm_cap, true);
    absolute_time_t end = make_timeout_time_ms(20);
    while (dma_channel_is_busy(ch_cap) && !time_reached(end)) tight_loop_contents();
    pio_sm_set_enabled(TDM_PIO, sm_cap, false);
    if (dma_channel_is_busy(ch_cap)) { dma_channel_abort(ch_cap); printf("selftest FAIL no BCLK\n"); return; }

    const uint16_t *s = (const uint16_t *)cap;
    int start = -1, syncs = 0;
    for (int i = 0; i < 256; i++) if (s[i] & 0x100) { syncs++; if (start < 0) start = i; }
    if (syncs != 2 || start > 127) { printf("selftest FAIL fsync count %d\n", syncs); return; }
    unsigned bad = 0;
    for (unsigned slot = 0; slot < 4; slot++)
        for (unsigned card = 0; card < 8; card++) {
            uint32_t v = 0;
            for (unsigned b = 0; b < 32; b++) v = (v << 1) | ((s[start + slot * 32 + b] >> card) & 1u);
            if (v != amp32_test_sample(card, slot) << 8) bad++;
        }
    printf("selftest %s %u of 32 channels wrong\n", bad ? "FAIL" : "PASS", bad);
}

// ---------------------------------------------------------------- USB console
static pwr_t power;
static pwr_in_t pin;
static uint32_t boot_bclk_hz;

// The same text goes to USB when asked for, and to the Pi over one wire all the time.
static char tx_buf[512];
static unsigned tx_n, tx_pos;
static void tx_line(const char *s) {         // dropped if the last text is still going out
    if (tx_pos < tx_n) return;
    int n = snprintf(tx_buf, sizeof tx_buf, "%s", s);
    tx_n = n < (int)sizeof tx_buf ? (unsigned)n : sizeof tx_buf - 1; tx_pos = 0;
}
static void tx_poll(void) { while (tx_pos < tx_n && uart_is_writable(uart0)) uart_get_hw(uart0)->dr = (uint8_t)tx_buf[tx_pos++]; }

static void status_text(char *s, size_t n) {
    snprintf(s, n, "status state=%s good=%lu crc=%lu gaps=%lu underruns=%lu resyncs=%lu queued=%ld bclk=%lu "
           "want=%02x on=%02x present=%02x fault=%02x latched=%02x tas=%02x order_wrong=%02x talarm=%d i2c=%d rail=%d wake=%s pvdd=%d crowbar=%d clocks=%d as2=%02x busy=%02x\n",
           pwr_state_name(power.state), ring.good, ring.crc_errors, ring.seq_gaps, ring.underruns, link_resyncs,
           ring.running ? (long)(ring.wr - done_blocks) : 0L, boot_bclk_hz,
           pin.want, power.enable, pin.present, pin.fault, power.latched, pin.tas, power.mismatch, gpio_get(PIN_T_ALARM), pin.i2c_ok,
           pin.rail, pwr_wake_name(power.wake), pin.pvdd_ok, !pin.crowbar_n, pin.clocks_ok, pin.as2, busy_cards);
}

static void print_status(void) { char s[400]; status_text(s, sizeof s); printf("%s", s); }

static void print_cards(void) {
    char s[200];
    for (unsigned i = 0; i < 8; i++) if (pin.tas & (1u << i)) { card_ic_text(s, sizeof s, i); printf("%s", s); }
    printf("ok\n");
}

static void command(char *s) {
    if (!strcmp(s, "status")) print_status();
    else if (!strcmp(s, "cards")) print_cards();
    else if (!strcmp(s, "clear")) { ring.good = ring.crc_errors = ring.seq_gaps = ring.underruns = link_resyncs = 0; printf("ok\n"); }
    else if (!strcmp(s, "selftest")) selftest();
    else if (!strncmp(s, "enable ", 7)) { pin.want = (uint8_t)strtoul(s + 7, NULL, 16); printf("ok\n"); }
    else if (!strcmp(s, "bye")) { pin.pi_done = true; printf("ok\n"); }
    else printf("error commands: status cards clear selftest enable <hex mask> bye\n");
}

static void console_poll(void) {
    static char line[64];
    static unsigned n;
    int ch = getchar_timeout_us(0);
    if (ch < 0) return;
    if (ch == '\n' || ch == '\r') { line[n] = 0; if (n) command(line); n = 0; }
    else if (n < sizeof line - 1) line[n++] = (char)ch;
}

int main(void) {
    // First thing: cards in reset. PS_ON follows as soon as the backplane has power.
#if !AMP32_BENCH
    bus_pins(false);
    gpio_init(PIN_PS_ON);   gpio_put(PIN_PS_ON, 0);   gpio_set_dir(PIN_PS_ON, GPIO_OUT);
    gpio_init(PIN_RESET_N); gpio_put(PIN_RESET_N, 0); gpio_set_dir(PIN_RESET_N, GPIO_OUT);
    gpio_set_drive_strength(PIN_RESET_N, GPIO_DRIVE_STRENGTH_12MA);   // 1k pull-down: 3.3 mA
    gpio_init(PIN_AS2_RUN); gpio_put(PIN_AS2_RUN, 0); gpio_set_dir(PIN_AS2_RUN, GPIO_OUT);
    const uint8_t inputs[] = { PIN_PWR_SW, PIN_PVDD_OK, PIN_T_ALARM, PIN_CROWBAR_N };
    for (unsigned i = 0; i < sizeof inputs; i++) { gpio_init(inputs[i]); gpio_disable_pulls(inputs[i]); }
    uart_init(uart0, 115200);
    gpio_set_function(PIN_STATUS_TX, UART_FUNCSEL_NUM(uart0, PIN_STATUS_TX));
    i2c_init(i2c0, 400000);
    gpio_set_function(PIN_SDA, GPIO_FUNC_I2C);
    gpio_set_function(PIN_SCL, GPIO_FUNC_I2C);
    gpio_disable_pulls(PIN_SDA);
    gpio_disable_pulls(PIN_SCL);
#else
    // 150 MHz / 12 = 12.5 MHz, 50 % duty. Close to 12.288 MHz, but NOT an audio-grade clock.
    gpio_set_function(PIN_BENCH_CLK, GPIO_FUNC_PWM);
    uint slice = pwm_gpio_to_slice_num(PIN_BENCH_CLK);
    pwm_set_wrap(slice, 11);
    pwm_set_gpio_level(PIN_BENCH_CLK, 6);
    pwm_set_enabled(slice, true);
    bus_pins(true);
#endif
    stdio_init_all();
    amp32_crc32_init();
    pwr_init(&power);
    card_ic_init();
    tdm_start();
    link_start();
    watchdog_enable(500, true);

    uint32_t tick = to_ms_since_boot(get_absolute_time());
    uint32_t moved_done = 0, rate_done = 0, rate_ms = tick;
    uint32_t moved_ms = tick;
    bool exp_ready = false, asked = false, rail_lost = false;
    uint8_t en = 0, run = 0;                // last written to the expanders
    for (;;) {
        watchdog_update();
        link_poll();
        console_poll();
#if !AMP32_BENCH
        if (!rail_present()) { bus_pins(false); gpio_put(PIN_RESET_N, 0); rail_lost = true; }
#endif
        uint32_t now = to_ms_since_boot(get_absolute_time());
        if (now == tick) continue;
        tick = now;

        uint32_t d = done_blocks;
        if (d != moved_done) { moved_done = d; moved_ms = now; }
        if (now - rate_ms >= 1000) {         // 48 frames of 128 clocks per block
            boot_bclk_hz = (uint32_t)((uint64_t)(d - rate_done) * AMP32_BLOCK_FRAMES * 128u * 1000u / (now - rate_ms));
            rate_done = d; rate_ms = now;
        }
#if !AMP32_BENCH
        pin.rail = !rail_lost; rail_lost = false;
        pin.clocks_ok = clocks_run = now - moved_ms < 5;
        static bool by_link;                 // the USB command "enable" is for the bench
        if (rx_ctl) {
            by_link = now - rx_ctl_ms < 1000;
            pin.want = by_link ? AMP32_FLAG_ON_MASK(rx_ctl) : 0;     // the Pi stopped: cards off
            pin.req_ok = by_link; pin.req_on = by_link && (rx_ctl & AMP32_FLAG_POWER_ON); pin.req_off = by_link && (rx_ctl & AMP32_FLAG_POWER_OFF);
            if (by_link && (rx_ctl & AMP32_FLAG_BYE)) pin.pi_done = true;
            if (!by_link) rx_ctl = 0;
        }
        tx_poll();
        if (now % 100 == 0) {                // two status lines a second, the card lines in between
            char s[400]; unsigned k = now / 100 % 10;
            if (k % 5 == 0) { status_text(s, sizeof s); tx_line(s); }
            else { k = k < 5 ? k - 1 : k - 2; if (pin.tas & (1u << k)) { card_ic_text(s, sizeof s, k); tx_line(s); } }
        }
        pin.pvdd_ok = gpio_get(PIN_PVDD_OK);
        pin.crowbar_n = gpio_get(PIN_CROWBAR_N);
        pin.switch_low = !gpio_get(PIN_PWR_SW);
        if (!power.reset_n) { exp_ready = false; pin.i2c_ok = false; }
        else if (!exp_ready) { exp_ready = pin.i2c_ok = exp_setup(); en = run = 0; }
        else if (now % 5 == 0) pin.i2c_ok = exp_status(&pin);
        pin.order = rx_order; pin.order_ok = rx_order_ok;
        uint8_t tas_run = tas_cards_tick(&pin, power.enable, now);

        pwr_tick(&power, &pin);

        gpio_put(PIN_AS2_RUN, power.as2_run);
        uint8_t want_run = power.enable & (tas_run | (uint8_t)~pin.tas);
        if (exp_ready && (power.enable != en || want_run != run)) {
            if (exp_enable(power.enable, want_run)) { en = power.enable; run = want_run; }
            else pin.i2c_ok = false;
        }
        bus_pins(power.bus_on);
        gpio_put(PIN_RESET_N, power.reset_n);
        gpio_put(PIN_PS_ON, power.ps_on);
        if (!power.ask_pi_shutdown) asked = pin.pi_done = false;   // an early "bye" does not count
        else if (!asked) { asked = true; printf("event power-off\n"); }
#else
        (void)moved_ms; (void)exp_ready; (void)rail_lost; (void)rail_present;
        (void)rx_ctl; (void)rx_ctl_ms; (void)tx_line; (void)tx_poll; clocks_run = true; (void)asked; (void)en; (void)run; (void)tas_cards_tick;
        (void)rx_order; (void)rx_order_ok;
        (void)exp_setup; (void)exp_enable; (void)exp_status;
#endif
    }
}
