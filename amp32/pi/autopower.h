// Decides when the amplifier switches on and off by itself. No hardware access.
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef AMP32_AUTOPOWER_H
#define AMP32_AUTOPOWER_H
#include <stdbool.h>

// ---- One player: did somebody tell it to play?
// Music Assistant sends s and u for play, p for pause and q for stop. Skipping a track also sends q and s, at the
// same moment. That must not switch on an amplifier that somebody has just switched off.
#define PW_IGNORE   30.0     // after a start of the program: Music Assistant may go on with what it did before
#define PW_STOPPED   1.0     // a play command counts after a pause or stop of at least this long
#define PW_QUIET    10.0     // ... or after this long without sound
#define PW_PLAYING   3.0
typedef struct { bool stopped; double stopped_at, sound_at, play_at; } play_watch_t;
bool play_command(play_watch_t *w, char cmd, double t);     // true = a new start
void play_sound(play_watch_t *w, double t);                 // there is sound now
bool play_active(const play_watch_t *w, double t);

// ---- The amplifier
enum { AP_UNKNOWN, AP_OFF, AP_FAILED, AP_WAKING, AP_RISING, AP_ON, AP_STOPPING };   // RISING: it has power, but the cards are not on
typedef struct {
    int state;
    bool ready;              // all cards that should be on are on and have finished their start
    bool trip;               // overvoltage protection
} ap_amp_t;

#define AP_SETTLE     0.6    // after the last card is ready
#define AP_HOLD_MAX  15.0
#define AP_LATE       0.7    // the state is up to 0.5 s old
typedef struct {
    bool hold;               // keep the players waiting, so that the start of the music is not lost
    bool blocked;            // a protection switched it off, or it did not start: only a person may switch it on
    // internal
    int last;
    bool was_up;
    double off_since, hold_at, ready_at, play_at, active_at;
} autopower_t;

// t: seconds since the program started. Returns 1 = switch on, -1 = switch off, 0 = nothing.
int  autopower(autopower_t *a, const ap_amp_t *amp, bool play, bool sound, bool auto_on, double auto_off_min, double t);
void autopower_clear(autopower_t *a);                       // a person has cleared the fault or switched on
#endif
