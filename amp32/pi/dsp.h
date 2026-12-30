// AMP32 processing: any of 32 inputs to any of 32 outputs, each output with its own
// crossover, equaliser, gain, delay and limiter. 96 kHz, double precision.
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef AMP32_DSP_H
#define AMP32_DSP_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "amp32_proto.h"

#define DSP_CH          AMP32_CHANNELS
#define DSP_MAX_SECTIONS 24         // per output: two 8th-order crossovers + 16 EQ bands
#define DSP_MAX_SOURCES  8          // inputs mixed into one output
#define DSP_MAX_DELAY    9600       // 100 ms
#define DSP_CARD_RESTART 28800      // 300 ms of silence for a card that restarts, see amp32d.c

typedef enum { F_PEAK, F_LOWSHELF, F_HIGHSHELF, F_LOWPASS, F_HIGHPASS, F_NOTCH, F_ALLPASS } filter_type_t;
typedef enum { X_BUTTERWORTH, X_LINKWITZ, X_BESSEL } xover_family_t;

typedef struct { double b0, b1, b2, a1, a2; } biquad_t;

typedef struct {
    // Settings that need a fade to change. Keep them first, see dsp_follow().
    bool used;
    uint8_t card_test;              // speaker tests that are off on this card. The card must restart to change it
    int n_src; uint8_t src[DSP_MAX_SOURCES]; double src_gain[DSP_MAX_SOURCES];
    int n_sec; biquad_t sec[DSP_MAX_SECTIONS];
    double gain;                    // linear; negative = inverted
    double limit;                   // linear peak ceiling
    unsigned delay;
    // Settings that change at any time.
    bool mute;
    double trim;                    // linear, at most 1
    char name[32];
    // Running state.
    bool hold;                      // silent until its new settings are in place
    double level;                   // moves to trim, or to 0 for mute and hold
    double lim_gain;
    double z[DSP_MAX_SECTIONS][2];
    unsigned pos, wait;             // wait: samples until new settings may be heard
    double line[DSP_MAX_DELAY];
    double peak;                    // since the last read
} dsp_out_t;

typedef struct { dsp_out_t out[DSP_CH]; double lim_release; } dsp_t;

void dsp_init(dsp_t *d);
// Both return the number of sections, or -1 for a setting that is not valid.
int  dsp_filter(biquad_t *s, filter_type_t t, double freq, double q, double gain_db);
int  dsp_crossover(biquad_t *s, xover_family_t fam, int order, bool highpass, double freq);
// Level of all filters of an output together at one frequency, in dB. Without gain.
double dsp_level_db(const dsp_out_t *o, double freq);
// Takes over new settings without clicks; other outputs play on. Call once per block until it returns true.
bool dsp_follow(dsp_t *d, const dsp_t *next);
// in and out: frames of 32 channels. Output is 24-bit.
void dsp_run(dsp_t *d, const float *in, int32_t *out, unsigned frames);
#endif
