/* tl_facts - see tl_facts.h. Portable C11. */
#include "tl_facts.h"

#include <stdio.h>
#include <string.h>

const char *const tl_fact_names[TL_F_COUNT] = {
    "frames_ok",      "err_crc",       "err_cobs",     "err_short",        "err_oversize",   "err_version",
    "err_length",     "seq_lost",      "seq_unexpected", "alarms",         "sender_restarts", "overruns",
    "restarts_resumed", "sync_discarded", "input_err",  "input_stall",      "eof",
};

int tl_fact_lookup(const char *name, size_t n)
{
    for (int i = 0; i < TL_F_COUNT; i++) {
        if (strlen(tl_fact_names[i]) == n && memcmp(tl_fact_names[i], name, n) == 0) {
            return i;
        }
    }
    return -1;
}

int tl_fact_is_state(tl_fact_id id)
{
    return id == TL_F_INPUT_ERR || id == TL_F_INPUT_STALL || id == TL_F_EOF;
}

/* Parse an optionally signed decimal of at most 18 digits from [p, e). Returns 0 on success. */
static int parse_ll(const char *p, const char *e, long long *out)
{
    int neg = 0;
    long long v = 0;
    int digits = 0;
    if (p < e && (*p == '-' || *p == '+')) {
        neg = (*p == '-');
        p++;
    }
    for (; p < e; p++) {
        if (*p < '0' || *p > '9' || digits >= 18) {
            return -1;
        }
        v = v * 10 + (*p - '0');
        digits++;
    }
    if (digits == 0) {
        return -1;
    }
    *out = neg ? -v : v;
    return 0;
}

int tl_facts_parse(const char *line, tl_facts_snap_t *out)
{
    int found = 0;
    memset(out, 0, sizeof *out);
    if (line == NULL) {
        return 0;
    }
    const char *p = line;
    while (*p != '\0') {
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        const char *tok = p;
        while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') {
            p++;
        }
        const char *eq = memchr(tok, '=', (size_t)(p - tok));
        if (eq == NULL) {
            continue;
        }
        int id = tl_fact_lookup(tok, (size_t)(eq - tok));
        long long v;
        if (eq - tok == 3 && memcmp(tok, "pid", 3) == 0 && parse_ll(eq + 1, p, &v) == 0) {
            out->pid = v;
            out->pid_present = 1;
            continue;
        }
        if (id < 0 || parse_ll(eq + 1, p, &v) != 0) {
            continue;
        }
        if (!out->present[id]) {
            found++;
        }
        out->v[id] = v;
        out->present[id] = 1;
    }
    return found;
}

/* A new tl_gw instance (pid changed) that did not resume from a checkpoint (restarts_resumed did not grow) counted
 * from 0, so end - start can look valid and still be wrong. A counter that went down is caught per field. */
static int restarted_from_zero(const tl_facts_t *f)
{
    if (!f->start.pid_present || !f->end.pid_present || f->start.pid == f->end.pid) {
        return 0;
    }
    const int r = TL_F_RESTARTS_RESUMED;
    return !(f->start.present[r] && f->end.present[r] && f->end.v[r] > f->start.v[r]);
}

int tl_fact_get(const tl_facts_t *f, tl_fact_id id, tl_scope scope, long long *out)
{
    if ((int)id < 0 || id >= TL_F_COUNT || !f->end.present[id]) {
        return -1;
    }
    if (scope == TL_SCOPE_TOTAL || tl_fact_is_state(id)) {
        *out = f->end.v[id];
        return 0;
    }
    if (scope != TL_SCOPE_WINDOW || !f->have_start || !f->start.present[id]) {
        return -1;
    }
    if (f->end.v[id] < f->start.v[id] || restarted_from_zero(f)) {
        return -1; /* a tl_gw restart without a checkpoint: the delta is unknown */
    }
    *out = f->end.v[id] - f->start.v[id];
    return 0;
}

long long tl_fact_event(const tl_facts_t *f, tl_fact_id id)
{
    long long v;
    if (f->have_start && tl_fact_get(f, id, TL_SCOPE_WINDOW, &v) == 0) {
        return v;
    }
    return tl_fact_get(f, id, TL_SCOPE_TOTAL, &v) == 0 ? v : 0;
}

static long long win_or_zero(const tl_facts_t *f, tl_fact_id id)
{
    return tl_fact_event(f, id);
}

tl_health tl_facts_health(const tl_facts_t *f)
{
    if (win_or_zero(f, TL_F_INPUT_ERR) != 0 || win_or_zero(f, TL_F_INPUT_STALL) != 0 ||
        win_or_zero(f, TL_F_SEQ_LOST) > 0 || win_or_zero(f, TL_F_OVERRUNS) > 0) {
        return TL_HEALTH_CRITICAL;
    }
    static const tl_fact_id deg[] = {TL_F_ERR_CRC,     TL_F_ERR_COBS,       TL_F_ERR_SHORT, TL_F_ERR_OVERSIZE,
                                     TL_F_ERR_VERSION, TL_F_ERR_LENGTH,     TL_F_SEQ_UNEXPECTED,
                                     TL_F_ALARMS,      TL_F_SENDER_RESTARTS};
    for (size_t i = 0; i < sizeof deg / sizeof deg[0]; i++) {
        if (win_or_zero(f, deg[i]) > 0) {
            return TL_HEALTH_DEGRADED;
        }
    }
    return TL_HEALTH_OK;
}

static const char *const health_names[] = {"ok", "degraded", "critical"};

const char *tl_health_name(tl_health h)
{
    return ((int)h >= 0 && h <= TL_HEALTH_CRITICAL) ? health_names[h] : "?";
}

int tl_health_lookup(const char *s, size_t n)
{
    for (int i = 0; i < 3; i++) {
        if (strlen(health_names[i]) == n && memcmp(health_names[i], s, n) == 0) {
            return i;
        }
    }
    return -1;
}

size_t tl_facts_sheet(const tl_facts_t *f, char *out, size_t cap)
{
    size_t len = 0;
    if (cap == 0) {
        return 0;
    }
    out[0] = '\0';
    for (int i = 0; i < TL_F_COUNT; i++) {
        long long t, w;
        char line[96];
        int n;
        if (tl_fact_get(f, (tl_fact_id)i, TL_SCOPE_TOTAL, &t) != 0) {
            continue;
        }
        if (tl_fact_is_state((tl_fact_id)i)) {
            n = snprintf(line, sizeof line, "%s now=%lld\n", tl_fact_names[i], t);
        } else if (tl_fact_get(f, (tl_fact_id)i, TL_SCOPE_WINDOW, &w) == 0) {
            n = snprintf(line, sizeof line, "%s total=%lld window=%lld\n", tl_fact_names[i], t, w);
        } else {
            n = snprintf(line, sizeof line, "%s total=%lld\n", tl_fact_names[i], t);
        }
        if (n < 0 || (size_t)n >= sizeof line || len + (size_t)n >= cap) {
            break;
        }
        memcpy(out + len, line, (size_t)n + 1);
        len += (size_t)n;
    }
    return len;
}
