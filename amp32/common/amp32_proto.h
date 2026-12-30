// AMP32 link and TDM format, shared by the Pi 5, the Pico 2 and the tests.
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef AMP32_PROTO_H
#define AMP32_PROTO_H
#include <stdint.h>
#include <stddef.h>

#define AMP32_RATE            96000u
#define AMP32_CARDS           8u      // one TDM data line per card
#define AMP32_SLOTS           4u      // TDM slots per line
#define AMP32_CHANNELS        (AMP32_CARDS * AMP32_SLOTS)
#define AMP32_SAMPLE_BITS     24u     // sent in 32-bit slots; the Pico adds 8 zero bits
#define AMP32_BLOCK_FRAMES    48u     // 0.5 ms

// One byte per BCLK: bit n = card n + 1. Four data bytes per 32-bit word,
// first BCLK in the lowest byte.
#define AMP32_FRAME_WORDS     (AMP32_SLOTS * AMP32_SAMPLE_BITS / 4u)                 // 24
#define AMP32_PAYLOAD_WORDS   (AMP32_BLOCK_FRAMES * AMP32_FRAME_WORDS)               // 1152
#define AMP32_HEADER_WORDS    4u      // magic, sequence, flags, no_test
#define AMP32_BLOCK_WORDS     (AMP32_HEADER_WORDS + AMP32_PAYLOAD_WORDS + 1u)        // + CRC-32
#define AMP32_CRC_WORDS       (AMP32_BLOCK_WORDS - 1u)

// The Pi puts this word in front of each block. Its PIO program uses it as the
// nibble count and does not send it.
#define AMP32_NIBBLE_COUNT    (AMP32_BLOCK_WORDS * 8u - 1u)
#define AMP32_TX_WORDS        (AMP32_BLOCK_WORDS + 1u)

#define AMP32_MAGIC           0x32504D41u   // "AMP2"
#define AMP32_FLAG_TEST       1u            // payload is the fixed test pattern
// Bits 8 to 15: cards 1 to 8 of type TAS6884, where slot n is channel n. The Pico only switches a card
// on when this fits the card in the slot.
#define AMP32_FLAG_TAS(cards)      ((uint32_t)(cards) << 8)
#define AMP32_FLAG_TAS_MASK(flags) ((uint8_t)((flags) >> 8))

// Commands to the Pico, in every block of the player. Bits 16 to 23: cards to switch on.
#define AMP32_FLAG_CTL        2u            // the command bits count
#define AMP32_FLAG_BYE        4u            // the Pi has shut down or does not need to: power may go off
// Power requests. Only the change from 0 to 1 counts, seen by a Pico that has already run,
// so a restart on either side never switches the amplifier on.
#define AMP32_FLAG_POWER_ON   8u
#define AMP32_FLAG_POWER_OFF 16u
#define AMP32_FLAG_ON(cards)       ((uint32_t)(cards) << 16)
#define AMP32_FLAG_ON_MASK(flags)  ((uint8_t)((flags) >> 16))

typedef struct {
    uint32_t magic, seq, flags;
    uint32_t no_test;                       // bit n = output n (0 = card 1 channel 1) may play although the speaker test found no speaker
    uint32_t payload[AMP32_PAYLOAD_WORDS];
    uint32_t crc;                           // zlib CRC-32 of everything before it
} amp32_block_t;
_Static_assert(sizeof(amp32_block_t) == AMP32_BLOCK_WORDS * 4u, "block layout");

// Test pattern: a different 24-bit value in every channel, never 0.
static inline uint32_t amp32_test_sample(unsigned card, unsigned slot) {
    return 0xA00005u | (card << 16) | (slot << 12) | ((card ^ 7u) << 8) | ((slot + 1u) << 4);
}
#endif
