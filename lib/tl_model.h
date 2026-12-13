/*
 * tl_model.h - tiny anomaly model: predicts that the node goes silent (a silent sample, then the input stall) within the next
 * TL_MODEL_HORIZON samples from the health window (portable C11, no QNX headers, no heap, no runtime).
 *
 * It is a logistic regression over TL_MODEL_NFEAT features, all computed from the gateway's own counters in the
 * lib/tl_health.h window (decode errors, sequence gaps, empty samples, restarts, overruns, frame counts). No battery value
 * is used. Weights are trained on the host (scripts/model/train.py) from synthetic streams with injected faults
 * (scripts/model/gen_dataset.py) and committed as lib/tl_model_weights.h. Evaluation (counts only):
 * docs/model-eval.md, produced by scripts/model/train.py.
 *
 * The model predicts; it does not restate. A failure is a silent sample (no frame in a sample period: the start of every
 * stall) or an input stall. CRITICAL health is not a failure label (it is the rule's own output from the same counters).
 * The model is only asked while no failure is on and health is OK or DEGRADED (tl_model_eligible), and it is graded on
 * whether a failure starts in the following samples, next to the rule-based alternative "health is DEGRADED".
 */
#ifndef TL_MODEL_H
#define TL_MODEL_H

#include "tl_health.h"

#define TL_MODEL_NFEAT 9u
#define TL_MODEL_HORIZON 6u /* samples ahead that a positive prediction covers */

/* Fill f[TL_MODEL_NFEAT] from the window. Every feature is a bounded count or ratio:
 *  0 bad percent over the window          5 frame-rate drop of the newest 2 samples vs. the window mean (0..1)
 *  1 bad in the newest 2 samples (log2)   6 sender restarts in the window
 *  2 bad trend: newest half - oldest half (log2, signed)
 *  3 empty samples in the window          7 1 if the ring overran in the window
 *  4 empty samples in the newest 2        8 frames lost whole (seq gaps) percent over the window */
void tl_model_features(const tl_health_t *h, float f[TL_MODEL_NFEAT]);

/* Probability 0..1 of a failure within the horizon, from features. */
float tl_model_prob(const float f[TL_MODEL_NFEAT]);

/* 1 if the model may be asked now: a full window, level OK or DEGRADED, no input stall or outage, and frames arrived in the
 * newest sample (a silence that has already begun is a failure in progress, not something to predict). */
int tl_model_eligible(const tl_health_t *h);

/* Decision threshold (from the weights header). */
float tl_model_threshold(void);

#endif /* TL_MODEL_H */
