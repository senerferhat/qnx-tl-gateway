/* Host tests of lib/tl_cmd: frame encoder (golden vector G2, docs/tl-proto-v1.md), command/ack codec, envelope, guard. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tl_cmd.h"
#include "tl_proto.h"

#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) {                                                                \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);  \
            exit(1);                                                                  \
        }                                                                             \
    } while (0)

/* Decode wire bytes with the real decoder; returns 1 and fills *f if exactly one frame came out at the end. */
static int decode(tl_decoder_t *d, const uint8_t *w, size_t n, tl_frame_t *f)
{
    int got = 0;

    for (size_t i = 0; i < n; i++) {
        if (tl_decoder_feed(d, w[i]) == TL_DEC_FRAME) {
            CHECK(tl_decoder_frame(d, f) == 0);
            got++;
        }
    }
    return got == 1;
}

/* Links: stalled, other_latched, downlink_ok, input_alive */
static const tl_link_t k_talking = {0, 0, 1, 1};
static const tl_link_t k_silent = {1, 0, 1, 1};
static const tl_link_t k_silent_alarm = {1, 1, 1, 1};
static const tl_link_t k_silent_blind = {1, 0, 1, 0}; /* the gateway's own input is hung: the stall says nothing */

/* Encode the in-flight command and report the write as done (the downlink took it). */
static size_t frame_sent(tl_guard_t *g, uint64_t t, uint8_t *out, size_t cap)
{
    size_t n = tl_guard_frame(g, t, out, cap);

    if (n > 0) {
        tl_guard_sent(g, 1);
    }
    return n;
}

static void test_golden_g2(void)
{
    static const uint8_t pl[] = {0x00, 0x11, 0x00, 0x00, 0x22};
    static const uint8_t want[] = {0x06, 0x01, 0x10, 0xFF, 0xFF, 0x05, 0x02, 0x11, 0x01, 0x04, 0x22, 0xC6, 0x8E, 0x00};
    uint8_t out[TL_FRAME_WIRE_MAX];
    tl_cmd_t c = {0x0011, 0x00, 0x0022};
    size_t n = tl_frame_encode(TL_TYPE_COMMAND, 0xFFFF, pl, sizeof pl, out, sizeof out);

    CHECK(n == sizeof want && memcmp(out, want, n) == 0);
    /* the same frame through the command encoder (cmd_seq 0x0011, opcode 0x00, arg 0x0022) */
    n = tl_cmd_encode(0xFFFF, &c, out, sizeof out);
    CHECK(n == sizeof want && memcmp(out, want, n) == 0);
    /* capacity */
    CHECK(tl_frame_encode(TL_TYPE_COMMAND, 0xFFFF, pl, sizeof pl, out, sizeof want - 1) == 0);
    CHECK(tl_frame_encode(TL_TYPE_COMMAND, 0, pl, (uint8_t)(TL_PAYLOAD_MAX + 1u), out, sizeof out) == 0);
}

static void test_roundtrip(void)
{
    uint8_t out[TL_FRAME_WIRE_MAX];
    uint8_t big[TL_PAYLOAD_MAX];
    tl_decoder_t d;
    tl_frame_t f;
    tl_cmd_t c = {0xBEEF, TL_OP_REBOOT, TL_REBOOT_MAGIC}, c2;
    tl_ack_t a = {0x0102, TL_OP_SET_PERIOD, TL_ACK_BAD_ARG, 1, 1000, 0xFFFF}, a2;
    size_t n;

    tl_decoder_init(&d);
    n = tl_cmd_encode(7, &c, out, sizeof out);
    CHECK(n > 0 && decode(&d, out, n, &f));
    CHECK(f.type == TL_TYPE_COMMAND && f.seq == 7 && tl_cmd_parse(&f, &c2) == 0);
    CHECK(c2.cmd_seq == c.cmd_seq && c2.op == c.op && c2.arg == c.arg);
    CHECK(tl_ack_parse(&f, &a2) == -1);
    n = tl_ack_encode(8, &a, out, sizeof out);
    CHECK(n > 0 && decode(&d, out, n, &f));
    CHECK(tl_ack_parse(&f, &a2) == 0 && tl_cmd_parse(&f, &c2) == -1);
    CHECK(a2.cmd_seq == a.cmd_seq && a2.op == a.op && a2.status == a.status && a2.mode == a.mode &&
          a2.period_ms == a.period_ms && a2.rx_bad == a.rx_bad);
    /* zero-heavy and maximal payloads */
    for (unsigned len = 0; len <= TL_PAYLOAD_MAX; len += 7u) {
        for (unsigned i = 0; i < len; i++) {
            big[i] = (uint8_t)((i % 3u) ? 0u : i);
        }
        n = tl_frame_encode(0x22, (uint16_t)len, big, (uint8_t)len, out, sizeof out);
        CHECK(n > 0 && n <= TL_FRAME_WIRE_MAX);
        for (size_t i = 0; i + 1 < n; i++) {
            CHECK(out[i] != 0);
        }
        CHECK(decode(&d, out, n, &f) && f.len == len && (len == 0 || memcmp(f.payload, big, len) == 0));
    }
    /* wrong length */
    f.type = TL_TYPE_ACK;
    f.len = 8;
    CHECK(tl_ack_parse(&f, &a2) == -1);
}

/* Golden vectors D0..D4 (commands) and K0..K4 (acks) from the node's protocol.md "Downlink" (produced outside both code
 * bases); the contract says to use them in the gateway's host tests. */
static void test_golden_downlink(void)
{
    static const struct {
        uint16_t seq;
        tl_cmd_t c;
        uint8_t wire[14];
    } d[] = {
        {0x0000, {1, TL_OP_PING, 0}, {0x03, 0x01, 0x10, 0x01, 0x02, 0x05, 0x03, 0x01, 0x01, 0x01, 0x03, 0xDF, 0x07, 0x00}},
        {0x0001, {2, TL_OP_SET_PERIOD, 100}, {0x03, 0x01, 0x10, 0x03, 0x01, 0x05, 0x03, 0x02, 0x02, 0x04, 0x64, 0x89, 0xC8, 0x00}},
        {0x0002, {3, TL_OP_SAFE_MODE, 1}, {0x03, 0x01, 0x10, 0x03, 0x02, 0x05, 0x03, 0x03, 0x03, 0x04, 0x01, 0x2C, 0xCD, 0x00}},
        {0x0003, {4, TL_OP_SAFE_MODE, 0}, {0x03, 0x01, 0x10, 0x03, 0x03, 0x05, 0x03, 0x04, 0x03, 0x01, 0x03, 0xD5, 0xA0, 0x00}},
        {0x0004, {5, TL_OP_REBOOT, 0xB007}, {0x03, 0x01, 0x10, 0x03, 0x04, 0x05, 0x07, 0x05, 0x04, 0xB0, 0x07, 0x51, 0x2A, 0x00}},
    };
    static const struct {
        uint16_t seq;
        tl_ack_t a;
        uint8_t wire[18];
    } k[] = {
        {0x0123, {1, TL_OP_PING, 0, 0, 10, 0},
         {0x06, 0x01, 0x07, 0x01, 0x23, 0x09, 0x03, 0x01, 0x01, 0x01, 0x01, 0x02, 0x0A, 0x01, 0x03, 0xD4, 0x8B, 0x00}},
        {0x0124, {2, TL_OP_SET_PERIOD, 0, 0, 100, 0},
         {0x06, 0x01, 0x07, 0x01, 0x24, 0x09, 0x03, 0x02, 0x02, 0x01, 0x01, 0x02, 0x64, 0x01, 0x03, 0x6D, 0xAB, 0x00}},
        {0x0125, {3, TL_OP_SAFE_MODE, 0, 1, 1000, 2},
         {0x06, 0x01, 0x07, 0x01, 0x25, 0x09, 0x03, 0x03, 0x03, 0x04, 0x01, 0x03, 0xE8, 0x04, 0x02, 0x15, 0xA4, 0x00}},
        {0x0126, {6, TL_OP_SET_PERIOD, TL_ACK_BAD_ARG, 0, 100, 0xFFFF},
         {0x06, 0x01, 0x07, 0x01, 0x26, 0x09, 0x04, 0x06, 0x02, 0x02, 0x01, 0x06, 0x64, 0xFF, 0xFF, 0x54, 0x3A, 0x00}},
        {0x0127, {2, TL_OP_SET_PERIOD, TL_ACK_DUPLICATE, 0, 100, 0},
         {0x06, 0x01, 0x07, 0x01, 0x27, 0x09, 0x04, 0x02, 0x02, 0x03, 0x01, 0x02, 0x64, 0x01, 0x03, 0xDB, 0xB1, 0x00}},
    };
    uint8_t out[TL_FRAME_WIRE_MAX];
    tl_decoder_t dec;
    tl_frame_t f;
    tl_guard_t g;

    tl_decoder_init(&dec);
    for (size_t i = 0; i < sizeof d / sizeof d[0]; i++) {
        tl_cmd_t c;
        size_t n = tl_cmd_encode(d[i].seq, &d[i].c, out, sizeof out);

        CHECK(n == sizeof d[i].wire && memcmp(out, d[i].wire, n) == 0);
        CHECK(decode(&dec, d[i].wire, sizeof d[i].wire, &f) && f.seq == d[i].seq && tl_cmd_parse(&f, &c) == 0);
        CHECK(c.cmd_seq == d[i].c.cmd_seq && c.op == d[i].c.op && c.arg == d[i].c.arg);
    }
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
        tl_ack_t a;
        size_t n = tl_ack_encode(k[i].seq, &k[i].a, out, sizeof out);

        CHECK(n == sizeof k[i].wire && memcmp(out, k[i].wire, n) == 0);
        CHECK(decode(&dec, k[i].wire, sizeof k[i].wire, &f) && f.seq == k[i].seq && tl_ack_parse(&f, &a) == 0);
        CHECK(a.cmd_seq == k[i].a.cmd_seq && a.op == k[i].a.op && a.status == k[i].a.status && a.mode == k[i].a.mode &&
              a.period_ms == k[i].a.period_ms && a.rx_bad == k[i].a.rx_bad);
    }
    /* the guard sends D0 exactly, behind a lone 0x00: first command, host seq 0, cmd_seq 1 (seed 1) */
    tl_guard_init(&g, 1);
    CHECK(tl_guard_propose(&g, TL_OP_PING, 0, &k_talking, 0) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, 0, out, sizeof out) == 1u + sizeof d[0].wire);
    CHECK(out[0] == 0x00 && memcmp(out + 1, d[0].wire, sizeof d[0].wire) == 0);
    CHECK(tl_guard_frame(&g, 0, out, sizeof d[0].wire) == 0); /* too small: nothing counted */
    CHECK(g.frames_written == 1);
    /* seed 0 is never used as a cmd_seq; a wrap skips 0 */
    tl_guard_init(&g, 0);
    CHECK(g.next_cmd_seq == 1);
    tl_guard_init(&g, 0xFFFF);
    CHECK(tl_guard_propose(&g, TL_OP_PING, 0, &k_talking, 0) == TL_V_ACCEPT && g.cur.cmd_seq == 0xFFFF);
    CHECK(g.next_cmd_seq == 1);
}

static void test_reboot_seen(void)
{
    tl_guard_t g;
    uint8_t out[TL_FRAME_WIRE_MAX];
    tl_link_t silent = {1, 0, 1, 1};

    tl_guard_init(&g, 9);
    CHECK(tl_guard_reboot_seen(&g) == 0);
    CHECK(tl_guard_propose(&g, TL_OP_PING, 0, &silent, 0) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, 0, out, sizeof out) > 0);
    CHECK(tl_guard_reboot_seen(&g) == 0 && g.pending); /* not a reboot in flight */
    {
        tl_ack_t a = {g.cur.cmd_seq, TL_OP_PING, TL_ACK_APPLIED, 0, 10, 0};

        CHECK(tl_guard_ack(&g, &a) == 1);
    }
    CHECK(tl_guard_propose(&g, TL_OP_REBOOT, TL_REBOOT_MAGIC, &silent, 5000) == TL_V_ACCEPT);
    CHECK(tl_guard_reboot_seen(&g) == 0); /* accepted but not sent yet */
    CHECK(frame_sent(&g, 5000, out, sizeof out) > 0);
    CHECK(tl_guard_reboot_seen(&g) == 1 && !g.pending && g.reboots_seen == 1);
    CHECK(tl_guard_tick(&g, 9000, &k_silent) == TL_GA_NONE);
}

static void ack_cur(tl_guard_t *g)
{
    tl_ack_t a = {g->cur.cmd_seq, g->cur.op, TL_ACK_APPLIED, 0, 100, 0};

    CHECK(tl_guard_ack(g, &a) == 1);
}

static void test_envelope(void)
{
    tl_guard_t g;
    uint8_t out[TL_FRAME_WIRE_MAX];
    uint64_t t = 1000;

    tl_guard_init(&g, 1);
    CHECK(tl_guard_propose(&g, 0, 0, &k_talking, t) == TL_V_REJ_OPCODE);
    CHECK(tl_guard_propose(&g, 5, 0, &k_talking, t) == TL_V_REJ_OPCODE);
    CHECK(tl_guard_propose(&g, TL_OP_SET_PERIOD, 9, &k_talking, t) == TL_V_REJ_ARG);
    CHECK(tl_guard_propose(&g, TL_OP_SET_PERIOD, 1001, &k_talking, t) == TL_V_REJ_ARG);
    CHECK(tl_guard_propose(&g, TL_OP_SET_PERIOD, 1, &k_talking, t) == TL_V_REJ_ARG);
    CHECK(tl_guard_propose(&g, TL_OP_SAFE_MODE, 2, &k_talking, t) == TL_V_REJ_ARG);
    CHECK(tl_guard_propose(&g, TL_OP_REBOOT, 0xB006, &k_silent, t) == TL_V_REJ_ARG);
    CHECK(tl_guard_propose(&g, TL_OP_REBOOT, TL_REBOOT_MAGIC, &k_talking, t) == TL_V_REJ_REBOOT_TALKING);
    CHECK(tl_guard_propose(&g, TL_OP_REBOOT, TL_REBOOT_MAGIC, &k_silent_alarm, t) == TL_V_REJ_REBOOT_ALARM);
    {
        tl_link_t down = {0, 0, 0, 1};

        CHECK(tl_guard_propose(&g, TL_OP_PING, 0, &down, t) == TL_V_REJ_NO_DOWNLINK);
    }
    CHECK(g.accepted == 0 && g.cmd_written == 0 && g.proposed == 10);

    /* boundaries accepted, one per 2 s */
    CHECK(tl_guard_propose(&g, TL_OP_SET_PERIOD, 10, &k_talking, t) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, t, out, sizeof out) > 0);
    ack_cur(&g);
    CHECK(tl_guard_propose(&g, TL_OP_SET_PERIOD, 1000, &k_talking, t + 1999) == TL_V_REJ_RATE);
    CHECK(tl_guard_propose(&g, TL_OP_SET_PERIOD, 1000, &k_talking, t + 2000) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, t + 2000, out, sizeof out) > 0);
    ack_cur(&g);
    t += 4000;
    /* safe_mode: at most once per 10 s, even with the 2 s gap satisfied */
    CHECK(tl_guard_propose(&g, TL_OP_SAFE_MODE, 1, &k_talking, t) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, t, out, sizeof out) > 0);
    ack_cur(&g);
    CHECK(tl_guard_propose(&g, TL_OP_SAFE_MODE, 0, &k_talking, t + 9999) == TL_V_REJ_SAFE_RATE);
    CHECK(tl_guard_propose(&g, TL_OP_PING, 77, &k_talking, t + 9999) == TL_V_ACCEPT);
    CHECK(g.cur.arg == 0); /* ping arg is sent as 0 */
    CHECK(frame_sent(&g, t + 9999, out, sizeof out) > 0);
    ack_cur(&g);
    CHECK(tl_guard_propose(&g, TL_OP_SAFE_MODE, 0, &k_talking, t + 12000) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, t + 12000, out, sizeof out) > 0);
    ack_cur(&g);
    t += 20000;
    /* reboot: only silent, no other alarm, once per 60 s */
    CHECK(tl_guard_propose(&g, TL_OP_REBOOT, TL_REBOOT_MAGIC, &k_silent, t) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, t, out, sizeof out) > 0);
    ack_cur(&g);
    CHECK(tl_guard_propose(&g, TL_OP_REBOOT, TL_REBOOT_MAGIC, &k_silent, t + 59999) == TL_V_REJ_REBOOT_RATE);
    CHECK(tl_guard_propose(&g, TL_OP_REBOOT, TL_REBOOT_MAGIC, &k_silent, t + 60000) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, t + 60000, out, sizeof out) > 0);
    ack_cur(&g);
    CHECK(g.cmd_written == g.accepted && g.acked == g.accepted && g.frames_written == g.accepted);
    CHECK(g.rejected[TL_V_REJ_SAFE_RATE] == 1 && g.rejected[TL_V_REJ_REBOOT_RATE] == 1 && g.rejected[TL_V_REJ_RATE] == 1);
}

/* The guard state survives a tl_gw restart (saved, then restored into a fresh guard). */
static void test_guard_restore(void)
{
    tl_guard_t g, g2, fresh;
    tl_guard_ckpt_t c;
    uint8_t out[TL_FRAME_WIRE_MAX];
    uint64_t t = 50000;
    uint16_t next;

    tl_guard_init(&g, 100);
    CHECK(tl_guard_propose(&g, TL_OP_SAFE_MODE, 1, &k_talking, t) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, t, out, sizeof out) > 0);
    ack_cur(&g);
    CHECK(tl_guard_propose(&g, TL_OP_PING, 0, &k_talking, t + 500) == TL_V_REJ_RATE);
    CHECK(tl_guard_propose(&g, 9, 0, &k_talking, t + 600) == TL_V_REJ_OPCODE);
    next = g.next_cmd_seq;
    tl_guard_save(&g, &c);
    CHECK(c.pending == 0u && c.have_safe == 1u && c.last_safe_ms == t && c.proposed == 3u);

    /* the restarted guard: another seed, same envelope */
    tl_guard_init(&g2, 7777);
    tl_guard_restore(&g2, &c, t + 3000);
    CHECK(g2.resumes == 1u && g2.inflight_dropped == 0u && g2.pending == 0u);
    CHECK(g2.proposed == 3u && g2.accepted == 1u && g2.acked == 1u && g2.cmd_written == 1u);
    CHECK(g2.rejected[TL_V_REJ_RATE] == 1u && g2.rejected[TL_V_REJ_OPCODE] == 1u);
    CHECK(tl_guard_propose(&g2, TL_OP_SAFE_MODE, 0, &k_talking, t + 3000) == TL_V_REJ_SAFE_RATE);
    CHECK(tl_guard_propose(&g2, TL_OP_SAFE_MODE, 0, &k_talking, t + 9999) == TL_V_REJ_SAFE_RATE);
    /* control: a guard without the saved state accepts the same proposal (the hole this closes) */
    tl_guard_init(&fresh, 7777);
    CHECK(tl_guard_propose(&fresh, TL_OP_SAFE_MODE, 0, &k_talking, t + 3000) == TL_V_ACCEPT);
    /* cmd_seq continues from the saved value, not from the new seed */
    CHECK(tl_guard_propose(&g2, TL_OP_PING, 0, &k_talking, t + 9999) == TL_V_ACCEPT);
    CHECK(g2.cur.cmd_seq == next);
    CHECK(frame_sent(&g2, t + 9999, out, sizeof out) > 0);
    ack_cur(&g2);
    CHECK(tl_guard_propose(&g2, TL_OP_SAFE_MODE, 0, &k_talking, t + 12000) == TL_V_ACCEPT);
    CHECK(frame_sent(&g2, t + 12000, out, sizeof out) > 0);

    /* a command in flight at the kill (review 2026-12-09 finding 4): resumed, the same cmd_seq stays awaited and its ack
     * matches (it used to be dropped: acks_stale, inflight_dropped, node_mode unknown until a later ping) */
    tl_guard_save(&g2, &c);
    CHECK(c.pending == 1u && c.tries == 1u && c.cur_seq == g2.cur.cmd_seq && c.cur_op == TL_OP_SAFE_MODE && c.cur_arg == 0u);
    tl_guard_init(&g, 1);
    tl_guard_restore(&g, &c, t + 12100);
    {
        uint64_t due = 0;
        tl_ack_t a;

        CHECK(g.pending == 1u && g.tries == 1u && g.inflight_dropped == 0u && g.resumes == 2u);
        CHECK(g.cur.cmd_seq == g2.cur.cmd_seq && g.cur.op == TL_OP_SAFE_MODE && g.cur.arg == 0u);
        CHECK(tl_guard_due(&g, &due) == 1 && due == t + 12100 + TL_ACK_TIMEOUT_MS); /* the timeout runs from the restart */
        memset(&a, 0, sizeof a);
        a.cmd_seq = g.cur.cmd_seq;
        a.op = TL_OP_SAFE_MODE;
        a.status = TL_ACK_APPLIED;
        CHECK(tl_guard_ack(&g, &a) == 1 && !g.pending && g.acked == c.acked + 1u && g.acks_stale == c.acks_stale);
    }
    /* the gap of the command still counts */
    CHECK(tl_guard_propose(&g, TL_OP_PING, 0, &k_talking, t + 13999) == TL_V_REJ_RATE);

    /* no ack ever comes: the usual resends, then one node_unresponsive alarm (the resumed command is not forgotten) */
    tl_guard_init(&g, 1);
    tl_guard_restore(&g, &c, t + 12100);
    CHECK(tl_guard_tick(&g, t + 12100 + TL_ACK_TIMEOUT_MS - 1u, &k_talking) == TL_GA_NONE);
    CHECK(tl_guard_tick(&g, t + 12100 + TL_ACK_TIMEOUT_MS, &k_talking) == TL_GA_RESEND && g.unresponsive == 0u);

    /* saved before the first frame (tries 0): still unsent after the restore; due now, the tick asks for the first frame (not
     * a retry), which then counts as cmd_written like any first send */
    c.tries = 0u;
    tl_guard_init(&g, 1);
    tl_guard_restore(&g, &c, t + 12100);
    {
        uint64_t due = 0;
        uint32_t cw = g.cmd_written, fw = g.frames_written;
        uint8_t fr[TL_FRAME_WIRE_MAX + 1u];

        CHECK(g.pending == 1u && g.tries == 0u);
        CHECK(tl_guard_due(&g, &due) == 1 && due == t + 12100);
        CHECK(tl_guard_tick(&g, t + 12100, &k_talking) == TL_GA_RESEND && g.retries == c.retries);
        CHECK(frame_sent(&g, t + 12100, fr, sizeof fr) > 0 && g.tries == 1u);
        CHECK(g.cmd_written == cw + 1u && g.frames_written == fw + 1u);
    }
    /* a reboot saved before its first frame obeys the reboot rule at that first frame: the node talks -> cancelled */
    tl_guard_init(&g, 50);
    CHECK(tl_guard_propose(&g, TL_OP_REBOOT, TL_REBOOT_MAGIC, &k_silent, t + 200000) == TL_V_ACCEPT);
    tl_guard_save(&g, &c);
    CHECK(c.pending == 1u && c.tries == 0u);
    tl_guard_init(&g2, 3);
    tl_guard_restore(&g2, &c, t + 200100);
    CHECK(tl_guard_tick(&g2, t + 200100, &k_talking) == TL_GA_CANCELLED && !g2.pending && g2.reboots_cancelled == 1u);
    c.tries = 0u;
    tl_guard_init(&g2, 3);
    tl_guard_restore(&g2, &c, t + 200100);
    CHECK(tl_guard_tick(&g2, t + 200100, &k_silent) == TL_GA_RESEND); /* silent, alive: sent */
    c.tries = 1u;

    /* an impossible in-flight command in a saved state is dropped and counted, never awaited */
    c.cur_op = 77u;
    tl_guard_init(&g, 1);
    tl_guard_restore(&g, &c, t + 12100);
    CHECK(g.pending == 0u && g.tries == 0u && g.inflight_dropped == c.inflight_dropped + 1u);
    c.cur_op = TL_OP_SAFE_MODE;
    c.cur_seq = 0u;
    tl_guard_init(&g, 1);
    tl_guard_restore(&g, &c, t + 12100);
    CHECK(g.pending == 0u && g.inflight_dropped == c.inflight_dropped + 1u);

    /* a forged saved command (security review, run 8): an argument the accept would refuse, or an impossible try count */
    c.cur_op = TL_OP_REBOOT;
    c.cur_seq = 5u;
    c.cur_arg = 0u;
    tl_guard_init(&g, 1);
    tl_guard_restore(&g, &c, t + 12100);
    CHECK(g.pending == 0u && g.inflight_dropped == c.inflight_dropped + 1u);
    c.cur_op = TL_OP_SET_PERIOD;
    c.cur_arg = 3u;
    tl_guard_init(&g, 1);
    tl_guard_restore(&g, &c, t + 12100);
    CHECK(g.pending == 0u);
    c.cur_op = TL_OP_SAFE_MODE;
    c.cur_arg = 2u;
    tl_guard_init(&g, 1);
    tl_guard_restore(&g, &c, t + 12100);
    CHECK(g.pending == 0u);
    c.cur_arg = 1u;
    c.tries = 200u;
    tl_guard_init(&g, 1);
    tl_guard_restore(&g, &c, t + 12100);
    CHECK(g.pending == 0u);
    c.tries = 1u;
    tl_guard_init(&g, 1);
    tl_guard_restore(&g, &c, t + 12100);
    CHECK(g.pending == 1u && g.cur.op == TL_OP_SAFE_MODE && g.cur.arg == 1u); /* a valid one still resumes */

    /* an OLDER copy (distrust): its in-flight command may not be the one on the wire, so it is dropped */
    c.cur_seq = g2.cur.cmd_seq;
    tl_guard_init(&g, 1);
    tl_guard_restore(&g, &c, t + 12100);
    CHECK(g.pending == 1u);
    tl_guard_distrust(&g, t + 12100);
    CHECK(g.pending == 0u && g.tries == 0u && g.inflight_dropped == c.inflight_dropped + 1u);

    /* a reboot in flight at the kill is resumed too, and its resend still obeys the rule: the node talks -> cancelled */
    tl_guard_init(&g, 50);
    CHECK(tl_guard_propose(&g, TL_OP_REBOOT, TL_REBOOT_MAGIC, &k_silent, t + 100000) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, t + 100000, out, sizeof out) > 0);
    tl_guard_save(&g, &c);
    CHECK(c.pending == 1u && c.cur_op == TL_OP_REBOOT && c.cur_arg == TL_REBOOT_MAGIC);
    tl_guard_init(&g2, 3);
    tl_guard_restore(&g2, &c, t + 100200);
    CHECK(g2.pending == 1u && g2.cur.op == TL_OP_REBOOT);
    CHECK(tl_guard_tick(&g2, t + 100200 + TL_ACK_TIMEOUT_MS, &k_talking) == TL_GA_CANCELLED && !g2.pending);
    /* the node view defaults to unknown in a fresh save */
    CHECK(c.view.node_mode == -1 && c.view.last_ack_seq == -1 && c.view.last_cmd_seq == -1 && c.view.node_period_ms == -1);

    /* reboot cooldown and a saved time from the future (corrupt or foreign): taken as now, so the full gap applies */
    tl_guard_init(&g, 1);
    tl_guard_save(&g, &c);
    c.have_reboot = 1u;
    c.last_reboot_ms = t + 500000u;
    c.have_cmd = 1u;
    c.last_cmd_ms = t + 500000u;
    c.next_cmd_seq = 0u;
    tl_guard_init(&g2, 5);
    tl_guard_restore(&g2, &c, t);
    CHECK(g2.next_cmd_seq == 1u); /* 0 is never used */
    CHECK(tl_guard_propose(&g2, TL_OP_REBOOT, TL_REBOOT_MAGIC, &k_silent, t + 59999) == TL_V_REJ_REBOOT_RATE);
    CHECK(tl_guard_propose(&g2, TL_OP_REBOOT, TL_REBOOT_MAGIC, &k_silent, t + 60000) == TL_V_ACCEPT);
    printf("guard restore: cooldowns kept across a restart (safe_mode rejected, fresh guard accepts), cmd_seq continues, "
           "in-flight dropped=1, future time clamped\n");
}

/* Review finding 2: every field survives save + restore (distinct non-zero values), resumes + 1, and a lost
 * state starts with every cooldown active. */
static void test_guard_ckpt_all_fields(void)
{
    tl_guard_t g, r;
    tl_guard_ckpt_t c;
    uint64_t now = 900000u;

    tl_guard_init(&g, 1);
    g.last_cmd_ms = now - 1u;
    g.last_safe_ms = now - 2u;
    g.last_reboot_ms = now - 3u;
    g.have_cmd = 1;
    g.have_safe = 1;
    g.have_reboot = 1;
    g.proposed = 101;
    g.accepted = 102;
    g.cmd_written = 103;
    g.frames_written = 104;
    g.send_failed = 105;
    g.acked = 106;
    g.ack_not_applied = 107;
    g.acks_stale = 108;
    g.retries = 109;
    g.unresponsive = 110;
    g.reboots_seen = 111;
    g.reboots_cancelled = 112;
    for (unsigned v = 0; v < TL_V_COUNT; v++) {
        g.rejected[v] = 200u + v;
    }
    g.resumes = 7;
    g.inflight_dropped = 8;
    g.next_cmd_seq = 4321;
    g.host_seq = 1234;
    g.pending = 0;
    tl_guard_save(&g, &c);
    tl_guard_init(&r, 99);
    tl_guard_restore(&r, &c, now);
    CHECK(r.last_cmd_ms == now - 1u && r.last_safe_ms == now - 2u && r.last_reboot_ms == now - 3u);
    CHECK(r.have_cmd == 1 && r.have_safe == 1 && r.have_reboot == 1);
    CHECK(r.proposed == 101u && r.accepted == 102u && r.cmd_written == 103u && r.frames_written == 104u);
    CHECK(r.send_failed == 105u && r.acked == 106u && r.ack_not_applied == 107u && r.acks_stale == 108u);
    CHECK(r.retries == 109u && r.unresponsive == 110u && r.reboots_seen == 111u && r.reboots_cancelled == 112u);
    for (unsigned v = 0; v < TL_V_COUNT; v++) {
        CHECK(r.rejected[v] == 200u + v);
    }
    CHECK(r.resumes == 8u && r.inflight_dropped == 8u && r.next_cmd_seq == 4321u && r.host_seq == 1234u);
    CHECK(r.pending == 0u && r.tries == 0u);

    /* lost state: every cooldown from now */
    tl_guard_init(&r, 3);
    tl_guard_assume_recent(&r, now);
    CHECK(tl_guard_propose(&r, TL_OP_PING, 0, &k_talking, now + 1999) == TL_V_REJ_RATE);
    CHECK(tl_guard_propose(&r, TL_OP_SAFE_MODE, 1, &k_talking, now + 9999) == TL_V_REJ_SAFE_RATE);
    CHECK(tl_guard_propose(&r, TL_OP_REBOOT, TL_REBOOT_MAGIC, &k_silent, now + 59999) == TL_V_REJ_REBOOT_RATE);
    CHECK(tl_guard_propose(&r, TL_OP_REBOOT, TL_REBOOT_MAGIC, &k_silent, now + 60000) == TL_V_ACCEPT);

    /* restored from the older copy: cooldowns in full and cmd_seq moved past anything the lost save may have sent */
    tl_guard_init(&r, 3);
    tl_guard_restore(&r, &c, now);
    tl_guard_distrust(&r, now + 5u);
    CHECK(r.next_cmd_seq == (uint16_t)(4321u + TL_GUARD_SEQ_SKIP));
    CHECK(tl_guard_propose(&r, TL_OP_SAFE_MODE, 0, &k_talking, now + 5u + 9999u) == TL_V_REJ_SAFE_RATE);
    r.next_cmd_seq = (uint16_t)(65536u - 4u);
    tl_guard_distrust(&r, now);
    CHECK(r.next_cmd_seq != 0u && r.next_cmd_seq < TL_GUARD_SEQ_SKIP + 1u);
    printf("guard ckpt: all fields round-trip; lost or older state starts with every cooldown active, cmd_seq skips ahead\n");
}

static void test_retries(void)
{
    tl_guard_t g;
    uint8_t out[TL_FRAME_WIRE_MAX];
    tl_decoder_t d;
    tl_frame_t f;
    tl_cmd_t c;
    uint64_t t = 50;
    size_t n;
    uint16_t seq;

    tl_guard_init(&g, 1);
    tl_decoder_init(&d);
    CHECK(frame_sent(&g, t, out, sizeof out) == 0); /* nothing in flight */
    CHECK(tl_guard_tick(&g, t, &k_silent) == TL_GA_NONE);
    {
        uint64_t due = 0;

        CHECK(tl_guard_due(&g, &due) == 0); /* nothing in flight, the guard waits without a timeout */
    }
    CHECK(tl_guard_propose(&g, TL_OP_PING, 0, &k_talking, t) == TL_V_ACCEPT);
    CHECK(tl_guard_propose(&g, TL_OP_PING, 0, &k_talking, t + 5000) == TL_V_REJ_BUSY);
    seq = g.cur.cmd_seq;
    n = frame_sent(&g, t, out, sizeof out);
    CHECK(n > 0 && decode(&d, out, n, &f) && tl_cmd_parse(&f, &c) == 0 && c.cmd_seq == seq && f.seq == 0);
    {
        uint64_t due = 0;

        /* the guard thread sleeps until exactly the tick that resends */
        CHECK(tl_guard_due(&g, &due) == 1 && due == t + TL_ACK_TIMEOUT_MS);
    }
    CHECK(tl_guard_tick(&g, t + 499, &k_silent) == TL_GA_NONE);
    CHECK(tl_guard_tick(&g, t + 500, &k_silent) == TL_GA_RESEND);
    n = frame_sent(&g, t + 500, out, sizeof out);
    CHECK(n > 0 && decode(&d, out, n, &f) && tl_cmd_parse(&f, &c) == 0 && c.cmd_seq == seq && f.seq == 1);
    CHECK(tl_guard_tick(&g, t + 1000, &k_silent) == TL_GA_RESEND);
    CHECK(frame_sent(&g, t + 1000, out, sizeof out) > 0);
    CHECK(tl_guard_tick(&g, t + 1499, &k_silent) == TL_GA_NONE);
    CHECK(tl_guard_tick(&g, t + 1500, &k_silent) == TL_GA_UNRESPONSIVE);
    CHECK(tl_guard_tick(&g, t + 9000, &k_silent) == TL_GA_NONE); /* one alarm, not one per tick */
    CHECK(g.unresponsive == 1 && g.retries == 2 && g.frames_written == 3 && g.cmd_written == 1 && !g.pending);
    {
        uint64_t due = 0;

        CHECK(tl_guard_due(&g, &due) == 0); /* done: no deadline left */
    }
    /* a late ack is stale */
    {
        tl_ack_t a = {seq, TL_OP_PING, TL_ACK_APPLIED, 0, 100, 0};

        CHECK(tl_guard_ack(&g, &a) == 0 && g.acks_stale == 1);
    }
    /* ack after one retry; wrong seq or op first */
    CHECK(tl_guard_propose(&g, TL_OP_SET_PERIOD, 200, &k_talking, t + 10000) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, t + 10000, out, sizeof out) > 0);
    CHECK(tl_guard_tick(&g, t + 10500, &k_silent) == TL_GA_RESEND);
    CHECK(frame_sent(&g, t + 10500, out, sizeof out) > 0);
    {
        tl_ack_t a = {(uint16_t)(g.cur.cmd_seq + 1u), TL_OP_SET_PERIOD, TL_ACK_APPLIED, 0, 200, 0};

        CHECK(tl_guard_ack(&g, &a) == 0);
        a.cmd_seq = g.cur.cmd_seq;
        a.op = TL_OP_PING;
        CHECK(tl_guard_ack(&g, &a) == 0);
        a.op = TL_OP_SET_PERIOD;
        a.status = TL_ACK_BAD_ARG;
        CHECK(tl_guard_ack(&g, &a) == 1);
    }
    CHECK(g.ack_not_applied == 1 && g.acks_stale == 3 && !g.pending);
    CHECK(tl_guard_tick(&g, t + 20000, &k_silent) == TL_GA_NONE);
}

/* Review 2026-12-08 items 3 and 6: written counters count what the downlink took; a refused write ends the
 * command without a node_unresponsive alarm; a duplicate ack on the first send is not "applied". */
static void test_send_result_and_duplicate(void)
{
    tl_guard_t g;
    uint8_t out[TL_FRAME_WIRE_MAX];
    uint64_t t = 100;

    tl_guard_init(&g, 7);
    tl_guard_sent(&g, 1); /* nothing in flight: ignored */
    CHECK(g.frames_written == 0 && g.cmd_written == 0);
    /* first send refused */
    CHECK(tl_guard_propose(&g, TL_OP_PING, 0, &k_talking, t) == TL_V_ACCEPT);
    CHECK(tl_guard_frame(&g, t, out, sizeof out) > 0);
    CHECK(g.frames_written == 0 && g.cmd_written == 0); /* prepared is not written */
    tl_guard_sent(&g, 0);
    CHECK(!g.pending && g.send_failed == 1 && g.cmd_written == 0 && g.frames_written == 0);
    CHECK(tl_guard_tick(&g, t + 5000, &k_silent) == TL_GA_NONE && g.unresponsive == 0);
    /* resend refused: written once, then ended, no alarm */
    t += 3000;
    CHECK(tl_guard_propose(&g, TL_OP_PING, 0, &k_talking, t) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, t, out, sizeof out) > 0);
    CHECK(tl_guard_tick(&g, t + 500, &k_silent) == TL_GA_RESEND);
    CHECK(tl_guard_frame(&g, t + 500, out, sizeof out) > 0);
    tl_guard_sent(&g, 0);
    CHECK(!g.pending && g.send_failed == 2 && g.cmd_written == 1 && g.frames_written == 1 && g.unresponsive == 0);
    CHECK(tl_guard_tick(&g, t + 9000, &k_silent) == TL_GA_NONE);
    /* duplicate on the first send: the node had already applied this very command (cmd_seq, opcode, arg), not this send */
    t += 3000;
    CHECK(tl_guard_propose(&g, TL_OP_PING, 0, &k_talking, t) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, t, out, sizeof out) > 0);
    {
        tl_ack_t a = {g.cur.cmd_seq, TL_OP_PING, TL_ACK_DUPLICATE, 0, 100, 0};

        CHECK(tl_guard_ack(&g, &a) == 1 && g.ack_not_applied == 1);
    }
    /* duplicate after a resend: the first send was applied, its ack was lost */
    t += 3000;
    CHECK(tl_guard_propose(&g, TL_OP_PING, 0, &k_talking, t) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, t, out, sizeof out) > 0);
    CHECK(tl_guard_tick(&g, t + 500, &k_silent) == TL_GA_RESEND);
    CHECK(frame_sent(&g, t + 500, out, sizeof out) > 0);
    {
        tl_ack_t a = {g.cur.cmd_seq, TL_OP_PING, TL_ACK_DUPLICATE, 0, 100, 0};

        CHECK(tl_guard_ack(&g, &a) == 1 && g.ack_not_applied == 1);
    }
    CHECK(g.acked == 2 && g.accepted == 4 && g.cmd_written == 3 && g.send_failed == 2);
}

static void test_fuzz(void)
{
    tl_guard_t g;
    uint8_t out[TL_FRAME_WIRE_MAX];
    uint64_t t = 0;
    uint32_t prepared = 0, failed = 0, failed_first = 0;

    srand(11);
    tl_guard_init(&g, 1);
    for (unsigned i = 0; i < 200000; i++) {
        tl_link_t l = {rand() % 2, rand() % 3 == 0, rand() % 8 != 0, rand() % 6 != 0};
        int r = rand() % 4;

        t += (uint64_t)(rand() % 900);
        if (r == 0) {
            uint8_t op = (uint8_t)(rand() % 7);
            uint16_t arg = (rand() % 2) ? TL_REBOOT_MAGIC : (uint16_t)rand();
            uint64_t before_cmd = g.last_cmd_ms;
            int had = g.have_cmd;

            if (tl_guard_propose(&g, op, arg, &l, t) == TL_V_ACCEPT) {
                /* every accept obeys the envelope */
                CHECK(op >= 1 && op <= 4);
                CHECK(!had || t - before_cmd >= TL_ENV_CMD_GAP_MS);
                CHECK(op != TL_OP_SET_PERIOD || (arg >= 10 && arg <= 1000));
                CHECK(op != TL_OP_REBOOT || (l.stalled && l.input_alive && !l.other_latched && arg == TL_REBOOT_MAGIC));
                CHECK(l.downlink_ok);
                CHECK(tl_guard_frame(&g, t, out, sizeof out) > 0);
                prepared++;
                if (rand() % 10 == 0) {
                    failed++;
                    failed_first++;
                    tl_guard_sent(&g, 0);
                } else {
                    tl_guard_sent(&g, 1);
                }
            }
        } else if (r == 1) {
            uint8_t op_before = g.cur.op;
            tl_guard_action_t ga = tl_guard_tick(&g, t, &l);

            if (ga == TL_GA_CANCELLED) {
                CHECK(op_before == TL_OP_REBOOT && (!l.stalled || !l.input_alive || l.other_latched) && !g.pending);
            }
            if (ga == TL_GA_RESEND) {
                /* never resend a reboot blind, to a talking node or with a path alarm latched */
                CHECK(g.cur.op != TL_OP_REBOOT || (l.stalled && l.input_alive && !l.other_latched));
                CHECK(tl_guard_frame(&g, t, out, sizeof out) > 0);
                prepared++;
                if (rand() % 10 == 0) {
                    failed++;
                    tl_guard_sent(&g, 0);
                } else {
                    tl_guard_sent(&g, 1);
                }
            }
        } else if (r == 2 && g.pending && rand() % 2) {
            ack_cur(&g);
        } else {
            tl_ack_t a = {(uint16_t)rand(), (uint8_t)(rand() % 5), (uint8_t)(rand() % 4), 0, 0, 0};

            (void)tl_guard_ack(&g, &a);
        }
        CHECK(g.cmd_written + failed_first == g.accepted);
        CHECK(g.send_failed == failed && g.frames_written + failed == prepared);
        CHECK(g.frames_written <= g.cmd_written * (1u + TL_ACK_RETRIES));
    }
    {
        uint32_t rej = 0;

        for (unsigned v = 0; v < TL_V_COUNT; v++) {
            rej += g.rejected[v];
        }
        CHECK(rej + g.accepted == g.proposed);
    }
}

/* ---- Guard vs the node contract (protocol.md "Downlink" on the node's branch downlink, design decisions 2026-12-08 09:40) ---- */

static const uint8_t k_d[5][14] = {
    {0x03, 0x01, 0x10, 0x01, 0x02, 0x05, 0x03, 0x01, 0x01, 0x01, 0x03, 0xDF, 0x07, 0x00}, /* D0 ping, cmd_seq 1 */
    {0x03, 0x01, 0x10, 0x03, 0x01, 0x05, 0x03, 0x02, 0x02, 0x04, 0x64, 0x89, 0xC8, 0x00}, /* D1 set_period 100 */
    {0x03, 0x01, 0x10, 0x03, 0x02, 0x05, 0x03, 0x03, 0x03, 0x04, 0x01, 0x2C, 0xCD, 0x00}, /* D2 safe_mode 1 */
    {0x03, 0x01, 0x10, 0x03, 0x03, 0x05, 0x03, 0x04, 0x03, 0x01, 0x03, 0xD5, 0xA0, 0x00}, /* D3 safe_mode 0 */
    {0x03, 0x01, 0x10, 0x03, 0x04, 0x05, 0x07, 0x05, 0x04, 0xB0, 0x07, 0x51, 0x2A, 0x00}, /* D4 reboot */
};
static const uint8_t k_k0[18] = {0x06, 0x01, 0x07, 0x01, 0x23, 0x09, 0x03, 0x01, 0x01, 0x01,
                                 0x01, 0x02, 0x0A, 0x01, 0x03, 0xD4, 0x8B, 0x00}; /* ack cmd_seq 1 ping */
static const uint8_t k_k1[18] = {0x06, 0x01, 0x07, 0x01, 0x24, 0x09, 0x03, 0x02, 0x02, 0x01,
                                 0x01, 0x02, 0x64, 0x01, 0x03, 0x6D, 0xAB, 0x00}; /* ack cmd_seq 2 set_period applied */
static const uint8_t k_k3[18] = {0x06, 0x01, 0x07, 0x01, 0x26, 0x09, 0x04, 0x06, 0x02, 0x02,
                                 0x01, 0x06, 0x64, 0xFF, 0xFF, 0x54, 0x3A, 0x00}; /* ack cmd_seq 6 bad arg */
static const uint8_t k_k4[18] = {0x06, 0x01, 0x07, 0x01, 0x27, 0x09, 0x04, 0x02, 0x02, 0x03,
                                 0x01, 0x02, 0x64, 0x01, 0x03, 0xDB, 0xB1, 0x00}; /* ack cmd_seq 2 duplicate */

/* Append a node frame to a byte stream. */
static size_t put(uint8_t *s, size_t at, uint8_t type, uint16_t seq, const uint8_t *pl, uint8_t len)
{
    size_t n = tl_frame_encode(type, seq, pl, len, s + at, TL_FRAME_WIRE_MAX);

    CHECK(n > 0);
    return at + n;
}

static size_t put_raw(uint8_t *s, size_t at, const uint8_t *w, size_t n)
{
    memcpy(s + at, w, n);
    return at + n;
}

/* Feed a node stream through the real decoder, the classifier and the guard, like tl_gw's decoder and guard threads. */
typedef struct {
    unsigned frames, sensors, acks, acks_matched, boots, boots_sw, reboots_completed;
} feed_result_t;

static feed_result_t feed_stream(tl_guard_t *g, tl_decoder_t *dec, const uint8_t *s, size_t n)
{
    feed_result_t r = {0};

    for (size_t i = 0; i < n; i++) {
        tl_frame_t f;
        tl_ack_t a;

        if (tl_decoder_feed(dec, s[i]) != TL_DEC_FRAME) {
            continue;
        }
        CHECK(tl_decoder_frame(dec, &f) == 0);
        r.frames++;
        switch (tl_uplink_classify(&f, &a)) {
        case TL_UP_ACK:
            r.acks++;
            r.acks_matched += (unsigned)tl_guard_ack(g, &a);
            break;
        case TL_UP_BOOT_SW:
            r.boots_sw++;
            r.reboots_completed += (unsigned)tl_guard_reboot_seen(g);
            break;
        case TL_UP_BOOT:
            r.boots++;
            break;
        default:
            r.sensors += (f.type == 0x02u);
            break;
        }
    }
    return r;
}

/* Run under the envelope, the guard writes exactly D0..D4, each behind one lone 0x00, and the node's acks K0 / K1 complete
 * the first two (ack payloads from the node's golden table). */
static void test_guard_writes_golden_sequence(void)
{
    static const struct {
        uint8_t op;
        uint16_t arg;
        uint64_t t;
    } seq[5] = {
        {TL_OP_PING, 0, 0},
        {TL_OP_SET_PERIOD, 100, 2000},
        {TL_OP_SAFE_MODE, 1, 4000},
        {TL_OP_SAFE_MODE, 0, 14000},
        {TL_OP_REBOOT, TL_REBOOT_MAGIC, 16000},
    };
    tl_guard_t g;
    tl_decoder_t dec;
    uint8_t out[TL_FRAME_WIRE_MAX + 1u];

    tl_guard_init(&g, 1);
    tl_decoder_init(&dec);
    for (unsigned i = 0; i < 5u; i++) {
        tl_link_t link = {seq[i].op == TL_OP_REBOOT, 0, 1, 1};
        size_t n;

        CHECK(tl_guard_propose(&g, seq[i].op, seq[i].arg, &link, seq[i].t) == TL_V_ACCEPT);
        n = frame_sent(&g, seq[i].t, out, sizeof out);
        CHECK(n == 1u + sizeof k_d[i]);
        CHECK(out[0] == 0x00); /* the lone 0x00 that ends a half-received frame at the node */
        CHECK(memcmp(out + 1, k_d[i], sizeof k_d[i]) == 0);
        if (i == 0u) {
            CHECK(feed_stream(&g, &dec, k_k0, sizeof k_k0).acks_matched == 1u);
        } else if (i == 1u) {
            CHECK(feed_stream(&g, &dec, k_k1, sizeof k_k1).acks_matched == 1u);
        } else if (i < 4u) {
            ack_cur(&g);
        }
    }
    CHECK(g.cmd_written == 5u && g.frames_written == 5u && g.acked == 4u && g.pending);
    printf("guard golden sequence: D0..D4 written, each after a lone 0x00\n");
}

/* Acks are matched by cmd_seq, not by position: sensor frames, a stale ack (an earlier cmd_seq), an ack with another
 * cmd_seq's bad-arg status and line damage all come between the command and its ack. */
static void test_ack_by_cmd_seq_interleaved(void)
{
    static uint8_t s[2048];
    const uint8_t sensor[8] = {0x00, 0x01, 0x02, 0x03, 0x09, 0x60, 0x04, 0xB0};
    const uint8_t junk[5] = {0x11, 0x22, 0x33, 0x44, 0x55};
    uint8_t out[TL_FRAME_WIRE_MAX + 1u];
    tl_guard_t g;
    tl_decoder_t dec;
    feed_result_t r;
    size_t n = 0;

    tl_guard_init(&g, 2); /* the in-flight command will be cmd_seq 2, set_period 100: K1 is its ack */
    tl_decoder_init(&dec);
    CHECK(tl_guard_propose(&g, TL_OP_SET_PERIOD, 100, &k_talking, 0) == TL_V_ACCEPT && g.cur.cmd_seq == 2u);
    CHECK(frame_sent(&g, 0, out, sizeof out) > 0);
    n = put(s, n, 0x02, 0x0120, sensor, sizeof sensor); /* sensor before the ack (the node's main loop has priority) */
    n = put_raw(s, n, k_k0, sizeof k_k0);                /* stale: cmd_seq 1 */
    n = put(s, n, 0x02, 0x0121, sensor, sizeof sensor);
    n = put_raw(s, n, k_k3, sizeof k_k3);                /* cmd_seq 6, not ours */
    n = put_raw(s, n, junk, sizeof junk);                /* damage, ended by the next delimiter */
    s[n++] = 0x00;
    n = put(s, n, 0x02, 0x0122, sensor, sizeof sensor);
    r = feed_stream(&g, &dec, s, n);
    CHECK(r.acks == 2u && r.acks_matched == 0u && g.pending && g.acks_stale == 2u && r.sensors == 3u);
    CHECK(tl_guard_tick(&g, 400, &k_silent) == TL_GA_NONE);
    n = 0;
    n = put(s, n, 0x02, 0x0123, sensor, sizeof sensor);
    n = put_raw(s, n, k_k1, sizeof k_k1); /* ours */
    n = put(s, n, 0x02, 0x0125, sensor, sizeof sensor);
    n = put_raw(s, n, k_k1, sizeof k_k1); /* the same ack again: nothing in flight any more */
    r = feed_stream(&g, &dec, s, n);
    CHECK(r.acks_matched == 1u && !g.pending && g.acked == 1u && g.ack_not_applied == 0u && g.acks_stale == 3u);
    CHECK(tl_guard_tick(&g, 5000, &k_silent) == TL_GA_NONE && g.retries == 0u && g.unresponsive == 0u);
    printf("ack by cmd_seq: matched 1 of 4 acks among 5 sensor frames and line damage\n");
}

/* A boot frame (13 bytes): reset cause u32 big-endian, then the fault flag, its reason and its uptime. */
static size_t put_boot(uint8_t *s, size_t at, uint32_t cause)
{
    uint8_t pl[TL_BOOT_PAYLOAD_LEN] = {0};
    const uint8_t hello[4] = {'0', '.', '4', '0'};

    pl[0] = (uint8_t)(cause >> 24);
    pl[1] = (uint8_t)(cause >> 16);
    pl[2] = (uint8_t)(cause >> 8);
    pl[3] = (uint8_t)cause;
    s[at++] = 0x00; /* a booting node starts with a lone 0x00 */
    at = put(s, at, TL_TYPE_HELLO, 0, hello, sizeof hello);
    return put(s, at, TL_TYPE_BOOT, 1, pl, sizeof pl);
}

/* Reboot whose ack is lost. (a) the ack timeout comes first: the guard resends the same cmd_seq, the rebooted node keeps that
 * cmd_seq and answers duplicate: the reboot counts as done once, not as "not applied", and the boot frame that follows does
 * not complete anything again. (b) the boot frame (cause software, with the pin bit too) comes first: it completes the
 * reboot; a late duplicate ack is stale. (c) a boot frame without the software bit completes nothing. */
static void test_reboot_retry_duplicate(void)
{
    static uint8_t s[512];
    uint8_t out[TL_FRAME_WIRE_MAX + 1u];
    tl_guard_t g;
    tl_decoder_t dec;
    tl_frame_t f;
    tl_cmd_t c;
    feed_result_t r;
    size_t n;

    /* (a) */
    tl_guard_init(&g, 5);
    tl_decoder_init(&dec);
    CHECK(tl_guard_propose(&g, TL_OP_REBOOT, TL_REBOOT_MAGIC, &k_silent, 0) == TL_V_ACCEPT && g.cur.cmd_seq == 5u);
    CHECK(frame_sent(&g, 0, out, sizeof out) == 15u);
    CHECK(tl_guard_tick(&g, 499, &k_silent) == TL_GA_NONE);
    CHECK(tl_guard_tick(&g, 500, &k_silent) == TL_GA_RESEND);
    n = frame_sent(&g, 500, out, sizeof out);
    CHECK(n == 15u && out[0] == 0x00);
    {
        tl_decoder_t d2;

        tl_decoder_init(&d2);
        CHECK(decode(&d2, out + 1, n - 1u, &f) && tl_cmd_parse(&f, &c) == 0);
        CHECK(c.cmd_seq == 5u && c.op == TL_OP_REBOOT && c.arg == TL_REBOOT_MAGIC && f.seq == 1u); /* same cmd_seq */
    }
    n = 0;
    {
        tl_ack_t dup = {5, TL_OP_REBOOT, TL_ACK_DUPLICATE, 0, 10, 0};

        n = put_boot(s, n, 0x03u); /* pin + software: bit 1 counts */
        n = tl_ack_encode(2, &dup, s + n, sizeof s - n) + n;
    }
    /* order (a): the duplicate ack is seen by the guard before the boot frame is handled */
    {
        tl_ack_t dup = {5, TL_OP_REBOOT, TL_ACK_DUPLICATE, 0, 10, 0};

        CHECK(tl_guard_ack(&g, &dup) == 1 && g.acked == 1u && g.ack_not_applied == 0u && g.retries == 1u);
    }
    r = feed_stream(&g, &dec, s, n);
    CHECK(r.boots_sw == 1u && r.reboots_completed == 0u && r.acks == 1u && r.acks_matched == 0u);
    CHECK(g.reboots_seen == 0u && g.acked == 1u && g.unresponsive == 0u && !g.pending);
    /* a second reboot is refused for 60 s even though the node is silent again */
    CHECK(tl_guard_propose(&g, TL_OP_REBOOT, TL_REBOOT_MAGIC, &k_silent, 59999) == TL_V_REJ_REBOOT_RATE);

    /* (b) */
    tl_guard_init(&g, 5);
    tl_decoder_init(&dec);
    CHECK(tl_guard_propose(&g, TL_OP_REBOOT, TL_REBOOT_MAGIC, &k_silent, 0) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, 0, out, sizeof out) == 15u);
    r = feed_stream(&g, &dec, s, n); /* boot (sw + pin) then the late duplicate ack */
    CHECK(r.reboots_completed == 1u && g.reboots_seen == 1u && r.acks_matched == 0u && g.acks_stale == 1u);
    CHECK(tl_guard_tick(&g, 600, &k_silent) == TL_GA_NONE && g.retries == 0u);

    /* (c) */
    tl_guard_init(&g, 5);
    tl_decoder_init(&dec);
    CHECK(tl_guard_propose(&g, TL_OP_REBOOT, TL_REBOOT_MAGIC, &k_silent, 0) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, 0, out, sizeof out) == 15u);
    n = put_boot(s, 0, 0x01u); /* pin only */
    r = feed_stream(&g, &dec, s, n);
    CHECK(r.boots == 1u && r.boots_sw == 0u && g.pending && g.reboots_seen == 0u);
    printf("reboot retry: resent cmd_seq 5, duplicate counted as done once; boot-first completes it; pin-only does not\n");
}

/* K4 (duplicate of cmd_seq 2 on the FIRST send) is "not applied" by this send: the node had already applied the same
 * set_period 100 under cmd_seq 2 (design decision 2026-12-08 19:55: duplicate only when cmd_seq, opcode and argument match). */
static void test_k4_first_send(void)
{
    uint8_t out[TL_FRAME_WIRE_MAX + 1u];
    tl_guard_t g;
    tl_decoder_t dec;

    tl_guard_init(&g, 2);
    tl_decoder_init(&dec);
    CHECK(tl_guard_propose(&g, TL_OP_SET_PERIOD, 100, &k_talking, 0) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, 0, out, sizeof out) > 0);
    CHECK(feed_stream(&g, &dec, k_k4, sizeof k_k4).acks_matched == 1u);
    CHECK(g.acked == 1u && g.ack_not_applied == 1u);
}

/* Design decision 2026-12-08 19:55 (docs/command-channel.md, node review finding 2): a command is a duplicate only when cmd_seq, opcode
 * and argument all equal the last applied command; another command under the same cmd_seq is judged on its own. The guard
 * did not rely on the old rule: a restarted gateway that reuses a cmd_seq for another command now gets "applied" (before:
 * a silent drop counted as ack_not_applied); the very same command again is still "not applied" on a first send. */
static void test_duplicate_rule(void)
{
    const tl_cmd_t d1 = {2, TL_OP_SET_PERIOD, 100}; /* D1; K4 is its retry */
    const tl_cmd_t boot = {5, TL_OP_REBOOT, TL_REBOOT_MAGIC}; /* D4, the retained reboot record */
    tl_cmd_t c, last;
    int have = 0;
    tl_guard_t g;
    uint8_t out[TL_FRAME_WIRE_MAX + 1u];

    /* the predicate */
    CHECK(!tl_cmd_is_duplicate(0, &d1, &d1));
    CHECK(!tl_cmd_is_duplicate(1, NULL, &d1) && !tl_cmd_is_duplicate(1, &d1, NULL));
    CHECK(tl_cmd_is_duplicate(1, &d1, &d1));
    c = d1, c.op = TL_OP_SAFE_MODE, c.arg = 1;
    CHECK(!tl_cmd_is_duplicate(1, &d1, &c));
    c = d1, c.arg = 200;
    CHECK(!tl_cmd_is_duplicate(1, &d1, &c));
    c = d1, c.op = TL_OP_PING;
    CHECK(!tl_cmd_is_duplicate(1, &d1, &c));
    c = d1, c.cmd_seq = 3;
    CHECK(!tl_cmd_is_duplicate(1, &d1, &c));
    {
        const tl_cmd_t p0 = {7, TL_OP_PING, 0}, p1 = {7, TL_OP_PING, 1}; /* the ping argument is compared too */

        CHECK(tl_cmd_is_duplicate(1, &p0, &p0) && !tl_cmd_is_duplicate(1, &p0, &p1));
    }
    /* the node model: a rejected command never becomes "last", so its retry is judged again */
    c = d1, c.arg = 5;
    CHECK(tl_cmd_node_status(&have, &last, &c) == TL_ACK_BAD_ARG && !have);
    CHECK(tl_cmd_node_status(&have, &last, &c) == TL_ACK_BAD_ARG);
    CHECK(tl_cmd_node_status(&have, &last, &d1) == TL_ACK_APPLIED && tl_cmd_node_status(&have, &last, &d1) == TL_ACK_DUPLICATE);
    c = d1, c.op = TL_OP_SAFE_MODE, c.arg = 1;
    CHECK(tl_cmd_node_status(&have, &last, &c) == TL_ACK_APPLIED); /* same cmd_seq 2, another command: applied */
    CHECK(tl_cmd_node_status(&have, &last, &d1) == TL_ACK_APPLIED); /* and back: the last applied is safe_mode now */
    /* the retained reboot record: the retry is a duplicate, any other command under cmd_seq 5 is judged on its own */
    CHECK(tl_cmd_node_status(&have, &last, &boot) == TL_ACK_APPLIED);
    CHECK(tl_cmd_node_status(&have, &last, &boot) == TL_ACK_DUPLICATE);
    c = boot, c.op = TL_OP_PING, c.arg = 0;
    CHECK(tl_cmd_node_status(&have, &last, &c) == TL_ACK_APPLIED);
    /* a command rejected under the last applied cmd_seq gets its own status, not duplicate */
    c = boot, c.op = 9;
    CHECK(tl_cmd_node_status(&have, &last, &c) == TL_ACK_UNKNOWN_OP);
    c = boot, c.arg = 1;
    CHECK(tl_cmd_node_status(&have, &last, &c) == TL_ACK_BAD_ARG);

    /* the guard: gateway 1 (seed 2) sends set_period 100 as cmd_seq 2; a restarted gateway 2 that happens to pick the same
     * seed proposes safe_mode enter, also cmd_seq 2: the node applies it, the guard counts it acked and applied */
    have = 0;
    tl_guard_init(&g, 2);
    CHECK(tl_guard_propose(&g, TL_OP_SET_PERIOD, 100, &k_talking, 0) == TL_V_ACCEPT && g.cur.cmd_seq == 2u);
    CHECK(frame_sent(&g, 0, out, sizeof out) > 0);
    {
        tl_ack_t a = {g.cur.cmd_seq, g.cur.op, tl_cmd_node_status(&have, &last, &g.cur), 0, 100, 0};

        CHECK(a.status == TL_ACK_APPLIED && tl_guard_ack(&g, &a) == 1 && g.ack_not_applied == 0u);
    }
    tl_guard_init(&g, 2);
    CHECK(tl_guard_propose(&g, TL_OP_SAFE_MODE, 1, &k_talking, 0) == TL_V_ACCEPT && g.cur.cmd_seq == 2u);
    CHECK(frame_sent(&g, 0, out, sizeof out) > 0);
    {
        tl_ack_t a = {g.cur.cmd_seq, g.cur.op, tl_cmd_node_status(&have, &last, &g.cur), 1, 1000, 0};

        CHECK(a.status == TL_ACK_APPLIED && tl_guard_ack(&g, &a) == 1 && g.acked == 1u && g.ack_not_applied == 0u);
    }
    /* gateway 3, same seed, the very same command as the last applied one (safe_mode 1, cmd_seq 2): duplicate on the first
     * send, counted as not applied by this send (unchanged guard rule) */
    tl_guard_init(&g, 2);
    CHECK(tl_guard_propose(&g, TL_OP_SAFE_MODE, 1, &k_talking, 0) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, 0, out, sizeof out) > 0);
    {
        tl_ack_t a = {g.cur.cmd_seq, g.cur.op, tl_cmd_node_status(&have, &last, &g.cur), 1, 1000, 0};

        CHECK(a.status == TL_ACK_DUPLICATE && tl_guard_ack(&g, &a) == 1 && g.ack_not_applied == 1u);
    }
    printf("duplicate rule: duplicate only when cmd_seq, opcode and arg match; another command under a reused cmd_seq is "
           "judged on its own; guard after a restart: reused cmd_seq applied, same command not\n");
}

/* Review 2026-12-08: (1) a stall caused by the gateway's own input (tl_rx hung) does not allow a reboot;
 * (2) a reboot is resent only while the reboot rule still holds: a node that is talking again (its frame was lost and it
 * reset for another reason) is not rebooted by the resend; (3) a command that cannot be encoded does not leave the guard
 * busy. */
static void test_reboot_rule_rechecked(void)
{
    uint8_t out[TL_FRAME_WIRE_MAX + 1u];
    tl_guard_t g;

    tl_guard_init(&g, 3);
    CHECK(tl_guard_propose(&g, TL_OP_REBOOT, TL_REBOOT_MAGIC, &k_silent_blind, 0) == TL_V_REJ_REBOOT_BLIND);
    CHECK(g.rejected[TL_V_REJ_REBOOT_BLIND] == 1u && g.accepted == 0u);
    CHECK(tl_guard_propose(&g, TL_OP_SET_PERIOD, 500, &k_silent_blind, 0) == TL_V_ACCEPT); /* only reboot needs it */
    CHECK(frame_sent(&g, 0, out, sizeof out) > 0);
    ack_cur(&g);

    /* reboot accepted while silent; at the resend the node talks again: cancelled, nothing written, no alarm */
    CHECK(tl_guard_propose(&g, TL_OP_REBOOT, TL_REBOOT_MAGIC, &k_silent, 3000) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, 3000, out, sizeof out) == 15u);
    CHECK(tl_guard_tick(&g, 3500, &k_talking) == TL_GA_CANCELLED);
    CHECK(!g.pending && g.reboots_cancelled == 1u && g.retries == 0u && g.unresponsive == 0u && g.frames_written == 2u);
    CHECK(tl_guard_tick(&g, 9000, &k_talking) == TL_GA_NONE);
    /* the same with the gateway's input hung at the resend */
    CHECK(tl_guard_propose(&g, TL_OP_REBOOT, TL_REBOOT_MAGIC, &k_silent, 70000) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, 70000, out, sizeof out) == 15u);
    CHECK(tl_guard_tick(&g, 70500, &k_silent_blind) == TL_GA_CANCELLED && g.reboots_cancelled == 2u);
    /* still silent at both resends: resent twice, then one node_unresponsive (not cancelled at the final timeout) */
    CHECK(tl_guard_propose(&g, TL_OP_REBOOT, TL_REBOOT_MAGIC, &k_silent, 140000) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, 140000, out, sizeof out) == 15u);
    CHECK(tl_guard_tick(&g, 140500, &k_silent) == TL_GA_RESEND && frame_sent(&g, 140500, out, sizeof out) == 15u);
    CHECK(tl_guard_tick(&g, 141000, &k_silent) == TL_GA_RESEND && frame_sent(&g, 141000, out, sizeof out) == 15u);
    CHECK(tl_guard_tick(&g, 141500, &k_talking) == TL_GA_UNRESPONSIVE && g.reboots_cancelled == 2u);
    /* other commands are resent whatever the link says */
    CHECK(tl_guard_propose(&g, TL_OP_PING, 0, &k_talking, 150000) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, 150000, out, sizeof out) > 0);
    CHECK(tl_guard_tick(&g, 150500, &k_silent_blind) == TL_GA_RESEND);
    CHECK(frame_sent(&g, 150500, out, sizeof out) > 0);
    ack_cur(&g);

    /* encode failure (buffer too small): ended as not sent, the next proposal is not rej_busy */
    CHECK(tl_guard_propose(&g, TL_OP_PING, 0, &k_talking, 160000) == TL_V_ACCEPT);
    CHECK(tl_guard_frame(&g, 160000, out, 4) == 0 && !g.pending && g.send_failed == 1u);
    CHECK(tl_guard_propose(&g, TL_OP_PING, 0, &k_talking, 162000) == TL_V_ACCEPT);
    CHECK(tl_guard_frame(&g, 162000, out, 0) == 0 && !g.pending && g.send_failed == 2u);
    CHECK(tl_guard_propose(&g, TL_OP_PING, 0, &k_talking, 164000) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, 164000, out, sizeof out) > 0);
    ack_cur(&g);

    /* a path alarm latched since the accept (run 6: the alarm half of the rule is rechecked at the resend too) */
    CHECK(tl_guard_propose(&g, TL_OP_REBOOT, TL_REBOOT_MAGIC, &k_silent, 280000) == TL_V_ACCEPT);
    CHECK(frame_sent(&g, 280000, out, sizeof out) == 15u);
    CHECK(tl_guard_tick(&g, 280500, &k_silent_alarm) == TL_GA_CANCELLED);
    CHECK(!g.pending && g.reboots_cancelled == 3u && g.unresponsive == 1u);
    printf("reboot rule rechecked: blind refused, 3 resends cancelled (talking, blind, path alarm latched), encode failure "
           "frees the guard\n");
}

int main(void)
{
    test_golden_g2();
    test_roundtrip();
    test_golden_downlink();
    test_reboot_seen();
    test_envelope();
    test_guard_restore();
    test_guard_ckpt_all_fields();
    test_retries();
    test_send_result_and_duplicate();
    test_guard_writes_golden_sequence();
    test_ack_by_cmd_seq_interleaved();
    test_reboot_retry_duplicate();
    test_k4_first_send();
    test_duplicate_rule();
    test_reboot_rule_rechecked();
    test_fuzz();
    puts("test_tl_cmd: all passed");
    return 0;
}
