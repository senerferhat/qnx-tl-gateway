/*
 * tl_fakenode - a stand-in for the telemetry node inside the QNX VM (QNX program; POSIX calls only). Test equipment, not
 * part of the gateway: it lets the gate run cases that need a node that degrades, goes quiet, or obeys commands, without
 * the board. Battery and temperature values it sends are fixed synthetic numbers.
 *
 *   tl_fakenode -o <uplink> -t <tick file> [-n <scenario index>]                         replay mode
 *   tl_fakenode -o <uplink> -d <downlink> [-p <period ms>] [-H <s> [-E] [-Z]] [-U] [-L <ms>] [-T <seconds>] [-B <n> [-b]]
 *                                                                                                             live mode
 *     -o <path>  where the node's bytes go: a FIFO that tl_rx reads (mkfifo), or a file
 *     -t <file>  replay one scenario of a tick file (scripts/model/gen_dataset.py format): every 500 ms the bytes of the
 *                next tick, its frames spread evenly over the 500 ms as the board sends them (a silent tick writes
 *                nothing, which the gateway sees as a pause); at the end it closes the output (end of input for tl_rx)
 *     -n <i>     scenario index in the file (default 0)
 *     -d <path>  live mode: read tl-proto v1 command frames (docs/tl-proto-v1.md "Downlink", contract
 *                docs/command-channel.md) from this FIFO and answer them as the node firmware does: one ack per valid
 *                command, a duplicate only when cmd_seq, opcode and argument equal the last applied command
 *                (design decision 2026-12-08 19:55, lib tl_cmd_is_duplicate), set_period 10..1000, safe mode (1000 ms),
 *                reboot 0xB007 (ack, then a lone 0x00, hello and a boot frame with reset cause software; the reboot
 *                command itself, cmd_seq, opcode and argument, is kept across it)
 *     -p <ms>    live mode: sensor period at boot (default 10, as the board)
 *     -H <s>     live mode: the sensor task hangs s seconds after the start: the uplink goes silent, commands are still
 *                read (the UART work queue lives) and a reboot command ends the hang (it does not come back)
 *     -E         with -H: the last thing the node sends before the hang is one broken frame (a sensor frame with one
 *                encoded byte changed, never to 0x00), so the gateway is left with an open error incident, a path alarm
 *                that stays latched while the node is silent (guard case LATCH, vm/post_start.guard)
 *     -Z         with -H and -B: the hang waits until the last battery frame sent had an alarm bit set, so the gateway is
 *                left with only a stale battery bit (design decision 2026-12-08 22:30: not a latched alarm; guard case LATCH)
 *     -U         live mode: never ack (unresponsive node; commands are read and dropped)
 *     -L <ms>    live mode: the FIRST applied reboot's ack is lost and the node takes <ms> to boot (it reads no command
 *                meanwhile; the bytes wait in the FIFO, as in the node's receive ring). The guard's resend (same cmd_seq) is
 *                read after the boot frames and answered duplicate, because the node keeps the reboot command (cmd_seq,
 *                opcode, argument) across the reset (protocol.md "Downlink", node rules): the node does not reboot twice.
 * Contract details the live node also follows (protocol.md "Downlink", design decisions 2026-12-08 09:40): a sensor frame is sent
 * between every command and its ack while the sensor task runs (the node's main loop has the higher priority), so the
 * gateway must match acks by cmd_seq; idle 0x00 bytes (a 0x00 right after a delimiter) end a broken frame and are not
 * rx_bad; they are counted as idle_zeros, so the gate can check that the guard sends one before every command frame.
 *     -T <s>     live mode: run this long, then print the totals and exit (default 60)
 *     -B <n>     live mode: after every n-th sensor frame send one battery frame (type 0x03, docs/tl-proto-v1.md). The
 *                values are a synthetic replay of a fixed table of four packs (k_bat below), not a battery: the first is
 *                the protocol example (alarm bits silent + under_v), the second repeats it, the third clears the bits,
 *                the fourth raises under_v again. The totals line reports battery_edges, the rising bits the node sent (2 on
 *                the first frame, then 1 per under_v return and 1 per silent return), which tl_gw must count as
 *                bat_alarm_edges. Default 0 = none. As the node (protocol.md "Downlink", safe_mode): no battery frame
 *                in safe mode, and the replay pauses there (it advances only when a frame is sent).
 *     -b         with -B: instead of the four packs, the same synthetic shape as the node's QNX demo image replay
 *                (zephyr-canfd-node app/src/battery.c, invented values): a cycle of 130 battery frames, SoC 60 % down to
 *                1 % over 120 (2 per percent), over-temperature alarm (bit 3) on frames 20..29, under-voltage (bit 2) at
 *                SoC 5 % and below (110..119), then 10 frames "battery silent" (bit 0) with the last values. Used by
 *                the board guard dry run (vm/post_start.boardguard, FAKE=1).
 *
 * QNX API evidence (local doc library <qnx-doc-library>/, BlackBerry copyright, read only; pages are cited, not copied):
 *   open / read / write  com.qnx.doc.neutrino.lib_ref/topic/o/open.md, com.qnx.doc.neutrino.lib_ref/topic/r/read.md,
 *                        com.qnx.doc.neutrino.lib_ref/topic/w/write.md (EPIPE once the reader is gone)
 *   O_NONBLOCK on a FIFO com.qnx.doc.neutrino.lib_ref/topic/o/open.md
 *   signal (SIGPIPE)     com.qnx.doc.neutrino.lib_ref/topic/s/signal.md
 *   getopt               com.qnx.doc.neutrino.lib_ref/topic/g/getopt.md
 *   clock_gettime        com.qnx.doc.neutrino.lib_ref/topic/c/clock_gettime.md
 *   clock_nanosleep      com.qnx.doc.neutrino.lib_ref/topic/c/clock_nanosleep.md (TIMER_ABSTIME)
 *   nanosleep            com.qnx.doc.neutrino.lib_ref/topic/n/nanosleep.md
 *   mkfifo (the caller)  com.qnx.doc.neutrino.utilities/topic/m/mkfifo.md
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "tl_cmd.h"
#include "tl_monitor.h"
#include "tl_proto.h"

#define TICK_NS 500000000L

static uint32_t be32(const uint8_t *b)
{
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
}

static int write_all(int fd, const uint8_t *p, size_t n)
{
    while (n > 0) {
        ssize_t w = write(fd, p, n);

        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        p += (size_t)w;
        n -= (size_t)w;
    }
    return 0;
}

static void ts_add(struct timespec *t, long ns)
{
    t->tv_nsec += ns;
    while (t->tv_nsec >= 1000000000L) {
        t->tv_nsec -= 1000000000L;
        t->tv_sec++;
    }
}

static void sleep_until(const struct timespec *t)
{
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, t, NULL) == EINTR) {
    }
}

/* Write one tick's bytes with its frames spread over the tick: frame i of n starts at tick_start + i * 500 ms / n. */
static int write_tick(int fd, const uint8_t *b, uint32_t n, const struct timespec *tick_start)
{
    uint32_t frames = 0;
    uint32_t start = 0;
    uint32_t k = 0;

    for (uint32_t i = 0; i < n; i++) {
        frames += (b[i] == 0x00);
    }
    if (frames == 0) {
        return n > 0 ? write_all(fd, b, n) : 0;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (b[i] == 0x00) {
            struct timespec at = *tick_start;

            ts_add(&at, (long)((int64_t)TICK_NS * k / frames));
            sleep_until(&at);
            if (write_all(fd, b + start, i + 1u - start) != 0) {
                return -1;
            }
            start = i + 1u;
            k++;
        }
    }
    return (start < n) ? write_all(fd, b + start, n - start) : 0;
}

static int replay(const char *out_path, const char *tick_path, long want)
{
    FILE *f;
    char magic[6];
    int fd;
    long scen = -1;
    unsigned ticks = 0;
    static uint8_t buf[1u << 20];
    struct timespec next;

    f = fopen(tick_path, "rb");
    if (f == NULL || fread(magic, 1, 6, f) != 6 || memcmp(magic, "TLTK1\n", 6) != 0) {
        fprintf(stderr, "tl_fakenode: not a tick file: %s\n", tick_path);
        return 1;
    }
    fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644); /* a FIFO blocks here until the reader (tl_rx) opens it */
    if (fd < 0) {
        fprintf(stderr, "tl_fakenode: open %s: %s\n", out_path, strerror(errno));
        return 1;
    }
    if (clock_gettime(CLOCK_MONOTONIC, &next) != 0) {
        fprintf(stderr, "tl_fakenode: clock_gettime: %s\n", strerror(errno));
        return 1;
    }
    for (;;) {
        int k = fgetc(f);
        uint8_t h[4];
        uint32_t n;

        if (k == 'E' || (k == EOF && scen >= want)) {
            break;
        }
        if (k == 'S') {
            if (fread(h, 1, 4, f) != 4) {
                fprintf(stderr, "tl_fakenode: bad tick file (cut scenario record)\n");
                return 1;
            }
            if (++scen > want) {
                break;
            }
            continue;
        }
        if (k != 'T' || fread(h, 1, 4, f) != 4) {
            fprintf(stderr, "tl_fakenode: bad tick file\n");
            return 1;
        }
        n = be32(h);
        if (n > sizeof buf || (n > 0 && fread(buf, 1, n, f) != n)) {
            fprintf(stderr, "tl_fakenode: bad tick record\n");
            return 1;
        }
        if (scen != want) {
            continue;
        }
        if (write_tick(fd, buf, n, &next) != 0) {
            fprintf(stderr, "tl_fakenode: write: %s\n", strerror(errno));
            return 1;
        }
        ticks++;
        ts_add(&next, TICK_NS);
        sleep_until(&next);
    }
    if (scen < want) {
        fprintf(stderr, "tl_fakenode: scenario %ld not in %s\n", want, tick_path);
        return 1;
    }
    printf("TL_FAKENODE scenario=%ld ticks=%u done\n", want, ticks);
    fflush(stdout);
    close(fd);
    fclose(f);
    return 0;
}

#define LIVE_POLL_NS 10000000L /* 10 ms: command poll granularity */

typedef struct {
    int up, down;
    uint16_t seq;         /* node frame counter (record seq of every uplink frame) */
    unsigned period_ms;   /* sensor period in force */
    unsigned saved_period; /* the period before safe mode */
    int safe;
    tl_cmd_t last_applied; /* the last applied command: cmd_seq, opcode and argument (duplicate rule) */
    int have_applied;
    uint16_t rx_bad;
    uint32_t uptime_ms;
    unsigned long sensors, acks, cmds, reboots;
    unsigned long since_boot; /* sensor frames since the last boot (for -H) */
    int hung;             /* the uplink is silent (sensor task hung); commands are still read */
    int deaf;             /* -U: commands are read and dropped, never acked */
    unsigned lose_boot_ms; /* -L: lose the first applied reboot's ack, then boot this long */
    int ack_lost;         /* -L done */
    unsigned long interleaved; /* sensor frames sent between a command and its ack */
    unsigned long idle_zeros;  /* 0x00 bytes received right after a delimiter (or first): the lone 0x00 before a command */
    unsigned bat_every;        /* -B: a battery frame after every n-th sensor frame (0 = none) */
    unsigned long batteries;   /* battery frames sent */
    unsigned long bat_edges;   /* alarm bits that rose from one battery frame to the next (from all 0): what tl_gw must count */
    uint16_t bat_bits;         /* alarm bits of the last battery frame sent */
} node_t;

/* -B: synthetic battery packs, wire layout of docs/tl-proto-v1.md type 0x03 (13 bytes, big-endian: mV u32, mA i32, SoC u8,
 * 0.01 degC i16, alarm bits u16). Entry 0 is the protocol example 00 00 C8 00 FF FF CF 2C 20 08 66 00 05. */
static const uint8_t k_bat[4][TL_BATTERY_PAYLOAD_LEN] = {
    {0x00, 0x00, 0xC8, 0x00, 0xFF, 0xFF, 0xCF, 0x2C, 0x20, 0x08, 0x66, 0x00, 0x05}, /* 51200 mV -12500 mA 32 % 21.50 C */
    {0x00, 0x00, 0xC8, 0x00, 0xFF, 0xFF, 0xCF, 0x2C, 0x20, 0x08, 0x66, 0x00, 0x05}, /* same bits: no edge */
    {0x00, 0x00, 0xC9, 0x00, 0x00, 0x00, 0x07, 0xD0, 0x21, 0x08, 0x98, 0x00, 0x00}, /* 51456 mV +2000 mA 33 % 22.00 C, clear */
    {0x00, 0x00, 0xC4, 0x00, 0xFF, 0xFF, 0xD8, 0xF0, 0x1F, 0x08, 0x34, 0x00, 0x04}, /* 50176 mV -10000 mA 31 % 21.00 C, under_v */
};


static int g_bat_board; /* -b: the node's demo replay shape instead of k_bat */
static int g_hang_bad;  /* -E: one broken frame right before the hang */
static int g_hang_bat;  /* -Z: hang only once the last battery frame sent had an alarm bit set */

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

/* -b: battery frame number `step` (0 = the first) of the replay described in the header; payload in docs/tl-proto-v1.md
 * layout. The silent frames repeat frame 119's values with bit 0 added, as the node keeps its last values. */
static void bat_board(unsigned long step, uint8_t out[TL_BATTERY_PAYLOAD_LEN])
{
    unsigned phase = (unsigned)(step % 130u);
    unsigned p = (phase < 120u) ? phase : 119u;
    unsigned soc = 60u - p / 2u;
    int hot = (p >= 20u && p < 30u);
    uint16_t temp = (uint16_t)(hot ? 4650u + (p - 20u) * 10u : 2150u + p % 20u);
    uint16_t bits = (uint16_t)((hot ? TL_BAT_OVER_T : 0u) | (soc <= 5u ? TL_BAT_UNDER_V : 0u));

    if (phase >= 120u) {
        bits = (uint16_t)(bits | TL_BAT_SILENT);
    }
    put32(&out[0], 48000u + soc * 100u);
    put32(&out[4], (uint32_t)0xFFFFCF2Cu); /* -12500 mA, two's complement */
    out[8] = (uint8_t)soc;
    out[9] = (uint8_t)(temp >> 8);
    out[10] = (uint8_t)temp;
    out[11] = (uint8_t)(bits >> 8);
    out[12] = (uint8_t)bits;
}

static int64_t mono_ns(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static int send_frame(node_t *n, uint8_t type, const uint8_t *pl, uint8_t len)
{
    uint8_t w[TL_FRAME_WIRE_MAX];
    size_t k = tl_frame_encode(type, n->seq, pl, len, w, sizeof w);

    if (k == 0) {
        return -1;
    }
    n->seq++;
    return write_all(n->up, w, k);
}

/* -E: a sensor frame with one encoded byte changed (never to 0x00, so the frame keeps its length and its delimiter): the
 * decoder sees a CRC or COBS error. It uses a seq number, as a frame the node sent and the line damaged. */
static int send_bad(node_t *n)
{
    static const uint8_t p[8] = {0, 0, 0, 0, 0x09, 0x29, 0x0C, 0xE4};
    uint8_t w[TL_FRAME_WIRE_MAX];
    size_t k = tl_frame_encode(0x02u, n->seq, p, (uint8_t)sizeof p, w, sizeof w);
    size_t i;

    if (k < 4u) {
        return -1;
    }
    i = k - 3u; /* inside the CRC bytes, before the delimiter */
    w[i] = (uint8_t)((w[i] ^ 0x55u) != 0u ? (w[i] ^ 0x55u) : (w[i] ^ 0xAAu));
    n->seq++;
    return write_all(n->up, w, k);
}

/* What a board reset sends: a lone 0x00, hello (seq 0), boot (seq 1) with the reset cause flags. */
static int send_boot(node_t *n, uint32_t cause)
{
    static const uint8_t zero = 0x00;
    static const char fw[] = "fakenode-1";
    uint8_t boot[TL_BOOT_PAYLOAD_LEN];

    memset(boot, 0, sizeof boot);
    boot[0] = (uint8_t)(cause >> 24);
    boot[1] = (uint8_t)(cause >> 16);
    boot[2] = (uint8_t)(cause >> 8);
    boot[3] = (uint8_t)cause;
    n->seq = 0;
    if (write_all(n->up, &zero, 1) != 0 || send_frame(n, TL_TYPE_HELLO, (const uint8_t *)fw, (uint8_t)(sizeof fw - 1u)) != 0) {
        return -1;
    }
    return send_frame(n, TL_TYPE_BOOT, boot, (uint8_t)sizeof boot);
}

static int send_sensor(node_t *n)
{
    uint8_t p[8];

    p[0] = (uint8_t)(n->uptime_ms >> 24);
    p[1] = (uint8_t)(n->uptime_ms >> 16);
    p[2] = (uint8_t)(n->uptime_ms >> 8);
    p[3] = (uint8_t)n->uptime_ms;
    p[4] = 0x09; /* 2345 = 23.45 degC (synthetic) */
    p[5] = 0x29;
    p[6] = 0x0C; /* 3300 mV (synthetic) */
    p[7] = 0xE4;
    n->sensors++;
    n->since_boot++;
    if (send_frame(n, 0x02u, p, (uint8_t)sizeof p) != 0) {
        return -1;
    }
    if (n->bat_every > 0u && !n->safe && n->sensors % n->bat_every == 0u) {
        uint8_t pl[TL_BATTERY_PAYLOAD_LEN];
        const uint8_t *b = k_bat[n->batteries % (sizeof k_bat / sizeof k_bat[0])];
        uint16_t bits;

        if (g_bat_board) {
            bat_board(n->batteries, pl);
            b = pl;
        }
        bits = (uint16_t)(((unsigned)b[11] << 8) | b[12]);

        if (send_frame(n, TL_TYPE_BATTERY, b, (uint8_t)TL_BATTERY_PAYLOAD_LEN) != 0) {
            return -1;
        }
        /* counted only once the frame went out */
        for (uint16_t rose = (uint16_t)(bits & (uint16_t)~n->bat_bits); rose != 0u; rose &= (uint16_t)(rose - 1u)) {
            n->bat_edges++;
        }
        n->bat_bits = bits;
        n->batteries++;
    }
    return 0;
}

/* Apply one command per the contract (docs/command-channel.md "Opcodes", "Status codes"); returns 1 if it was a reboot. */
static int obey(node_t *n, const tl_cmd_t *c)
{
    tl_ack_t a;
    uint8_t w[TL_FRAME_WIRE_MAX];
    size_t k;
    int reboot = 0;

    n->cmds++;
    if (n->deaf) {
        return 0;
    }
    memset(&a, 0, sizeof a);
    a.cmd_seq = c->cmd_seq;
    a.op = c->op;
    a.status = tl_cmd_node_status(&n->have_applied, &n->last_applied, c); /* lib: duplicate rule, opcode, argument */
    if (a.status == TL_ACK_APPLIED) {
        switch (c->op) {
        case TL_OP_SET_PERIOD:
            if (n->safe) {
                n->saved_period = c->arg; /* applies when safe mode is left */
            } else {
                n->period_ms = c->arg;
            }
            break;
        case TL_OP_SAFE_MODE:
            if (c->arg == 1u && !n->safe) {
                n->safe = 1;
                n->saved_period = n->period_ms;
                n->period_ms = 1000u;
            } else if (c->arg == 0u && n->safe) {
                n->safe = 0;
                n->period_ms = n->saved_period;
            }
            break;
        case TL_OP_REBOOT:
            reboot = 1;
            break;
        default:
            break;
        }
    }
    a.mode = (uint8_t)n->safe;
    a.period_ms = (uint16_t)n->period_ms;
    a.rx_bad = n->rx_bad;
    if (!n->hung && !reboot) {
        /* the main loop may send a sensor frame before the ack: always do it here, so the gateway must match by cmd_seq */
        if (send_sensor(n) == 0) {
            n->interleaved++;
        }
    }
    if (reboot && a.status == TL_ACK_APPLIED && n->lose_boot_ms > 0u && !n->ack_lost) {
        n->ack_lost = 1; /* -L: this ack never reaches the gateway */
        printf("TL_FAKENODE ack_lost cmd_seq=%u op=reboot\n", (unsigned)c->cmd_seq);
    } else if (!n->hung || reboot) {
        /* a hung sensor task sends nothing; the reboot ack still goes out (the UART work queue sends it, then resets) */
        k = tl_ack_encode(n->seq, &a, w, sizeof w);
        if (k > 0 && write_all(n->up, w, k) == 0) {
            n->seq++;
            n->acks++;
        }
    }
    printf("TL_FAKENODE cmd cmd_seq=%u op=%s arg=%u status=%u mode=%u period_ms=%u\n", (unsigned)c->cmd_seq,
           tl_op_name(c->op), (unsigned)c->arg, (unsigned)a.status, (unsigned)a.mode, (unsigned)a.period_ms);
    fflush(stdout);
    return reboot && a.status == TL_ACK_APPLIED;
}

/* Live node: -o uplink, -d downlink, run for -T seconds. -H <s>: the sensor task hangs s seconds after the start (uplink
 * silent until a reboot command). -U: never ack. -L <ms>: lose the first reboot's ack and boot for ms. */
static int live(const char *up_path, const char *down_path, unsigned period, unsigned long hang_after, int deaf,
                unsigned run_s, unsigned lose_boot_ms, unsigned bat_every)
{
    node_t n;
    tl_decoder_t dec;
    int64_t t0, next_sensor, end;
    uint8_t buf[256];
    uint32_t bad_before = 0;

    int prev_zero = 1; /* the first byte of the downlink counts as after a delimiter */

    memset(&n, 0, sizeof n);
    n.period_ms = period;
    n.deaf = deaf;
    n.lose_boot_ms = lose_boot_ms;
    n.bat_every = bat_every;
    /* the downlink first, non-blocking (a FIFO opened for reading with O_NONBLOCK does not wait for the writer) */
    n.down = open(down_path, O_RDONLY | O_NONBLOCK);
    if (n.down < 0) {
        fprintf(stderr, "tl_fakenode: open %s: %s\n", down_path, strerror(errno));
        return 1;
    }
    n.up = open(up_path, O_WRONLY | O_CREAT | O_TRUNC, 0644); /* a FIFO blocks here until the reader (tl_rx) opens it */
    if (n.up < 0) {
        fprintf(stderr, "tl_fakenode: open %s: %s\n", up_path, strerror(errno));
        return 1;
    }
    tl_decoder_init(&dec);
    if (send_boot(&n, 0x01u) != 0) { /* pin reset at power-up */
        return 1;
    }
    t0 = mono_ns();
    next_sensor = t0;
    end = t0 + (int64_t)run_s * 1000000000LL;
    while (mono_ns() < end) {
        ssize_t r = read(n.down, buf, sizeof buf);
        int64_t now;

        for (ssize_t i = 0; i < r; i++) {
            tl_dec_status_t st;
            tl_frame_t f;
            tl_cmd_t c;

            if (buf[i] == 0x00u && prev_zero) {
                n.idle_zeros++;
            }
            prev_zero = (buf[i] == 0x00u);
            st = tl_decoder_feed(&dec, buf[i]);

            if (st != TL_DEC_FRAME || tl_decoder_frame(&dec, &f) != 0) {
                continue;
            }
            if (tl_cmd_parse(&f, &c) != 0) {
                /* a valid frame of another type, or a command whose payload is not 5 bytes (protocol.md "Ack fields") */
                n.rx_bad = (uint16_t)(n.rx_bad == 0xFFFFu ? 0xFFFFu : n.rx_bad + 1u);
                continue;
            }
            {
                if (obey(&n, &c)) {
                    /* reboot: the ack is out; a cold start sends the boot sequence with cause software */
                    n.reboots++;
                    n.hung = 0;
                    n.safe = 0;
                    n.period_ms = period;
                    /* the node keeps only the reboot command (cmd_seq, opcode, argument) across the reset
                     * (have_applied/last_applied stay), so a retried reboot is answered duplicate and any other command,
                     * even under the same cmd_seq, is judged on its own; rx_bad counts since boot */
                    n.rx_bad = 0;
                    n.since_boot = 0;
                    hang_after = 0; /* the hang does not come back after the reboot */
                    if (n.ack_lost && n.lose_boot_ms > 0u) {
                        struct timespec bt = {(time_t)(n.lose_boot_ms / 1000u), (long)(n.lose_boot_ms % 1000u) * 1000000L};

                        /* -L: booting; the downlink is not read meanwhile (its bytes wait) */
                        while (nanosleep(&bt, &bt) == -1 && errno == EINTR) {
                        }
                        n.lose_boot_ms = 0;
                    }
                    if (send_boot(&n, 0x02u) != 0) {
                        return 1;
                    }
                    next_sensor = mono_ns() + (int64_t)n.period_ms * 1000000LL;
                }
            }
        }
        {
            const tl_stats_t *s = tl_decoder_stats(&dec);
            uint32_t bad = s->err_cobs + s->err_crc + s->err_length + s->err_oversize + s->err_short + s->err_version;

            if (bad != bad_before) {
                uint32_t sum = n.rx_bad + (bad - bad_before);

                n.rx_bad = (uint16_t)(sum > 0xFFFFu ? 0xFFFFu : sum);
                bad_before = bad;
            }
        }
        now = mono_ns();
        if (now >= next_sensor) {
            if (!n.hung && hang_after > 0 && now - t0 >= (int64_t)hang_after * 1000000000LL &&
                (!g_hang_bat || n.bat_bits != 0u)) {
                int bad = 0;

                if (g_hang_bad) {
                    if (send_bad(&n) != 0) {
                        return 1;
                    }
                    bad = 1;
                }
                n.hung = 1;
                printf("TL_FAKENODE hung after_sensors=%lu bad_frame=%d last_bat_bits=0x%04x\n", n.sensors, bad,
                       (unsigned)n.bat_bits);
                fflush(stdout);
            }
            if (!n.hung && send_sensor(&n) != 0) {
                return 1;
            }
            n.uptime_ms += n.period_ms;
            next_sensor += (int64_t)n.period_ms * 1000000LL;
            if (next_sensor < now) {
                next_sensor = now + (int64_t)n.period_ms * 1000000LL;
            }
        }
        {
            struct timespec ts = {0, LIVE_POLL_NS};

            while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {
            }
        }
    }
    printf("TL_FAKENODE live done sensors=%lu acks=%lu cmds=%lu reboots=%lu rx_bad=%u mode=%d period_ms=%u "
           "interleaved=%lu idle_zeros=%lu ack_lost=%d batteries=%lu battery_edges=%lu\n", n.sensors, n.acks, n.cmds,
           n.reboots, (unsigned)n.rx_bad, n.safe, n.period_ms, n.interleaved, n.idle_zeros, n.ack_lost, n.batteries,
           n.bat_edges);
    fflush(stdout);
    close(n.up);
    close(n.down);
    return 0;
}

static int num(const char *s, long lo, long hi, long *out)
{
    char *end;
    long v;

    errno = 0;
    v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v < lo || v > hi) {
        fprintf(stderr, "tl_fakenode: bad number %s (%ld..%ld)\n", s, lo, hi);
        return -1;
    }
    *out = v;
    return 0;
}

int main(int argc, char **argv)
{
    const char *out_path = NULL;
    const char *tick_path = NULL;
    const char *down_path = NULL;
    long want = 0, period = 10, hang = 0, run_s = 60, lose_ms = 0, bat_every = 0;
    int deaf = 0;
    int opt;

    while ((opt = getopt(argc, argv, "o:t:n:d:p:H:EZUL:T:B:b")) != -1) {
        switch (opt) {
        case 'o':
            out_path = optarg;
            break;
        case 't':
            tick_path = optarg;
            break;
        case 'd':
            down_path = optarg;
            break;
        case 'U':
            deaf = 1;
            break;
        case 'b':
            g_bat_board = 1;
            break;
        case 'E':
            g_hang_bad = 1;
            break;
        case 'Z':
            g_hang_bat = 1;
            break;
        case 'L':
            if (num(optarg, 1, 60000, &lose_ms) != 0) {
                return 2;
            }
            break;
        case 'n':
            if (num(optarg, 0, 65535, &want) != 0) {
                return 2;
            }
            break;
        case 'p':
            if (num(optarg, TL_ENV_PERIOD_MIN, TL_ENV_PERIOD_MAX, &period) != 0) {
                return 2;
            }
            break;
        case 'H':
            if (num(optarg, 1, 86400, &hang) != 0) {
                return 2;
            }
            break;
        case 'T':
            if (num(optarg, 1, 86400, &run_s) != 0) {
                return 2;
            }
            break;
        case 'B':
            if (num(optarg, 1, 100000, &bat_every) != 0) {
                return 2;
            }
            break;
        default:
            out_path = NULL;
            break;
        }
    }
    if ((g_hang_bad || g_hang_bat) && hang == 0) {
        fprintf(stderr, "tl_fakenode: -E and -Z need -H\n");
        out_path = NULL;
    }
    if (g_hang_bat && bat_every == 0) {
        fprintf(stderr, "tl_fakenode: -Z needs -B\n");
        out_path = NULL;
    }
    if (out_path == NULL || (tick_path == NULL) == (down_path == NULL)) {
        fprintf(stderr, "usage: %s -o <uplink> -t <tick file> [-n <scenario>]\n"
                        "       %s -o <uplink> -d <downlink> [-p ms] [-H s [-E] [-Z]] [-U] [-L ms] [-T s] [-B n [-b]]\n", argv[0], argv[0]);
        return 2;
    }
    signal(SIGPIPE, SIG_IGN); /* a gone reader shows as EPIPE from write */
    if (tick_path != NULL) {
        return replay(out_path, tick_path, want);
    }
    return live(out_path, down_path, (unsigned)period, (unsigned long)hang, deaf, (unsigned)run_s, (unsigned)lose_ms,
                (unsigned)bat_every);
}
