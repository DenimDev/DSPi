// Block queue between the link receiver and the TDM output. No hardware access,
// so the tests can run it on a PC.
//
// The TDM DMA walks play[] for ever. Every entry points to a block of samples or
// to silence. "done" counts blocks that finished playing: slot done plays now and
// slot done + 1 may already be fetched, so a new block goes to done + 2 or later.
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef AMP32_RING_H
#define AMP32_RING_H
#include <stdbool.h>
#include "amp32_proto.h"

#define RING_BLOCKS   64u     // power of two: 32 ms
#define RING_PREFILL  32u     // blocks of silence before playing starts: 16 ms

typedef struct {
    amp32_block_t buf[RING_BLOCKS];
    uint32_t rx;              // next receive buffer
    uint32_t wr;              // next play slot
    uint32_t next_seq;
    bool     running;
    uint32_t good, crc_errors, seq_gaps, underruns;
} ring_t;

static inline amp32_block_t *ring_rx_buffer(ring_t *r) { return &r->buf[r->rx % RING_BLOCKS]; }

// Room for one more block? If not, READY stays low and the Pi waits.
static inline bool ring_has_room(const ring_t *r, uint32_t done) {
    return !r->running || (int32_t)(r->wr - done) < (int32_t)(RING_BLOCKS - 2u);
}

// The queue ran dry: stop, so that the next block starts a new prefill.
static inline void ring_check_underrun(ring_t *r, uint32_t done) {
    if (r->running && (int32_t)(r->wr - done) < 2) { r->running = false; r->underruns++; }
}

// A block arrived. crc_ok is the result of the check. A bad block plays as silence.
static inline void ring_accept(ring_t *r, const uint32_t **play, const uint32_t *silence,
                               uint32_t done, bool crc_ok) {
    amp32_block_t *b = ring_rx_buffer(r);
    bool ok = crc_ok && b->magic == AMP32_MAGIC;
    ring_check_underrun(r, done);
    if (!ok) {
        r->crc_errors++;
        if (r->running) { play[r->wr % RING_BLOCKS] = silence; r->wr++; r->next_seq++; }
        return;                                  // same buffer is used again
    }
    if (!r->running) { r->wr = done + RING_PREFILL; r->running = true; }
    else if (b->seq != r->next_seq) r->seq_gaps++;
    play[r->wr % RING_BLOCKS] = b->payload;
    r->wr++; r->rx++; r->good++;
    r->next_seq = b->seq + 1u;
}

// Slot "done" has finished: make it silent, so an old block is not played again.
static inline void ring_slot_done(const uint32_t **play, const uint32_t *silence, uint32_t done) {
    play[done % RING_BLOCKS] = silence;
}
#endif
