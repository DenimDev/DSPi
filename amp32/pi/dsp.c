// SPDX-License-Identifier: GPL-3.0-or-later
// The filter formulas and Bessel tables follow DSPi (firmware/DSPi/dsp_pipeline.c, crossover.c).
#include "dsp.h"
#include <complex.h>
#include <math.h>
#include <string.h>

#define FS ((double)AMP32_RATE)
#define FADE (1 / (0.01 * FS))                         // silence to full level in 10 ms

void dsp_init(dsp_t *d) {
    memset(d, 0, sizeof *d);
    for (unsigned i = 0; i < DSP_CH; i++) { d->out[i].gain = 1; d->out[i].limit = 1; d->out[i].lim_gain = d->out[i].trim = d->out[i].level = 1; }
    d->lim_release = 1 - exp(-1 / (0.1 * FS));      // 100 ms
}

int dsp_filter(biquad_t *s, filter_type_t t, double freq, double q, double db) {
    if (!(freq >= 10 && freq <= FS * 0.45) || !(q >= 0.1 && q <= 20) || !(fabs(db) <= 30)) return -1;
    double A = pow(10, db / 40), w = 2 * M_PI * freq / FS, c = cos(w), al = sin(w) / (2 * q), r = 2 * sqrt(A) * al;
    double b0, b1, b2, a0, a1, a2;
    switch (t) {
    case F_LOWPASS:  b0 = b2 = (1 - c) / 2; b1 = 1 - c; a0 = 1 + al; a1 = -2 * c; a2 = 1 - al; break;
    case F_HIGHPASS: b0 = b2 = (1 + c) / 2; b1 = -(1 + c); a0 = 1 + al; a1 = -2 * c; a2 = 1 - al; break;
    case F_PEAK:     b0 = 1 + al * A; b1 = -2 * c; b2 = 1 - al * A; a0 = 1 + al / A; a1 = -2 * c; a2 = 1 - al / A; break;
    case F_NOTCH:    b0 = b2 = 1; b1 = -2 * c; a0 = 1 + al; a1 = -2 * c; a2 = 1 - al; break;
    case F_ALLPASS:  b0 = 1 - al; b1 = -2 * c; b2 = 1 + al; a0 = 1 + al; a1 = -2 * c; a2 = 1 - al; break;
    case F_LOWSHELF:
        b0 = A * ((A + 1) - (A - 1) * c + r); b1 = 2 * A * ((A - 1) - (A + 1) * c); b2 = A * ((A + 1) - (A - 1) * c - r);
        a0 = (A + 1) + (A - 1) * c + r; a1 = -2 * ((A - 1) + (A + 1) * c); a2 = (A + 1) + (A - 1) * c - r; break;
    case F_HIGHSHELF:
        b0 = A * ((A + 1) + (A - 1) * c + r); b1 = -2 * A * ((A - 1) + (A + 1) * c); b2 = A * ((A + 1) + (A - 1) * c - r);
        a0 = (A + 1) - (A - 1) * c + r; a1 = 2 * ((A - 1) - (A + 1) * c); a2 = (A + 1) - (A - 1) * c - r; break;
    default: return -1;
    }
    *s = (biquad_t){ b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0 };
    return 1;
}

static void pole_pair(biquad_t *s, double sig, double om, bool hp, double wa) {
    double r2 = sig * sig + om * om;
    if (hp) { sig /= r2; om /= r2; }
    sig *= wa; om *= wa;
    double K = 2 * FS, A = 2 * sig, B = sig * sig + om * om, a0 = K * K + A * K + B;
    if (hp) { s->b0 = s->b2 = K * K / a0; s->b1 = -2 * K * K / a0; }
    else    { s->b0 = s->b2 = B / a0;     s->b1 = 2 * B / a0; }
    s->a1 = 2 * (B - K * K) / a0; s->a2 = (K * K - A * K + B) / a0;
}
static void real_pole(biquad_t *s, bool hp, double wa) {      // Butterworth: pole at 1
    double K = 2 * FS, a0 = K + wa;
    s->b0 = (hp ? K : wa) / a0; s->b1 = (hp ? -K : wa) / a0; s->b2 = 0;
    s->a1 = (wa - K) / a0; s->a2 = 0;
}
static int butterworth(biquad_t *s, int n, bool hp, double wa) {
    int k = 0;
    if (n & 1) real_pole(&s[k++], hp, wa);
    for (int p = 0; p < n / 2; p++) {
        double th = (n & 1) ? M_PI * (p + 1) / n : M_PI * (2 * p + 1) / (2 * n);
        pole_pair(&s[k++], cos(th), sin(th), hp, wa);
    }
    return k;
}

int dsp_crossover(biquad_t *s, xover_family_t fam, int n, bool hp, double freq) {
    static const double bes[4][4][2] = {
        { { 1.10160, 0.63601 } },
        { { 1.37007, 0.41025 }, { 0.99521, 1.25711 } },
        { { 1.57149, 0.32090 }, { 1.38186, 0.97147 }, { 0.93066, 1.66186 } },
        { { 1.75741, 0.27287 }, { 1.63694, 0.82280 }, { 1.37384, 1.38836 }, { 0.89287, 1.99833 } },
    };
    if (!(freq >= 10 && freq <= FS * 0.45)) return -1;
    double wa = 2 * FS * tan(M_PI * freq / FS);
    if (fam == X_BUTTERWORTH) return n >= 1 && n <= 8 ? butterworth(s, n, hp, wa) : -1;
    if (n != 2 && n != 4 && n != 6 && n != 8) return -1;
    if (fam == X_LINKWITZ) {
        int k = butterworth(s, n / 2, hp, wa);
        memcpy(s + k, s, (size_t)k * sizeof *s);
        return 2 * k;
    }
    for (int p = 0; p < n / 2; p++) pole_pair(&s[p], bes[n / 2 - 1][p][0], bes[n / 2 - 1][p][1], hp, wa);
    return n / 2;
}

double dsp_level_db(const dsp_out_t *o, double freq) {
    double complex z = cexp(-I * 2 * M_PI * freq / FS), h = 1;
    for (int i = 0; i < o->n_sec; i++) { const biquad_t *s = &o->sec[i]; h *= (s->b0 + s->b1 * z + s->b2 * z * z) / (1 + s->a1 * z + s->a2 * z * z); }
    return 20 * log10(cabs(h) + 1e-30);
}

bool dsp_follow(dsp_t *d, const dsp_t *next) {
    enum { SET = offsetof(dsp_out_t, mute) };
    bool done = true, swapped = false;
    for (unsigned ch = 0; ch < DSP_CH; ch++) {
        dsp_out_t *o = &d->out[ch]; const dsp_out_t *n = &next->out[ch];
        if (memcmp(o, n, SET)) {
            o->hold = true;
            if ((o->used && o->level > 0) || swapped) { done = false; continue; }
            swapped = true;                          // one output per block, to keep the time per block short
            unsigned restart = o->card_test != n->card_test ? DSP_CARD_RESTART : 0;
            memcpy(o, n, SET);
            memset(o->z, 0, sizeof o->z); memset(o->line, 0, o->delay * sizeof *o->line);
            o->pos = 0; o->wait = o->delay + 480 + restart;         // the delay line and the filters fill first
            o->lim_gain = 1; o->level = 0; o->hold = false;
        }
        o->mute = n->mute; o->trim = n->trim; memcpy(o->name, n->name, sizeof o->name);
    }
    return done;
}

void dsp_run(dsp_t *d, const float *in, int32_t *out, unsigned frames) {
    double buf[AMP32_BLOCK_FRAMES];
    while (frames) {
        unsigned n = frames < AMP32_BLOCK_FRAMES ? frames : AMP32_BLOCK_FRAMES;
        for (unsigned ch = 0; ch < DSP_CH; ch++) {
            dsp_out_t *o = &d->out[ch];
            if (!o->used) { for (unsigned i = 0; i < n; i++) out[i * DSP_CH + ch] = 0; continue; }
            double level = o->mute || o->hold ? 0 : o->trim;
            memset(buf, 0, sizeof buf);
            for (int s = 0; s < o->n_src; s++) {
                const float *p = in + o->src[s]; double g = o->src_gain[s];
                for (unsigned i = 0; i < n; i++) buf[i] += g * p[i * DSP_CH];
            }
            for (int s = 0; s < o->n_sec; s++) {
                const biquad_t c = o->sec[s]; double z1 = o->z[s][0], z2 = o->z[s][1];
                for (unsigned i = 0; i < n; i++) {
                    double x = buf[i], y = c.b0 * x + z1;
                    z1 = c.b1 * x - c.a1 * y + z2; z2 = c.b2 * x - c.a2 * y;
                    buf[i] = y;
                }
                // Decaying state would end in very slow denormal numbers.
                o->z[s][0] = fabs(z1) < 1e-30 ? 0 : z1; o->z[s][1] = fabs(z2) < 1e-30 ? 0 : z2;
            }
            for (unsigned i = 0; i < n; i++) {
                double x = buf[i];
                if (o->delay) {
                    double y = o->line[o->pos]; o->line[o->pos] = x; x = y;
                    if (++o->pos >= o->delay) o->pos = 0;
                }
                x *= o->gain;
                double a = fabs(x);
                if (a * o->lim_gain > o->limit) o->lim_gain = o->limit / a;   // instant attack
                else o->lim_gain += (1 - o->lim_gain) * d->lim_release;
                x *= o->lim_gain;
                if (x > o->limit) x = o->limit; else if (x < -o->limit) x = -o->limit;
                if (o->wait) o->wait--;
                else if (o->level != level) o->level = o->level < level ? fmin(o->level + FADE, level) : fmax(o->level - FADE, level);
                x *= o->level;
                if (!(x == x)) x = 0;                                        // NaN must not reach a speaker
                a = fabs(x); if (a > o->peak) o->peak = a;
                long v = lrint(x * 8388608.0);
                out[i * DSP_CH + ch] = (int32_t)(v > 8388607 ? 8388607 : v < -8388608 ? -8388608 : v);
            }
        }
        in += n * DSP_CH; out += n * DSP_CH; frames -= n;
    }
}
