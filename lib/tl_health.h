/*
 * tl_health.h - link/node health score from the gateway's own counters (portable C11, no QNX headers, no heap).
 *
 * Input: the /dev/tl status line (src/tl_gw.c format_stats), sampled at a fixed period by a client (src/tl_policy.c).
 * tl_line_parse() turns one line into numbers; tl_health_update() keeps a sliding window of the last TL_HEALTH_WINDOW
 * samples as per-sample deltas and computes a score 0..100 and a level. Only counters the gateway measures itself are used:
 * decode errors, sequence gaps, sender restarts, ring overruns, input outages, the input stall flag, and "empty samples"
 * (a sample period in which no frame arrived: an inter-frame gap seen on the gateway's clock). No battery value is used.
 *
 * Score (every constant is in this header; docs/guard-and-policy.md "Health score" summarises it):
 *   input_err != 0 or input_stall == 1 now                      -> score 0
 *   otherwise score = 100 - err_pen - gap_pen - restart_pen - overrun_pen, at least 0, where over the window
 *     bad      = max(decode errors, seq_lost) + seq_unexpected, each summed over the window (frames that did not arrive intact; a corrupted
 *                frame is one decode error plus the sequence gap it leaves, so max() counts it once)
 *     permille = 1000 * bad / (frames_ok + bad)                  (0 if both are 0)
 *     err_pen  = min(TL_HEALTH_ERR_PEN_MAX, TL_HEALTH_ERR_PEN_PER_PERMILLE * permille)
 *     gap_pen  = TL_HEALTH_GAP_PEN * empty samples (no good or bad frame in the sample; not counted after eof=1)
 *     restart_pen = TL_HEALTH_RESTART_PEN * sender restarts       (at most 2 counted)
 *     overrun_pen = TL_HEALTH_OVERRUN_PEN if the ring overran in the window
 *   level: score >= TL_HEALTH_OK_MIN -> OK, >= TL_HEALTH_DEGRADED_MIN -> DEGRADED, else CRITICAL; a level is left
 *          downwards at once, but upwards only at the threshold + TL_HEALTH_HYSTERESIS (no flapping on a boundary)
 *   bad is summed over the window first and max() is taken then, because a corrupted frame's decode error and the gap it
 *   leaves can land in two different samples.
 *   A change of the gateway's pid starts a new baseline (no delta across two processes). TL_HEALTH_NO_DATA_MISSES samples
 *   in a row without a usable line (tl_health_no_data) make the level CRITICAL with score 0.
 */
#ifndef TL_HEALTH_H
#define TL_HEALTH_H

#include <stddef.h>
#include <stdint.h>

#define TL_HEALTH_WINDOW 8u /* samples */
#define TL_HEALTH_ERR_PEN_PER_PERMILLE 2u
#define TL_HEALTH_ERR_PEN_MAX 60u
#define TL_HEALTH_GAP_PEN 10u
#define TL_HEALTH_RESTART_PEN 20u
#define TL_HEALTH_OVERRUN_PEN 30u
#define TL_HEALTH_OK_MIN 80
#define TL_HEALTH_DEGRADED_MIN 50
#define TL_HEALTH_HYSTERESIS 5     /* going UP a level needs the threshold + this; going down is immediate */
#define TL_HEALTH_NO_DATA_MISSES 3 /* samples in a row with no usable line: the gateway itself is gone (CRITICAL) */

typedef enum {
    TL_LEVEL_UNKNOWN = 0, /* no sample with a valid line yet */
    TL_LEVEL_OK = 1,
    TL_LEVEL_DEGRADED = 2,
    TL_LEVEL_CRITICAL = 3
} tl_level_t;

/* The numbers of one /dev/tl status line that the health score and the model use. */
typedef struct {
    uint32_t frames_ok;
    uint32_t err_total; /* sum of every err_* field */
    uint32_t seq_lost;
    uint32_t seq_unexpected;
    uint32_t alarms;
    uint32_t sender_restarts;
    uint64_t overruns;
    long pid;
    int input_err;
    int eof;
    int input_stall;
} tl_line_t;

/* Parse a status line ("key=value" tokens separated by white space). Returns 0 if frames_ok=, alarms= and input_stall= (the
 * last field of the line, so a line cut short is refused) were found, -1 otherwise. Unknown keys are ignored; other missing
 * keys are 0. Never reads past the terminating NUL. */
int tl_line_parse(const char *s, tl_line_t *out);

/* 1 if the line says the NODE is silent, as the policy's reboot rule needs it (review 2026-12-09 finding 1): input_stall=1, no
 * input error, and the gateway's reader alive (input_alive != 0; pass -1 or 1 for a line that has no input_alive= field: an
 * older gateway counts as alive). A hung reader (input_alive=0) also stalls the input but says nothing about the node. */
int tl_line_node_silent(const tl_line_t *l, long input_alive);

/* Deltas of one sample against the previous one. */
typedef struct {
    uint32_t frames;
    uint32_t err;        /* decode errors */
    uint32_t unexpected; /* seq_unexpected */
    uint32_t lost;       /* seq_lost */
    uint32_t restarts;
    uint32_t overruns;
    uint8_t empty; /* no frame at all (good or bad) arrived in this sample and the input had not ended */
} tl_hsample_t;

typedef struct {
    tl_line_t prev;
    int have_prev;
    tl_hsample_t win[TL_HEALTH_WINDOW];
    unsigned count; /* samples in the window (<= TL_HEALTH_WINDOW) */
    unsigned head;  /* index of the oldest sample when count == TL_HEALTH_WINDOW */
    int score;
    tl_level_t level;
    uint32_t level_changes;
    uint32_t samples;   /* valid samples taken */
    uint32_t baselines; /* new baselines taken because the gateway pid changed */
    unsigned no_data;   /* samples in a row without a usable line (tl_health_no_data) */
    int input_bad;      /* input_err or input_stall in the latest sample, or no data */
} tl_health_t;

void tl_health_init(tl_health_t *h);

/*
 * Add one sample. A counter below its previous value (same pid) is a 32-bit wrap: the modular difference is exact. A
 * changed pid starts a new baseline (no sample added). The first sample only sets the reference (no window entry) but already sets the level from input_err/stall.
 * Returns 1 if the level changed, else 0.
 */
int tl_health_update(tl_health_t *h, const tl_line_t *line);

/* No usable line this sample (open, read or parse failed); misses = how many in a row. From TL_HEALTH_NO_DATA_MISSES on the
 * window is cleared, score 0, level CRITICAL. Returns 1 if the level changed. */
int tl_health_no_data(tl_health_t *h, unsigned misses);

/* Window sums (for the model and the dashboard). */
typedef struct {
    uint32_t frames;
    uint32_t bad; /* max(decode errors, seq_lost) + seq_unexpected over the summed samples */
    uint32_t lost;
    uint32_t restarts;
    uint32_t overruns;
    uint32_t empty;
    uint32_t n; /* samples summed */
} tl_hsum_t;

/* Sum the newest `last` samples of the window (all of them if last >= count). */
void tl_health_sum(const tl_health_t *h, unsigned last, tl_hsum_t *out);

/* Sample i of the window, 0 = oldest. Returns NULL if i >= count. */
const tl_hsample_t *tl_health_at(const tl_health_t *h, unsigned i);

const char *tl_level_name(tl_level_t level);

#endif /* TL_HEALTH_H */
