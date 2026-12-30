// Turns 32 channels of 24-bit samples into link words (see amp32_proto.h).
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef AMP32_PACK_H
#define AMP32_PACK_H
#include <string.h>
#include "amp32_proto.h"
#include "amp32_crc32.h"

// TDM slot of each card channel, for cards with TAD5242 DACs (TPA3255, AS2). The card's first DAC (channels 1, 2) plays the last
// two slots and passes the first two to the second DAC (channels 3, 4).
// For TAS6884 cards we send channel n in slot n, and their driver must set them up for that. AMP32_FLAG_TAS tells which cards those are.
static const uint8_t amp32_channel_slot[AMP32_SLOTS] = { 2, 3, 0, 1 };

// 8 x 8 bit transpose: bit r*8+c moves to c*8+r.
static inline uint64_t amp32_transpose8(uint64_t x) {
    uint64_t t;
    t = (x ^ (x >> 7)) & 0x00AA00AA00AA00AAull;  x ^= t ^ (t << 7);
    t = (x ^ (x >> 14)) & 0x0000CCCC0000CCCCull; x ^= t ^ (t << 14);
    t = (x ^ (x >> 28)) & 0x00000000F0F0F0F0ull; x ^= t ^ (t << 28);
    return x;
}

// slots[card][slot]: 24-bit value in the low bits. out: 96 bytes.
static inline void amp32_pack_frame(int32_t slots[AMP32_CARDS][AMP32_SLOTS], uint8_t *out) {
    for (unsigned s = 0; s < AMP32_SLOTS; s++)
        for (int shift = 16; shift >= 0; shift -= 8) {
            uint64_t x = 0;
            for (unsigned c = 0; c < AMP32_CARDS; c++)
                x |= (uint64_t)(((uint32_t)slots[c][s] >> shift) & 0xFFu) << (8 * c);
            x = amp32_transpose8(x);
            for (int b = 7; b >= 0; b--) *out++ = (uint8_t)(x >> (8 * b));   // MSB first
        }
}

// samples: frame order, channel 0 = card 1 channel 1. Fills one transmit block.
static inline void amp32_build_block(uint32_t tx[AMP32_TX_WORDS], const int32_t *samples,
                                     uint32_t seq, uint32_t flags, uint32_t no_test) {
    tx[0] = AMP32_NIBBLE_COUNT;
    amp32_block_t *b = (amp32_block_t *)&tx[1];
    b->magic = AMP32_MAGIC; b->seq = seq; b->flags = flags; b->no_test = no_test;
    for (unsigned f = 0; f < AMP32_BLOCK_FRAMES; f++) {
        int32_t sl[AMP32_CARDS][AMP32_SLOTS];
        for (unsigned c = 0; c < AMP32_CARDS; c++)
            for (unsigned k = 0; k < AMP32_SLOTS; k++)
                sl[c][(AMP32_FLAG_TAS_MASK(flags) >> c) & 1u ? k : amp32_channel_slot[k]] = samples[f * AMP32_CHANNELS + c * AMP32_SLOTS + k];
        uint8_t bytes[AMP32_FRAME_WORDS * 4];
        amp32_pack_frame(sl, bytes);
        memcpy(&b->payload[f * AMP32_FRAME_WORDS], bytes, sizeof bytes);
    }
    b->crc = amp32_crc32(&tx[1], AMP32_CRC_WORDS);
}
#endif
