// SPDX-License-Identifier: GPL-3.0-or-later
#include "pico_ctl.h"
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static const char *tty, *off_cmd;
static pthread_t th;
static volatile bool quit, bye;
static bool started, off_done;
static pico_words_t words;
static ap_amp_t amp, amp_of(const char *s);
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static bool say(int fd, const char *s) { size_t n = strlen(s); return write(fd, s, n) == (ssize_t)n; }

static void keep(const char *s) {
    pthread_mutex_lock(&lock);
    if (!strncmp(s, "status ", 7)) { snprintf(words.status, sizeof words.status, "%.399s", s); words.at = now(); amp = amp_of(s); }
    else if (!strncmp(s, "tas slot=", 9) && s[9] >= '1' && s[9] <= '8') snprintf(words.tas[s[9] - '1'], sizeof words.tas[0], "%.159s", s);
    pthread_mutex_unlock(&lock);
}
void pico_ctl_words(pico_words_t *w) { pthread_mutex_lock(&lock); *w = words; pthread_mutex_unlock(&lock); }
double pico_ctl_now(void) { return now(); }
static unsigned field(const char *s, const char *name, int base) { const char *p = strstr(s, name); return p ? (unsigned)strtoul(p + strlen(name), NULL, base) : 0; }
static ap_amp_t amp_of(const char *s) {
    ap_amp_t a = { .state = AP_UNKNOWN };
    if (!strstr(s, " rail=")) return a;
    a.trip = field(s, " rail=", 10) && field(s, " crowbar=", 10);
    if (!field(s, " rail=", 10)) a.state = strstr(s, " wake=busy") ? AP_WAKING : strstr(s, " wake=failed") ? AP_FAILED : AP_OFF;
    else if (strstr(s, "state=run ")) a.state = AP_ON;
    else a.state = strstr(s, "state=wait-supply ") || strstr(s, "state=clock-settle ") ? AP_RISING : AP_STOPPING;
    unsigned expect = field(s, " want=", 16) & field(s, " present=", 16) & ~field(s, " latched=", 16) & ~field(s, " order_wrong=", 16);
    a.ready = field(s, " want=", 16) && (field(s, " on=", 16) & expect) == expect && !(field(s, " busy=", 16) & expect);
    return a;
}
ap_amp_t pico_ctl_amp(void) {
    static ap_amp_t last; static double at;
    if (!pthread_mutex_trylock(&lock)) { last = amp; at = words.at; pthread_mutex_unlock(&lock); }
    return at && now() - at < 3 ? last : (ap_amp_t){ .state = AP_UNKNOWN };
}

static void line(const char *s) {
    keep(s);
    static char last[200];
    if (!strncmp(s, "tas ", 4)) {                       // a TAS6884 card: log what changes
        static char seen[8][160]; const char *q = strstr(s, "slot="); int k = q ? atoi(q + 5) - 1 : -1;
        if (k >= 0 && k < 8 && strncmp(seen[k], s, 150)) { snprintf(seen[k], sizeof seen[k], "%.150s", s); fprintf(stderr, "Pico: %s\n", s); }
        return;
    }
    bool status = !strncmp(s, "status ", 7);
    // The state shows the switch too, in case the event line was lost.
    bool off = !strcmp(s, "event power-off") || (status && (strstr(s, "state=muting") || strstr(s, "state=clock-off") || strstr(s, "state=wait-pi")));
    if (status && !off) off_done = bye = false;          // switched on again while the Pi kept running
    if (off && !*off_cmd) off_done = bye = true;
    else if (off && !off_done) {
        off_done = true;
        fprintf(stderr, "Power switch: %s\n", off_cmd);
        if (system(off_cmd)) fprintf(stderr, "Power-off command failed\n");
    }
    if (!status) return;
    const char *w = strstr(s, "want=");
    // Log the card states when they change.
    if (w && strncmp(w, last, sizeof last - 1)) { snprintf(last, sizeof last, "%s", w); fprintf(stderr, "Pico: %s\n", s); }
}

static void *run(void *arg) {
    (void)arg;
    int fd = -1; bool told = false; char buf[512]; size_t n = 0; double next = 0, heard = 0;
    while (!quit) {
        if (fd < 0) {
            fd = open(tty, O_RDWR | O_NOCTTY | O_NONBLOCK);
            if (fd < 0) { if (!told) { perror(tty); told = true; } usleep(500000); continue; }
            struct termios t; if (!tcgetattr(fd, &t)) { cfmakeraw(&t); cfsetspeed(&t, B115200); t.c_cflag |= CLOCAL; tcsetattr(fd, TCSANOW, &t); }
            told = false; n = 0; next = 0; heard = now();
        }
        double t = now(); bool bad = false;
        if (t >= next) { bad = !say(fd, "status\n"); next = t + 1; }
        struct pollfd p = { fd, POLLIN, 0 };
        if (!bad && poll(&p, 1, 100) > 0) {
            char c[128]; ssize_t k = read(fd, c, sizeof c);
            if (k <= 0) bad = true;
            for (ssize_t i = 0; i < k; i++) {
                if (c[i] == '\n' || c[i] == '\r') { buf[n] = 0; if (n) { line(buf); heard = t; } n = 0; }
                else if (n < sizeof buf - 1) buf[n++] = c[i];
            }
        }
        if (bad || t - heard > 5) { fprintf(stderr, "No answer from the Pico\n"); close(fd); fd = -1; usleep(500000); }
    }
    if (fd >= 0) close(fd);
    return NULL;
}

bool pico_ctl_bye(void) { return bye; }
int pico_ctl_start(const char *dev, const char *cmd) {
    tty = dev; off_cmd = cmd;
    started = !pthread_create(&th, NULL, run, NULL);
    return started ? 0 : -1;
}
void pico_ctl_stop(void) { if (started) { quit = true; pthread_join(th, NULL); started = false; } }
