// AMP32 player: runs the Music Assistant players, processes 32 channels and sends them to the Pico.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <getopt.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "autopower.h"
#include "config.h"
#include "ctl.h"
#include "pack.h"
#include "pico_ctl.h"
#include "players.h"
#ifdef AMP32_HAVE_LINK
#include "link_tx.h"
#endif

static volatile sig_atomic_t stop;
static void on_signal(int s) { (void)s; stop = 1; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

// Only cards with an output in the file are switched on.
static unsigned used_cards(const dsp_t *d) {
    unsigned c = 0;
    for (unsigned i = 0; i < AMP32_CHANNELS; i++) if (d->out[i].used) c |= 1u << (i / 4);
    return c;
}
// Does anybody hear this player?
static bool heard(const dsp_t *d, int player) {
    for (unsigned i = 0; i < AMP32_CHANNELS; i++) if (d->out[i].used && !d->out[i].mute)
        for (int s = 0; s < d->out[i].n_src; s++) if (d->out[i].src[s] / 2 == player) return true;
    return false;
}

static int usage(void) {
    fprintf(stderr, "usage: amp32d -c file.conf [options]\n"
        "  -n             check the configuration only\n"
        "  -t tty         where the Pico's status comes in (/dev/ttyAMA0 = ribbon, /dev/ttyACM0 = USB), \"none\" = nowhere\n"
        "  -b             switch the amplifier off because the Pi shuts down, and stop\n"
        "  -p command     what to run when the amplifier is switched off, such as \"systemctl poweroff\".\n"
        "                 Without it the Pi stays on\n"
        "  -S path        control socket for amp32_api.py\n"
        "  -s program     Squeezelite program (squeezelite)\n"
        "tests:\n"
        "  -i input.raw   play a raw file instead of the players: S32LE, 32 channels, 96 kHz, - = stdin\n"
        "  -o blocks.bin  write the blocks to a file instead of the link\n"
        "  -r             with -o: run at normal speed\n");
    return 2;
}

int main(int argc, char **argv) {
    const char *conf = NULL, *in = NULL, *file = NULL, *tty = "/dev/ttyAMA0", *off = "", *sq_path = NULL, *sq = "squeezelite";
    bool check = false, paced = false, bye = false; int o;
    while ((o = getopt(argc, argv, "bc:i:o:nrt:p:s:S:")) != -1) {
        switch (o) {
        case 'c': conf = optarg; break;    case 'i': in = optarg; break;
        case 'o': file = optarg; break;    case 'n': check = true; break;
        case 'b': bye = true; break;
        case 'S': sq_path = optarg; break;
        case 'r': paced = true; break;     case 't': tty = optarg; break;
        case 'p': off = optarg; break;     case 's': sq = optarg; break;
        default: return usage();
        }
    }
    if ((!conf && !bye) || optind != argc) return usage();
    if (bye) {
#ifdef AMP32_HAVE_LINK
        static uint32_t tb[AMP32_TX_WORDS]; static const int32_t zero[AMP32_BLOCK_FRAMES * AMP32_CHANNELS];
        alarm(3);                                        // the Pico may not listen
        amp32_crc32_init();
        if (link_tx_open(1)) return 1;
        for (uint32_t i = 0; i < 1000; i++) { amp32_build_block(tb, zero, i, AMP32_FLAG_CTL | AMP32_FLAG_BYE | (i < 200 ? 0 : AMP32_FLAG_POWER_OFF), 0); if (link_tx_write(tb, 1)) return 1; }
        link_tx_close();
#endif
        return 0;
    }
    static cfg_t cfg; static dsp_t dsp; char err[256];
    if (config_load(conf, &cfg, &dsp, err, sizeof err)) { fprintf(stderr, "%s: %s\n", conf, err); return 1; }
    if (check) { printf("%s: ok, %d players\n", conf, cfg.n_players); return 0; }
    unsigned cards = used_cards(&dsp);

    FILE *fi = !in ? NULL : strcmp(in, "-") ? fopen(in, "rb") : stdin, *fo = NULL;
    if (in && !fi) { perror(in); return 1; }
    if (file && !(fo = fopen(file, "wb"))) { perror(file); return 1; }
    struct sigaction sa = { .sa_handler = on_signal }; sigaction(SIGTERM, &sa, NULL); sigaction(SIGINT, &sa, NULL);
#ifndef AMP32_HAVE_LINK
    if (!fo) { fprintf(stderr, "This build has no link. Use -o.\n"); return 2; }
#endif
    // Before real-time priority and locked memory, which only this thread needs.
    if (sq_path && ctl_start(sq_path, conf, &cfg)) return 1;
    if (strcmp(tty, "none") && pico_ctl_start(tty, off)) { fprintf(stderr, "No control thread\n"); return 1; }
#ifdef AMP32_HAVE_LINK
    if (!fo) {
        struct sched_param sp = { .sched_priority = 50 };
        if (sched_setscheduler(0, SCHED_FIFO | SCHED_RESET_ON_FORK, &sp)) fprintf(stderr, "Note: not real-time\n");
        mlockall(MCL_CURRENT | MCL_FUTURE);
        if (link_tx_open(1)) { pico_ctl_stop(); return 1; }
    }
#endif
    int rc = 0;
    if (!fi && players_start(&cfg, sq)) { stop = 1; rc = 1; }

    amp32_crc32_init();
    enum { N = AMP32_BLOCK_FRAMES * AMP32_CHANNELS };
    static int32_t raw[N], smp[N]; static float x[N]; static uint32_t tx[AMP32_TX_WORDS];
    uint32_t seq = 0; double t0 = now(), next_check = t0 + 1;
    unsigned renew = 0; double renew_at = 0;             // cards that restart, because a speaker test was switched on or off
    static play_watch_t watch[CFG_MAX_PLAYERS]; static autopower_t ap; static ctl_snap_t snap;
    while (!stop && !ctl_restart()) {
        if (fi) {
            size_t got = fread(raw, 4, N, fi);
            if (!got) break;
            memset(raw + got, 0, (N - got) * 4);
            for (int i = 0; i < N; i++) x[i] = (float)raw[i] * (1.0f / 2147483648.0f);
        } else players_read(x);
        const settings_t *next = ctl_settings();
        if (next && dsp_follow(&dsp, &next->dsp)) {
            uint32_t x_test = cfg.no_test ^ next->cfg.no_test;
            for (int i = 0; i < 8; i++) if (x_test >> 4 * i & 0xF) { renew |= 1u << i; renew_at = now(); }
            cfg = next->cfg; cards = used_cards(&dsp); ctl_settings_done();
        }
        dsp_run(&dsp, x, smp, AMP32_BLOCK_FRAMES);
        double tn = now(); bool clear;
        bool play = false, sound = false;
        for (int i = 0; !fi && i < cfg.n_players; i++) {
            const player_t *p = players_get(i); int c;
            while (seq % 20 == 0 && (c = players_command(i))) if (play_command(&watch[i], (char)c, tn - t0) && heard(&dsp, i)) {
                play = true; fprintf(stderr, "Player \"%s\" starts\n", cfg.player[i].name); }
            if (p->sound) { play_sound(&watch[i], tn - t0); if (heard(&dsp, i)) sound = true; }
            snap.player[i].running = p->fd >= 0; snap.player[i].playing = play_active(&watch[i], tn - t0);
            snap.player[i].underruns = p->underruns; snap.player[i].starts = p->starts;
        }
        if (ctl_unblock()) autopower_clear(&ap);
        ap_amp_t amp = pico_ctl_amp(); bool was = ap.blocked;
        int act = autopower(&ap, &amp, play, sound, cfg.auto_on, cfg.auto_off, tn - t0);
        if (act) { fprintf(stderr, act > 0 ? "Amplifier on\n" : "Nothing plays: amplifier off\n"); ctl_power(act > 0); }
        if (ap.blocked && !was) fprintf(stderr, "The amplifier went off by itself or did not start. A player does not switch it on until somebody clears this\n");
        players_hold(ap.hold); snap.blocked = ap.blocked;
        if (sq_path && seq % 20 == 0) {                  // 100 times a second
            snap.uptime = tn - t0; snap.n_players = fi ? 0 : cfg.n_players;
            for (int i = 0; i < (int)AMP32_CHANNELS; i++) { snap.peak[i] = dsp.out[i].peak; dsp.out[i].peak = 0; snap.limiting[i] = dsp.out[i].lim_gain; }
            ctl_publish(&snap);
        }
        uint32_t req = ctl_flags(tn, &clear);
        // The Pico still plays what it has in its queue, so wait for the end of the fade. Its outputs stay silent for DSP_CARD_RESTART.
        if (renew && tn - renew_at > 0.3) renew = 0;
        unsigned off_now = clear ? 0xFF : renew && tn - renew_at > 0.1 ? renew : 0;
        amp32_build_block(tx, smp, seq++, req | AMP32_FLAG_TAS(cfg.tas) | AMP32_FLAG_CTL | AMP32_FLAG_ON(cards & ~off_now) | (pico_ctl_bye() ? AMP32_FLAG_BYE : 0), cfg.no_test);
        if (fo) { if (fwrite(tx, 4, AMP32_TX_WORDS, fo) != AMP32_TX_WORDS) { perror(file); rc = 1; break; } }
#ifdef AMP32_HAVE_LINK
        else if (link_tx_write(tx, 1)) { rc = 1; break; }     // waits: the amplifier's crystal sets the speed
#endif
        double t = now();
        if (paced && t0 + seq * (AMP32_BLOCK_FRAMES / (double)AMP32_RATE) > t) usleep((useconds_t)((t0 + seq * (AMP32_BLOCK_FRAMES / (double)AMP32_RATE) - t) * 1e6));
        if (!fi && t >= next_check) { players_check(t); next_check = t + 1; }
    }
    // Cards off before the audio stops. The Pico does the same by itself 1 s after the last block.
    memset(smp, 0, sizeof smp);
    for (int i = 0; i < 40 && !rc; i++) {
        amp32_build_block(tx, smp, seq++, AMP32_FLAG_TAS(cfg.tas) | AMP32_FLAG_CTL, cfg.no_test);
        if (fo) { if (fwrite(tx, 4, AMP32_TX_WORDS, fo) != AMP32_TX_WORDS) break; }
#ifdef AMP32_HAVE_LINK
        else if (link_tx_write(tx, 1)) break;
#endif
    }
    ctl_stop();
    pico_ctl_stop();
    players_stop();
    if (fo && fclose(fo)) { perror(file); return 1; }
    return rc;
}
