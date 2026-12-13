/* tl_model.c - see tl_model.h. */
#include "tl_model.h"

#include "tl_model_weights.h"

/* log2(1 + x) for counts, without libm's log2 (keeps the host and target results identical enough and avoids -lm issues). */
static float lg(float x)
{
    float r = 0.0f;
    float v = 1.0f + x;

    while (v >= 2.0f) {
        v *= 0.5f;
        r += 1.0f;
    }
    /* v in [1, 2): linear interpolation of log2 is within 0.09 of the true value, enough for a feature */
    return r + (v - 1.0f);
}

void tl_model_features(const tl_health_t *h, float f[TL_MODEL_NFEAT])
{
    tl_hsum_t all;
    tl_hsum_t recent;
    tl_hsum_t newest_half;
    unsigned half = h->count / 2u;
    float total;
    float mean;
    float newer_bad;

    tl_health_sum(h, TL_HEALTH_WINDOW, &all);
    tl_health_sum(h, 2u, &recent);
    tl_health_sum(h, half, &newest_half); /* the oldest half is all - newest half */
    newer_bad = (float)newest_half.bad;
    total = (float)all.frames + (float)all.bad;

    f[0] = (total > 0.0f) ? 100.0f * (float)all.bad / total : 0.0f;
    f[1] = lg((float)recent.bad);
    f[2] = lg(newer_bad) - lg((float)all.bad - newer_bad);
    f[3] = (float)all.empty;
    f[4] = (float)recent.empty;
    mean = (all.n > 0u) ? (float)all.frames / (float)all.n : 0.0f;
    if (mean > 0.0f && recent.n > 0u) {
        float drop = 1.0f - ((float)recent.frames / (float)recent.n) / mean;

        f[5] = (drop < 0.0f) ? 0.0f : (drop > 1.0f) ? 1.0f : drop;
    } else {
        f[5] = 0.0f;
    }
    f[6] = (float)all.restarts;
    f[7] = (all.overruns > 0u) ? 1.0f : 0.0f;
    total = (float)all.frames + (float)all.lost;
    f[8] = (total > 0.0f) ? 100.0f * (float)all.lost / total : 0.0f;
}

/* e^x for |x| <= 30 without libm: e^x = (e^(x/64))^64, e^(x/64) by a 6-term Taylor series (|x/64| < 0.47). */
static float expo(float x)
{
    float y = x / 64.0f;
    float t = 1.0f + y * (1.0f + y / 2.0f * (1.0f + y / 3.0f * (1.0f + y / 4.0f * (1.0f + y / 5.0f * (1.0f + y / 6.0f)))));

    for (int i = 0; i < 6; i++) {
        t *= t;
    }
    return t;
}

float tl_model_prob(const float f[TL_MODEL_NFEAT])
{
    float z = TL_MODEL_BIAS;

    for (unsigned i = 0; i < TL_MODEL_NFEAT; i++) {
        float x = (f[i] - k_tl_model_mean[i]) / k_tl_model_scale[i];

        z += k_tl_model_w[i] * x;
    }
    if (z > 30.0f) {
        z = 30.0f;
    } else if (z < -30.0f) {
        z = -30.0f;
    }
    return 1.0f / (1.0f + expo(-z));
}

int tl_model_eligible(const tl_health_t *h)
{
    const tl_hsample_t *newest = tl_health_at(h, h->count - 1u);

    return h->count == TL_HEALTH_WINDOW && newest != NULL && !newest->empty && !h->input_bad &&
           (h->level == TL_LEVEL_OK || h->level == TL_LEVEL_DEGRADED);
}

float tl_model_threshold(void)
{
    return TL_MODEL_THRESHOLD;
}
