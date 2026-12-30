// SPDX-License-Identifier: GPL-3.0-or-later
#include "players.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

static player_t pl[CFG_MAX_PLAYERS];
static const cfg_t *cfg;
static const char *prog;
static bool holding;

void player_fill(player_t *p) {
    while (p->fd >= 0 && p->n < sizeof p->buf) {
        size_t w = (p->rd + p->n) % sizeof p->buf, room = sizeof p->buf - p->n;
        if (room > sizeof p->buf - w) room = sizeof p->buf - w;
        ssize_t k = read(p->fd, p->buf + w, room);
        if (k > 0) { p->n += (size_t)k; continue; }
        if (k == 0) { close(p->fd); p->fd = -1; }        // the program stopped
        else if (errno == EINTR) continue;
        return;
    }
}

void player_take(player_t *p, float *out) {
    enum { B = AMP32_BLOCK_FRAMES };
    if (!p->running && p->n >= PL_START_FRAMES * PL_FRAME) p->running = true;
    if (p->running && p->n < B * PL_FRAME) { p->running = false; p->underruns++; }
    p->sound = false;
    if (!p->running) { for (unsigned f = 0; f < B; f++) out[f * AMP32_CHANNELS] = out[f * AMP32_CHANNELS + 1] = 0; return; }
    int32_t s[B * 2];                                    // whole frames, so the read point stays aligned
    size_t a = sizeof p->buf - p->rd; if (a > sizeof s) a = sizeof s;
    memcpy(s, p->buf + p->rd, a); memcpy((char *)s + a, p->buf, sizeof s - a);
    p->rd = (p->rd + sizeof s) % sizeof p->buf; p->n -= sizeof s;
    for (unsigned f = 0; f < B; f++) for (int c = 0; c < 2; c++) out[f * AMP32_CHANNELS + c] = (float)s[f * 2 + c] * (1.0f / 2147483648.0f);
    for (unsigned i = 0; i < B * 2; i++) if (s[i] > 2147 || s[i] < -2147) { p->sound = true; break; }      // -120 dB
}

void players_hold(bool on) { holding = on; }

// Squeezelite writes "... strm command s" for each command. Its other messages of this kind are dropped, errors go to our log.
int players_command(int i) {
    player_t *p = &pl[i]; char c;
    while (p->log >= 0) {
        ssize_t k = read(p->log, &c, 1);
        if (k == 0) { close(p->log); p->log = -1; }
        if (k <= 0) return 0;
        if (c != '\n') { if (p->text_n < sizeof p->text - 1) p->text[p->text_n++] = c; continue; }
        p->text[p->text_n] = 0; p->text_n = 0;
        const char *q = strstr(p->text, "strm command ");
        if (q) { if (q[13] && strchr("supq", q[13])) return q[13]; }
        else if (!strstr(p->text, "slimproto") && !strstr(p->text, "process") && !strstr(p->text, "send")) fprintf(stderr, "%s: %s\n", cfg->player[i].name, p->text);
    }
    return 0;
}
const player_t *players_get(int i) { return &pl[i]; }

// Music Assistant knows a player by its MAC address. It must stay the same, so it comes from this computer and the id.
static void mac_of(const char *key, char out[18]) {
    uint64_t h = 1469598103934665603ull; char id[64] = ""; FILE *f = fopen("/etc/machine-id", "r");
    if (f) { if (!fgets(id, sizeof id, f)) id[0] = 0; fclose(f); }
    for (const char *s = id; *s; s++) h = (h ^ (uint8_t)*s) * 1099511628211ull;
    for (const char *s = key; *s; s++) h = (h ^ (uint8_t)*s) * 1099511628211ull;
    h ^= h >> 29;
    snprintf(out, 18, "02:%02x:%02x:%02x:%02x:%02x", (unsigned)(h & 255), (unsigned)(h >> 8 & 255), (unsigned)(h >> 16 & 255), (unsigned)(h >> 24 & 255), (unsigned)(h >> 32 & 255));
}

static int launch(int i) {
    int fd[2], lg[2]; player_t *p = &pl[i];
    if (pipe2(fd, O_CLOEXEC)) return -1;
    if (pipe2(lg, O_CLOEXEC)) { close(fd[0]); close(fd[1]); return -1; }
    fcntl(lg[0], F_SETFL, O_NONBLOCK);
    fcntl(fd[0], F_SETPIPE_SZ, PL_PIPE_BYTES);
    fcntl(fd[0], F_SETFL, O_NONBLOCK);                   // only our end
    char mac[18], rate[24]; mac_of(cfg->player[i].id, mac);
    snprintf(rate, sizeof rate, "%u-%u", AMP32_RATE, AMP32_RATE);
    pid_t parent = getpid(), pid = fork();
    if (pid < 0) { close(fd[0]); close(fd[1]); close(lg[0]); close(lg[1]); return -1; }
    if (!pid) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() != parent) _exit(1);
        signal(SIGPIPE, SIG_DFL);
        dup2(fd[1], 1); dup2(lg[1], 2);
        int nul = open("/dev/null", O_RDONLY); if (nul >= 0) dup2(nul, 0);
        const char *a[24]; int n = 0;
        a[n++] = prog; a[n++] = "-n"; a[n++] = cfg->player[i].name; a[n++] = "-m"; a[n++] = mac;
        a[n++] = "-o"; a[n++] = "-"; a[n++] = "-a"; a[n++] = "32"; a[n++] = "-r"; a[n++] = rate; a[n++] = "-R"; a[n++] = "vLX";
        a[n++] = "-M"; a[n++] = "AMP32"; a[n++] = "-d"; a[n++] = "slimproto=debug";     // its messages show the play commands
        if (cfg->server[0]) { a[n++] = "-s"; a[n++] = cfg->server; }
        a[n] = NULL;
        execvp(prog, (char *const *)a);
        perror(prog); _exit(127);
    }
    close(fd[1]); close(lg[1]);
    if (p->log >= 0) close(p->log);
    p->log = lg[0]; p->text_n = 0;
    p->fd = fd[0]; p->pid = pid; p->rd = p->n = 0; p->running = false; p->starts++;
    return 0;
}

int players_start(const cfg_t *c, const char *program) {
    cfg = c; prog = program;
    for (int i = 0; i < c->n_players; i++) { pl[i].fd = pl[i].log = -1; if (launch(i)) { perror("player"); return -1; } }
    return 0;
}

void players_read(float *x) {
    for (int i = 0; i < cfg->n_players; i++) {
        if (holding) { pl[i].sound = false; for (unsigned f = 0; f < AMP32_BLOCK_FRAMES; f++) x[f * AMP32_CHANNELS + 2 * i] = x[f * AMP32_CHANNELS + 2 * i + 1] = 0; continue; }
        player_fill(&pl[i]); player_take(&pl[i], x + 2 * i);
    }
}

void players_check(double now) {
    for (int i = 0; i < cfg->n_players; i++) {
        player_t *p = &pl[i]; int st;
        if (p->pid > 0 && waitpid(p->pid, &st, WNOHANG) == p->pid) {
            fprintf(stderr, "Player \"%s\" stopped (%d). It starts again in 2 s.\n", cfg->player[i].name, WIFEXITED(st) ? WEXITSTATUS(st) : -WTERMSIG(st));
            p->pid = 0; p->retry_at = now + 2;
        }
        if (!p->pid && now >= p->retry_at) { if (p->fd >= 0) close(p->fd); p->fd = -1; if (launch(i)) p->retry_at = now + 2; }
    }
}

void players_stop(void) { if (cfg) for (int i = 0; i < cfg->n_players; i++) if (pl[i].pid > 0) kill(pl[i].pid, SIGTERM); }
