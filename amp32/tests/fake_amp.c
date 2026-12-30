// Stands in for the Pico, the backplane and the power supply, for tests of amp32d and amp32_api.py on a PC.
// It runs the real power sequence (pico/power.c) on the real blocks of amp32d. The hardware around it is a simple model.
//   fake_amp <blocks: a FIFO, "amp32d -o"> <link to make for the status, "amp32d -t"> [present cards, hex] [TAS6884 cards] [AS2 cards]
// Commands on stdin: press (front button) | hold (button for 4 s: clears a protection fault) | trip (protection switches off)
//   dead 0|1 (supply does not start) | fault <mask> | open <mask> (TAS6884 outputs of all such cards without a speaker) | short <mask> (the same, with a short circuit) | silent 0|1 (no status)
// SPDX-License-Identifier: GPL-3.0-or-later
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include "amp32_crc32.h"
#include "amp32_proto.h"
#include "power.h"

// How long a TAS6884 card needs to start. Made-up numbers, not from the chip.
static uint32_t start_ms(uint8_t no_test) { return no_test ? 1000 : 300; }
static uint32_t ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000); }

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    uint8_t present = argc > 3 ? (uint8_t)strtoul(argv[3], NULL, 16) : 3, tas = argc > 4 ? (uint8_t)strtoul(argv[4], NULL, 16) : 2, as2 = argc > 5 ? (uint8_t)strtoul(argv[5], NULL, 16) : 0;
    setvbuf(stdout, NULL, _IOLBF, 0);
    int m, s; if (openpty(&m, &s, NULL, NULL, NULL)) return 1;
    struct termios tio; tcgetattr(s, &tio); cfmakeraw(&tio); tcsetattr(s, TCSANOW, &tio); fcntl(m, F_SETFL, O_NONBLOCK);
    unlink(argv[2]); if (symlink(ttyname(s), argv[2])) { perror(argv[2]); return 1; }
    int fd = open(argv[1], O_RDONLY | O_NONBLOCK); if (fd < 0) { perror(argv[1]); return 1; }
    int keep = open(argv[1], O_WRONLY | O_NONBLOCK); (void)keep;
    amp32_crc32_init();
    pwr_t p; pwr_init(&p); pwr_in_t in = { .switch_low = true };
    static uint8_t buf[AMP32_TX_WORDS * 4]; size_t n = 0; char cmd[64]; size_t cn = 0;
    uint32_t ctl = 0, ctl_at = 0, start = ms(), done = 0, latch_at = 0, off_at = 0, ps_low = 0, press_end = 0, on_at[8] = { 0 }, crc = 0, seq = 0, gaps = 0, good = 0;
    bool latch = false, ps = false, seen = false, dead = false, locked = false, silent = false; uint32_t no_test = 0; uint8_t fault = 0, open_ch = 0, short_ch = 0, nt[8] = { 0 }, was = 0; int last_state = -1;
    bool in_open = true;
    for (;;) {
        struct pollfd pf[2] = { { fd, POLLIN, 0 }, { in_open ? 0 : -1, POLLIN, 0 } };
        poll(pf, 2, 1);
        ssize_t k;
        while ((k = read(fd, buf + n, sizeof buf - n)) > 0) if ((n += (size_t)k) == sizeof buf) {
            const amp32_block_t *b = (const amp32_block_t *)(buf + 4); n = 0;
            if (b->magic != AMP32_MAGIC || amp32_crc32((const uint32_t *)b, AMP32_CRC_WORDS) != b->crc) { crc++; continue; }
            if (good && b->seq != seq + 1 && b->seq) gaps++;
            seq = b->seq; good++; ctl = b->flags; no_test = b->no_test; ctl_at = ms(); in.order = AMP32_FLAG_TAS_MASK(ctl); in.order_ok = true;
        }
        if (pf[1].revents) {
            char c; if (read(0, &c, 1) <= 0) in_open = false;
            else if (c != '\n') { if (cn < sizeof cmd - 1) cmd[cn++] = c; }
            else {
                cmd[cn] = 0; cn = 0; unsigned v = 0; sscanf(cmd, "%*s %x", &v); uint32_t t = ms();
                if (!strcmp(cmd, "press")) { press_end = t + 200; if (!latch && !locked && !dead) { latch = true; seen = false; latch_at = t; } }
                else if (!strcmp(cmd, "hold")) { press_end = t + 4000; locked = false; if (latch) { latch = false; off_at = t; } }
                else if (!strcmp(cmd, "trip")) { locked = true; if (latch) { latch = false; off_at = t; } }
                else if (!strncmp(cmd, "dead", 4)) dead = v; else if (!strncmp(cmd, "fault", 5)) fault = (uint8_t)v;
                else if (!strncmp(cmd, "open", 4)) open_ch = (uint8_t)v; else if (!strncmp(cmd, "short", 5)) short_ch = (uint8_t)v; else if (!strncmp(cmd, "silent", 6)) silent = v;
                else printf("unknown: %s\n", cmd);
            }
        }
        for (uint32_t now = ms() - start; done < now; done++) {
            uint32_t t = start + done;
            // Power supply: PS_ON rises in standby = a press. The latch needs PS_ON within 30 s, and goes off 250 ms after PS_ON.
            if (p.ps_on && !ps && !in.rail && !latch && !locked && !dead) { latch = true; seen = false; latch_at = t; }
            if (p.ps_on && !ps && in.rail) seen = true;
            ps = p.ps_on; if (ps) ps_low = 0; else ps_low++;
            if (latch && ((seen && ps_low > 250) || (!seen && t - latch_at > 30000))) { latch = false; off_at = t; }
            in.rail = latch ? t - latch_at > 400 : off_at && t - off_at < 600 && t - latch_at > 400;
            in.pvdd_ok = latch && t - latch_at > 1200; in.crowbar_n = !locked;
            in.switch_low = !in.rail || t < press_end;
            in.clocks_ok = in.i2c_ok = p.reset_n;
            in.req_ok = ctl && (int32_t)(t - ctl_at) < 1000; in.want = in.req_ok ? AMP32_FLAG_ON_MASK(ctl) : 0;
            in.req_on = in.req_ok && (ctl & AMP32_FLAG_POWER_ON); in.req_off = in.req_ok && (ctl & AMP32_FLAG_POWER_OFF);
            if (!p.ask_pi_shutdown) in.pi_done = false; else if (in.req_ok && (ctl & AMP32_FLAG_BYE)) in.pi_done = true;
            in.present = present; in.tas = tas; in.as2 = as2; in.fault = fault & p.enable;
            pwr_tick(&p, &in);
            for (int i = 0; i < 8; i++) if ((p.enable & ~was) >> i & 1) { on_at[i] = t; nt[i] = no_test >> 4 * i & 0xF; }
            if (p.state != last_state || p.enable != was) printf("%7.2f s  %s, cards on %02x%s\n", done / 1000.0, in.rail ? pwr_state_name(p.state) : "standby", p.enable, p.wake == WAKE_BUSY ? ", waking" : "");
            last_state = p.state; was = p.enable;
            if (done % 100 || silent) continue;
            uint8_t busy = 0; for (int i = 0; i < 8; i++) if ((p.enable & tas) >> i & 1 && t - on_at[i] <= start_ms(nt[i])) busy |= (uint8_t)(1u << i);
            char x[400]; unsigned q = done / 100 % 10; int l = 0;
            if (q % 5 == 0) l = snprintf(x, sizeof x, "status state=%s good=%u crc=%u gaps=%u underruns=0 resyncs=0 queued=64 bclk=12288000 want=%02x on=%02x present=%02x fault=%02x latched=%02x tas=%02x order_wrong=%02x talarm=0 i2c=%d rail=%d wake=%s pvdd=%d crowbar=%d clocks=%d as2=%02x busy=%02x\n",
                pwr_state_name(p.state), good, crc, gaps, in.want, p.enable, in.present, in.fault, p.latched, in.tas, p.mismatch, in.i2c_ok, in.rail, pwr_wake_name(p.wake), in.pvdd_ok, !in.crowbar_n, in.clocks_ok, in.as2, busy);
            else { unsigned c = q < 5 ? q - 1 : q - 2; if (in.rail && (tas >> c & 1)) { unsigned ok = 15 & ~((open_ch & ~nt[c]) | short_ch); bool run = (p.enable >> c & 1) && t - on_at[c] > start_ms(nt[c]);
                l = snprintf(x, sizeof x, "tas slot=%u state=%s play=%x load_ok=%x short=%x stuck=0 load=0000 error=none info=00000000\n", c + 1, run ? "run" : p.enable >> c & 1 ? "load-test" : "off", run ? ok : 0, run ? ok : 0, run ? short_ch : 0); } }
            if (l > 0 && write(m, x, (size_t)l) < 0) {}
            char junk[256]; while (read(m, junk, sizeof junk) > 0) {}
        }
    }
}
