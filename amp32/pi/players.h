// Runs one Squeezelite per player and collects their audio.
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef AMP32_PLAYERS_H
#define AMP32_PLAYERS_H
#include <stdbool.h>
#include "config.h"
#include "amp32_proto.h"

#define PL_FRAME        8u                       // stereo, 32 bit
#define PL_RING_FRAMES  4096u                    // 43 ms
#define PL_START_FRAMES 2880u                    // 30 ms in the queue before a player is heard
#define PL_PIPE_BYTES   16384                    // 21 ms

typedef struct {
    int fd, log, pid;                                // log: its messages
    char text[256]; size_t text_n;
    double retry_at; bool running;
    unsigned char buf[PL_RING_FRAMES * PL_FRAME]; size_t rd, n;    // bytes
    unsigned long underruns, starts;
    bool sound;                                     // the last block was not silent
} player_t;

// Pure queue functions, also used by the tests.
void player_fill(player_t *p);                              // takes what the pipe has, never waits
void player_take(player_t *p, float *out);                  // one block into out[0], out[1] of each 32-channel frame

int  players_start(const cfg_t *c, const char *program);    // 0 = ok
void players_read(float *x);                                // one block for all players
void players_check(double now);                             // restarts programs that stopped
void players_stop(void);
const player_t *players_get(int i);
int  players_command(int i);                                // the next command from Music Assistant: s u p q, or 0. Call it often
void players_hold(bool on);                                 // true = leave the audio in the pipes, so the programs wait
#endif
