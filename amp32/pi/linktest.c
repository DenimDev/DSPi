// Bench test for the Pi 5 to Pico 2 link. Sends blocks as fast as the Pico takes them,
// then compares its own count with the Pico's.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include "link_tx.h"
#include "pack.h"

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

static int tty_open(const char *dev) {
    int fd = open(dev, O_RDWR | O_NOCTTY);
    if (fd < 0) { perror(dev); return -1; }
    struct termios t;
    tcgetattr(fd, &t); cfmakeraw(&t); tcsetattr(fd, TCSANOW, &t); tcflush(fd, TCIOFLUSH);
    return fd;
}
// Sends a command and returns the first answer line that starts with want.
static int ask(int fd, const char *cmd, const char *want, char *out, size_t n) {
    dprintf(fd, "%s\n", cmd);
    size_t k = 0; double end = now() + 2;
    while (now() < end) {
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, 100) <= 0) continue;
        char c;
        if (read(fd, &c, 1) != 1) continue;
        if (c == '\n' || c == '\r') {
            out[k] = 0;
            if (k && !strncmp(out, want, strlen(want))) return 0;
            k = 0;
        } else if (k < n - 1) out[k++] = c;
    }
    out[0] = 0;
    return -1;
}
static long field(const char *s, const char *key) {
    const char *p = strstr(s, key);
    return p ? strtol(p + strlen(key), NULL, 10) : -1;
}

int main(int argc, char **argv) {
    double secs = 60; float div = 1; const char *dev = "/dev/ttyACM0";
    int o;
    while ((o = getopt(argc, argv, "s:d:t:")) != -1) {
        if (o == 's') secs = atof(optarg);
        else if (o == 'd') div = (float)atof(optarg);
        else if (o == 't') dev = optarg;
        else { fprintf(stderr, "usage: linktest [-s seconds] [-d clock divider, 1 = 25 MHz] [-t pico tty]\n"); return 2; }
    }
    int fd = tty_open(dev);
    if (fd < 0) return 2;
    char s[512];
    if (ask(fd, "status", "status", s, sizeof s)) { fprintf(stderr, "No answer from the Pico on %s\n", dev); return 2; }

    amp32_crc32_init();
    struct sched_param sp = { .sched_priority = 50 };
    if (sched_setscheduler(0, SCHED_FIFO, &sp)) fprintf(stderr, "Note: not real-time. Run with sudo for the real result.\n");
    mlockall(MCL_CURRENT | MCL_FUTURE);

    static int32_t smp[AMP32_BLOCK_FRAMES * AMP32_CHANNELS];
    for (unsigned f = 0; f < AMP32_BLOCK_FRAMES; f++)
        for (unsigned c = 0; c < AMP32_CARDS; c++)
            for (unsigned k = 0; k < AMP32_SLOTS; k++)
                smp[f * AMP32_CHANNELS + c * AMP32_SLOTS + k] = (int32_t)amp32_test_sample(c, amp32_channel_slot[k]);

    if (link_tx_open(div)) return 2;
    static uint32_t tx[AMP32_TX_WORDS];
    uint32_t seq = 0;
    // Half a second to fill the queue and get in step, then count.
    double t0 = now();
    while (now() - t0 < 0.5) { amp32_build_block(tx, smp, seq++, AMP32_FLAG_TEST, 0); if (link_tx_write(tx, 1)) return 2; }
    ask(fd, "clear", "ok", s, sizeof s);
    uint32_t first = seq; double worst = 0; t0 = now();
    double last = t0;
    while (last - t0 < secs) {
        amp32_build_block(tx, smp, seq++, AMP32_FLAG_TEST, 0);
        if (link_tx_write(tx, 1)) return 2;
        double t = now(); if (t - last > worst) worst = t - last; last = t;
    }
    char st[512], self[128];
    int bad = ask(fd, "status", "status", st, sizeof st);
    // The self-test needs data that keeps coming. The Pico holds 16 ms or more, which is enough.
    for (int i = 0; i < 40; i++) { amp32_build_block(tx, smp, seq++, AMP32_FLAG_TEST, 0); link_tx_write(tx, 1); }
    bad |= ask(fd, "selftest", "selftest", self, sizeof self);
    link_tx_close();

    double rate = (seq - 40 - first) / (last - t0);
    long crc = field(st, "crc="), gaps = field(st, "gaps="), und = field(st, "underruns="), res = field(st, "resyncs="), bclk = field(st, "bclk=");
    printf("Pico: %s\nPico: %s\n", st, self);
    printf("Sent %.1f blocks/s (%.2f MB/s). Longest wait %.1f ms.\n", rate, rate * AMP32_BLOCK_WORDS * 4 / 1e6, worst * 1e3);
    double need = bclk / 128.0 / AMP32_BLOCK_FRAMES;
    int ok = !bad && crc == 0 && gaps == 0 && und == 0 && res == 0 && bclk > 0 && rate > need * 0.995 && strstr(self, "PASS");
    printf("%s\n", ok ? "PASS" : "FAIL");
    return !ok;
}
