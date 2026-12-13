/* tl_verify - see tl_verify.h. Portable C11. */
#include "tl_verify.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "tl_json.h"

#define MAX_TOKS 256
#define MAX_WORDS 64

/* ---- report writer: bounded, always NUL-terminated, model text sanitised to printable ASCII ---- */
typedef struct {
    char *buf;
    size_t cap, len;
} out_t;

#ifdef __GNUC__
static void outf(out_t *o, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#endif
static void outf(out_t *o, const char *fmt, ...)
{
    if (o->cap == 0 || o->len + 1 >= o->cap) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(o->buf + o->len, o->cap - o->len, fmt, ap);
    va_end(ap);
    if (n < 0) {
        o->buf[o->len] = '\0';
        return;
    }
    o->len += (size_t)n;
    if (o->len >= o->cap) {
        o->len = o->cap - 1;
    }
}

/* Model bytes: only printable ASCII is copied, anything else (control bytes, escape sequences, UTF-8) becomes '?'. */
static void out_text(out_t *o, const char *s, size_t n)
{
    for (size_t i = 0; i < n && o->len + 1 < o->cap; i++) {
        unsigned char c = (unsigned char)s[i];
        o->buf[o->len++] = (c >= 0x20 && c < 0x7f) ? (char)c : '?';
    }
    if (o->cap > 0) {
        o->buf[o->len < o->cap ? o->len : o->cap - 1] = '\0';
    }
}

/* ---- facts helpers ---- */
/* The same value the health rule uses (tl_fact_event), so checks, note words and health can never disagree. */
static long long ev(const tl_facts_t *f, tl_fact_id id)
{
    return tl_fact_event(f, id);
}

static int any_frame_error(const tl_facts_t *f)
{
    return ev(f, TL_F_ERR_CRC) > 0 || ev(f, TL_F_ERR_COBS) > 0 || ev(f, TL_F_ERR_SHORT) > 0 ||
           ev(f, TL_F_ERR_OVERSIZE) > 0 || ev(f, TL_F_ERR_LENGTH) > 0 || ev(f, TL_F_ERR_VERSION) > 0;
}

/* ---- checks: id, operator text, precondition ---- */
typedef enum { C_CABLE, C_BOARD, C_PORT, C_LOSS, C_VERSION, C_NONE } check_id;
static const struct {
    const char *id;
    const char *text;
    const char *needs;
} check_table[] = {
    {"cable_noise", "Check the serial cable, connectors and electrical noise", "a frame error (err_*) in the window"},
    {"board_reset", "Check the board's power and reset cause", "a sender restart in the window"},
    {"serial_port", "Check that the serial port is present and the board is sending", "input_err or input_stall now"},
    {"frame_loss", "Check where frames were lost (seq_lost, overruns)", "seq_lost, seq_unexpected or overruns in the window"},
    {"protocol_version", "Check that the board firmware speaks tl-proto v1", "err_version in the window"},
    {"none", "Nothing to check", "health ok"},
};

static int check_holds(const tl_facts_t *f, check_id c)
{
    switch (c) {
    case C_CABLE:
        return ev(f, TL_F_ERR_CRC) > 0 || ev(f, TL_F_ERR_COBS) > 0 || ev(f, TL_F_ERR_SHORT) > 0 ||
               ev(f, TL_F_ERR_OVERSIZE) > 0 || ev(f, TL_F_ERR_LENGTH) > 0;
    case C_BOARD:
        return ev(f, TL_F_SENDER_RESTARTS) > 0;
    case C_PORT:
        return ev(f, TL_F_INPUT_ERR) != 0 || ev(f, TL_F_INPUT_STALL) != 0;
    case C_LOSS:
        return ev(f, TL_F_SEQ_LOST) > 0 || ev(f, TL_F_SEQ_UNEXPECTED) > 0 || ev(f, TL_F_OVERRUNS) > 0;
    case C_VERSION:
        return ev(f, TL_F_ERR_VERSION) > 0;
    case C_NONE:
        return tl_facts_health(f) == TL_HEALTH_OK;
    }
    return 0;
}

const char *tl_check_text(const char *id, size_t n)
{
    for (size_t i = 0; i < sizeof check_table / sizeof check_table[0]; i++) {
        if (strlen(check_table[i].id) == n && memcmp(check_table[i].id, id, n) == 0) {
            return check_table[i].text;
        }
    }
    return NULL;
}

/* ---- note keywords ---- */
typedef enum { P_RESTART, P_RESUME, P_LOSS, P_CRC, P_STALL, P_OVERRUN, P_ERROR, P_ALARM, P_HEALTHY, P_UNHEALTHY, P_DEGRADED, P_CRITICAL } pred;
static const struct {
    const char *stem;
    pred p;
} keywords[] = {
    {"restart", P_RESTART},   {"reset", P_RESTART},      {"reboot", P_RESTART},     {"resume", P_RESUME},
    {"lost", P_LOSS},
    {"loss", P_LOSS},         {"miss", P_LOSS},          {"drop", P_LOSS},          {"crc", P_CRC},
    {"corrupt", P_CRC},       {"corruption", P_CRC},     {"checksum", P_CRC},       {"stall", P_STALL},
    {"silent", P_STALL},      {"overrun", P_OVERRUN},    {"overflow", P_OVERRUN},   {"error", P_ERROR},
    {"fault", P_ERROR},       {"alarm", P_ALARM},        {"unhealthy", P_UNHEALTHY}, {"healthy", P_HEALTHY},
    {"degraded", P_DEGRADED}, {"critical", P_CRITICAL},
};
/* What the counters show for each condition: [0] when it is false, [1] when it is true. */
static const char *const pred_text[][2] = {
    {"no sender restart", "a sender restart"},
    {"no tl_gw resume from a checkpoint", "a tl_gw resume from a checkpoint"},
    {"no lost frames", "lost frames"},
    {"no CRC/COBS error", "a CRC/COBS error"},
    {"no input stall", "an input stall"},
    {"no ring overrun", "a ring overrun"},
    {"no frame or input error", "a frame or input error"},
    {"no alarm", "an alarm"},
    {"health not ok", "health ok"},
    {"health ok", "health not ok"},
    {"health not degraded", "health degraded"},
    {"health not critical", "health critical"},
};

static int pred_holds(const tl_facts_t *f, pred p)
{
    tl_health h = tl_facts_health(f);
    switch (p) {
    case P_RESTART: /* restart/reset/reboot: the board (sender), as in the board_reset check */
        return ev(f, TL_F_SENDER_RESTARTS) > 0;
    case P_RESUME: /* tl_gw resumed from its checkpoint */
        return ev(f, TL_F_RESTARTS_RESUMED) > 0;
    case P_LOSS:
        return ev(f, TL_F_SEQ_LOST) > 0 || ev(f, TL_F_OVERRUNS) > 0;
    case P_CRC:
        return ev(f, TL_F_ERR_CRC) > 0 || ev(f, TL_F_ERR_COBS) > 0;
    case P_STALL:
        return ev(f, TL_F_INPUT_STALL) != 0;
    case P_OVERRUN:
        return ev(f, TL_F_OVERRUNS) > 0;
    case P_ERROR:
        return any_frame_error(f) || ev(f, TL_F_INPUT_ERR) != 0;
    case P_ALARM:
        return ev(f, TL_F_ALARMS) > 0;
    case P_HEALTHY:
        return h == TL_HEALTH_OK;
    case P_UNHEALTHY:
        return h != TL_HEALTH_OK;
    case P_DEGRADED:
        return h == TL_HEALTH_DEGRADED;
    case P_CRITICAL:
        return h == TL_HEALTH_CRITICAL;
    }
    return 0;
}

static char lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static int is_alpha(char c)
{
    c = lower(c);
    return (c >= 'a' && c <= 'z') || c == '\'';
}

typedef struct {
    const char *s;
    size_t n;
    int clause; /* clauses end at , : and at a clause word (is_clause_word) */
    char sep;   /* the character right after the word ('-' for "error-free"), or 0 */
} word_t;

static int word_is(const word_t *w, const char *lit)
{
    size_t n = strlen(lit);
    if (w->n != n) {
        return 0;
    }
    for (size_t i = 0; i < n; i++) {
        if (lower(w->s[i]) != lit[i]) {
            return 0;
        }
    }
    return 1;
}

/* Whole-word match of a keyword stem: 1 for the stem or an inflection (s, es, ed, d, ing, ped, ping, ted, ting, ly),
 * 2 for the absence form stem+"less" ("lossless", "faultless"), 0 otherwise ("lossy", "mission", "errand" do not match). */
static int word_match(const word_t *w, const char *stem)
{
    static const char *const suffix[] = {"", "s", "es", "ed", "d", "ing", "ped", "ping", "ted", "ting", "ly"};
    size_t n = strlen(stem);
    if (w->n < n) {
        return 0;
    }
    for (size_t i = 0; i < n; i++) {
        if (lower(w->s[i]) != stem[i]) {
            return 0;
        }
    }
    word_t rest = {w->s + n, w->n - n, 0, 0};
    if (word_is(&rest, "less")) {
        return 2;
    }
    for (size_t i = 0; i < sizeof suffix / sizeof suffix[0]; i++) {
        if (word_is(&rest, suffix[i])) {
            return 1;
        }
    }
    return 0;
}

/* 1: a determiner negator ("no", "without", "zero", ...) that governs only the words after it in its clause
 * ("the board restarted without lost frames" negates "lost", not "restarted");
 * 2: a verb negator ("not", "never", "n't") that also governs the words before it in its clause
 * ("CRC errors did not occur"); 0: not a negator. */
static int is_negator(const word_t *w)
{
    static const char *const pre[] = {"no", "without", "zero", "none", "nothing", "neither", "nor", "nobody"};
    for (size_t i = 0; i < sizeof pre / sizeof pre[0]; i++) {
        if (word_is(w, pre[i])) {
            return 1;
        }
    }
    if (word_is(w, "not") || word_is(w, "never")) {
        return 2;
    }
    return (w->n >= 3 && lower(w->s[w->n - 3]) == 'n' && w->s[w->n - 2] == '\'' && lower(w->s[w->n - 1]) == 't') ? 2
                                                                                                                  : 0;
}

/* A count written as a word is a number in free text, like a digit ("seven frames were lost"). */
static int is_number_word(const word_t *w)
{
    static const char *const nums[] = {
        "one",      "two",      "three",    "four",     "five",     "six",       "seven",    "eight",
        "nine",     "ten",      "eleven",   "twelve",   "thirteen", "fourteen",  "fifteen",  "sixteen",
        "seventeen", "eighteen", "nineteen", "twenty",  "thirty",   "forty",     "fifty",    "sixty",
        "seventy",  "eighty",   "ninety",   "hundred",  "hundreds", "thousand",  "thousands", "million",
        "millions", "dozen",    "dozens",   "single",   "once",     "twice",     "thrice",   "first",
        "second",   "third",    "half",     "double",   "triple",   "couple",    "pair",     "percent",
    };
    for (size_t i = 0; i < sizeof nums / sizeof nums[0]; i++) {
        if (word_is(w, nums[i])) {
            return 1;
        }
    }
    return 0;
}

static int is_clause_word(const word_t *w)
{
    static const char *const cw[] = {"but",   "and",    "although", "though", "while", "yet",    "however", "whereas",
                                     "with",  "without", "because", "since",  "after", "before", "when",    "as",
                                     "until", "unless", "despite",  "so",     "which", "that",   "if",      "whether",
                                     "then",  "once",   "where"};
    for (size_t i = 0; i < sizeof cw / sizeof cw[0]; i++) {
        if (word_is(w, cw[i])) {
            return 1;
        }
    }
    return 0;
}

/* Judge one note sentence [s, s+n). Each keyword is judged within its clause: a determiner negator before it in the
 * clause ("no frames were lost"), a verb negator anywhere in the clause ("CRC errors did not occur") or an absence form
 * ("lossless", "error-free") expects the condition to be false. One contradicted keyword rejects the sentence, and so
 * do a number (digits or a number word) and a sentence too long to judge whole. */
static void judge_sentence(const tl_facts_t *f, const char *s, size_t n, out_t *o, tl_vcounts *c)
{
    word_t words[MAX_WORDS];
    int nw = 0, digits = 0, clause = 0, too_long = 0;
    for (size_t i = 0; i < n;) {
        if (s[i] >= '0' && s[i] <= '9') {
            digits = 1;
        }
        if (s[i] == ',' || s[i] == ':') {
            clause++;
        }
        if (is_alpha(s[i])) {
            size_t b = i;
            while (i < n && is_alpha(s[i])) {
                i++;
            }
            word_t w = {s + b, i - b, clause, i < n ? s[i] : 0};
            if (is_clause_word(&w)) {
                clause++;
                w.clause = clause;
            }
            if (is_number_word(&w)) {
                digits = 1;
            }
            if (nw < MAX_WORDS) {
                words[nw++] = w;
            } else {
                too_long = 1;
            }
        } else {
            i++;
        }
    }
    if (nw == 0 && !digits) {
        return; /* empty or punctuation only */
    }
    outf(o, "  \"");
    out_text(o, s, n);
    if (digits) {
        outf(o, "\" [REJECTED: a number in free text is not tied to a counter; removed]\n");
        c->rejected++;
        return;
    }
    if (too_long) {
        outf(o, "\" [REJECTED: sentence longer than %d words, not judged; removed]\n", MAX_WORDS);
        c->rejected++;
        return;
    }
    int checked = 0;
    for (int k = 0; k < nw; k++) {
        for (size_t q = 0; q < sizeof keywords / sizeof keywords[0]; q++) {
            int m = word_match(&words[k], keywords[q].stem);
            if (m == 0) {
                continue;
            }
            int negated = (m == 2) || (words[k].sep == '-' && k + 1 < nw && word_is(&words[k + 1], "free"));
            for (int b = 0; b < nw; b++) {
                int kind = (b != k && words[b].clause == words[k].clause) ? is_negator(&words[b]) : 0;
                if (kind == 2 || (kind == 1 && b < k)) {
                    negated = 1;
                }
            }
            int holds = pred_holds(f, keywords[q].p);
            checked = 1;
            if (holds == negated) {
                outf(o, "\" [REJECTED: says %s'", negated ? "no " : "");
                out_text(o, words[k].s, words[k].n);
                outf(o, "' but the counters show %s; removed]\n", pred_text[keywords[q].p][holds ? 1 : 0]);
                c->rejected++;
                return;
            }
            break; /* one keyword per word */
        }
    }
    if (checked) {
        outf(o, "\" [verified]\n");
        c->verified++;
    } else {
        outf(o, "\" (not checked: no counter keyword)\n");
        c->unchecked++;
    }
}

static void judge_note(const tl_facts_t *f, const char *s, size_t n, out_t *o, tl_vcounts *c)
{
    /* Sentences end at . ! ? ; and at a JSON escape (\n, \", ...; the escape letter is skipped). A '.' between two digits
     * ("1.5") does not end a sentence, so the number stays whole and is rejected with its sentence. */
    size_t b = 0, i = 0;
    while (i <= n) {
        int end = 0;
        size_t skip = 1;
        if (i == n) {
            end = 1;
        } else if (s[i] == '\\') {
            end = 1;
            skip = i + 1 < n ? 2 : 1;
        } else if (s[i] == '.') {
            end = !(i > 0 && i + 1 < n && s[i - 1] >= '0' && s[i - 1] <= '9' && s[i + 1] >= '0' && s[i + 1] <= '9');
        } else if (s[i] == '!' || s[i] == '?' || s[i] == ';') {
            end = 1;
        }
        if (!end) {
            i++;
            continue;
        }
        size_t a = b;
        while (a < i && s[a] == ' ') {
            a++;
        }
        if (i > a) {
            judge_sentence(f, s + a, i - a, o, c);
        }
        if (i == n) {
            break;
        }
        i += skip;
        b = i;
    }
}

/* ---- claims ---- */
static void judge_claim(const tl_facts_t *f, const char *txt, const tl_json_tok *t, int ntok, int ci, out_t *o,
                        tl_vcounts *c)
{
    if (t[ci].type != TL_JSON_OBJECT) {
        outf(o, "  claim [REJECTED: not an object; removed]\n");
        c->rejected++;
        return;
    }
    int in = tl_json_member(txt, t, ntok, ci, "name");
    int is = tl_json_member(txt, t, ntok, ci, "scope");
    int iv = tl_json_member(txt, t, ntok, ci, "value");
    long long said;
    if (in < 0 || t[in].type != TL_JSON_STRING || iv < 0 || tl_json_int(txt, &t[iv], &said) != 0 ||
        (is >= 0 && t[is].type != TL_JSON_STRING) || t[ci].size != (is >= 0 ? 3 : 2)) {
        outf(o, "  claim [REJECTED: needs exactly name, scope, integer value; removed]\n");
        c->rejected++;
        return;
    }
    tl_scope scope = TL_SCOPE_TOTAL;
    if (is >= 0) {
        if (tl_json_streq(txt, &t[is], "window")) {
            scope = TL_SCOPE_WINDOW;
        } else if (!tl_json_streq(txt, &t[is], "total")) {
            outf(o, "  claim [REJECTED: scope must be total or window; removed]\n");
            c->rejected++;
            return;
        }
    }
    int id = tl_fact_lookup(txt + t[in].start, t[in].end - t[in].start);
    if (id < 0) {
        outf(o, "  claim '");
        out_text(o, txt + t[in].start, t[in].end - t[in].start > 32 ? 32 : t[in].end - t[in].start);
        outf(o, "' = %lld [REJECTED: not a /dev/tl counter; removed]\n", said);
        c->rejected++;
        return;
    }
    const char *sc = scope == TL_SCOPE_WINDOW ? "window" : "total";
    long long truth;
    if (tl_fact_get(f, (tl_fact_id)id, scope, &truth) != 0) {
        outf(o, "  %s (%s) = %lld [REJECTED: cannot be checked, the counter is not available; removed]\n",
             tl_fact_names[id], sc, said);
        c->rejected++;
        return;
    }
    if (truth == said) {
        outf(o, "  %s (%s) = %lld [verified]\n", tl_fact_names[id], sc, truth);
        c->verified++;
    } else {
        outf(o, "  %s (%s) = %lld [CORRECTED: the model said %lld]\n", tl_fact_names[id], sc, truth, said);
        c->corrected++;
    }
}

const char *tl_vmark_name(int mark)
{
    return (mark == TL_VMARK_VERIFIED) ? "verified" : (mark == TL_VMARK_CORRECTED) ? "corrected" : "rejected";
}

size_t tl_verify_summary(const tl_vcounts *c, const char *source, char *out, size_t cap)
{
    int n;

    if (c == NULL || source == NULL || out == NULL || cap == 0u) {
        return 0;
    }
    out[0] = '\0';
    if (strcmp(source, "llm") != 0 && strcmp(source, "file") != 0) {
        return 0;
    }
    if (c->health < (int)TL_HEALTH_OK || c->health > (int)TL_HEALTH_CRITICAL) {
        return 0;
    }
    n = snprintf(out, cap, "COPILOT_SUMMARY health=%s model_word=%s verified=%d corrected=%d rejected=%d unchecked=%d source=%s\n",
                 tl_health_name((tl_health)c->health), tl_vmark_name(c->health_mark), c->verified, c->corrected, c->rejected,
                 c->unchecked, source);
    if (n < 0 || (size_t)n >= cap) {
        out[0] = '\0';
        return 0;
    }
    return (size_t)n;
}

int tl_verify_answer(const tl_facts_t *facts, const char *answer, size_t len, char *report, size_t cap, tl_vcounts *counts)
{
    tl_json_tok t[MAX_TOKS];
    out_t o = {report, cap, 0};
    tl_vcounts c = {0, 0, 0, 0, 0, TL_VMARK_REJECTED};
    if (cap > 0) {
        report[0] = '\0';
    }
    tl_health truth_h = tl_facts_health(facts);
    int ntok = answer != NULL ? tl_json_parse(answer, len, t, MAX_TOKS) : TL_JSON_ESYNTAX;
    if (ntok < 1 || t[0].type != TL_JSON_OBJECT) {
        outf(&o, "answer [REJECTED whole: %s]\n",
             ntok == TL_JSON_ENOMEM ? "too long" : ntok == TL_JSON_EDEPTH ? "nested too deep" : "not one JSON object");
        outf(&o, "health (from the counters, not the model): %s\n", tl_health_name(truth_h));
        c.rejected = 1;
        c.health = (int)truth_h;
        *counts = c;
        return -1;
    }

    /* health */
    int ih = tl_json_member(answer, t, ntok, 0, "health");
    int said_h = (ih >= 0 && t[ih].type == TL_JSON_STRING) ? tl_health_lookup(answer + t[ih].start, t[ih].end - t[ih].start)
                                                         : -1;
    c.health = (int)truth_h;
    if (said_h < 0) {
        outf(&o, "health: %s (from the counters) [REJECTED: the model gave no valid health word]\n", tl_health_name(truth_h));
        c.rejected++;
    } else if (said_h == (int)truth_h) {
        outf(&o, "health: %s [verified]\n", tl_health_name(truth_h));
        c.verified++;
        c.health_mark = TL_VMARK_VERIFIED;
    } else {
        c.health_mark = TL_VMARK_CORRECTED;
        outf(&o, "health: %s [CORRECTED: the model said %s]\n", tl_health_name(truth_h), tl_health_name((tl_health)said_h));
        c.corrected++;
    }

    /* claims */
    int icl = tl_json_member(answer, t, ntok, 0, "claims");
    if (icl >= 0) {
        if (t[icl].type != TL_JSON_ARRAY) {
            outf(&o, "claims [REJECTED: not a list; removed]\n");
            c.rejected++;
        } else {
            outf(&o, "counters:\n");
            int j = icl + 1;
            for (int k = 0; k < t[icl].size && j < ntok; k++) {
                judge_claim(facts, answer, t, ntok, j, &o, &c);
                j = tl_json_skip(t, ntok, j);
            }
        }
    }

    /* checks */
    int ick = tl_json_member(answer, t, ntok, 0, "checks");
    if (ick >= 0) {
        if (t[ick].type != TL_JSON_ARRAY) {
            outf(&o, "checks [REJECTED: not a list; removed]\n");
            c.rejected++;
        } else {
            outf(&o, "what to check:\n");
            int j = ick + 1;
            for (int k = 0; k < t[ick].size && j < ntok; k++) {
                const tl_json_tok *x = &t[j];
                int found = -1;
                if (x->type == TL_JSON_STRING) {
                    for (size_t q = 0; q < sizeof check_table / sizeof check_table[0]; q++) {
                        if (tl_json_streq(answer, x, check_table[q].id)) {
                            found = (int)q;
                        }
                    }
                }
                if (found < 0) {
                    outf(&o, "  [REJECTED: unknown check; removed]\n");
                    c.rejected++;
                } else if (check_holds(facts, (check_id)found)) {
                    outf(&o, "  %s (%s) [verified: %s]\n", check_table[found].text, check_table[found].id,
                         check_table[found].needs);
                    c.verified++;
                } else {
                    outf(&o, "  %s [REJECTED: needs %s, the counters show none; removed]\n", check_table[found].id,
                         check_table[found].needs);
                    c.rejected++;
                }
                j = tl_json_skip(t, ntok, j);
            }
        }
    }

    /* note */
    int inote = tl_json_member(answer, t, ntok, 0, "note");
    if (inote >= 0) {
        if (t[inote].type != TL_JSON_STRING) {
            outf(&o, "note [REJECTED: not text; removed]\n");
            c.rejected++;
        } else {
            outf(&o, "note (model text, sentence by sentence):\n");
            judge_note(facts, answer + t[inote].start, t[inote].end - t[inote].start, &o, &c);
        }
    }

    /* unknown and repeated top-level members (only the first of a repeated field is judged above) */
    static const char *const known[] = {"health", "claims", "checks", "note"};
    int seen[4] = {0, 0, 0, 0};
    int j = 1;
    for (int k = 0; k < t[0].size && j < ntok; k++) {
        int kk = -1;
        for (int q = 0; q < 4; q++) {
            if (tl_json_streq(answer, &t[j], known[q])) {
                kk = q;
            }
        }
        if (kk < 0 || seen[kk]++ > 0) {
            outf(&o, "field '");
            out_text(&o, answer + t[j].start, t[j].end - t[j].start > 32 ? 32 : t[j].end - t[j].start);
            outf(&o, "' [REJECTED: %s; removed]\n",
                 kk < 0 ? "not part of the answer format" : "repeated, only the first is judged");
            c.rejected++;
        }
        j = tl_json_skip(t, ntok, j);
    }
    *counts = c;
    return 0;
}
