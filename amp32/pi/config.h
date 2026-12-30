// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef AMP32_CONFIG_H
#define AMP32_CONFIG_H
#include "dsp.h"
#define CFG_MAX_PLAYERS (AMP32_CHANNELS / 2)
typedef struct { char name[32], id[32]; } cfg_player_t;   // stereo: inputs 2n-1 and 2n. id: what Music Assistant knows it by
enum { DRV_NONE, DRV_FULL, DRV_WOOFER, DRV_SUB, DRV_MID, DRV_TWEETER };
typedef struct { int line; uint8_t driver, hp_order; double hp_hz, limit_db;
                double min_hz, min_slope, max_limit; } cfg_guard_t;     // min_hz 0 = no protection
typedef struct { int n_players; uint8_t tas;         // tas: cards of type TAS6884, bit 0 = card 1
                uint32_t no_test;           // outputs whose speaker test is off, see amp32_proto.h
                bool auto_on; double auto_off;       // auto_off: minutes, 0 = never
                bool mute;                  // mute: all outputs. Already in dsp_t
                cfg_player_t player[CFG_MAX_PLAYERS];
                char server[64];       // Music Assistant address, empty = find it on the network
                cfg_guard_t guard[AMP32_CHANNELS]; }
               cfg_t;
// Reads a configuration. On any error d is not valid, err holds the reason, returns -1.
int config_load(const char *path, cfg_t *c, dsp_t *d, char *err, size_t n);
#endif
