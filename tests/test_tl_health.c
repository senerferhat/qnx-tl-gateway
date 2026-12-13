#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tl_health.h"
#include "tl_monitor.h"

#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) {                                                                \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);  \
            exit(1);                                                                  \
        }                                                                             \
    } while (0)

/* A real line from the gate (format of src/tl_gw.c format_stats). */
static const char *k_line =
    "frames_ok=11429 err_crc=1 err_cobs=2 err_short=0 err_oversize=3 err_version=0 err_length=0 seq_lost=4 "
    "seq_unexpected=5 first_seq=52152 last_seq=63580 sync_discarded=17 alarms=6 sender_restarts=7 reset_cause=pin+software "
    "prev_fault=0 overruns=8 restarts_resumed=10 pid=123456 input_err=0 eof=1 input_stall=0\n";

static void test_parse(void)
{
    tl_line_t l;

    CHECK(tl_line_parse(k_line, &l) == 0);
    CHECK(l.frames_ok == 11429u);
    CHECK(l.err_total == 6u);
    CHECK(l.seq_lost == 4u);
    CHECK(l.seq_unexpected == 5u);
    CHECK(l.alarms == 6u);
    CHECK(l.sender_restarts == 7u);
    CHECK(l.overruns == 8u);
    CHECK(l.pid == 123456);
    CHECK(l.input_err == 0);
    CHECK(l.eof == 1);
    CHECK(l.input_stall == 0);

    CHECK(tl_line_parse("frames_ok=1 alarms=0 input_err=5 input_stall=1 first_seq=-1", &l) == 0);
    CHECK(l.input_err == 1 && l.input_stall == 1);
    /* unusable lines */
    CHECK(tl_line_parse("", &l) == -1);
    CHECK(tl_line_parse("frames_ok=1", &l) == -1);
    CHECK(tl_line_parse("alarms=1", &l) == -1);
    CHECK(tl_line_parse("frames_ok= alarms=1", &l) == -1);
    CHECK(tl_line_parse("garbage without equals signs", &l) == -1);
    CHECK(tl_line_parse("=== = frames_ok=x", &l) == -1);
    /* saturation, no overflow */
    CHECK(tl_line_parse("frames_ok=99999999999999999999999 alarms=1 err_crc=4294967295 err_cobs=4294967295 input_stall=0", &l) == 0);
    CHECK(l.frames_ok == 0xFFFFFFFFu);
    CHECK(l.err_total == 0xFFFFFFFFu);
}

static tl_line_t line(uint32_t frames, uint32_t errs, uint32_t lost)
{
    tl_line_t l;

    memset(&l, 0, sizeof l);
    l.frames_ok = frames;
    l.err_total = errs;
    l.seq_lost = lost;
    return l;
}

/* Feed n clean samples of `per` frames each, starting from *f. */
static void clean(tl_health_t *h, uint32_t *f, unsigned n, uint32_t per)
{
    for (unsigned i = 0; i < n; i++) {
        tl_line_t l;

        *f += per;
        l = line(*f, 0, 0);
        (void)tl_health_update(h, &l);
    }
}

static void test_clean_is_ok(void)
{
    tl_health_t h;
    uint32_t f = 0;

    tl_health_init(&h);
    CHECK(h.level == TL_LEVEL_UNKNOWN);
    clean(&h, &f, 20, 52);
    CHECK(h.score == 100);
    CHECK(h.level == TL_LEVEL_OK);
    CHECK(h.count == TL_HEALTH_WINDOW);
    CHECK(h.level_changes == 1u); /* UNKNOWN -> OK */
}

static void test_error_rate_levels(void)
{
    tl_health_t h;
    uint32_t f = 0;
    uint32_t e = 0;

    /* 1 bad frame in 8 x 100 = 1.25 permille -> err_pen 2 -> score 98, OK */
    tl_health_init(&h);
    clean(&h, &f, 9, 100);
    {
        tl_line_t l;

        f += 99;
        e += 1;
        l = line(f, e, 0);
        (void)tl_health_update(&h, &l);
    }
    CHECK(h.score == 98);
    CHECK(h.level == TL_LEVEL_OK);

    /* 2 % bad (16 of 800) -> 20 permille -> err_pen 40 -> score 60, DEGRADED */
    tl_health_init(&h);
    f = 0;
    e = 0;
    {
        tl_line_t l = line(0, 0, 0);
        (void)tl_health_update(&h, &l);
    }
    for (int i = 0; i < 8; i++) {
        tl_line_t l;

        f += 98;
        e += 2;
        l = line(f, e, 0);
        (void)tl_health_update(&h, &l);
    }
    CHECK(h.score == 60);
    CHECK(h.level == TL_LEVEL_DEGRADED);

    /* seq_lost counts as bad: 5 % lost -> err_pen capped at 60 -> score 40, CRITICAL */
    tl_health_init(&h);
    {
        tl_line_t l = line(0, 0, 0);
        (void)tl_health_update(&h, &l);
    }
    f = 0;
    for (uint32_t i = 1; i <= 8; i++) {
        tl_line_t l;

        f += 95;
        l = line(f, 0, 5u * i);
        (void)tl_health_update(&h, &l);
    }
    CHECK(h.score == 40);
    CHECK(h.level == TL_LEVEL_CRITICAL);

    /* boundary: exactly 80 is OK, 79 is DEGRADED; exactly 50 is DEGRADED */
    tl_health_init(&h);
    {
        tl_line_t l = line(0, 0, 0);
        (void)tl_health_update(&h, &l);
        l = line(990, 10, 0); /* 10 permille -> pen 20 -> 80 */
        (void)tl_health_update(&h, &l);
    }
    CHECK(h.score == 80 && h.level == TL_LEVEL_OK);
    tl_health_init(&h);
    {
        tl_line_t l = line(0, 0, 0);
        (void)tl_health_update(&h, &l);
        l = line(975, 25, 0); /* 25 permille -> pen 50 -> 50 */
        (void)tl_health_update(&h, &l);
    }
    CHECK(h.score == 50 && h.level == TL_LEVEL_DEGRADED);

    /* a corrupted frame = 1 decode error + 1 seq gap: counted once (max), plus seq_unexpected on top */
    tl_health_init(&h);
    {
        tl_line_t l = line(0, 0, 0);
        tl_hsum_t s;

        (void)tl_health_update(&h, &l);
        l = line(990, 10, 10); /* 10 corrupted frames */
        (void)tl_health_update(&h, &l);
        CHECK(h.score == 80);
        l = line(1980, 10, 13); /* 3 frames lost whole */
        l.seq_unexpected = 2;
        (void)tl_health_update(&h, &l);
        tl_health_sum(&h, 1, &s);
        CHECK(s.bad == 5u && s.lost == 3u);
    }
}

static void test_gaps_and_stall(void)
{
    tl_health_t h;
    uint32_t f = 0;
    tl_line_t l;

    tl_health_init(&h);
    clean(&h, &f, 10, 52);
    /* two empty samples -> gap_pen 20 -> 80 OK; three -> 70 DEGRADED; six -> 40 CRITICAL */
    l = line(f, 0, 0);
    (void)tl_health_update(&h, &l);
    (void)tl_health_update(&h, &l);
    CHECK(h.score == 80 && h.level == TL_LEVEL_OK);
    CHECK(tl_health_update(&h, &l) == 1);
    CHECK(h.score == 70 && h.level == TL_LEVEL_DEGRADED);
    (void)tl_health_update(&h, &l);
    (void)tl_health_update(&h, &l);
    (void)tl_health_update(&h, &l);
    CHECK(h.score == 40 && h.level == TL_LEVEL_CRITICAL);
    /* the stall flag is CRITICAL at once, whatever the window */
    tl_health_init(&h);
    f = 0;
    clean(&h, &f, 10, 52);
    l = line(f + 52, 0, 0);
    l.input_stall = 1;
    CHECK(tl_health_update(&h, &l) == 1);
    CHECK(h.score == 0 && h.level == TL_LEVEL_CRITICAL);
    /* input outage likewise */
    l.input_stall = 0;
    l.input_err = 1;
    (void)tl_health_update(&h, &l);
    CHECK(h.score == 0);
    /* back: data again, the empty samples age out of the window */
    l.input_err = 0;
    f = l.frames_ok;
    clean(&h, &f, 8, 52);
    CHECK(h.score == 100 && h.level == TL_LEVEL_OK);
    /* eof: an ended replay is not a gap */
    tl_health_init(&h);
    f = 0;
    clean(&h, &f, 3, 52);
    l = line(f, 0, 0);
    l.eof = 1;
    for (int i = 0; i < 10; i++) {
        (void)tl_health_update(&h, &l);
    }
    CHECK(h.score == 100);
}

static void test_restarts_overruns_backwards(void)
{
    tl_health_t h;
    uint32_t f = 0;
    tl_line_t l;

    tl_health_init(&h);
    clean(&h, &f, 9, 52);
    l = line(f + 52, 0, 0);
    l.sender_restarts = 1;
    (void)tl_health_update(&h, &l);
    CHECK(h.score == 80);
    l.frames_ok += 52;
    l.sender_restarts = 4; /* at most two count */
    (void)tl_health_update(&h, &l);
    CHECK(h.score == 60);
    /* overrun */
    tl_health_init(&h);
    f = 0;
    clean(&h, &f, 9, 52);
    l = line(f + 52, 0, 0);
    l.overruns = 3;
    (void)tl_health_update(&h, &l);
    CHECK(h.score == 70 && h.level == TL_LEVEL_DEGRADED);
    /* a gateway that restarted from 0: the new values are the deltas, no huge numbers */
    tl_health_init(&h);
    f = 100000;
    clean(&h, &f, 9, 52);
    l = line(52, 0, 0);
    l.pid = 7; /* a new gateway process that started from 0 */
    (void)tl_health_update(&h, &l);
    CHECK(h.score == 100);
    {
        tl_hsum_t s;

        tl_health_sum(&h, 1, &s);
        CHECK(s.frames == 52u && s.n == 1u);
        tl_health_sum(&h, 100, &s);
        CHECK(s.n == TL_HEALTH_WINDOW && s.frames == 52u * TL_HEALTH_WINDOW);
    }
    CHECK(tl_health_at(&h, TL_HEALTH_WINDOW) == NULL);
    CHECK(strcmp(tl_level_name(TL_LEVEL_DEGRADED), "DEGRADED") == 0);
    CHECK(strcmp(tl_level_name((tl_level_t)42), "UNKNOWN") == 0);
}

/* Pseudo-random lines never crash the parser or the score, and the score stays in 0..100. */
static void test_fuzz(void)
{
    uint32_t x = 12345u;
    tl_health_t h;
    char buf[256];

    tl_health_init(&h);
    for (int it = 0; it < 20000; it++) {
        tl_line_t l;
        size_t n;

        x = x * 1103515245u + 12345u;
        n = (x >> 8) % (sizeof buf);
        for (size_t i = 0; i < n; i++) {
            static const char alphabet[] = "frames_ok=alarms=input_stall=err_crc=seq_lost=pid=0123456789 -=\n\t";
            x = x * 1103515245u + 12345u;
            buf[i] = alphabet[(x >> 16) % (sizeof alphabet - 1u)];
        }
        buf[n] = '\0';
        if (tl_line_parse(buf, &l) == 0) {
            (void)tl_health_update(&h, &l);
            CHECK(h.score >= 0 && h.score <= 100);
        }
    }
}

/* Review fixes: cut lines refused, white space, wrap vs. restart, a sample with only bad frames is not empty. */
static void test_review_fixes(void)
{
    tl_line_t l;
    tl_health_t h;
    uint32_t f = 0;

    /* a line cut before its last field is not usable */
    CHECK(tl_line_parse("frames_ok=5 alarms=0 eof=0 input_sta", &l) == -1);
    CHECK(tl_line_parse("frames_ok=5 alarms=0 eof=0", &l) == -1);
    /* tabs and CR separate tokens like spaces */
    CHECK(tl_line_parse("frames_ok=5\talarms=7\r\ninput_stall=1", &l) == 0);
    CHECK(l.frames_ok == 5u && l.alarms == 7u && l.input_stall == 1);

    /* a 32-bit wrap with the same pid is the exact modular difference */
    tl_health_init(&h);
    l = line(0xFFFFFFF0u, 0, 0);
    l.pid = 5;
    (void)tl_health_update(&h, &l);
    l.frames_ok = 0x00000010u; /* +32 across the wrap */
    (void)tl_health_update(&h, &l);
    {
        tl_hsum_t s;

        tl_health_sum(&h, 1, &s);
        CHECK(s.frames == 32u);
    }

    /* 0 good + 1 bad frame in a sample: an error, not a silence */
    tl_health_init(&h);
    clean(&h, &f, 9, 52);
    l = line(f, 1, 0);
    (void)tl_health_update(&h, &l);
    {
        tl_hsum_t s;

        tl_health_sum(&h, 1, &s);
        CHECK(s.empty == 0u && s.bad == 1u);
    }
}

/* Code-review fixes: error and gap in two samples count once; hysteresis; pid change = new baseline; no data = CRITICAL. */
static void test_review_fixes_2(void)
{
    tl_health_t h;
    tl_line_t l;
    uint32_t f = 0;
    tl_hsum_t s;

    /* a corrupted frame's error in one sample, its gap in the next: bad = 1, not 2 */
    tl_health_init(&h);
    clean(&h, &f, 9, 100);
    l = line(f + 99, 1, 0);
    (void)tl_health_update(&h, &l);
    l = line(f + 199, 1, 1);
    (void)tl_health_update(&h, &l);
    tl_health_sum(&h, 2, &s);
    CHECK(s.bad == 1u);

    /* hysteresis: DEGRADED at 70 stays DEGRADED at 80 and 84, goes OK at 85 */
    tl_health_init(&h);
    l = line(0, 0, 0);
    (void)tl_health_update(&h, &l);
    l = line(985, 15, 0); /* 15 permille -> 70 */
    (void)tl_health_update(&h, &l);
    CHECK(h.level == TL_LEVEL_DEGRADED);
    tl_health_init(&h);
    {
        /* build 80 from DEGRADED: one window with 10 permille after a DEGRADED sample */
        uint32_t fr = 0, er = 0;

        l = line(0, 0, 0);
        (void)tl_health_update(&h, &l);
        fr += 970;
        er += 30; /* 30 permille -> 40 -> CRITICAL */
        l = line(fr, er, 0);
        (void)tl_health_update(&h, &l);
        CHECK(h.level == TL_LEVEL_CRITICAL);
        /* 30 bad in (window) 1000 + 6 * 1000 clean... add clean samples until the score climbs */
        for (int i = 0; i < 2; i++) {
            fr += 1000;
            l = line(fr, er, 0);
            (void)tl_health_update(&h, &l);
        }
        CHECK(h.score == 80); /* 30 / 3000 = 10 permille -> 80 */
        CHECK(h.level == TL_LEVEL_DEGRADED); /* up from CRITICAL to DEGRADED (>= 55), not yet OK (< 85) */
        fr += 3000;
        l = line(fr, er, 0); /* 30 / 6000 = 5 permille -> 90 */
        (void)tl_health_update(&h, &l);
        CHECK(h.score == 90 && h.level == TL_LEVEL_OK);
    }
    /* CRITICAL stays CRITICAL at 50..54 */
    tl_health_init(&h);
    l = line(0, 0, 0);
    (void)tl_health_update(&h, &l);
    l = line(100, 0, 0);
    l.input_stall = 1;
    (void)tl_health_update(&h, &l);
    CHECK(h.level == TL_LEVEL_CRITICAL);
    l = line(100 + 974, 26, 0);
    (void)tl_health_update(&h, &l);
    l = line(100 + 974 + 975, 26 + 25, 0); /* window 51 bad / 2100 = 24 permille -> 52 */
    (void)tl_health_update(&h, &l);
    CHECK(h.score == 52 && h.level == TL_LEVEL_CRITICAL); /* 52 < 50 + 5: stays CRITICAL */

    /* pid change: new baseline, no sample added, no huge delta */
    tl_health_init(&h);
    f = 0;
    clean(&h, &f, 5, 52);
    CHECK(h.count == 4u);
    l = line(10, 3, 3);
    l.pid = 99;
    (void)tl_health_update(&h, &l);
    CHECK(h.count == 4u && h.baselines == 1u && h.score == 100);
    l.frames_ok += 52;
    (void)tl_health_update(&h, &l);
    CHECK(h.count == 5u && h.score == 100);

    /* no data: two misses change nothing, the third is CRITICAL; the next good line is a baseline */
    CHECK(tl_health_no_data(&h, 1) == 0 && h.level == TL_LEVEL_OK);
    CHECK(tl_health_no_data(&h, 2) == 0);
    CHECK(tl_health_no_data(&h, 3) == 1 && h.level == TL_LEVEL_CRITICAL && h.score == 0 && h.count == 0u);
    l.frames_ok += 52;
    (void)tl_health_update(&h, &l);
    CHECK(h.count == 0u && h.score == 100 && h.level == TL_LEVEL_OK);
}

/* tests/data/degrade.bin (scripts/make-degrade-capture.py) decodes to the counts the VM health case expects. */
static void test_degrade_capture(void)
{
    FILE *fp = fopen("tests/data/degrade.bin", "rb");
    tl_monitor_t m;
    int c;

    CHECK(fp != NULL);
    tl_monitor_init(&m);
    tl_monitor_open(&m);
    while ((c = fgetc(fp)) != EOF) {
        (void)tl_monitor_feed(&m, (uint8_t)c);
    }
    fclose(fp);
    CHECK(m.dec.stats.frames_ok == 5970u);
    CHECK(m.dec.stats.err_crc == 30u);
    CHECK(m.dec.stats.seq_lost == 30u);
    CHECK(m.sync_discarded == 1u);
}

/* Review 2026-12-09 finding 1: the policy proposes a reboot only for a silent NODE, not for a hung reader. */
static void test_node_silent(void)
{
    tl_line_t l;

    CHECK(tl_line_parse("frames_ok=1 alarms=0 input_err=0 input_stall=1", &l) == 0);
    CHECK(tl_line_node_silent(&l, 1) == 1);   /* stalled, reader alive */
    CHECK(tl_line_node_silent(&l, 0) == 0);   /* stalled, reader NOT alive: a hung tl_rx, no reboot */
    CHECK(tl_line_node_silent(&l, -1) == 1);  /* a line without input_alive= (field default) counts as alive */
    CHECK(tl_line_parse("frames_ok=1 alarms=0 input_err=5 input_stall=1", &l) == 0);
    CHECK(tl_line_node_silent(&l, 1) == 0);   /* an input outage is not a silent node */
    CHECK(tl_line_parse("frames_ok=1 alarms=0 input_err=0 input_stall=0", &l) == 0);
    CHECK(tl_line_node_silent(&l, 1) == 0);   /* talking */
}

int main(void)
{
    test_parse();
    test_node_silent();
    test_clean_is_ok();
    test_error_rate_levels();
    test_gaps_and_stall();
    test_restarts_overruns_backwards();
    test_fuzz();
    test_review_fixes();
    test_review_fixes_2();
    test_degrade_capture();
    puts("test_tl_health: ok");
    return 0;
}
