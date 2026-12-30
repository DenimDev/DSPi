// Configuration file reader. See example.conf.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "config.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char *w[16]; int n; } words_t;

static int fail(char *err, size_t n, int line, const char *f, ...) {
    va_list a; va_start(a, f);
    int k = snprintf(err, n, "line %d: ", line);
    if (k > 0 && (size_t)k < n) vsnprintf(err + k, n - (size_t)k, f, a);
    va_end(a);
    return -1;
}
static bool num(const char *s, double *v) { char *e; *v = strtod(s, &e); return e != s && !*e && isfinite(*v); }
static double db(double v) { return pow(10, v / 20); }

static words_t split(char *s) {                     // "quoted words" may hold spaces
    words_t w = { .n = 0 };
    while (*s) {
        while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') s++;
        if (!*s || *s == '#') break;
        if (w.n == 16) { w.n = 17; break; }
        if (*s == '"') { w.w[w.n++] = ++s; while (*s && *s != '"') s++; }
        else { w.w[w.n++] = s; while (*s && !strchr(" \t\r\n", *s)) s++; }
        if (*s) *s++ = 0;
    }
    return w;
}

// The rules that protect a speaker. They hold for every configuration, wherever it comes from.
static int guard(const cfg_guard_t *g, const dsp_out_t *o, char *err, size_t en) {
#define NO(...) return fail(err, en, g->line, __VA_ARGS__)
    if (g->driver == DRV_TWEETER && !g->min_hz) NO("output \"%s\": a tweeter needs a protect line", o->name);
    if (!g->min_hz) return 0;
    if (!g->hp_hz) NO("output \"%s\": protect needs a highpass", o->name);
    if (g->hp_hz < g->min_hz) NO("output \"%s\": the highpass is at %g Hz, below the protected %g Hz", o->name, g->hp_hz, g->min_hz);
    if (g->hp_order * 6 < g->min_slope) NO("output \"%s\": the highpass has %d dB per octave, and protect asks for %g", o->name, g->hp_order * 6, g->min_slope);
    if (g->limit_db > g->max_limit) NO("output \"%s\": the limit is %g dB, above the protected %g dB", o->name, g->limit_db, g->max_limit);
    // An equaliser boost must not undo the highpass: at least half the slope must remain.
    for (double f = g->min_hz / 2; f >= 5; f /= 1.02)
        if (dsp_level_db(o, f) > -0.5 * g->min_slope * log2(g->min_hz / f)) NO("output \"%s\": the equaliser lets too much through at %.0f Hz", o->name, f);
#undef NO
    return 0;
}

int config_load(const char *path, cfg_t *c, dsp_t *d, char *err, size_t en) {
    FILE *f = fopen(path, "r");
    if (!f) { snprintf(err, en, "cannot open %s", path); return -1; }
    memset(c, 0, sizeof *c); c->auto_on = true; c->auto_off = 20;
    cfg_guard_t *gd = NULL; unsigned seen = 0; bool all_mute = false;
    dsp_init(d);
    char buf[512]; int ln = 0, rc = 0; unsigned cards = 0; dsp_out_t *o = NULL;
#define BAD(...) { rc = fail(err, en, ln, __VA_ARGS__); break; }
    while (fgets(buf, sizeof buf, f)) {
        ln++;
        words_t w = split(buf);
        if (!w.n) continue;
        if (w.n > 16) BAD("too many words")
        const char *k = w.w[0]; double a, b, g;
        if (!strcmp(k, "player")) {
            // player "name" ["id"]. The id is the first name, for a player that was renamed.
            if (w.n < 2 || w.n > 3 || c->n_players == CFG_MAX_PLAYERS) BAD("player \"name\", at most %u players", CFG_MAX_PLAYERS)
            const char *id = w.w[w.n - 1];
            int p = 0; while (p < c->n_players && strcmp(c->player[p].name, w.w[1]) && strcmp(c->player[p].id, id)) p++;
            if (p < c->n_players || !*w.w[1] || !*id || *w.w[1] == '-' || strlen(w.w[1]) > 31 || strlen(id) > 31) BAD("every player needs its own name, at most 31 bytes")
            snprintf(c->player[c->n_players].name, 32, "%s", w.w[1]);
            snprintf(c->player[c->n_players++].id, 32, "%s", id);
            continue;
        }
        if (!strcmp(k, "server")) {
            if (w.n != 2 || c->server[0] || !*w.w[1] || strlen(w.w[1]) > 63 || w.w[1][0] == '-') BAD("server <address of Music Assistant>, once")
            snprintf(c->server, sizeof c->server, "%s", w.w[1]);
            continue;
        }
        if (!strcmp(k, "auto_on")) {
            if (w.n != 2 || (strcmp(w.w[1], "yes") && strcmp(w.w[1], "no"))) BAD("auto_on yes|no")
            c->auto_on = !strcmp(w.w[1], "yes");
            continue;
        }
        if (!strcmp(k, "auto_off")) {
            bool never = w.n == 2 && !strcmp(w.w[1], "never"); a = 0;
            if (!never && (w.n != 2 || !num(w.w[1], &a) || a < 5 || a > 1440)) BAD("auto_off <minutes, 5 to 1440>|never")
            c->auto_off = a;
            continue;
        }
        if (!strcmp(k, "mute_all")) { all_mute = c->mute = true; continue; }
        if (!strcmp(k, "card")) {
            // card <1-8> tas6884|tpa3255|as2
            bool t = w.n == 3 && !strcmp(w.w[2], "tas6884");
            if (w.n != 3 || !num(w.w[1], &a) || a < 1 || a > 8 || a != floor(a) || !(t || !strcmp(w.w[2], "tpa3255") || !strcmp(w.w[2], "as2")))
                BAD("card <1-8> tas6884|tpa3255|as2")
            if (cards & (1u << ((int)a - 1))) BAD("card %s is there twice", w.w[1])
            cards |= 1u << ((int)a - 1);
            if (t) c->tas |= (uint8_t)(1u << ((int)a - 1));
            continue;
        }
        if (!strcmp(k, "output")) {
            // output <card>.<channel> "name"
            char *e; long card = strtol(w.n > 1 ? w.w[1] : "", &e, 10), ch = *e == '.' ? strtol(e + 1, &e, 10) : 0;
            if (w.n != 3 || *e || card < 1 || card > 8 || ch < 1 || ch > 4) BAD("output <card 1-8>.<channel 1-4> \"name\"")
            o = &d->out[(card - 1) * 4 + ch - 1];
            if (o->used) BAD("output %s is there twice", w.w[1])
            if (strlen(w.w[2]) > 31) BAD("the name of an output has at most 31 bytes")
            gd = &c->guard[(card - 1) * 4 + ch - 1]; gd->line = ln; seen = 0;
            o->used = true; snprintf(o->name, sizeof o->name, "%s", w.w[2]);
            continue;
        }
        if (!o) BAD("\"%s\" must come after an output line", k)
        static const char *const once[] = { "highpass", "lowpass", "gain", "invert", "limit", "delay", "mute", "trim", "driver", "protect", "room", "speaker", "speaker_test" };
        unsigned nth = 0; while (nth < 13 && strcmp(k, once[nth])) nth++;
        if (nth < 13 && (seen & (1u << nth))) BAD("\"%s\" is there twice for this output", k)
        if (nth < 13) seen |= 1u << nth;
        if (!strcmp(k, "from")) {
            // from "player" left|right|mono [gain dB]
            int p = 0;
            while (w.n > 1 && p < c->n_players && strcmp(c->player[p].name, w.w[1])) p++;
            bool l = w.n > 2 && !strcmp(w.w[2], "left"), r = w.n > 2 && !strcmp(w.w[2], "right"), m = w.n > 2 && !strcmp(w.w[2], "mono");
            a = 0;
            if (w.n < 3 || w.n > 4 || !(l || r || m) || (w.n == 4 && (!num(w.w[3], &a) || a > 12 || a < -80))) BAD("from \"player\" left|right|mono [dB]")
            if (p == c->n_players) BAD("no player called \"%s\"", w.w[1])
            if (o->n_src + (m ? 2 : 1) > DSP_MAX_SOURCES) BAD("too many sources")
            if (l || m) { o->src[o->n_src] = (uint8_t)(2 * p); o->src_gain[o->n_src++] = db(a) * (m ? 0.5 : 1); }
            if (r || m) { o->src[o->n_src] = (uint8_t)(2 * p + 1); o->src_gain[o->n_src++] = db(a) * (m ? 0.5 : 1); }
        } else if (!strcmp(k, "highpass") || !strcmp(k, "lowpass")) {
            // highpass|lowpass lr4 2000
            const char *t = w.n == 3 ? w.w[1] : "?";
            xover_family_t fam = !strncmp(t, "lr", 2) ? X_LINKWITZ : !strncmp(t, "bw", 2) ? X_BUTTERWORTH : X_BESSEL;
            biquad_t s[8]; int n = -1;
            if (w.n == 3 && num(w.w[2], &a) && (fam != X_BESSEL || !strncmp(t, "be", 2)) && strlen(t) == 3)
                n = dsp_crossover(s, fam, t[2] - '0', *k == 'h', a);
            if (n < 0) BAD("%s lr2|lr4|lr6|lr8|bw1..bw8|be2|be4|be6|be8 <Hz>", k)
            if (o->n_sec + n > DSP_MAX_SECTIONS) BAD("too many filters on this output")
            if (*k == 'h') { gd->hp_hz = a; gd->hp_order = (uint8_t)(t[2] - '0'); }
            memcpy(&o->sec[o->n_sec], s, (size_t)n * sizeof *s); o->n_sec += n;
        } else if (!strcmp(k, "eq")) {
            // eq peak|lowshelf|highshelf|notch|allpass <Hz> <Q> [dB]
            static const struct { const char *n; filter_type_t t; } types[] = {
                { "peak", F_PEAK }, { "lowshelf", F_LOWSHELF }, { "highshelf", F_HIGHSHELF }, { "notch", F_NOTCH }, { "allpass", F_ALLPASS } };
            unsigned t = 0; while (t < 5 && (w.n < 2 || strcmp(types[t].n, w.w[1]))) t++;
            biquad_t s; g = 0;
            if (t == 5 || w.n < 4 || w.n > 5 || !num(w.w[2], &a) || !num(w.w[3], &b) || (w.n == 5 && !num(w.w[4], &g)) ||
                dsp_filter(&s, types[t].t, a, b, g) < 0) BAD("eq peak|lowshelf|highshelf|notch|allpass <Hz> <Q> [dB]")
            if (o->n_sec == DSP_MAX_SECTIONS) BAD("too many filters on this output")
            o->sec[o->n_sec++] = s;
        } else if (!strcmp(k, "gain")) {
            if (w.n != 2 || !num(w.w[1], &a) || a > 24 || a < -80) BAD("gain <dB, -80 to 24>")
            o->gain = copysign(db(a), o->gain);
        } else if (!strcmp(k, "invert")) o->gain = -fabs(o->gain);
        else if (!strcmp(k, "limit")) {
            if (w.n != 2 || !num(w.w[1], &a) || a > 0 || a < -60) BAD("limit <dB, -60 to 0>")
            o->limit = db(a); gd->limit_db = a;
        } else if (!strcmp(k, "delay")) {
            if (w.n != 2 || !num(w.w[1], &a) || a < 0 || a > 100) BAD("delay <ms, 0 to 100>")
            o->delay = (unsigned)lrint(a * AMP32_RATE / 1000);
        } else if (!strcmp(k, "mute")) o->mute = true;
        else if (!strcmp(k, "room") || !strcmp(k, "speaker")) {      // only for the control interface
            if (w.n != 2 || strlen(w.w[1]) > 31) BAD("%s \"name\", at most 31 bytes", k)
        }
        else if (!strcmp(k, "speaker_test")) {
            if (w.n != 2 || (strcmp(w.w[1], "on") && strcmp(w.w[1], "off"))) BAD("speaker_test on|off")
            if (!strcmp(w.w[1], "off")) c->no_test |= 1u << (o - d->out);
        }
        else if (!strcmp(k, "trim")) {
            if (w.n != 2 || !num(w.w[1], &a) || a > 0 || a < -60) BAD("trim <dB, -60 to 0>")
            o->trim = db(a);
        } else if (!strcmp(k, "driver")) {
            static const char *const dn[] = { "", "full", "woofer", "sub", "mid", "tweeter" };
            unsigned t = 1; while (t < 6 && (w.n != 2 || strcmp(dn[t], w.w[1]))) t++;
            if (t == 6) BAD("driver full|woofer|sub|mid|tweeter")
            gd->driver = (uint8_t)t;
        } else if (!strcmp(k, "protect")) {
            if (w.n != 4 || !num(w.w[1], &a) || !num(w.w[2], &b) || !num(w.w[3], &g) || a < 20 || a > 20000 || b < 12 || b > 48 || g > 0 || g < -60)
                BAD("protect <lowest highpass, 20 to 20000 Hz> <lowest slope, 12 to 48 dB per octave> <highest limit, dB>")
            gd->min_hz = a; gd->min_slope = b; gd->max_limit = g;
        } else BAD("unknown word \"%s\"", k)
    }
#undef BAD
    fclose(f);
    for (unsigned i = 0; i < AMP32_CHANNELS && !rc; i++) if (d->out[i].used) rc = guard(&c->guard[i], &d->out[i], err, en);
    for (unsigned i = 0; i < AMP32_CHANNELS && !rc; i++) {
        if ((c->no_test >> i & 1) && !(c->tas >> i / 4 & 1)) rc = fail(err, en, c->guard[i].line, "output \"%s\": only a tas6884 card has a speaker test", d->out[i].name);
        d->out[i].card_test = (uint8_t)(c->no_test >> i / 4 * 4 & 0xF);
    }
    for (unsigned i = 0; i < AMP32_CHANNELS; i++) d->out[i].mute |= all_mute;
    if (rc) dsp_init(d);                            // no half-read crossover may play
    return rc;
}
