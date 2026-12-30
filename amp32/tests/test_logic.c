// Tests for the power sequence, the filters, the configuration and the packing.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <complex.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include "autopower.h"
#include "config.h"
#include "pack.h"
#include "players.h"
#include "power.h"

static int bad;
#define CHECK(c, ...) do { if (!(c)) { bad++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static double complex resp(const biquad_t *s, int n, double f) {
    double complex z = cexp(-I * 2 * M_PI * f / AMP32_RATE), h = 1;
    for (int i = 0; i < n; i++) h *= (s[i].b0 + s[i].b1 * z + s[i].b2 * z * z) / (1 + s[i].a1 * z + s[i].a2 * z * z);
    return h;
}
static double dB(double complex h) { return 20 * log10(cabs(h)); }

static void filters(void) {
    biquad_t l[8], h[8];
    const double fc[] = { 20, 80, 500, 2000, 8000 };
    for (int i = 0; i < 5; i++) {
        double f = fc[i], t = tan(M_PI * f / AMP32_RATE);
        for (int n = 2; n <= 8; n += 2) {               // Linkwitz-Riley: -6 dB, and the sum is flat
            int k = dsp_crossover(l, X_LINKWITZ, n, false, f), m = dsp_crossover(h, X_LINKWITZ, n, true, f);
            CHECK(fabs(dB(resp(l, k, f)) + 6.0206) < 0.01 && fabs(dB(resp(h, m, f)) + 6.0206) < 0.01, "lr%d %g Hz corner", n, f);
            double sign = (n / 2) & 1 ? -1 : 1;
            for (double g = 10; g < 40000; g *= 1.07) CHECK(fabs(dB(resp(l, k, g) + sign * resp(h, m, g))) < 0.01, "lr%d %g Hz sum at %g", n, f, g);
        }
        for (int n = 1; n <= 8; n++) for (int hp = 0; hp < 2; hp++) {   // Butterworth: exact formula
            int k = dsp_crossover(l, X_BUTTERWORTH, n, hp, f);
            for (double g = 10; g < 40000; g *= 1.3) {
                double r = tan(M_PI * g / AMP32_RATE) / t; if (hp) r = 1 / r;
                double want = -10 * log10(1 + pow(r, 2 * n));
                if (want > -120) CHECK(fabs(dB(resp(l, k, g)) - want) < 0.02, "bw%d %s %g Hz at %g: %g not %g", n, hp ? "hp" : "lp", f, g, dB(resp(l, k, g)), want);
            }
        }
        for (int n = 2; n <= 8; n += 2) for (int hp = 0; hp < 2; hp++) {
            int k = dsp_crossover(l, X_BESSEL, n, hp, f);
            CHECK(fabs(dB(resp(l, k, f)) + 3.0103) < 0.02, "be%d %g: %g dB", n, f, dB(resp(l, k, f)));
        }
        for (double g = -12; g <= 12; g += 6) {
            dsp_filter(l, F_PEAK, f, 2, g); CHECK(fabs(dB(resp(l, 1, f)) - g) < 1e-6, "peak");
            dsp_filter(l, F_LOWSHELF, f, 0.707, g); CHECK(fabs(dB(resp(l, 1, 1e-3)) - g) < 1e-3, "low shelf");
            dsp_filter(l, F_HIGHSHELF, f, 0.707, g); CHECK(fabs(dB(resp(l, 1, 47999)) - g) < 1e-2, "high shelf");
        }
    }
    CHECK(dsp_crossover(l, X_LINKWITZ, 3, false, 100) < 0 && dsp_crossover(l, X_BUTTERWORTH, 9, false, 100) < 0 &&
          dsp_crossover(l, X_BUTTERWORTH, 4, false, 0) < 0 && dsp_crossover(l, X_BUTTERWORTH, 4, false, NAN) < 0, "limits");
}

static int conf(const char *text, dsp_t *d) {
    static cfg_t c; char err[256] = "", name[] = "/tmp/amp32confXXXXXX"; int fd = mkstemp(name);
    if (write(fd, text, strlen(text)) < 0) return -9;
    close(fd); int r = config_load(name, &c, d, err, sizeof err); unlink(name); return r;
}

static void config(const char *example) {
    static dsp_t d; static cfg_t c; char err[256];
    CHECK(!config_load(example, &c, &d, err, sizeof err), "example: %s", err);
    CHECK(c.tas == 0x02 && !c.no_test, "example card types");
    CHECK(d.out[0].used && d.out[0].n_sec == 3 && d.out[1].delay == 10 && d.out[2].n_src == 4 && !d.out[3].used && d.out[4].used, "example content");
    CHECK(!conf("output 2.3 \"x\"\nspeaker_test off\noutput 2.1 \"y\"\nspeaker_test on\ncard 2 tas6884\n", &d) && d.out[6].card_test == 4 && d.out[4].card_test == 4 && !d.out[0].card_test, "speaker test off");
    const char *wrong[] = {
        "output 9.1 \"x\"\n", "output 1.5 \"x\"\n", "from \"a\" left\n", "output 1.1 \"x\"\nfrom \"nobody\" left\n",
        "player \"a\"\noutput 1.1 \"x\"\nhighpass lr4\n", "output 1.1 \"x\"\nhighpass lr5 2000\n", "output 1.1 \"x\"\nhighpass lr4 nan\n",
        "output 1.1 \"x\"\nlowpass lr4 60000\n", "output 1.1 \"x\"\ngain 40\n", "output 1.1 \"x\"\ndelay -1\n", "output 1.1 \"x\"\nwobble 3\n",
        "output 1.1 \"x\"\noutput 1.1 \"y\"\n", "output 1.1 \"x\"\neq peak 100 0 3\n", "output 1.1 \"x\"\nhighpass lr44 2000\n",
        "output 1.1 \"x\"\nspeaker_test off\n", "card 1 tas6884\noutput 1.1 \"x\"\nspeaker_test no\n", "card 9 tas6884\n", "card 1.5 tas6884\n", "card 1 tas\n", "card 1\n", "card 1 as2\ncard 1 tas6884\n", "player \"a\"\nplayer \"a\"\n", "player \"\"\n", "server a\nserver b\n", "server -x\n" };
    for (unsigned i = 0; i < sizeof wrong / sizeof *wrong; i++) {
        CHECK(conf(wrong[i], &d) == -1, "accepted: %s", wrong[i]);
        CHECK(!d.out[0].used, "output left on after an error");
    }
}

// Speaker protection, player ids and the words of the control interface.
static void rules(void) {
    static dsp_t d;
#define PL "player \"a\"\n"
#define TW PL "output 1.1 \"t\"\nfrom \"a\" left\ndriver tweeter\n"
    const char *good[] = {
        TW "protect 1800 24 -10\nhighpass lr4 2000\nlimit -12\n", TW "limit -10\nprotect 2000 24 -10\nhighpass lr4 2000\neq peak 3000 1 6\n",
        TW "protect 2000 12 -10\nhighpass bw2 2000\nlimit -10\n", TW "protect 2000 24 -10\nhighpass be4 2000\nlimit -10\n", TW "protect 2000 48 -10\nhighpass lr8 2000\nlimit -10\n", TW "protect 2000 12 -10\nhighpass be2 2000\nlimit -10\n",
        PL "output 1.1 \"f\"\ndriver full\nmute\ntrim -6\nroom \"Living room\"\nspeaker \"Left\"\n", "player \"new name\" \"old\"\nplayer \"b\"\nauto_on no\nmute_all\n" };
    for (unsigned i = 0; i < sizeof good / sizeof *good; i++) CHECK(!conf(good[i], &d), "refused: %s", good[i]);
    CHECK(!conf(good[6], &d) && d.out[0].mute && fabs(d.out[0].trim - 0.501187) < 1e-5, "mute and trim");
    const char *wrong[] = {
        TW, TW "highpass lr4 2000\nlimit -12\n", TW "protect 1800 24 -10\nlimit -12\n", TW "protect 1800 24 -10\nlowpass lr4 2000\nlimit -12\n",
        TW "protect 2100 24 -10\nhighpass lr4 2000\nlimit -12\n", TW "protect 1800 24 -10\nhighpass bw3 2000\nlimit -12\n", TW "protect 1800 24 -10\nhighpass lr4 2000\n",
        TW "protect 1800 24 -10\nhighpass lr4 2000\nlimit -9\n", TW "protect 1800 24 -10\nhighpass lr4 1800\nlimit -12\neq lowshelf 1000 0.7 24\n",
        TW "protect 1800 24 -10\nhighpass lr4 1800\nlimit -12\neq peak 200 1 30\neq peak 220 1 30\neq peak 180 1 30\n",
        TW "protect 2000 24 -10\nhighpass lr4 2000\nhighpass lr4 20\nlimit -12\n", TW "protect 10 12 -10\nhighpass lr4 2000\nlimit -12\n",
        "player \"a\" \"x\"\nplayer \"b\" \"x\"\n", "player \"-a\"\n", "auto_on maybe\n", "auto_off 2\n", "auto_off\n", PL "output 1.1 \"x\"\ntrim 3\n", PL "output 1.1 \"x\"\ngain 1\ngain 2\n", PL "output 1.1 \"x\"\ndriver horn\n",
        "output 1.1 \"12345678901234567890123456789012\"\n" };
    for (unsigned i = 0; i < sizeof wrong / sizeof *wrong; i++) CHECK(conf(wrong[i], &d) == -1, "accepted: %s", wrong[i]);
}

// New settings while playing: changed outputs fade, the others stay exact, and there is no step.
static void follow(void) {
    static dsp_t d, n; static float in[48 * 32]; static int32_t out[48 * 32]; int last[2] = { 0, 0 }, step[2] = { 0, 0 }, calls = 0, zero = 0; bool done = false;
    CHECK(!conf(PL "output 1.1 \"x\"\nfrom \"a\" left\noutput 1.2 \"y\"\nfrom \"a\" left\n", &d) && !conf(PL "output 1.1 \"z\"\nfrom \"a\" left\noutput 1.2 \"y\"\nfrom \"a\" left\ngain -6\ndelay 5\noutput 2.1 \"new\"\nfrom \"a\" left\nmute\n", &n), "conf");
    for (int b = 0, t = 0; b < 200; b++) {
        for (int i = 0; i < 48; i++, t++) in[i * 32] = 0.5f * sinf(2 * (float)M_PI * 50 * t / 96000);
        if (b >= 50 && !done) { calls++; done = dsp_follow(&d, &n); }
        dsp_run(&d, in, out, 48);
        for (int i = 0; i < 48; i++) {
            CHECK(abs(out[i * 32] - (int)lrint(in[i * 32] * 8388608.0)) <= 1, "unchanged output"); if (bad) return;
            for (int c = 0; c < 2; c++) { int s = abs(out[i * 32 + c] - last[c]); if (s > step[c]) step[c] = s; last[c] = out[i * 32 + c]; }
            zero |= out[i * 32 + 4];
        }
    }
    CHECK(done && calls > 15 && calls < 40 && !strcmp(d.out[0].name, "z") && d.out[1].delay == 480, "settings taken over in %d blocks", calls);
    CHECK(step[1] < step[0] * 2, "step %d, sine alone %d", step[1], step[0]); CHECK(!zero && d.out[4].used, "new output is muted");
    // A speaker test that changes restarts the card, so its outputs stay silent for longer. The other card plays on.
    static dsp_t r; r = n; r.out[0].card_test = r.out[1].card_test = 2; int quiet = 0, heard0 = 0; done = false;
    for (int b = 0; b < 800; b++) { if (!done) done = dsp_follow(&d, &r); for (int i = 0; i < 48; i++) in[i * 32] = 0.25f; dsp_run(&d, in, out, 48); if (out[0]) { if (quiet > 100) heard0 = 1; } else if (!heard0) quiet++; }
    CHECK(done && heard0 && quiet >= 600 && quiet < 660, "silence for a card restart: %d blocks", quiet); n = r;
    int pk = 0; for (int i = 0; i < 48; i++) pk |= out[i * 32 + 1]; CHECK(pk, "plays after the change");
    n.out[0].mute = true; CHECK(dsp_follow(&d, &n), "mute needs no wait"); for (int b = 0; b < 25; b++) dsp_run(&d, in, out, 48); for (int i = 0; i < 48; i++) CHECK(!out[i * 32], "mute");
    n.out[0].mute = false; n.out[0].used = false; n.out[0].n_src = 0; for (int b = 0; b < 30 && !dsp_follow(&d, &n); b++) dsp_run(&d, in, out, 48); CHECK(!d.out[0].used, "output removed");
}

// Play commands as Music Assistant 2.11.3 sends them.
static void commands(void) {
    play_watch_t w = { 0 };
    CHECK(!play_command(&w, 's', 5) && !play_command(&w, 'u', 5.1), "just after the start"); for (double t = 6; t < 100; t += 0.01) play_sound(&w, t);
    CHECK(!play_command(&w, 'q', 100) && !play_command(&w, 's', 100) && !play_command(&w, 'u', 100.1), "next track"); play_sound(&w, 101);
    CHECK(!play_command(&w, 'p', 102) && play_command(&w, 'u', 106), "pause and play"); CHECK(!play_command(&w, 'u', 106.5), "one start only"); play_sound(&w, 120);
    CHECK(play_command(&w, 's', 200) && !play_command(&w, 'u', 200.1), "end of the queue, then play"); CHECK(!play_command(&w, 't', 300) && !play_command(&w, 'f', 300), "other commands");
    w = (play_watch_t){ 0 }; CHECK(play_command(&w, 's', 31), "first play");
}

static int ap_n[3]; static double ap_t;
static void ap(autopower_t *a, int state, bool ready, bool play, bool sound, double secs) {
    for (double e = ap_t + secs; ap_t < e; ap_t += 0.0005) { ap_amp_t m = { state, ready, false }; ap_n[1 + autopower(a, &m, play, sound, true, 20, ap_t)]++; play = false; }
}
static void autopwr(void) {
#define NEW a = (autopower_t){ 0 }; ap_t = 100; memset(ap_n, 0, sizeof ap_n)
#define ONS ap_n[2]
#define OFFS ap_n[0]
    autopower_t a; NEW;
    ap(&a, AP_OFF, false, false, true, 5); CHECK(!ONS && !a.hold, "sound alone does not switch on");
    ap(&a, AP_OFF, false, true, false, 0.4); CHECK(ONS == 1 && a.hold, "play switches on once"); ap(&a, AP_WAKING, false, false, false, 1); ap(&a, AP_RISING, false, false, false, 2); ap(&a, AP_ON, false, false, false, 0.5); CHECK(a.hold, "music waits");
    ap(&a, AP_ON, true, false, false, 0.5); CHECK(a.hold, "settling"); ap(&a, AP_ON, true, false, false, 0.2); CHECK(!a.hold && ONS == 1, "music goes on");
    // Switched off at the panel while it plays.
    ap(&a, AP_ON, true, false, true, 60); ap(&a, AP_STOPPING, false, false, true, 1); ap(&a, AP_OFF, false, false, true, 600); CHECK(ONS == 1 && !a.blocked, "stays off"); ap(&a, AP_OFF, false, true, false, 1); CHECK(ONS == 2, "a new play switches on");
    // Goes off by itself.
    ap(&a, AP_ON, true, false, true, 60); ap(&a, AP_OFF, false, false, true, 1); CHECK(!a.blocked, "short loss"); ap(&a, AP_OFF, false, false, false, 2); CHECK(a.blocked, "protection"); ap(&a, AP_OFF, false, true, false, 5); CHECK(ONS == 2 && !a.hold, "blocked");
    autopower_clear(&a); ap(&a, AP_OFF, false, true, false, 0.4); CHECK(ONS == 3, "cleared"); ap(&a, AP_WAKING, false, false, false, 7); ap(&a, AP_FAILED, false, false, false, 5); CHECK(a.blocked && !a.hold, "failed start: blocked, music goes on"); ap(&a, AP_FAILED, false, true, false, 5); CHECK(ONS == 3, "no more tries");
    ap(&a, AP_ON, true, false, true, 5); CHECK(!a.blocked, "somebody used the button");
    // Play while it is switching off, also when the state is not up to date.
    NEW; ap(&a, AP_ON, true, false, false, 5); ap(&a, AP_STOPPING, false, true, false, 0.3); CHECK(ONS == 1 && a.hold, "play while switching off"); NEW; ap(&a, AP_ON, true, false, false, 5); ap(&a, AP_ON, true, true, false, 0.4); ap(&a, AP_STOPPING, false, false, false, 0.4); CHECK(ONS == 1, "late state");
    NEW; ap(&a, AP_ON, true, true, true, 5); ap(&a, AP_STOPPING, false, false, true, 5); CHECK(!ONS, "the panel wins");
    NEW; ap(&a, AP_UNKNOWN, false, true, false, 20); CHECK(!ONS && !a.hold, "no Pico"); ap(&a, AP_OFF, false, true, false, 0.1); ap(&a, AP_RISING, false, false, false, 16); CHECK(!a.hold, "longest wait");
    // Idle.
    NEW; ap(&a, AP_ON, true, false, false, 1190); CHECK(!OFFS, "not yet"); ap(&a, AP_ON, true, false, true, 1); ap(&a, AP_ON, true, false, false, 1195); CHECK(!OFFS, "sound starts the time again"); ap(&a, AP_ON, true, false, false, 6); CHECK(OFFS == 1, "off after 20 minutes");
    ap(&a, AP_STOPPING, false, false, false, 1); ap(&a, AP_OFF, false, false, false, 60); CHECK(!a.blocked && OFFS == 1, "a normal switch-off"); ap(&a, AP_ON, true, false, false, 60); CHECK(OFFS == 1, "switched on by hand: the full time again");
}

static void process(void) {
    static dsp_t d; enum { N = 4800 }; static float in[N * 32]; static int32_t out[N * 32];
    CHECK(!conf("player \"a\"\nplayer \"b\"\noutput 1.1 \"p\"\nfrom \"a\" left\noutput 8.4 \"q\"\nfrom \"b\" right -6\ninvert\ndelay 1\n"
                "output 2.1 \"lim\"\nfrom \"a\" left 6\nlimit -6\noutput 3.1 \"nan\"\nfrom \"b\" left\n", &d), "conf");
    for (int i = 0; i < N; i++) { in[i * 32] = 0.9f * sinf(2 * (float)M_PI * 1000 * i / 96000); in[i * 32 + 3] = i == 100 ? 0.5f : 0; in[i * 32 + 2] = NAN; }
    dsp_run(&d, in, out, N);
    int e = 0, pk = 0, others = 0, impulse = -1;
    for (int i = 0; i < N; i++) {
        e |= abs(out[i * 32] - (int)lrint(in[i * 32] * 8388608.0)) > 1;
        if (abs(out[i * 32 + 4]) > pk) pk = abs(out[i * 32 + 4]);
        if (out[i * 32 + 31]) impulse = i;
        others |= out[i * 32 + 8];
        for (int c = 0; c < 32; c++) if (c != 0 && c != 4 && c != 31) others |= out[i * 32 + c];
    }
    CHECK(!e, "straight through is not exact"); CHECK(!others, "silent outputs are not silent");
    CHECK(pk <= 8388608 * 0.50119 + 1 && pk > 8388608 * 0.45, "limiter peak %d", pk);
    CHECK(impulse == 100 + 96 && abs(out[impulse * 32 + 31] + (int)lrint(0.5 * 0.501187 * 8388608)) < 2, "delay/invert: %d", impulse);
    // Worst case load: 24 filters on all 32 outputs
    dsp_init(&d);
    for (int o = 0; o < 32; o++) { d.out[o].used = true; d.out[o].n_src = 8; d.out[o].delay = 960; d.out[o].n_sec = 24; for (int s = 0; s < 8; s++) { d.out[o].src[s] = (uint8_t)s; d.out[o].src_gain[s] = .1; } for (int s = 0; s < 24; s++) dsp_filter(&d.out[o].sec[s], F_PEAK, 100 + 300 * s, 1, 1); }
    for (int i = 0; i < N * 32; i++) in[i] = (float)(rand() % 1000 - 500) / 2000;
    struct timespec a, b; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &a);
    for (int i = 0; i < 20; i++) dsp_run(&d, in, out, N);
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &b);
    printf("processing, heaviest mix (24 filters x 32 outputs): %.0f %% of one core of THIS computer\n", ((b.tv_sec - a.tv_sec) + (b.tv_nsec - a.tv_nsec) * 1e-9) * 100);
}

static void packing(void) {
    amp32_crc32_init();
    uint32_t w[3] = { 0x34333231, 0x38373635, 0x31303039 };
    CHECK(amp32_crc32(w, 2) == 0x9AE0DAAFu, "crc of 12345678: %08x", amp32_crc32(w, 2));
    for (int n = 0; n < 2000; n++) {
        int32_t s[8][4]; uint8_t o[96];
        for (int c = 0; c < 8; c++) for (int k = 0; k < 4; k++) s[c][k] = (rand() ^ (rand() << 12)) & 0xFFFFFF;
        amp32_pack_frame(s, o);
        for (int b = 0; b < 96; b++) for (int c = 0; c < 8; c++) CHECK(((o[b] >> c) & 1) == ((s[c][b / 24] >> (23 - b % 24)) & 1), "pack");
        if (bad) return;
    }
    // Card types: read the block back as each card does, for a mix of cards.
    static uint32_t tx[AMP32_TX_WORDS]; static int32_t smp[AMP32_BLOCK_FRAMES * 32];
    for (int i = 0; i < (int)(AMP32_BLOCK_FRAMES * 32); i++) smp[i] = (rand() ^ (rand() << 12)) & 0xFFFFFF;
    amp32_build_block(tx, smp, 1, AMP32_FLAG_TAS(0xA4), 0x80000001u);
    const amp32_block_t *b = (const amp32_block_t *)&tx[1]; CHECK(b->no_test == 0x80000001u, "speaker tests in the block"); const uint8_t *o = (const uint8_t *)b->payload;
    CHECK(AMP32_FLAG_TAS_MASK(b->flags) == 0xA4, "card types in the block");
    uint32_t fl = AMP32_FLAG_TAS(0x81) | AMP32_FLAG_ON(0x42) | AMP32_FLAG_CTL;
    CHECK(AMP32_FLAG_TAS_MASK(fl) == 0x81 && AMP32_FLAG_ON_MASK(fl) == 0x42 && !(fl & (AMP32_FLAG_BYE | AMP32_FLAG_TEST)), "command bits");
    for (int f = 0; f < 48; f++) for (int c = 0; c < 8; c++) for (int k = 0; k < 4; k++) {
        static const int tad[4] = { 2, 3, 0, 1 }; int32_t v = 0; int slot = (0xA4 >> c) & 1 ? k : tad[k];
        for (int i = 0; i < 24; i++) v = v << 1 | ((o[f * 96 + slot * 24 + i] >> c) & 1);
        CHECK(v == smp[f * 32 + c * 4 + k], "card %d channel %d", c + 1, k + 1);
    }
}

// A player's pipe in odd-sized pieces, with a gap and an end.
static void players(void) {
    int fd[2]; if (pipe(fd)) return;
    fcntl(fd[0], F_SETFL, O_NONBLOCK); fcntl(fd[1], F_SETFL, O_NONBLOCK);
    static player_t p; p.fd = fd[0]; static float x[AMP32_BLOCK_FRAMES * 32];
    uint32_t wr = 0, next = 1; int silent = 0; static unsigned char piece[4099];
    for (int n = 0; n < 40000; n++) {
        bool gap = n >= 20000 && n < 20400;
        if (!gap && fd[1] >= 0) {                       // sample k of the stream is k * 256, so left = odd k, right = even k
            size_t len = 1 + (size_t)rand() % sizeof piece;
            for (size_t i = 0; i < len; i++) { uint32_t v = ((wr + (uint32_t)i) / 4 + 1) * 256; piece[i] = (unsigned char)(v >> (8 * ((wr + i) & 3))); }
            ssize_t k = write(fd[1], piece, len); if (k > 0) wr += (uint32_t)k;
        }
        if (n == 39000) { close(fd[1]); fd[1] = -1; }
        player_fill(&p); player_take(&p, x);
        for (unsigned f = 0; f < AMP32_BLOCK_FRAMES; f++) {
            if (x[f * 32] == 0 && x[f * 32 + 1] == 0) { silent++; continue; }
            CHECK(x[f * 32] == (float)(next * 256) / 2147483648.0f && x[f * 32 + 1] == (float)((next + 1) * 256) / 2147483648.0f, "player order at block %d", n);
            if (bad) return;
            next += 2;
        }
    }
    CHECK(p.underruns == 2 && p.fd == -1 && next > 3000000 && silent > 0, "gap and end: %lu underruns, fd %d, next %u", p.underruns, p.fd, next);
}

static void ticks(pwr_t *p, pwr_in_t *in, int n) {
    while (n--) { bool was = p->reset_n; pwr_tick(p, in); in->clocks_ok = p->reset_n && was; in->i2c_ok = in->clocks_ok;
        CHECK(!p->enable || p->reset_n, "card on without clocks"); CHECK(!p->enable || (in->pvdd_ok && in->crowbar_n) , "card on without supply"); CHECK(!p->as2_run || p->enable, "AS2 on alone"); }
}
static void power(void) {
    pwr_t p; pwr_in_t in = { .rail = true, .switch_low = true, .want = 0x07, .present = 0x03, .as2 = 0x02, .order_ok = true };   // still held from switch-on
    pwr_init(&p); CHECK(!p.ps_on && !p.reset_n && !p.enable && !p.bus_on, "start state");
    ticks(&p, &in, 10); CHECK(p.ps_on && p.bus_on, "holds the unit on");
    ticks(&p, &in, 500); CHECK(p.state == PWR_WAIT_SUPPLY && !p.enable, "no supply");
    in.pvdd_ok = in.crowbar_n = true; ticks(&p, &in, 1000);
    CHECK(p.state == PWR_RUN && p.enable == 0x03 && p.as2_run, "run: state %d on %02x", p.state, p.enable);
    in.switch_low = false; ticks(&p, &in, 100); CHECK(p.state == PWR_RUN, "release");
    in.fault = 0x01; ticks(&p, &in, 300); CHECK(p.enable == 0x02 && !p.latched, "fault turns only its card off");
    ticks(&p, &in, 6000); CHECK(p.latched == 0x01 && p.enable == 0x02, "latch after 3 tries: %02x", p.latched);
    in.fault = 0; in.want = 0x02; ticks(&p, &in, 5); in.want = 0x03; ticks(&p, &in, 5); CHECK(p.enable == 0x03 && !p.latched, "clear the latch");
    in.order = 0x02; pwr_tick(&p, &in); CHECK(p.enable == 0x01 && p.mismatch == 0x02, "wrong channel order: off in 1 ms");
    in.tas = 0x02; ticks(&p, &in, 90); CHECK(p.enable == 0x01, "old audio still in the queue"); ticks(&p, &in, 20); CHECK(p.enable == 0x03, "right order");
    in.tas = 0; ticks(&p, &in, 1); CHECK(p.enable == 0x01, "card does not fit the audio"); in.order = 0; ticks(&p, &in, 110); CHECK(p.enable == 0x03, "fits again");
    in.order_ok = false; ticks(&p, &in, 1); CHECK(!p.enable, "no audio yet"); in.order_ok = true; ticks(&p, &in, 110);
    in.pvdd_ok = false; pwr_tick(&p, &in); CHECK(!p.enable && !p.reset_n && !p.as2_run, "supply lost: off in 1 ms");
    in.pvdd_ok = true; ticks(&p, &in, 500); CHECK(p.state == PWR_RUN && p.enable == 0x03, "supply back");
    in.i2c_ok = false; pwr_tick(&p, &in); CHECK(!p.reset_n && !p.enable, "I2C lost: reset");
    ticks(&p, &in, 500); CHECK(p.state == PWR_RUN, "I2C back");
    in.switch_low = true; int t_mute = -1, t_clk = -1, t_off = -1;
    for (int i = 0; i < 1000; i++) { ticks(&p, &in, 1); if (t_mute < 0 && !p.enable) t_mute = i; if (t_clk < 0 && !p.reset_n) t_clk = i; if (i == 400) in.pi_done = true; if (t_off < 0 && !p.ps_on) t_off = i; }
    CHECK(t_mute >= 0 && t_clk - t_mute >= 10 && t_off - t_clk >= 100 && p.ask_pi_shutdown && t_off >= 400, "power off order: %d %d %d", t_mute, t_clk, t_off);
    // Standby: the 3V3 goes away, the switch line reads low, and nothing may be driven high.
    in.rail = in.pvdd_ok = in.pi_done = false; in.switch_low = true; pwr_tick(&p, &in); CHECK(!p.bus_on && !p.reset_n && !p.ps_on, "standby in 1 ms");
    for (int i = 0; i < 5000; i++) { ticks(&p, &in, 1); CHECK(!p.bus_on && !p.reset_n && !p.ps_on && !p.enable && (i < 1000 || !p.ask_pi_shutdown), "driven in standby"); if (bad) return; }
    // Switched on again, with the switch still held for a second.
    in.rail = true; ticks(&p, &in, 10); CHECK(p.ps_on && p.bus_on, "on again"); in.pvdd_ok = true; ticks(&p, &in, 1000);
    CHECK(p.state == PWR_RUN && p.enable == 0x03 && !p.ask_pi_shutdown, "the switch-on press is not a power-off"); in.switch_low = false; ticks(&p, &in, 100);
    // Short loss while playing, such as a stuck I2C bus: silent at once, back by itself, unit stays on.
    in.rail = false; pwr_tick(&p, &in); CHECK(!p.bus_on && !p.reset_n && !p.enable && p.ps_on, "loss in 1 ms");
    in.switch_low = true; ticks(&p, &in, 200); CHECK(p.ps_on && !p.ask_pi_shutdown, "short loss"); in.rail = true; in.switch_low = false;
    ticks(&p, &in, 500); CHECK(p.state == PWR_RUN && p.enable == 0x03, "back after a short loss");
}

// Switch-on by the Pi: the backplane turns a rising edge of PS_ON in standby into a press.
static int edges; static bool ps_was;
static void st(pwr_t *p, pwr_in_t *in, int n) { while (n--) { ticks(p, in, 1); if (p->ps_on && !ps_was) edges++; ps_was = p->ps_on; } }
static void wake(void) {
    pwr_t p; pwr_in_t in = { .want = 1, .present = 1, .order_ok = true, .switch_low = true };
    pwr_init(&p); edges = 0; ps_was = false;
    // A Pico that starts while the request is already there, with or without a gap before the first block.
    in.req_ok = in.req_on = true; st(&p, &in, 5000); CHECK(!edges, "stuck request at the start");
    pwr_init(&p); in.req_ok = false; st(&p, &in, 2000); in.req_ok = true; st(&p, &in, 5000); CHECK(!edges, "stuck request after a restart");
    // The Pi goes away and comes back with the bit set.
    in.req_ok = false; st(&p, &in, 2000); in.req_ok = true; st(&p, &in, 3000); CHECK(!edges, "stuck request after a Pi restart");
    // A real request. No 3V3: three presses of 200 ms, then it stops.
    in.req_on = false; st(&p, &in, 10); in.req_on = true; st(&p, &in, 2); CHECK(edges == 1 && p.ps_on && p.wake == WAKE_BUSY && !p.bus_on && !p.reset_n, "press");
    int high = 0; for (int i = 0; i < 2000; i++) { st(&p, &in, 1); high += p.ps_on; } CHECK(high > 190 && high <= 200 && edges == 1, "press length %d", high);
    st(&p, &in, 60000); CHECK(edges == 3 && p.wake == WAKE_FAILED && !p.ps_on, "gives up: %d presses", edges);
    // Again, and now the 3V3 comes during the press: PS_ON goes low, then high for good. The switch line is still low.
    in.req_on = false; st(&p, &in, 10); in.req_on = true; edges = 0; st(&p, &in, 150); in.rail = true; int low = 0;
    for (int i = 0; i < 100; i++) { st(&p, &in, 1); low += !p.ps_on; if (!p.ps_on) CHECK(!p.bus_on, "bus before PS_ON"); }
    CHECK(edges == 2 && p.ps_on && low >= 20 && low < 60 && p.wake == WAKE_NONE, "second edge: %d, low %d ms", edges, low);
    st(&p, &in, 200); in.switch_low = false; in.pvdd_ok = in.crowbar_n = true; st(&p, &in, 40000); CHECK(p.state == PWR_RUN && p.enable == 1 && edges == 2, "runs");
    // A second request while it is on does nothing. Off by request, with an on request on top while it switches off.
    in.req_on = false; st(&p, &in, 10); in.req_on = true; st(&p, &in, 100); CHECK(p.wake == WAKE_NONE && p.state == PWR_RUN, "on twice"); in.req_on = false;
    in.req_off = true; st(&p, &in, 1); CHECK(!p.enable && p.state == PWR_MUTING, "off request"); st(&p, &in, 50); in.req_on = true; in.pi_done = true; st(&p, &in, 300);
    CHECK(p.state == PWR_OFF && !p.ps_on && p.wake == WAKE_BUSY, "off, and on again asked"); in.rail = in.pvdd_ok = false; in.switch_low = true; edges = 0;
    st(&p, &in, 990); CHECK(!edges, "waits for standby"); st(&p, &in, 20); CHECK(edges == 1, "then presses");
    // Off again before it has come up: it still comes up once from the press, and goes off.
    in.req_off = false; st(&p, &in, 5); in.req_off = true; st(&p, &in, 5); in.rail = true; st(&p, &in, 300); CHECK(p.state >= PWR_MUTING, "cancelled start");
    in.rail = false; in.pi_done = false; st(&p, &in, 5000); edges = 0; st(&p, &in, 20000); CHECK(!edges && p.wake == WAKE_NONE && !p.off_req, "stays off");
    // Off by hand while the Pi's old request is still up.
    in.rail = in.pvdd_ok = true; st(&p, &in, 100); in.switch_low = false; st(&p, &in, 1000); CHECK(p.state == PWR_RUN, "on by hand"); in.switch_low = true; in.pi_done = true; st(&p, &in, 500); in.rail = false; edges = 0;
    st(&p, &in, 20000); CHECK(!edges, "stays off after the switch");
}

int main(int argc, char **argv) {
    filters(); config(argc > 1 ? argv[1] : "example.conf"); rules(); follow(); commands(); autopwr(); process(); packing(); power(); wake(); players();
    printf("%s\n", bad ? "LOGIC TESTS FAIL" : "LOGIC TESTS PASS");
    return bad != 0;
}
