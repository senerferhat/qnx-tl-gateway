/*
 * tl_model_dump - host tool (not built for QNX): replays a tick file (scripts/model/gen_dataset.py) through the same lib code
 * the gateway and tl_policy run (lib/tl_monitor: decoder, alarms, input stall; lib/tl_health: score; lib/tl_model: features
 * and probability) and prints one CSV row per tick. scripts/model/train.py reads it for training and evaluation, so the
 * numbers it grades are the C implementation's, not a Python re-implementation.
 *
 * Time is simulated: tick k ends at (k + 1) * 500 ms; a tick with bytes is a byte arrival at that time, a silent tick is a
 * stall check (lib/tl_monitor.h tl_stall_*, default threshold 2000 ms), as tl_gw does on a quiet input.
 *
 * Build (WSL): gcc -std=c11 -O2 -Ilib -o /tmp/tl_model_dump tools/tl_model_dump.c lib/(every .c file)
 * Usage: tl_model_dump <tick file>  > out.csv
 * Columns: scen,family,split,tick,frames_ok,bad_total,lost_total,alarms,stall,empty,level,score,eligible,f0..f8,p
 * (empty: no frame arrived in this tick)
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tl_health.h"
#include "tl_model.h"
#include "tl_monitor.h"

#define TICK_MS 500u

static int rd(FILE *f, void *p, size_t n)
{
    return fread(p, 1, n, f) == n ? 0 : -1;
}

static uint32_t be32(const uint8_t *b)
{
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
}

typedef struct {
    tl_monitor_t mon;
    tl_stall_t stall;
    tl_health_t health;
    unsigned tick;
    int id, family, split;
    int active;
} sim_t;

static void line_from_monitor(const tl_monitor_t *m, tl_line_t *l)
{
    const tl_stats_t *s = &m->dec.stats;

    memset(l, 0, sizeof *l);
    l->frames_ok = s->frames_ok;
    l->err_total = s->err_crc + s->err_cobs + s->err_short + s->err_oversize + s->err_version + s->err_length;
    l->seq_lost = s->seq_lost;
    l->seq_unexpected = s->seq_unexpected;
    l->alarms = m->alarms;
    l->sender_restarts = s->sender_restarts;
    l->input_err = m->input_err;
    l->input_stall = m->input_stall;
}

static void sim_tick(sim_t *s, const uint8_t *b, uint32_t n)
{
    uint64_t now = (uint64_t)(s->tick + 1u) * TICK_MS;
    tl_line_t l;
    float f[TL_MODEL_NFEAT];
    float p = -1.0f;
    int elig;
    int empty;

    if (n > 0) {
        if (tl_stall_byte(&s->stall, now) == TL_STALL_END) {
            (void)tl_monitor_stall(&s->mon, TL_STALL_END);
        }
        for (uint32_t i = 0; i < n; i++) {
            (void)tl_monitor_feed(&s->mon, b[i]);
        }
    } else {
        (void)tl_monitor_stall(&s->mon, tl_stall_check(&s->stall, now));
        (void)tl_monitor_flush(&s->mon);
    }
    line_from_monitor(&s->mon, &l);
    (void)tl_health_update(&s->health, &l);
    tl_model_features(&s->health, f);
    elig = tl_model_eligible(&s->health);
    if (elig) {
        p = tl_model_prob(f);
    }
    {
        const tl_hsample_t *nw = tl_health_at(&s->health, s->health.count - 1u);

        empty = (s->health.count > 0u && nw != NULL) ? nw->empty : 0;
    }
    printf("%d,%d,%d,%u,%lu,%lu,%lu,%lu,%d,%d,%d,%d,%d", s->id, s->family, s->split, s->tick, (unsigned long)l.frames_ok,
           (unsigned long)(l.err_total + l.seq_unexpected), (unsigned long)l.seq_lost, (unsigned long)l.alarms,
           l.input_stall, empty, (int)s->health.level, s->health.score, elig);
    for (unsigned i = 0; i < TL_MODEL_NFEAT; i++) {
        printf(",%.5f", (double)f[i]);
    }
    printf(",%.5f\n", (double)p);
    s->tick++;
}

int main(int argc, char **argv)
{
    FILE *f;
    char magic[6];
    static sim_t sim;
    static uint8_t buf[1u << 20];

    if (argc != 2) {
        fprintf(stderr, "usage: %s <tick file>\n", argv[0]);
        return 2;
    }
    f = fopen(argv[1], "rb");
    if (f == NULL || rd(f, magic, 6) != 0 || memcmp(magic, "TLTK1\n", 6) != 0) {
        fprintf(stderr, "tl_model_dump: not a tick file: %s\n", argv[1]);
        return 1;
    }
    printf("scen,family,split,tick,frames_ok,bad_total,lost_total,alarms,stall,empty,level,score,eligible");
    for (unsigned i = 0; i < TL_MODEL_NFEAT; i++) {
        printf(",f%u", i);
    }
    printf(",p\n");
    for (;;) {
        uint8_t k;
        uint8_t h[4];

        if (rd(f, &k, 1) != 0) {
            fprintf(stderr, "tl_model_dump: truncated file\n");
            return 1;
        }
        if (k == 'E') {
            break;
        }
        if (k == 'S') {
            if (rd(f, h, 4) != 0) {
                return 1;
            }
            memset(&sim, 0, sizeof sim);
            sim.id = (h[0] << 8) | h[1];
            sim.family = h[2];
            sim.split = h[3];
            tl_monitor_init(&sim.mon);
            tl_monitor_open(&sim.mon);
            tl_stall_init(&sim.stall, TL_STALL_DEFAULT_MS, 0);
            tl_health_init(&sim.health);
            sim.active = 1;
        } else if (k == 'T') {
            uint32_t n;

            if (rd(f, h, 4) != 0) {
                return 1;
            }
            n = be32(h);
            if (n > sizeof buf || (n > 0 && rd(f, buf, n) != 0) || !sim.active) {
                fprintf(stderr, "tl_model_dump: bad tick record\n");
                return 1;
            }
            sim_tick(&sim, buf, n);
        } else {
            fprintf(stderr, "tl_model_dump: bad record kind %u\n", k);
            return 1;
        }
    }
    fclose(f);
    return 0;
}
