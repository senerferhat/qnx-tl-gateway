/* tl_health.c - see tl_health.h. */
#include "tl_health.h"

#include <string.h>

static int is_space(char c)
{
    return c == ' ' || c == '\n' || c == '\r' || c == '\t';
}

static int is_digit(char c)
{
    return c >= '0' && c <= '9';
}

/* Parse an unsigned decimal at s (no sign). Returns the number of digits read (0 = none); saturates at UINT64_MAX. */
static size_t parse_u64(const char *s, uint64_t *out)
{
    uint64_t v = 0;
    size_t i = 0;

    while (is_digit(s[i])) {
        uint64_t d = (uint64_t)(s[i] - '0');

        if (v > (UINT64_MAX - d) / 10u) {
            v = UINT64_MAX;
        } else {
            v = v * 10u + d;
        }
        i++;
    }
    *out = v;
    return i;
}

/* Parse an optionally negative decimal. Returns digits read (0 = none). */
static size_t parse_long(const char *s, long *out)
{
    uint64_t v;
    size_t n;
    int neg = (s[0] == '-');

    n = parse_u64(s + (neg ? 1 : 0), &v);
    if (n == 0) {
        return 0;
    }
    if (v > (uint64_t)0x7FFFFFFFu) {
        v = 0x7FFFFFFFu;
    }
    *out = neg ? -(long)v : (long)v;
    return n + (neg ? 1u : 0u);
}

static uint32_t sat32(uint64_t v)
{
    return (v > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (uint32_t)v;
}

static int key_is(const char *k, size_t klen, const char *name)
{
    size_t n = strlen(name);

    return klen == n && memcmp(k, name, n) == 0;
}

int tl_line_node_silent(const tl_line_t *l, long input_alive)
{
    return l->input_stall != 0 && l->input_err == 0 && input_alive != 0;
}

int tl_line_parse(const char *s, tl_line_t *out)
{
    int have_frames = 0;
    int have_alarms = 0;
    int have_stall = 0;
    size_t i = 0;

    memset(out, 0, sizeof *out);
    while (s[i] != '\0') {
        size_t k0;
        size_t klen;
        const char *v;

        while (is_space(s[i])) {
            i++;
        }
        if (s[i] == '\0') {
            break;
        }
        k0 = i;
        while (s[i] != '\0' && s[i] != '=' && !is_space(s[i])) {
            i++;
        }
        klen = i - k0;
        if (s[i] != '=') {
            continue; /* a token without '=': skip it */
        }
        i++;
        v = s + i;
        {
            uint64_t u = 0;
            long l = 0;
            const char *k = s + k0;

            if (klen > 4 && memcmp(k, "err_", 4) == 0) {
                if (parse_u64(v, &u) > 0) {
                    uint64_t t = (uint64_t)out->err_total + u;
                    out->err_total = sat32(t);
                }
            } else if (key_is(k, klen, "frames_ok")) {
                if (parse_u64(v, &u) > 0) {
                    out->frames_ok = sat32(u);
                    have_frames = 1;
                }
            } else if (key_is(k, klen, "alarms")) {
                if (parse_u64(v, &u) > 0) {
                    out->alarms = sat32(u);
                    have_alarms = 1;
                }
            } else if (key_is(k, klen, "seq_lost")) {
                if (parse_u64(v, &u) > 0) {
                    out->seq_lost = sat32(u);
                }
            } else if (key_is(k, klen, "seq_unexpected")) {
                if (parse_u64(v, &u) > 0) {
                    out->seq_unexpected = sat32(u);
                }
            } else if (key_is(k, klen, "sender_restarts")) {
                if (parse_u64(v, &u) > 0) {
                    out->sender_restarts = sat32(u);
                }
            } else if (key_is(k, klen, "overruns")) {
                if (parse_u64(v, &u) > 0) {
                    out->overruns = u;
                }
            } else if (key_is(k, klen, "pid")) {
                if (parse_long(v, &l) > 0) {
                    out->pid = l;
                }
            } else if (key_is(k, klen, "input_err")) {
                if (parse_long(v, &l) > 0) {
                    out->input_err = (l != 0) ? 1 : 0;
                }
            } else if (key_is(k, klen, "eof")) {
                if (parse_u64(v, &u) > 0) {
                    out->eof = (u != 0) ? 1 : 0;
                }
            } else if (key_is(k, klen, "input_stall")) {
                if (parse_u64(v, &u) > 0) {
                    out->input_stall = (u != 0) ? 1 : 0;
                    have_stall = 1; /* the last field of the line: a line cut short is not usable */
                }
            }
        }
        while (s[i] != '\0' && !is_space(s[i])) {
            i++;
        }
    }
    return (have_frames && have_alarms && have_stall) ? 0 : -1;
}

void tl_health_init(tl_health_t *h)
{
    memset(h, 0, sizeof *h);
    h->score = -1;
    h->level = TL_LEVEL_UNKNOWN;
}

/* Delta of a counter of the same gateway process: a value below the previous one is a 32-bit wrap, and the modular
 * difference is exact. (A change of gateway process starts a new baseline instead, see tl_health_update.) */
static uint32_t delta32(uint32_t now, uint32_t prev)
{
    return (uint32_t)(now - prev);
}

static uint32_t delta64(uint64_t now, uint64_t prev)
{
    return sat32(now - prev);
}

const tl_hsample_t *tl_health_at(const tl_health_t *h, unsigned i)
{
    if (i >= h->count) {
        return NULL;
    }
    return &h->win[(h->head + i) % TL_HEALTH_WINDOW];
}

static uint32_t add_sat(uint32_t a, uint32_t b)
{
    uint64_t t = (uint64_t)a + b;

    return sat32(t);
}

void tl_health_sum(const tl_health_t *h, unsigned last, tl_hsum_t *out)
{
    unsigned first = (last >= h->count) ? 0u : h->count - last;
    uint32_t err = 0;
    uint32_t unexp = 0;

    memset(out, 0, sizeof *out);
    for (unsigned i = first; i < h->count; i++) {
        const tl_hsample_t *s = &h->win[(h->head + i) % TL_HEALTH_WINDOW];

        out->frames = add_sat(out->frames, s->frames);
        err = add_sat(err, s->err);
        unexp = add_sat(unexp, s->unexpected);
        out->lost = add_sat(out->lost, s->lost);
        out->restarts = add_sat(out->restarts, s->restarts);
        out->overruns = add_sat(out->overruns, s->overruns);
        out->empty += s->empty;
        out->n++;
    }
    /* A corrupted frame shows as one decode error and one sequence gap (the next good frame's seq jumps over it), a frame
     * lost whole only as a gap. The error and its gap can fall into two different samples, so max() is taken over the
     * summed range, which counts each missing frame once. */
    out->bad = add_sat((err > out->lost) ? err : out->lost, unexp);
}

static int compute_score(const tl_health_t *h)
{
    tl_hsum_t s;
    uint64_t total;
    uint64_t permille = 0;
    uint64_t pen = 0;
    uint64_t e;

    if (h->input_bad) {
        return 0;
    }
    tl_health_sum(h, TL_HEALTH_WINDOW, &s);
    total = (uint64_t)s.frames + s.bad;
    if (total > 0) {
        permille = (1000u * (uint64_t)s.bad) / total;
    }
    e = TL_HEALTH_ERR_PEN_PER_PERMILLE * permille;
    pen += (e > TL_HEALTH_ERR_PEN_MAX) ? TL_HEALTH_ERR_PEN_MAX : e;
    pen += (uint64_t)TL_HEALTH_GAP_PEN * s.empty;
    pen += (uint64_t)TL_HEALTH_RESTART_PEN * ((s.restarts > 2u) ? 2u : s.restarts);
    if (s.overruns > 0u) {
        pen += TL_HEALTH_OVERRUN_PEN;
    }
    return (pen >= 100u) ? 0 : (int)(100u - pen);
}

/* Level from the score. Going down is immediate; going up needs TL_HEALTH_HYSTERESIS points above the threshold, so a score
 * that wobbles around a threshold does not flap between two levels. */
static tl_level_t level_of(int score, tl_level_t old)
{
    int up_ok = TL_HEALTH_OK_MIN + ((old == TL_LEVEL_DEGRADED || old == TL_LEVEL_CRITICAL) ? TL_HEALTH_HYSTERESIS : 0);
    int up_deg = TL_HEALTH_DEGRADED_MIN + ((old == TL_LEVEL_CRITICAL) ? TL_HEALTH_HYSTERESIS : 0);

    if (score >= up_ok) {
        return TL_LEVEL_OK;
    }
    if (old == TL_LEVEL_OK && score >= TL_HEALTH_OK_MIN) {
        return TL_LEVEL_OK;
    }
    if (score >= up_deg) {
        return TL_LEVEL_DEGRADED;
    }
    return TL_LEVEL_CRITICAL;
}

static int set_level(tl_health_t *h, tl_level_t level)
{
    if (level != h->level) {
        h->level = level;
        h->level_changes++;
        return 1;
    }
    return 0;
}

int tl_health_update(tl_health_t *h, const tl_line_t *line)
{
    h->input_bad = (line->input_err != 0 || line->input_stall != 0);
    /* Same gateway process: add a sample. A different process (pid changed) is a new baseline: a restart from 0 and a
     * resume from a slightly older ring checkpoint cannot be told apart from the line, so no delta is guessed across it. */
    if (h->have_prev && line->pid == h->prev.pid) {
        tl_hsample_t s;
        const tl_line_t *p = &h->prev;
        unsigned slot;

        memset(&s, 0, sizeof s);
        s.frames = delta32(line->frames_ok, p->frames_ok);
        s.err = delta32(line->err_total, p->err_total);
        s.lost = delta32(line->seq_lost, p->seq_lost);
        s.unexpected = delta32(line->seq_unexpected, p->seq_unexpected);
        s.restarts = delta32(line->sender_restarts, p->sender_restarts);
        s.overruns = delta64(line->overruns, p->overruns);
        /* empty: nothing at all arrived (no good and no bad frame) and the input has not ended */
        s.empty = (s.frames == 0u && s.err == 0u && s.unexpected == 0u && line->eof == 0) ? 1u : 0u;
        if (h->count < TL_HEALTH_WINDOW) {
            slot = (h->head + h->count) % TL_HEALTH_WINDOW;
            h->count++;
        } else {
            slot = h->head;
            h->head = (h->head + 1u) % TL_HEALTH_WINDOW;
        }
        h->win[slot] = s;
    } else if (h->have_prev) {
        h->baselines++;
    }
    h->prev = *line;
    h->have_prev = 1;
    h->samples++;
    h->no_data = 0;
    h->score = compute_score(h);
    return set_level(h, level_of(h->score, h->level));
}

int tl_health_no_data(tl_health_t *h, unsigned misses)
{
    h->no_data = misses;
    if (misses < TL_HEALTH_NO_DATA_MISSES) {
        return 0;
    }
    /* The gateway itself cannot be read: nothing is known about the link, which is a failure for the operator. The next
     * good line is a new baseline. */
    h->have_prev = 0;
    h->count = 0;
    h->head = 0;
    h->input_bad = 1;
    h->score = 0;
    return set_level(h, TL_LEVEL_CRITICAL);
}

const char *tl_level_name(tl_level_t level)
{
    switch (level) {
    case TL_LEVEL_OK:
        return "OK";
    case TL_LEVEL_DEGRADED:
        return "DEGRADED";
    case TL_LEVEL_CRITICAL:
        return "CRITICAL";
    default:
        return "UNKNOWN";
    }
}
