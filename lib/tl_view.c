/* tl_view.c - text dashboard of the gateway (see tl_view.h). Portable C11, no QNX headers, no heap. */
#include "tl_view.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tl_cmd.h"
#include "tl_monitor.h"

int tl_kv_get(const char *line, const char *key, char *out, size_t cap)
{
    size_t klen = strlen(key);
    const char *p = line;

    if (cap == 0u) {
        return 0;
    }
    out[0] = '\0';
    while (p != NULL && *p != '\0' && klen > 0u) {
        const char *at = strstr(p, key);

        if (at == NULL) {
            break;
        }
        if ((at == line || at[-1] == ' ') && at[klen] == '=') {
            const char *v = at + klen + 1;
            size_t n = strcspn(v, " \r\n");

            if (n >= cap) {
                n = cap - 1u;
            }
            memcpy(out, v, n);
            out[n] = '\0';
            return 1;
        }
        p = at + 1;
    }
    if (cap >= 2u) {
        out[0] = '-';
        out[1] = '\0';
    }
    return 0;
}

typedef struct {
    char *buf;
    size_t cap;
    size_t len;
    int ansi;
} out_t;

static void put(out_t *o, const char *fmt, ...)
{
    va_list ap;
    int n;

    if (o->len + 1u >= o->cap) {
        return;
    }
    va_start(ap, fmt);
    n = vsnprintf(o->buf + o->len, o->cap - o->len, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    o->len += (size_t)n;
    if (o->len >= o->cap) {
        o->len = o->cap - 1u; /* cut: vsnprintf terminated it */
    }
}

/* Colour levels of a state word. With ansi off both helpers print the bare text, so the ANSI text without its SGR
 * sequences is the plain text. */
enum { C_GOOD, C_WARN, C_BAD, C_DIM };

static void word(out_t *o, int level, const char *text)
{
    static const char *const sgr[] = {"\033[1;32m", "\033[1;33m", "\033[1;31m", "\033[2m"};

    if (o->ansi) {
        put(o, "%s%s\033[0m", sgr[level], text);
    } else {
        put(o, "%s", text);
    }
}

/* Section label, padded to the 8-column gutter every row starts with. */
static void label(out_t *o, const char *name)
{
    if (o->ansi) {
        put(o, "\033[1;36m%-8s\033[0m", name);
    } else {
        put(o, "%-8s", name);
    }
}

/* Every byte outside printable ASCII becomes '?' (keep_space: a space stays). The values come from files other
 * processes wrote; none of their bytes may steer the operator's terminal. */
static void clean(char *s, int keep_space)
{
    for (; *s != '\0'; s++) {
        unsigned char c = (unsigned char)*s;

        if (c > 0x7eu || c < 0x20u || (c == 0x20u && !keep_space)) {
            *s = '?';
        }
    }
}

static const char *or_empty(const char *s)
{
    return (s != NULL) ? s : "";
}

/* value of key as text ("-" if missing), cleaned */
#define V(line, key, var)                                          \
    char var[48];                                                  \
    (void)tl_kv_get(or_empty(line), (key), var, sizeof var);       \
    clean(var, 0)

/* 1 if s is 1..9 decimal digits */
static int is_count(const char *s)
{
    size_t n = strlen(s);

    return n >= 1u && n <= 9u && strspn(s, "0123456789") == n;
}

/* Numeric value of key in line; 0 if missing or not a number. */
static long field_num(const char *line, const char *key)
{
    char v[32];

    if (line == NULL || !tl_kv_get(line, key, v, sizeof v)) {
        return 0;
    }
    return strtol(v, NULL, 10);
}

typedef struct {
    const char *p;
    size_t n;
} span_t;

static const char *span_find(const char *p, size_t n, const char *needle)
{
    size_t m = strlen(needle);

    for (size_t i = 0; m > 0u && i + m <= n; i++) {
        if (memcmp(p + i, needle, m) == 0) {
            return p + i;
        }
    }
    return NULL;
}

/* The last `max` complete lines (ended by a newline) of text that hold needle (at their start if at_start), oldest
 * first. A last line without its newline may still be being written and is ignored. Returns how many. */
static size_t last_lines(const char *text, const char *needle, int at_start, span_t *out, size_t max)
{
    size_t cnt = 0;
    size_t m = strlen(needle);
    const char *p = text;

    while (p != NULL && *p != '\0' && max > 0u) {
        const char *e = strchr(p, '\n');
        size_t n;
        int hit;

        if (e == NULL) {
            break;
        }
        n = (size_t)(e - p);
        hit = at_start ? (n >= m && memcmp(p, needle, m) == 0) : (span_find(p, n, needle) != NULL);
        if (hit) {
            if (cnt == max) {
                memmove(out, out + 1, (max - 1u) * sizeof out[0]);
                cnt--;
            }
            out[cnt].p = p;
            out[cnt].n = n;
            cnt++;
        }
        p = e + 1;
    }
    return cnt;
}

/* A line as a string of its own (its first cap-1 bytes). */
static void span_copy(const span_t *s, char *buf, size_t cap)
{
    size_t n = (s->n < cap) ? s->n : cap - 1u;

    memcpy(buf, s->p, n);
    buf[n] = '\0';
}

/* Sum of numeric fields; -1 if none of them is present. */
static long sum_fields(const char *line, const char *const *keys, size_t n)
{
    long sum = 0;
    int any = 0;

    for (size_t i = 0; i < n; i++) {
        char v[32];

        if (line != NULL && tl_kv_get(line, keys[i], v, sizeof v)) {
            sum += strtol(v, NULL, 10);
            any = 1;
        }
    }
    return any ? sum : -1;
}

/* Names of the set battery alarm bits (lib/tl_monitor.h TL_BAT_*), "none" if none, "-" if hex is not a hex number. */
static void battery_alarm_names(const char *hex, char *buf, size_t cap)
{
    static const struct {
        unsigned long bit;
        const char *name;
    } k_bits[] = {{TL_BAT_SILENT, "silent"}, {TL_BAT_OVER_V, "over_v"},  {TL_BAT_UNDER_V, "under_v"},
                  {TL_BAT_OVER_T, "over_t"}, {TL_BAT_UNDER_T, "under_t"}, {TL_BAT_OVER_I, "over_i"}};
    char *end;
    unsigned long bits;
    size_t at = 0;

    errno = 0;
    bits = strtoul(hex, &end, 16);
    if (errno != 0 || end == hex || *end != '\0' || hex[0] == '-' || bits > 0xFFFFul) {
        (void)snprintf(buf, cap, "-");
        return;
    }
    buf[0] = '\0';
    for (size_t i = 0; i < sizeof k_bits / sizeof k_bits[0]; i++) {
        if ((bits & k_bits[i].bit) != 0u) {
            int m = snprintf(buf + at, cap - at, "%s%s", (at > 0u) ? "," : "", k_bits[i].name);

            if (m < 0 || (size_t)m >= cap - at) {
                return;
            }
            at += (size_t)m;
            bits &= ~k_bits[i].bit;
        }
    }
    if (bits != 0u) {
        (void)snprintf(buf + at, cap - at, "%sother", (at > 0u) ? "," : "");
    } else if (at == 0u) {
        (void)snprintf(buf, cap, "none");
    }
}

static const char *const k_errs[] = {"err_crc", "err_cobs", "err_short", "err_oversize", "err_version", "err_length"};
#define N_ERRS (sizeof k_errs / sizeof k_errs[0])

/* What an alarm line of tl_watch shows that the alarm before it did not: tl_watch's own "board restarted (cause: ...)"
 * text, then every counter that grew. prev is the alarm line before it; with prev NULL the comparison is against zero,
 * and only when the line says alarms=1 (the gateway's first alarm, so nothing was counted before it); otherwise the
 * baseline is not known: no counter is judged, and a state (node silent, input error) is named when the line shows it on. */
static void alarm_reason(const char *cur, const char *prev, char *buf, size_t cap)
{
    static const struct {
        const char *key;
        const char *text;
        int flag; /* 1: a state (0 -> not 0), 0: a counter (grew) */
    } k_why[] = {{"input_stall", "node silent", 1},        {"input_err", "input error", 1},
                 {"seq_lost", "frames lost", 0},           {"node_unresponsive", "node unresponsive", 0},
                 {"bat_alarm_edges", "battery alarm bit", 0}, {"overruns", "ring overrun", 0}};
    static const char k_restart[] = " board restarted (cause: ";
    const char *r = strstr(cur, k_restart);
    int base_known = (prev != NULL) || field_num(cur, "alarms") == 1;
    size_t at = 0;

    buf[0] = '\0';
    if (r != NULL) {
        const char *close = strchr(r, ')');

        if (close != NULL && (size_t)(close - r) < 64u && (size_t)(close - r) < cap) {
            at = (size_t)(close - r); /* without the leading space, with the ')' */
            memcpy(buf, r + 1, at);
            buf[at] = '\0';
            clean(buf, 1);
        }
    }
    {
        long e_cur = 0, e_prev = 0;

        for (size_t i = 0; i < N_ERRS; i++) {
            e_cur += field_num(cur, k_errs[i]);
            e_prev += field_num(prev, k_errs[i]);
        }
        for (size_t i = 0; i <= sizeof k_why / sizeof k_why[0]; i++) {
            const char *text = "decode error";
            int grew = e_cur > e_prev;

            if (i < sizeof k_why / sizeof k_why[0]) {
                long c = field_num(cur, k_why[i].key), p = field_num(prev, k_why[i].key);

                text = k_why[i].text;
                grew = k_why[i].flag ? (c != 0 && p == 0) : (c > p);
            }
            if (!base_known && !(i < sizeof k_why / sizeof k_why[0] && k_why[i].flag)) {
                continue; /* a counter without a baseline: not judged */
            }
            if (grew && at < cap) {
                int m = snprintf(buf + at, cap - at, "%s%s", (at > 0u) ? ", " : "", text);

                if (m < 0 || (size_t)m >= cap - at) {
                    buf[at] = '\0';
                    break;
                }
                at += (size_t)m;
            }
        }
    }
    /* Nothing grew since the alarm before (a second stall alarm in one silence, say): name a state that is still on. */
    for (size_t i = 0; at == 0u && i < sizeof k_why / sizeof k_why[0]; i++) {
        if (k_why[i].flag && field_num(cur, k_why[i].key) != 0) {
            int m = snprintf(buf, cap, "%s (still)", k_why[i].text);

            at = (m > 0 && (size_t)m < cap) ? (size_t)m : 0u;
        }
    }
    if (at == 0u) {
        (void)snprintf(buf, cap, "alarm");
    }
}

/* ALARMS panel: the last three TL_ALARM lines of tl_watch's output. */
static void alarms_panel(out_t *o, const char *gw, const char *watch)
{
    static char a[TL_VIEW_LINE], b[TL_VIEW_LINE]; /* two alarm lines; static: 8 kB kept off the stack (one renderer at a time) */
    span_t sp[4];
    size_t k, first;
    char *cur = a, *prev = b;

    V(gw, "alarms", ga);
    label(o, "ALARMS");
    if (watch == NULL) {
        put(o, "no tl_watch output given (gateway alarms=%s)\n", ga);
        return;
    }
    k = last_lines(watch, "TL_ALARM n=", 1, sp, 4);
    if (k == 0u) {
        put(o, "none seen by tl_watch (gateway alarms=%s)\n", ga);
        return;
    }
    first = (k > 3u) ? k - 3u : 0u;
    span_copy(&sp[k - 1u], cur, TL_VIEW_LINE);
    {
        V(cur, "n", seen);
        put(o, "seen_by_tl_watch=%s shown=%lu gateway_alarms=%s\n", seen, (unsigned long)(k - first), ga);
    }
    for (size_t i = first; i < k; i++) {
        char why[160];
        char *t;
        int have_prev = i > 0u;

        if (have_prev) {
            span_copy(&sp[i - 1u], prev, TL_VIEW_LINE);
        }
        span_copy(&sp[i], cur, TL_VIEW_LINE);
        alarm_reason(cur, have_prev ? prev : NULL, why, sizeof why);
        {
            V(cur, "n", n);
            V(cur, "frames_ok", frames);
            V(cur, "seq_lost", lost);
            V(cur, "alarms", alarms);
            put(o, "        n=%s ", n);
            word(o, C_WARN, why);
            put(o, " | frames=%s lost=%s alarms=%s\n", frames, lost, alarms);
        }
        t = cur;
        cur = prev;
        prev = t;
    }
}

/* GUARD rows of the operator view: the command in flight and the last verdicts in tl_gw's log. */
static void guard_extra(out_t *o, const char *gw, const char *gwlog)
{
    static char ln[TL_VIEW_LINE];
    span_t sp[4];
    size_t k;
    char *c1, *c2;

    V(gw, "cmd_inflight", fl);
    put(o, "        in_flight=");
    c1 = strchr(fl, ':');
    c2 = (c1 != NULL) ? strchr(c1 + 1, ':') : NULL;
    if (strcmp(fl, "none") == 0) {
        word(o, C_GOOD, "none");
        put(o, "\n");
    } else if (c2 != NULL) { /* <op>:<cmd_seq>:<sends> */
        *c1 = '\0';
        *c2 = '\0';
        word(o, C_WARN, fl);
        put(o, " cmd_seq=%s sends=%s (waiting for the node's ack)\n", c1 + 1, c2 + 1);
    } else {
        put(o, "%s\n", fl);
    }
    if (gwlog == NULL) {
        return;
    }
    k = last_lines(gwlog, "tl_gw: guard proposal ", 0, sp, 4);
    if (k == 0u) {
        put(o, "        verdicts: none in tl_gw's log\n");
        return;
    }
    put(o, "        verdicts (last %lu, oldest first):", (unsigned long)k);
    for (size_t i = 0; i < k; i++) {
        span_copy(&sp[i], ln, sizeof ln);
        {
            V(ln, "op", op);
            V(ln, "arg", arg);
            V(ln, "verdict", vd);
            put(o, " %s/%s:", op, arg);
            word(o, (strcmp(vd, "accept") == 0) ? C_GOOD : C_WARN, vd);
        }
    }
    put(o, "\n");
}

/* COPILOT row: the last complete line of the copilot's log, only if it is a well-formed COPILOT_SUMMARY line. */
static void copilot_panel(out_t *o, const char *text)
{
    static const char k_tag[] = "COPILOT_SUMMARY ";
    static char ln[512];
    span_t last = {NULL, 0u};
    const char *p = text;

    label(o, "COPILOT");
    if (text == NULL) {
        put(o, "no copilot log given\n");
        return;
    }
    while (*p != '\0') {
        const char *e = strchr(p, '\n');

        if (e == NULL) {
            break;
        }
        last.p = p;
        last.n = (size_t)(e - p);
        p = e + 1;
    }
    /* *p != 0: text after the last newline, an entry that is being written; its summary is not there yet */
    if (*p == '\0' && last.p != NULL && last.n < sizeof ln && last.n > sizeof k_tag && memcmp(last.p, k_tag, sizeof k_tag - 1u) == 0) {
        span_copy(&last, ln, sizeof ln);
        {
            V(ln, "health", h);
            V(ln, "model_word", mark);
            V(ln, "verified", ver);
            V(ln, "corrected", cor);
            V(ln, "rejected", rej);
            V(ln, "unchecked", unc);
            V(ln, "source", src);
            int hl = (strcmp(h, "ok") == 0) ? C_GOOD : (strcmp(h, "degraded") == 0) ? C_WARN : (strcmp(h, "critical") == 0) ? C_BAD : -1;
            int mk = strcmp(mark, "verified") == 0 || strcmp(mark, "corrected") == 0 || strcmp(mark, "rejected") == 0;
            int sr = strcmp(src, "llm") == 0 || strcmp(src, "file") == 0;

            if (hl >= 0 && mk && sr && is_count(ver) && is_count(cor) && is_count(rej) && is_count(unc)) {
                put(o, "health=");
                word(o, hl, h);
                put(o, " model_word=%s verified=%s corrected=%s rejected=%s unchecked=%s source=%s\n", mark, ver, cor, rej,
                    unc, src);
                put(o, "        (the verifier's last summary, from the copilot's own log; shown only, never acted on)\n");
                return;
            }
        }
    }
    put(o, "no verified summary at the end of its log\n");
}

/* BATTERY panel: the last battery frame (type 0x03) the node sent. The node replays a synthetic pack; the label says so. */
static void battery_panel(out_t *o, const char *gw)
{
    char names[64];

    V(gw, "bat_frames", bf);
    if (strcmp(bf, "-") == 0) {
        label(o, "BATTERY");
        put(o, "not reported by this tl_gw\n");
        return;
    }
    V(gw, "bat_alarm_edges", be);
    V(gw, "bat_bad", bb);
    if (strcmp(bf, "0") == 0) {
        label(o, "BATTERY");
        put(o, "synthetic replay from node: no battery frame yet (bad=%s)\n", bb);
        return;
    }
    V(gw, "bat_mv", mv);
    V(gw, "bat_ma", ma);
    V(gw, "bat_soc", soc);
    V(gw, "bat_temp_cdeg", tc);
    V(gw, "bat_alarm_bits", ab);
    battery_alarm_names(ab, names, sizeof names);
    label(o, "BATTERY");
    put(o, "synthetic replay from node: frames=%s bad=%s\n", bf, bb);
    put(o, "        pack_mv=%s current_ma=%s soc_pct=%s temp_cdeg=%s\n", mv, ma, soc, tc);
    put(o, "        alarm_bits=%s (%s) alarm_edges=%s\n", ab, names, be);
}

size_t tl_dash_render(const char *gw_line, const char *pol_line, char *out, size_t cap)
{
    tl_dash_in_t in = {gw_line, pol_line, NULL, NULL, NULL, 0};

    return tl_dash_render_view(&in, out, cap);
}

/* STATE row: the screen in one line. */
static void state_row(out_t *o, const char *gw, const char *pol)
{
    V(gw, "seq_lost", lost);
    V(gw, "alarms", alarms);
    V(gw, "guard", gon);
    V(gw, "cmd_inflight", fl);
    V(pol, "health", level);
    char *colon = strchr(fl, ':');

    label(o, "STATE");
    put(o, "link=");
    if (gw == NULL) {
        word(o, C_BAD, "unreadable");
    } else if (field_num(gw, "input_err") != 0) {
        word(o, C_BAD, "input_error");
    } else if (field_num(gw, "input_stall") != 0) {
        word(o, C_BAD, "silent");
    } else if (field_num(gw, "eof") != 0) {
        word(o, C_WARN, "ended");
    } else {
        word(o, C_GOOD, "up");
    }
    put(o, " lost=");
    word(o, (strcmp(lost, "0") == 0) ? C_GOOD : (strcmp(lost, "-") == 0) ? C_DIM : C_BAD, lost);
    put(o, " alarms=");
    word(o, (strcmp(alarms, "0") == 0) ? C_GOOD : (strcmp(alarms, "-") == 0) ? C_DIM : C_WARN, alarms);
    put(o, " health=");
    word(o, (strcmp(level, "OK") == 0) ? C_GOOD : (strcmp(level, "DEGRADED") == 0) ? C_WARN : (strcmp(level, "-") == 0) ? C_DIM : C_BAD,
         level);
    put(o, " guard=");
    word(o, (strcmp(gon, "on") == 0) ? C_GOOD : C_DIM, gon);
    if (colon != NULL) {
        *colon = '\0'; /* the opcode of <op>:<cmd_seq>:<sends> */
    }
    put(o, " in_flight=");
    word(o, (strcmp(fl, "none") == 0) ? C_GOOD : (strcmp(fl, "-") == 0) ? C_DIM : C_WARN, fl);
    put(o, "\n");
}

size_t tl_dash_render_view(const tl_dash_in_t *in, char *out, size_t cap)
{
    out_t o = {out, cap, 0u, 0};
    const char *gw, *pol_line;
    long e;
    char num[24];

    if (cap == 0u) {
        return 0;
    }
    out[0] = '\0';
    if (in == NULL) {
        return 0;
    }
    o.ansi = in->ansi != 0;
    gw = (in->gw_line != NULL && in->gw_line[0] != '\0') ? in->gw_line : NULL;
    pol_line = in->pol_line;
    if (o.ansi) {
        put(&o, "\033[1mqnx-tl-gateway operator view\033[0m (counts only, read only)\n");
    } else {
        put(&o, "qnx-tl-gateway operator view (counts only, read only)\n");
    }
    state_row(&o, gw, (pol_line != NULL && pol_line[0] != '\0') ? pol_line : NULL);
    put(&o, "------------------------------------------------------------------------------\n");
    if (gw == NULL) {
        label(&o, "LINK");
        put(&o, "gateway not readable\n");
    } else {
        V(gw, "frames_ok", frames);
        V(gw, "seq_lost", lost);
        V(gw, "seq_unexpected", unexp);
        V(gw, "alarms", alarms);
        V(gw, "input_err", ierr);
        V(gw, "input_stall", stall);
        V(gw, "eof", eof);
        V(gw, "sender_restarts", srst);
        V(gw, "reset_cause", cause);
        V(gw, "overruns", ovr);
        V(gw, "restarts_resumed", resumed);
        V(gw, "rx_restarts", rxr);
        V(gw, "pid", pid);

        e = sum_fields(gw, k_errs, N_ERRS);
        if (e < 0) {
            (void)snprintf(num, sizeof num, "-");
        } else {
            (void)snprintf(num, sizeof num, "%ld", e);
        }
        label(&o, "LINK");
        put(&o, "frames=%s lost=%s unexpected=%s errors=%s alarms=%s\n", frames, lost, unexp, num, alarms);
        put(&o, "        input_err=%s input_stall=%s eof=%s sender_restarts=%s reset_cause=%s\n", ierr, stall, eof, srst,
            cause);
        put(&o, "        gw_pid=%s gw_restarts_resumed=%s rx_restarts=%s ring_overruns=%s\n", pid, resumed, rxr, ovr);
        battery_panel(&o, gw);
    }
    alarms_panel(&o, gw, in->watch_text);
    if (pol_line == NULL || pol_line[0] == '\0') {
        label(&o, "HEALTH");
        put(&o, "no tl_policy status\n");
        label(&o, "MODEL");
        put(&o, "no tl_policy status\n");
    } else {
        V(pol_line, "health", level);
        V(pol_line, "score", score);
        V(pol_line, "level_changes", changes);
        V(pol_line, "samples", samples);
        V(pol_line, "model_p", mp);
        V(pol_line, "model_warnings", mw);
        V(pol_line, "model_onsets", mo);
        V(pol_line, "model_onsets_warned", mow);
        V(pol_line, "model_false", mf);
        V(pol_line, "prop_sent", ps);
        V(pol_line, "prop_eagain", pe);

        label(&o, "HEALTH");
        put(&o, "level=%s score=%s level_changes=%s samples=%s\n", level, score, changes, samples);
        label(&o, "MODEL");
        put(&o, "p_permille=%s warnings=%s onsets=%s onsets_warned=%s false_warnings=%s\n", mp, mw, mo, mow, mf);
        put(&o, "        policy proposals_sent=%s queue_full=%s\n", ps, pe);
    }
    if (gw != NULL) {
        char gon[8];

        (void)tl_kv_get(gw, "guard", gon, sizeof gon);
        clean(gon, 0);
        label(&o, "GUARD");
        if (strcmp(gon, "-") == 0) {
            put(&o, "not reported by this tl_gw\n");
        } else {
            const char *rej[TL_V_COUNT];
            size_t nrej = 0;

            V(gw, "proposals", props);
            V(gw, "accepted", acc);
            V(gw, "cmd_written", cw);
            V(gw, "frames_written", fw);
            V(gw, "write_err", we);
            V(gw, "acked", acked);
            V(gw, "ack_not_applied", nap);
            V(gw, "retries", retr);
            V(gw, "node_unresponsive", unr);
            V(gw, "reboots_seen", rbs);
            V(gw, "last_verdict", last);
            V(gw, "node_mode", nmode);
            V(gw, "node_period_ms", nper);

            for (unsigned v = 1; v < TL_V_COUNT; v++) {
                rej[nrej++] = tl_verdict_name((tl_verdict_t)v);
            }
            e = sum_fields(gw, rej, nrej);
            if (e < 0) {
                (void)snprintf(num, sizeof num, "-");
            } else {
                (void)snprintf(num, sizeof num, "%ld", e);
            }
            put(&o, "%s proposals=%s accepted=%s rejected=%s written=%s frames=%s write_err=%s\n", gon, props, acc, num, cw,
                fw, we);
            put(&o, "        acked=%s not_applied=%s retries=%s node_unresponsive=%s reboots_seen=%s\n", acked, nap, retr,
                unr, rbs);
            put(&o, "        last_verdict=%s node_mode=%s node_period_ms=%s\n", last, nmode, nper);
            guard_extra(&o, gw, in->gwlog_text);
            put(&o, "        rejected:");
            for (size_t i = 0; i < nrej; i++) {
                V(gw, rej[i], rv);
                if (strcmp(rv, "-") != 0 && strcmp(rv, "0") != 0) {
                    put(&o, " %s=%s", rej[i], rv);
                }
            }
            put(&o, "\n");
        }
    }
    copilot_panel(&o, in->copilot_text);
    return o.len;
}
