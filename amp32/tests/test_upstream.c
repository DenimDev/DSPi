// Compares the filters of the Pi program with DSPi's own filter code (firmware/DSPi), so that both keep the same sound.
// The Pi computes in double precision for 32 channels at 96 kHz. DSPi's code is tied to the RP2350: single precision,
// global tables and its own inner loops. So the Pi has its own small implementation, and this test holds the two together.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <complex.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "crossover.h"
#include "dsp.h"

// The answer of one DSPi section, from its SVF or biquad settings.
static double complex up_section(const Filter *f, double freq) {
    if (f->bypass) return 1;
    double complex z = cexp(-I * 2 * M_PI * freq / AMP32_RATE);
    if (!f->use_svf) return (f->b0 + f->b1 * z + f->b2 * z * z) / (1 + f->a1 * z + f->a2 * z * z);
    double g = f->sva2 / (double)f->sva1; double complex s = (1 - z) / (1 + z) / g;
    if (f->first_order) { double complex lp = 1 / (1 + s); return f->svm0 + f->svm1 * lp + f->svm2 * (1 - lp); }
    double k = (1 / (double)f->sva1 - 1) / g - g; double complex d = s * s + k * s + 1;
    return f->svm0 + f->svm1 * s / d + f->svm2 / d;
}
static double complex mine(const biquad_t *s, int n, double f) {
    double complex z = cexp(-I * 2 * M_PI * f / AMP32_RATE), h = 1;
    for (int i = 0; i < n; i++) h *= (s[i].b0 + s[i].b1 * z + s[i].b2 * z * z) / (1 + s[i].a1 * z + s[i].a2 * z * z);
    return h;
}

static double worst; static int bad;
static void note(double w, const char *what, int type, double f) { if (w > 1e-3 && bad++ < 12) printf("  %s, DSPi type %d, %g Hz: difference %.4f\n", what, type, f, w); worst = fmax(worst, w); }

int main(void) {
    static const double fc[] = { 40, 80, 500, 2000, 8000, 15000 };
    static const struct { xover_family_t mine; XoverFamily up; } fam[] = { { X_LINKWITZ, XOVER_FAMILY_LR }, { X_BUTTERWORTH, XOVER_FAMILY_BW }, { X_BESSEL, XOVER_FAMILY_BES } };
    static const struct { filter_type_t mine; int up; } eq[] = { { F_PEAK, FILTER_PEAKING }, { F_LOWSHELF, FILTER_LOWSHELF }, { F_HIGHSHELF, FILTER_HIGHSHELF }, { F_NOTCH, FILTER_NOTCH }, { F_ALLPASS, FILTER_ALLPASS } };
    int n = 0;
    for (int t = FILTER_XOVER_FIRST; t <= FILTER_XOVER_LAST; t++) for (int i = 0; i < 6; i++) {
        XoverFilterMeta m; if (!xover_filter_meta((uint8_t)t, &m)) continue;
        EqParamPacket p = { .type = (uint8_t)t, .freq = (float)fc[i], .Q = 0.707f }; static XoverFilter x; memset(&x, 0, sizeof x); xover_design_filter(&p, &x, AMP32_RATE);
        biquad_t s[8]; int k = -1; for (int j = 0; j < 3; j++) if (fam[j].up == m.family) k = dsp_crossover(s, fam[j].mine, m.order, m.is_highpass, fc[i]);
        if (k < 0) { printf("FAIL: no filter for DSPi type %d\n", t); return 1; }
        double w = 0; for (double f = 20; f < 40000; f *= 1.1) { double complex h = 1; for (int j = 0; j < x.num_sections; j++) h *= up_section(&x.sections[j], f); w = fmax(w, cabs(h - mine(s, k, f))); }
        note(w, "crossover", t, fc[i]);
        n++;
    }
    for (int t = 0; t < 5; t++) for (int i = 0; i < 6; i++) for (double g = -12; g <= 12; g += 8) {
        EqParamPacket p = { .type = (uint8_t)eq[t].up, .freq = (float)fc[i], .Q = 1.4f, .gain_db = (float)g }; static Filter x; memset(&x, 0, sizeof x); dsp_compute_coefficients(&p, &x, AMP32_RATE);
        biquad_t s; dsp_filter(&s, eq[t].mine, fc[i], 1.4, g);
        double w = 0; for (double f = 20; f < 40000; f *= 1.1) w = fmax(w, cabs(up_section(&x, f) - mine(&s, 1, f)));
        note(w, "equaliser", eq[t].up, fc[i]);
        n++;
    }
    bool ok = worst < 1e-3;
    printf("filters against DSPi: %d filters, biggest difference %.1e of full scale\n%s\n", n, worst, ok ? "UPSTREAM TESTS PASS" : "UPSTREAM TESTS FAIL");
    return !ok;
}
