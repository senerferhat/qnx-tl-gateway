/*
 * tl_facts - ground truth for tl_copilot: the counters of two /dev/tl lines (start and end of a window) and the facts the
 * verifier checks model claims against. Portable C11, no QNX headers, no heap.
 *
 * A /dev/tl line is "key=value key=value ...\n" (src/tl_gw.c format_stats()). tl_facts_parse() reads the numeric fields
 * listed in tl_fact_names (unknown keys are ignored, a missing key leaves the field absent). A fact is a (name, scope)
 * pair: scope TOTAL is the value on the end line, scope WINDOW is end - start for counters (for the state fields
 * input_err, input_stall and eof, WINDOW is the end value too, since they are not counters). A tl_gw restart without a
 * checkpoint inside the window makes every WINDOW counter fact unavailable rather than wrong. It is detected two ways:
 * the pid= field changed while restarts_resumed did not grow, or any counter went down.
 *
 * Health rule (deterministic, the reference the model's health word is checked against):
 *   critical  input_err != 0, or input_stall == 1, or seq_lost or overruns grew in the window (data was lost or the
 *             input is gone)
 *   degraded  otherwise, if any err_* counter, alarms or sender_restarts grew in the window
 *   ok        otherwise
 * The rule reads tl_fact_event(): the window delta when it is available, otherwise the end line's value (with only one
 * line: the totals since tl_gw started; after a counter went down, i.e. tl_gw restarted without a checkpoint: the count
 * since that restart). lib/tl_verify uses the same function for checks and note words, so they cannot disagree.
 */
#ifndef TL_FACTS_H
#define TL_FACTS_H

#include <stddef.h>

typedef enum {
    TL_F_FRAMES_OK,
    TL_F_ERR_CRC,
    TL_F_ERR_COBS,
    TL_F_ERR_SHORT,
    TL_F_ERR_OVERSIZE,
    TL_F_ERR_VERSION,
    TL_F_ERR_LENGTH,
    TL_F_SEQ_LOST,
    TL_F_SEQ_UNEXPECTED,
    TL_F_ALARMS,
    TL_F_SENDER_RESTARTS,
    TL_F_OVERRUNS,
    TL_F_RESTARTS_RESUMED,
    TL_F_SYNC_DISCARDED,
    TL_F_INPUT_ERR,   /* state */
    TL_F_INPUT_STALL, /* state */
    TL_F_EOF,         /* state */
    TL_F_COUNT
} tl_fact_id;

typedef enum { TL_SCOPE_TOTAL, TL_SCOPE_WINDOW } tl_scope;
typedef enum { TL_HEALTH_OK, TL_HEALTH_DEGRADED, TL_HEALTH_CRITICAL } tl_health;

typedef struct {
    long long v[TL_F_COUNT];
    unsigned char present[TL_F_COUNT];
    long long pid; /* tl_gw instance (pid= field); not a fact */
    unsigned char pid_present;
} tl_facts_snap_t;

typedef struct {
    tl_facts_snap_t start, end;
    int have_start; /* 0: only one line, WINDOW facts are unavailable */
} tl_facts_t;

extern const char *const tl_fact_names[TL_F_COUNT];

/* Parse one /dev/tl line. Returns the number of known fields found (0 = not a /dev/tl line). */
int tl_facts_parse(const char *line, tl_facts_snap_t *out);

/* Name -> id, or -1 if the name is not a known fact. Exact match, length n (need not be NUL-terminated). */
int tl_fact_lookup(const char *name, size_t n);

/* 1 if the field is a state (input_err, input_stall, eof), 0 if it is a counter. */
int tl_fact_is_state(tl_fact_id id);

/* Value of a fact. Returns 0 and sets *out, or -1 if it is not available (field absent, no start line for WINDOW,
 * or a counter that went down). */
int tl_fact_get(const tl_facts_t *f, tl_fact_id id, tl_scope scope, long long *out);

/* What happened for the health rule and the verifier (see above). Missing fields count as 0. */
long long tl_fact_event(const tl_facts_t *f, tl_fact_id id);

/* Health by the rule above. Missing fields count as 0. */
tl_health tl_facts_health(const tl_facts_t *f);
const char *tl_health_name(tl_health h);
/* "ok" / "degraded" / "critical" -> 0..2, or -1. Length n. */
int tl_health_lookup(const char *s, size_t n);

/* Compact fact sheet for the prompt: "name total=<v> window=<d>" per line, only available facts. Returns the length
 * written (always NUL-terminated if cap > 0; truncated at a line boundary when cap is too small). */
size_t tl_facts_sheet(const tl_facts_t *f, char *out, size_t cap);

#endif
