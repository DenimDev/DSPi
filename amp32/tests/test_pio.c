// Runs the three real PIO programs together, cycle by cycle, with the real block queue:
// Pi (200 MHz) -> link -> Pico (150 MHz) -> eight TDM lines -> model of the DACs.
// The DMA and the main loop are models. Pad delays are not included.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned int uint;
#include "tdm8x4.pio.h"
#include "link_rx.pio.h"
#include "link_tx.pio.h"
#include "pins.h"
#include "ring.h"
#include "pack.h"

// ---- PIO state machine
typedef struct {
    const uint16_t *prog; int wrap_t, wrap;
    int side_bits; bool side_opt;
    int in_base, out_base, out_n, side_base;
    bool autopull, autopush;
    uint32_t tx[8], rx[8]; int txn, rxn;
    int pc, delay; uint32_t x, y, osr, isr; int osrc, isrc;
    uint32_t *pins; bool exec_side;
} sm_t;

static void sm_reset(sm_t *s) { s->pc = s->wrap_t; s->delay = 0; s->osrc = 32; s->isrc = 0; s->isr = 0; s->exec_side = false; }
static void set_pins(sm_t *s, int base, int n, uint32_t v) {
    uint32_t m = (n == 32 ? ~0u : (1u << n) - 1) << base;
    *s->pins = (*s->pins & ~m) | ((v << base) & m);
}
// in: pin levels after the two-stage input synchroniser. Only the instructions we use.
static void sm_step(sm_t *s, uint32_t in) {
    // Autopull refills an empty OSR in the background.
    if (s->delay) { s->delay--; goto refill; }
    uint16_t i = s->prog[s->pc];
    int ds = (i >> 8) & 31, dbits = 5 - s->side_bits;
    int side = ds >> dbits;
    int nd = ds & ((1 << dbits) - 1);
    bool has_side = s->side_bits && (!s->side_opt || (side >> (s->side_bits - 1)));
    if (has_side) set_pins(s, s->side_base, 1, side & 1);
    int op = i >> 13, a = (i >> 5) & 7, n = i & 31; bool stall = false; int next = s->pc == s->wrap ? s->wrap_t : s->pc + 1;
    int cnt = n ? n : 32;
    switch (op) {
    case 0: {
        bool t;
        if (a == 0) t = true; else if (a == 2) t = s->x-- != 0; else if (a == 4) t = s->y-- != 0; else abort();
        if (t) next = n;
        break; }
    case 1: {
        assert(((i >> 5) & 3) == 1);                             // wait pin
        int lvl = (in >> (s->in_base + n)) & 1;
        stall = lvl != ((i >> 7) & 1);
        break; }
    case 2: {
        assert(a == 0);
        if (s->isrc + cnt >= 32 && s->rxn == 8) { stall = true; break; }
        uint32_t v = in >> s->in_base; if (cnt < 32) v &= (1u << cnt) - 1;
        s->isr = cnt == 32 ? v : (s->isr >> cnt) | (v << (32 - cnt)); s->isrc += cnt;
        if (s->isrc >= 32) { s->rx[s->rxn++] = s->isr; s->isr = 0; s->isrc = 0; }
        break; }
    case 3: {
        if (s->osrc >= 32) {                                     // empty: stall, refill below
            stall = true; break; }
        uint32_t v = cnt == 32 ? s->osr : s->osr & ((1u << cnt) - 1);
        s->osr = cnt == 32 ? 0 : s->osr >> cnt; s->osrc += cnt;
        if (a == 0) set_pins(s, s->out_base, s->out_n, v); else if (a == 2) s->y = v; else abort();
        break; }
    case 5:
        assert(a == 0 && (n & 7) == 3); set_pins(s, s->out_base, s->out_n, 0); break;   // mov pins, null
    case 7:
        if (a == 1) s->x = n; else if (a == 2) s->y = n; else abort();
        break;
    default: abort();
    }
    if (!stall) { s->pc = next; s->delay = nd; }
refill:
    if (s->autopull && s->osrc >= 32 && s->txn) {
        s->osr = s->tx[0]; memmove(s->tx, s->tx + 1, 28); s->txn--; s->osrc = 0;
    }
}

// ---- world
#define PI_PS   5000
#define PICO_PS 6667
static uint32_t rnd = 12345;
static uint32_t rng(void) { rnd ^= rnd << 13; rnd ^= rnd >> 17; rnd ^= rnd << 5; return rnd; }
static int32_t sample(uint32_t seq, unsigned f, unsigned ch) {   // known random 24-bit value, never 0
    uint32_t h = (seq * 48 + f) * 2654435761u ^ (ch * 0x9E3779B1u); h ^= h >> 15; h *= 0x85EBCA6Bu; h ^= h >> 13;
    return (int32_t)(h | 0x100u) >> 8;
}

typedef struct {
    const char *name; double ms; int skew_ps;            // link clock later than data (or earlier)
    double starve_at, starve_ms;                          // Pi data stops
    double restart_at;                                    // Pi program restarted mid-block
    double bclk_off_at, bclk_off_ms;
    int flip_every;                                       // damage one word of every nth block
    int expect_bad;                                       // 1: gaps allowed, 0: none
} scen_t;

static int run(const scen_t *sc) {
    static ring_t ring; static uint32_t silence[AMP32_PAYLOAD_WORDS]; static const uint32_t *play[RING_BLOCKS];
    memset(&ring, 0, sizeof ring);
    for (unsigned i = 0; i < RING_BLOCKS; i++) play[i] = silence;
    uint32_t pi_pins = 0, pico_pins = 0;
    sm_t tx = { .prog = link_tx_program_instructions, .wrap_t = link_tx_wrap_target, .wrap = link_tx_wrap, .side_bits = 1,
                .in_base = 0, .out_base = 0, .out_n = 4, .side_base = 4, .autopull = true, .pins = &pi_pins };
    sm_t rx = { .prog = link_rx_program_instructions, .wrap_t = link_rx_wrap_target, .wrap = link_rx_wrap, .in_base = PIN_LINK_D0, .autopush = true, .pins = &pico_pins };
    sm_t td = { .prog = tdm8x4_program_instructions, .wrap_t = tdm8x4_wrap_target, .wrap = tdm8x4_wrap, .side_bits = 2, .side_opt = true,
                .in_base = PIN_BCLK, .out_base = PIN_D1, .out_n = 8, .side_base = PIN_FSYNC, .autopull = true, .pins = &pico_pins };
    sm_reset(&tx); sm_reset(&rx); sm_reset(&td);

    static uint32_t txb[AMP32_TX_WORDS]; static int32_t smp[AMP32_BLOCK_FRAMES * 32];
    uint32_t seq = 0; int txpos = AMP32_TX_WORDS;
    uint32_t done = 0; int tdpos = 0;
    const uint32_t *tdsrc = play[0];
    int rxpos = 0; bool armed = false, ready = false; int lst = 0; int64_t lt = 0; uint32_t resyncs = 0;
    uint32_t rs1 = 0, rs2 = 0, ps1 = 0, ps2 = 0;
    // delay line for the link wires: 0.2 ns steps are not needed, use a small history
    enum { H = 64 }; static uint32_t hist[H]; memset(hist, 0, sizeof hist); int hp = 0;   // one entry per Pi cycle / 5 -> 1 ns
    bool bclk = false; int64_t bhalf = 0, bnext = 40690; int64_t bfall = -1;
    int64_t minlat = 1 << 30, maxlat = 0; uint32_t prevout = 0;
    // DAC model
    int bitpos = -1; uint32_t slotv[8][4]; int64_t frames = 0, good = 0, silent = 0, wrong = 0, syncerr = 0;
    int64_t expseq = -1; int jumps = 0; bool started = false; int64_t holes = 0;

    int64_t end = (int64_t)(sc->ms * 1e9); int64_t tpi = 0, tpc = 1234, tns = 0; bool restarted = false;
    uint32_t pi_out_now = 0;
    int64_t dly_d = 2 + (sc->skew_ps < 0 ? -sc->skew_ps / 1000 : 0), dly_c = 2 + (sc->skew_ps > 0 ? sc->skew_ps / 1000 : 0);

    while (tns < end) {
        int64_t t = tpi < tpc ? tpi : tpc; if (tns < t) t = tns; if (bnext < t) t = bnext;
        if (t == tns) { hist[hp++ % H] = pi_out_now; tns += 1000; if (t != tpi && t != tpc && t != bnext) continue; }
        if (t == bnext) {
            double ms = t / 1e9; bool off = sc->bclk_off_ms && ms >= sc->bclk_off_at && ms < sc->bclk_off_at + sc->bclk_off_ms;
            bhalf++; bnext = (int64_t)((bhalf + 1) * (1e12 / 24576000.0));
            if (off && !bclk) { /* stays low */ }
            else {
                bclk = !bclk;
                if (!bclk) {                             // falling edge: the DAC reads D1..D8 and FSYNC
                    bfall = t;
                    uint32_t v = pico_pins & 0x1FF;
                    if (v & 0x100) { if (bitpos >= 0 && bitpos != 128) syncerr++; bitpos = 0; memset(slotv, 0, sizeof slotv); }
                    else if (bitpos >= 128) { syncerr++; bitpos = -1; }
                    if (bitpos >= 0) {
                        for (int c = 0; c < 8; c++) slotv[c][bitpos / 32] = (slotv[c][bitpos / 32] << 1) | ((v >> c) & 1);
                        if (++bitpos == 128) {           // one frame: silence, or exactly one known frame
                            frames++; int zero = 1;
                            for (int c = 0; c < 8; c++) for (int s = 0; s < 4; s++) if (slotv[c][s]) zero = 0;
                            if (zero) { silent++; if (started) holes++; }
                            else {
                                // Look for the frame: the next one, or a jump of some blocks.
                                int found = 0;
                                for (int64_t k = 0; k < 4000 && !found; k++) {
                                    int64_t e = started ? expseq + k : k; int ok = 1;
                                    for (int c = 0; c < 8 && ok; c++) for (int h = 0; h < 4 && ok; h++)
                                        ok = slotv[c][amp32_channel_slot[h]] == ((uint32_t)sample((uint32_t)(e / 48), (unsigned)(e % 48), (unsigned)(c * 4 + h)) & 0xFFFFFF) << 8;
                                    if (ok) { found = 1; if (started && k) jumps++; expseq = e + 1; }
                                }
                                if (found) { good++; started = true; } else wrong++;
                            }
                        }
                    }
                }
            }
        }
        if (t == tpi) {
            tpi += PI_PS;
            pi_out_now = pi_pins;                        // outputs change one cycle later
            double ms = t / 1e9;
            if (sc->restart_at && !restarted && ms >= sc->restart_at) { restarted = true; sm_reset(&tx); tx.txn = 0; txpos = AMP32_TX_WORDS; pi_pins = 0; }
            bool starve = sc->starve_ms && ms >= sc->starve_at && ms < sc->starve_at + sc->starve_ms;
            if (tx.txn < 8 && !starve) {
                if (txpos == AMP32_TX_WORDS) {
                    for (unsigned f = 0; f < 48; f++) for (unsigned c = 0; c < 32; c++) smp[f * 32 + c] = sample(seq, f, c);
                    amp32_build_block(txb, smp, seq, 0, 0);
                    if (sc->flip_every && seq % sc->flip_every == (unsigned)sc->flip_every - 1) txb[1 + rng() % AMP32_BLOCK_WORDS] ^= 1u << (rng() % 32);
                    seq++; txpos = 0;
                }
                tx.tx[tx.txn++] = txb[txpos++];
            }
            rs2 = rs1; rs1 = ready;
            sm_step(&tx, rs2);
        }
        if (t == tpc) {
            tpc += PICO_PS;
            if (((pico_pins ^ prevout) & 0x1FF) && bfall >= 0) {
                int64_t l = t - bfall; if (l < minlat) minlat = l; if (l > maxlat && !sc->bclk_off_ms) maxlat = l;
            }
            prevout = pico_pins;
            uint32_t wire = (hist[(hp - dly_d) & (H - 1)] & 15) | (hist[(hp - dly_c) & (H - 1)] & 16);
            ps2 = ps1; ps1 = (wire << PIN_LINK_D0) | ((uint32_t)bclk << PIN_BCLK);
            sm_step(&rx, ps2);
            sm_step(&td, ps2 >> 0);
            // DMA models
            if (rx.rxn && armed && rxpos < (int)AMP32_BLOCK_WORDS) { ((uint32_t *)ring_rx_buffer(&ring))[rxpos++] = rx.rx[0]; memmove(rx.rx, rx.rx + 1, 28); rx.rxn--; }
            if (td.txn < 8) {
                td.tx[td.txn++] = tdsrc[tdpos++];
                if (tdpos == (int)AMP32_PAYLOAD_WORDS) { tdpos = 0; tdsrc = play[(done + 1) % RING_BLOCKS]; ring_slot_done(play, silence, done); done++; }
            }
            // main loop model, as link_poll() in main.c
            if (lst == 0) { if (t - lt > 2000000000ll) { sm_reset(&rx); rx.rxn = 0; armed = false; lst = 2; } }
            else if (lst == 1) {
                if (rxpos == (int)AMP32_BLOCK_WORDS) {
                    ready = false; armed = false; lt = t;
                    const amp32_block_t *b = ring_rx_buffer(&ring);
                    bool ok = amp32_crc32((const uint32_t *)b, AMP32_CRC_WORDS) == b->crc;
                    ring_accept(&ring, play, silence, done, ok);
                    if (ok) lst = 2; else { resyncs++; lst = 0; }
                } else if (t - lt > 10000000000ll) { ready = false; lt = t; resyncs++; lst = 0; }
            } else {
                ring_check_underrun(&ring, done);
                if (t - lt >= 2000000 && ring_has_room(&ring, done)) { rxpos = 0; armed = true; ready = true; lt = t; lst = 1; }
            }
        }
    }
    int ok = wrong == 0 && syncerr == 0 && good > 1000;
    if (!sc->expect_bad) ok = ok && holes == 0 && jumps == 0 && ring.crc_errors == 0 && ring.underruns == 0;
    if (sc->flip_every) ok = ok && ring.crc_errors > 0;
    // The last part must play: the link recovered.
    if (sc->expect_bad) ok = ok && ring.running;
    printf("%-34s %s  frames %lld good, %lld silent, %lld wrong; fsync errors %lld; crc %u, underruns %u, resyncs %u; BCLK fall to data %.1f..%.1f ns\n",
           sc->name, ok ? "PASS" : "FAIL", (long long)good, (long long)silent, (long long)wrong, (long long)syncerr,
           ring.crc_errors, ring.underruns, resyncs, minlat / 1e3, maxlat / 1e3);
    return !ok;
}

int main(void) {
    amp32_crc32_init();
    const scen_t s[] = {
        { .name = "steady 200 ms", .ms = 200 },
        { .name = "clock 4 ns late", .ms = 60, .skew_ps = 4000 },
        { .name = "clock 4 ns early", .ms = 60, .skew_ps = -4000 },
        { .name = "Pi late 10 ms (queue covers it)", .ms = 120, .starve_at = 60.1, .starve_ms = 9 },
        { .name = "Pi stops 60 ms mid-block", .ms = 200, .starve_at = 60.1, .starve_ms = 60, .expect_bad = 1 },
        { .name = "Pi program restarted mid-block", .ms = 200, .restart_at = 60.05, .expect_bad = 1 },
        { .name = "BCLK stops for 5 ms", .ms = 120, .bclk_off_at = 60, .bclk_off_ms = 5 },
        { .name = "damaged words on the link", .ms = 200, .flip_every = 40, .expect_bad = 1 },
    };
    int bad = 0;
    for (unsigned i = 0; i < sizeof s / sizeof s[0]; i++) bad += run(&s[i]);
    printf("%s\n", bad ? "PIO TESTS FAIL" : "PIO TESTS PASS");
    return bad != 0;
}
