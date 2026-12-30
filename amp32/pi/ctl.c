// SPDX-License-Identifier: GPL-3.0-or-later
#include "ctl.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include "pico_ctl.h"

#define REQ_LEAD   0.1             // request bits stay 0 for this long first, because only a change counts
#define REQ_TIME   1.0
#define CLEAR_TIME 0.2

static int fd = -1;
static bool started;
static pthread_t th;
static volatile bool quit;
static const char *conf_path;
static char sock_path[100];
static cfg_t cur;                  // only the socket thread uses it, after the start
static settings_t next;
enum { IDLE, OFFERED, TAKEN };
static atomic_int offer;
static atomic_bool restart, unblock;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static ctl_snap_t snap;            // under lock
static double pw_at, clear_at;     // under lock
static bool pw_on;

void ctl_publish(const ctl_snap_t *s) {
    if (pthread_mutex_trylock(&lock)) return;
    ctl_snap_t old = snap; snap = *s;
    for (unsigned i = 0; i < AMP32_CHANNELS; i++) { snap.peak[i] = fmax(old.peak[i], s->peak[i]); snap.limiting[i] = fmin(old.limiting[i], s->limiting[i]); }
    pthread_mutex_unlock(&lock);
}

const settings_t *ctl_settings(void) {
    int want = OFFERED;
    return atomic_compare_exchange_strong(&offer, &want, TAKEN) || want == TAKEN ? &next : NULL;
}
void ctl_settings_done(void) { atomic_store(&offer, IDLE); }
bool ctl_unblock(void) { return atomic_exchange(&unblock, false); }
bool ctl_restart(void) { return atomic_load(&restart); }

void ctl_power(bool on) { pthread_mutex_lock(&lock); pw_on = on; pw_at = pico_ctl_now(); pthread_mutex_unlock(&lock); }

uint32_t ctl_flags(double t, bool *clear) {
    static uint32_t f; static bool c;                      // keeps the last answer if the lock is taken
    if (!pthread_mutex_trylock(&lock)) {
        bool now_on = pw_at && t >= pw_at + REQ_LEAD && t < pw_at + REQ_LEAD + REQ_TIME;
        f = !now_on ? 0 : pw_on ? AMP32_FLAG_POWER_ON : AMP32_FLAG_POWER_OFF;
        c = clear_at && t < clear_at + CLEAR_TIME;
        pthread_mutex_unlock(&lock);
    }
    *clear = c;
    return f;
}

static bool same_players(const cfg_t *a, const cfg_t *b) {
    if (a->n_players != b->n_players || strcmp(a->server, b->server)) return false;
    for (int i = 0; i < a->n_players; i++) if (strcmp(a->player[i].name, b->player[i].name) || strcmp(a->player[i].id, b->player[i].id)) return false;
    return true;
}

static void reload(char *out, size_t n) {
    char err[256] = "";
    if (atomic_load(&offer) != IDLE) { snprintf(out, n, "error busy\n"); return; }
    if (config_load(conf_path, &next.cfg, &next.dsp, err, sizeof err)) { snprintf(out, n, "error %s\n", err); return; }
    if (!same_players(&cur, &next.cfg)) { atomic_store(&restart, true); snprintf(out, n, "restart\n"); return; }
    atomic_store(&offer, OFFERED);
    for (int i = 0; i < 200 && atomic_load(&offer) != IDLE; i++) usleep(10000);
    int want = OFFERED;
    if (atomic_compare_exchange_strong(&offer, &want, IDLE)) { snprintf(out, n, "error the audio is stopped, is the Pico connected?\n"); return; }
    cur = next.cfg;
    snprintf(out, n, "ok\n");
}

static double todb(double v) { return v < 1e-7 ? -140 : 20 * log10(v); }
static void clean(char *s) { for (; *s; s++) if (*s < ' ' || *s > '~' || *s == '"' || *s == '\\') *s = '?'; }

static void state(char *out, size_t size) {
    pico_words_t w; pico_ctl_words(&w); clean(w.status);
    pthread_mutex_lock(&lock);
    ctl_snap_t s = snap;
    for (unsigned i = 0; i < AMP32_CHANNELS; i++) { snap.peak[i] = 0; snap.limiting[i] = 1; }
    pthread_mutex_unlock(&lock);
    size_t n = 0;
#define P(...) do { int k = snprintf(out + n, size - n, __VA_ARGS__); if (k > 0) n += (size_t)k; if (n >= size) n = size - 1; } while (0)
    P("{\"uptime\":%.1f,\"blocked\":%s,\"pico\":{\"age\":", s.uptime, s.blocked ? "true" : "false");
    if (w.at) P("%.2f", pico_ctl_now() - w.at); else P("null");
    P(",\"status\":\"%s\",\"tas\":[", w.status);
    for (int i = 0; i < 8; i++) { clean(w.tas[i]); P("%s\"%s\"", i ? "," : "", w.tas[i]); }
    P("]},\"players\":[");
    for (int i = 0; i < s.n_players; i++) P("%s{\"running\":%s,\"playing\":%s,\"underruns\":%lu,\"starts\":%lu}", i ? "," : "", s.player[i].running ? "true" : "false", s.player[i].playing ? "true" : "false", s.player[i].underruns, s.player[i].starts);
    P("],\"peak\":[");
    for (unsigned i = 0; i < AMP32_CHANNELS; i++) P("%s%.1f", i ? "," : "", todb(s.peak[i]));
    P("],\"limiting\":[");
    for (unsigned i = 0; i < AMP32_CHANNELS; i++) P("%s%.1f", i ? "," : "", fmax(0, -todb(s.limiting[i])));
    P("]}\n");
#undef P
}

static void serve(int c) {
    static char out[16384]; char in[64]; size_t n = 0;
    struct timeval tv = { 2, 0 }; setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv); setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    while (n < sizeof in - 1) { ssize_t k = read(c, in + n, 1); if (k <= 0) return; if (in[n] == '\n') break; n++; }
    in[n] = 0;
    if (!strcmp(in, "state")) state(out, sizeof out);
    else if (!strcmp(in, "reload")) reload(out, sizeof out);
    else if (!strcmp(in, "power on") || !strcmp(in, "power off")) { if (in[7] == 'n') atomic_store(&unblock, true); ctl_power(in[7] == 'n'); snprintf(out, sizeof out, "ok\n"); }
    else if (!strcmp(in, "clear")) { pthread_mutex_lock(&lock); clear_at = pico_ctl_now(); pthread_mutex_unlock(&lock); atomic_store(&unblock, true); snprintf(out, sizeof out, "ok\n"); }
    else snprintf(out, sizeof out, "error unknown request\n");
    for (size_t p = 0, l = strlen(out); p < l;) { ssize_t k = send(c, out + p, l - p, MSG_NOSIGNAL); if (k <= 0) return; p += (size_t)k; }
}

static void *run(void *arg) {
    (void)arg;
    while (!quit) {
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, 200) <= 0) continue;
        int c = accept4(fd, NULL, NULL, SOCK_CLOEXEC);
        if (c < 0) continue;
        serve(c); close(c);
    }
    return NULL;
}

int ctl_start(const char *path, const char *conf, const cfg_t *running) {
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    if (strlen(path) >= sizeof sock_path) { errno = ENAMETOOLONG; perror(path); return -1; }
    strcpy(sock_path, path); strcpy(a.sun_path, path);
    conf_path = conf; cur = *running;
    for (unsigned i = 0; i < AMP32_CHANNELS; i++) snap.limiting[i] = 1;
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    unlink(path);
    if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof a) || chmod(path, 0660) || listen(fd, 8)) { perror(path); return -1; }
    started = !pthread_create(&th, NULL, run, NULL);
    return started ? 0 : -1;
}
void ctl_stop(void) { if (started) { quit = true; pthread_join(th, NULL); started = false; close(fd); unlink(sock_path); } }
