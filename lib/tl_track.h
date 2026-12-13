/*
 * tl_track.h - grades the model's warnings against what happened next, live (portable C11, no QNX headers, no heap).
 *
 * tl_policy feeds every sample: whether the model warned, whether a failure is on now (tl_track_failure_now: a silent
 * newest sample, an input stall or outage, or no data from the gateway - the same definition as the training labels in
 * scripts/model/train.py; CRITICAL health is NOT a failure, it is the rule's own output) and the gateway's frames_ok. Events, so every model alarm is logged next to the ground truth:
 *  - TL_TRACK_WARN: a warning episode starts (rising edge of warn while no episode is open)
 *  - TL_TRACK_ONSET: a failure starts. It is "warned" if the last warning sample was 1..TL_MODEL_HORIZON samples before it
 *    (the training label's window); lead_frames = frames_ok now - frames_ok at the first warning within those
 *    TL_MODEL_HORIZON samples (as scripts/model/train.py counts it).
 *  - TL_TRACK_FALSE: an open warning episode went TL_MODEL_HORIZON samples past its last warning with no failure.
 * Counts: warnings (episodes), onsets, onsets_warned, false_warnings.
 */
#ifndef TL_TRACK_H
#define TL_TRACK_H

#include <stdint.h>

#include "tl_health.h"
#include "tl_model.h"

typedef enum {
    TL_TRACK_NONE = 0,
    TL_TRACK_WARN = 1,
    TL_TRACK_ONSET = 2,
    TL_TRACK_FALSE = 4
} tl_track_event_t;

typedef struct {
    uint32_t warnings;       /* warning episodes */
    uint32_t onsets;         /* failure onsets */
    uint32_t onsets_warned;  /* onsets with a warning 1..TL_MODEL_HORIZON samples before them */
    uint32_t false_warnings; /* episodes that ran out without a failure (an episode: warnings with gaps of at most
                              * TL_MODEL_HORIZON samples; it ends true at the first warned onset) */
    uint32_t last_lead_frames;
    uint8_t last_warned;     /* the last onset was warned */
    /* internal */
    uint8_t fail_prev;
    uint8_t episode_open;
    uint32_t age;               /* samples since the episode's last warning sample */
    uint32_t hist_frames[TL_MODEL_HORIZON]; /* frames_ok of the last TL_MODEL_HORIZON samples (ring) */
    uint8_t hist_warn[TL_MODEL_HORIZON];    /* whether each of them warned */
    uint32_t hist_pos;                      /* next slot */
} tl_track_t;

void tl_track_init(tl_track_t *t);

/* One sample. Returns an OR of tl_track_event_t bits. */
unsigned tl_track_update(tl_track_t *t, int warn, int failure_now, uint32_t frames_ok);

/* The gateway restarted (new pid, so frames_ok starts again): forget the per-process history (warnings in the horizon,
 * the open episode) but keep the running totals; failure_now is the state the next update compares against, so a
 * failure that was already on is not counted again. */
void tl_track_rebase(tl_track_t *t, int failure_now);

/* The failure definition shared with training: 1 if input_err, input_stall or no data is set, else 1 if the newest window
 * sample is empty, else 0 (also 0 while the window is empty and none of those is set). */
int tl_track_failure_now(const tl_health_t *h);

#endif /* TL_TRACK_H */
