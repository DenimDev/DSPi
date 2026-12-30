// SPDX-License-Identifier: GPL-3.0-or-later
#include "autopower.h"

bool play_command(play_watch_t *w, char cmd, double t) {
    if (cmd == 'p' || cmd == 'q') { if (!w->stopped) { w->stopped = true; w->stopped_at = t; } return false; }
    if (cmd != 's' && cmd != 'u') return false;
    double last = w->sound_at > w->play_at ? w->sound_at : w->play_at;
    bool start = (w->stopped && t - w->stopped_at >= PW_STOPPED) || t - last >= PW_QUIET;
    w->stopped = false; w->play_at = t;
    return start && t >= PW_IGNORE;
}
void play_sound(play_watch_t *w, double t) { w->sound_at = t; }
bool play_active(const play_watch_t *w, double t) { return w->sound_at > 0 && t - w->sound_at < PW_PLAYING; }

void autopower_clear(autopower_t *a) { a->blocked = false; }

int autopower(autopower_t *a, const ap_amp_t *amp, bool play, bool sound, bool auto_on, double off_min, double t) {
    int s = amp->state, r = 0;
    if (play) a->play_at = t;
    if (play || sound) a->active_at = t;

    // Did it go off without being told to?
    if (s != a->last) {
        if (s == AP_FAILED) a->blocked = true;
        if (s == AP_ON) { a->blocked = false; a->active_at = t; }
        if (s == AP_OFF) a->off_since = t;
    }
    if (s == AP_ON || s == AP_RISING) a->was_up = true;
    if (s == AP_STOPPING) a->was_up = false;
    if (s == AP_OFF && a->was_up && t - a->off_since >= 2) { a->was_up = false; a->blocked = true; }
    if (amp->trip) a->blocked = true;

    bool fresh = a->play_at > 0 && (play || t - a->play_at < AP_LATE);
    if (fresh && auto_on && !a->blocked && !a->hold) {
        bool off = s == AP_OFF || s == AP_FAILED || s == AP_STOPPING;
        if (off) r = 1;
        if (off || s == AP_WAKING || s == AP_RISING) { a->hold = true; a->hold_at = t; a->play_at = 0; }
    }
    if (!(s == AP_ON && amp->ready)) a->ready_at = t;
    if (a->hold) {
        bool gave_up = a->blocked || (t - a->hold_at > 3 && (s == AP_OFF || s == AP_FAILED || s == AP_UNKNOWN)) || t - a->hold_at > AP_HOLD_MAX;
        if (gave_up || t - a->ready_at >= AP_SETTLE) a->hold = false;
        a->active_at = t;
    }
    if (s == AP_ON && off_min > 0 && t - a->active_at >= off_min * 60) { a->active_at = t; r = -1; }
    a->last = s;
    return r;
}
