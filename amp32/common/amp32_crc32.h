// zlib CRC-32, four bytes at a time. Input is whole little-endian words.
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef AMP32_CRC32_H
#define AMP32_CRC32_H
#include <stdint.h>
#include <stddef.h>

static uint32_t amp32_crc_table[4][256];

static inline void amp32_crc32_init(void) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ ((c & 1u) ? 0xEDB88320u : 0u);
        amp32_crc_table[0][i] = c;
    }
    for (int t = 1; t < 4; t++)
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t p = amp32_crc_table[t - 1][i];
            amp32_crc_table[t][i] = (p >> 8) ^ amp32_crc_table[0][p & 0xFFu];
        }
}

static inline uint32_t amp32_crc32(const uint32_t *w, size_t words) {
    uint32_t c = 0xFFFFFFFFu;
    while (words--) {
        c ^= *w++;
        c = amp32_crc_table[3][c & 0xFFu] ^ amp32_crc_table[2][(c >> 8) & 0xFFu] ^
            amp32_crc_table[1][(c >> 16) & 0xFFu] ^ amp32_crc_table[0][c >> 24];
    }
    return ~c;
}
#endif
