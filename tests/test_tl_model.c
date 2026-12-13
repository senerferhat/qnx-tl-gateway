/* Host tests of lib/tl_model (features, eligibility, probability against a reference) and lib/tl_track (live grading, and
 * agreement with the training grader's rule in scripts/model/train.py). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tl_health.h"
#include "tl_model.h"
#include "tl_model_weights.h"
#include "tl_track.h"

#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) {                                                                \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);  \
            exit(1);                                                                  \
        }                                                                             \
    } while (0)
#define NEAR(a, b, tol) ((a) - (b) < (tol) && (b) - (a) < (tol))

static void feed(tl_health_t *h, uint32_t *f, uint32_t per, uint32_t *errs, uint32_t err_step)
{
    tl_line_t l;

    memset(&l, 0, sizeof l);
    *f += per;
    *errs += err_step;
    l.frames_ok = *f;
    l.err_total = *errs;
    l.seq_lost = *errs;
    (void)tl_health_update(h, &l);
}

/* Reference e^x in double, independent of lib/tl_model.c: e^x = (e^(x/2^20))^(2^20), series to 8 terms. */
static double ref_exp(double x)
{
    double y = x / 1048576.0;
    double t = 1.0, term = 1.0;

    for (int k = 1; k <= 8; k++) {
        term *= y / k;
        t += term;
    }
    for (int i = 0; i < 20; i++) {
        t *= t;
    }
    return t;
}

static double ref_prob(const float f[TL_MODEL_NFEAT])
{
    double z = TL_MODEL_BIAS;

    for (unsigned i = 0; i < TL_MODEL_NFEAT; i++) {
        z += (double)k_tl_model_w[i] * ((double)f[i] - (double)k_tl_model_mean[i]) / (double)k_tl_model_scale[i];
    }
    return 1.0 / (1.0 + ref_exp(-z));
}

static void test_features_and_eligibility(void)
{
    tl_health_t h;
    float x[TL_MODEL_NFEAT];
    uint32_t f = 0, e = 0;

    tl_health_init(&h);
    CHECK(!tl_model_eligible(&h));
    for (unsigned i = 0; i < TL_HEALTH_WINDOW; i++) {
        feed(&h, &f, 52, &e, 0);
    }
    CHECK(!tl_model_eligible(&h)); /* the first sample only set the reference: the window is not full yet */
    feed(&h, &f, 52, &e, 0);
    CHECK(h.count == TL_HEALTH_WINDOW && h.level == TL_LEVEL_OK && tl_model_eligible(&h));
    tl_model_features(&h, x);
    for (unsigned i = 0; i < TL_MODEL_NFEAT; i++) {
        CHECK(x[i] == 0.0f); /* a clean steady link: every feature is 0 */
    }
    CHECK(tl_model_prob(x) < tl_model_threshold());

    /* one sample of 46 frames with 8 bad ones: DEGRADED, still eligible */
    feed(&h, &f, 46, &e, 8);
    CHECK(h.level == TL_LEVEL_DEGRADED);
    CHECK(tl_model_eligible(&h));
    CHECK(!tl_track_failure_now(&h)); /* DEGRADED is not a failure */
    tl_model_features(&h, x);
    /* window: 7 x 52 + 46 = 410 frames, bad 8 */
    CHECK(NEAR(x[0], 100.0f * 8.0f / 418.0f, 1e-3f));
    CHECK(NEAR(x[1], 3.125f, 1e-4f)); /* lg(8): 9 -> 1.125 after 3 halvings */
    CHECK(NEAR(x[2], 3.125f, 1e-4f)); /* all 8 bad in the newest half */
    CHECK(x[3] == 0.0f && x[4] == 0.0f && x[6] == 0.0f && x[7] == 0.0f);
    CHECK(NEAR(x[5], 1.0f - 49.0f / 51.25f, 1e-4f)); /* newest 2 samples 49 per sample vs window mean 51.25 */
    CHECK(NEAR(x[8], 100.0f * 8.0f / 418.0f, 1e-3f));

    /* a silent sample: a failure, and the model is not asked */
    feed(&h, &f, 0, &e, 0);
    CHECK(tl_track_failure_now(&h));
    CHECK(!tl_model_eligible(&h));
}

static void test_prob_reference(void)
{
    float x[TL_MODEL_NFEAT];

    srand(3);
    for (unsigned n = 0; n < 20000; n++) {
        for (unsigned i = 0; i < TL_MODEL_NFEAT; i++) {
            x[i] = k_tl_model_mean[i] + k_tl_model_scale[i] * ((float)(rand() % 2001) / 250.0f - 4.0f);
        }
        {
            float p = tl_model_prob(x);
            double r = ref_prob(x);

            CHECK(p >= 0.0f && p <= 1.0f);
            CHECK(NEAR((double)p, r, 2e-3));
        }
    }
    for (unsigned i = 0; i < TL_MODEL_NFEAT; i++) {
        x[i] = 1e30f;
    }
    CHECK(tl_model_prob(x) >= 0.0f && tl_model_prob(x) <= 1.0f);
    for (unsigned i = 0; i < TL_MODEL_NFEAT; i++) {
        x[i] = -1e30f;
    }
    CHECK(tl_model_prob(x) >= 0.0f && tl_model_prob(x) <= 1.0f);
}

static void test_failure_now(void)
{
    tl_health_t h;
    tl_line_t l;

    tl_health_init(&h);
    CHECK(!tl_track_failure_now(&h));
    memset(&l, 0, sizeof l);
    l.frames_ok = 10;
    l.input_stall = 1;
    (void)tl_health_update(&h, &l);
    CHECK(tl_track_failure_now(&h));
}

static void test_track_basic(void)
{
    tl_track_t t;

    tl_track_init(&t);
    CHECK(tl_track_update(&t, 0, 0, 100) == TL_TRACK_NONE);
    CHECK(tl_track_update(&t, 1, 0, 152) == TL_TRACK_WARN);
    CHECK(tl_track_update(&t, 1, 0, 204) == TL_TRACK_NONE); /* same episode */
    CHECK(tl_track_update(&t, 0, 0, 256) == TL_TRACK_NONE);
    CHECK(tl_track_update(&t, 0, 1, 256) == TL_TRACK_ONSET);
    CHECK(t.onsets == 1 && t.onsets_warned == 1 && t.last_warned == 1);
    CHECK(t.last_lead_frames == 256u - 152u);
    CHECK(tl_track_update(&t, 1, 1, 256) == TL_TRACK_NONE); /* failing: no warning counted */
    CHECK(t.warnings == 1 && t.false_warnings == 0);

    tl_track_init(&t);
    CHECK(tl_track_update(&t, 1, 0, 0) == TL_TRACK_WARN);
    for (unsigned i = 0; i < TL_MODEL_HORIZON; i++) {
        CHECK(tl_track_update(&t, 0, 0, 0) == TL_TRACK_NONE); /* still inside the warning's horizon */
    }
    CHECK(tl_track_update(&t, 0, 0, 0) == TL_TRACK_FALSE);
    CHECK(tl_track_update(&t, 0, 1, 0) == TL_TRACK_ONSET && t.last_warned == 0);
    /* lead wraps modulo 2^32 */
    tl_track_init(&t);
    (void)tl_track_update(&t, 1, 0, 0xFFFFFFF0u);
    (void)tl_track_update(&t, 0, 1, 0x10u);
    CHECK(t.last_warned == 1 && t.last_lead_frames == 0x20u);

    /* gateway restart: totals kept, history dropped, a failure already on is not a new onset */
    tl_track_init(&t);
    (void)tl_track_update(&t, 1, 0, 100);
    (void)tl_track_update(&t, 0, 1, 150);
    CHECK(t.onsets == 1 && t.onsets_warned == 1 && t.warnings == 1);
    (void)tl_track_update(&t, 1, 0, 200); /* a new warning, then the restart */
    tl_track_rebase(&t, 1);
    CHECK(t.onsets == 1 && t.onsets_warned == 1 && t.warnings == 2);
    CHECK(tl_track_update(&t, 0, 1, 5) == TL_TRACK_NONE); /* still the same silence */
    CHECK(tl_track_update(&t, 0, 0, 60) == TL_TRACK_NONE);
    CHECK(tl_track_update(&t, 0, 1, 60) == TL_TRACK_ONSET && t.last_warned == 0); /* pre-restart warning forgotten */
    CHECK(t.onsets == 2);
}

/* The live grader must count warned onsets exactly as scripts/model/train.py grade() does: an onset (failure now, not
 * the sample before) is warned if any sample in [t - HORIZON, t) warned; warnings are only possible while not failing
 * (train.py only predicts on eligible samples, which exclude failures). Lead: from the oldest such warning. */
static void test_track_matches_training_rule(void)
{
    enum { N = 4000 };
    static int warn[N], fail[N];
    static uint32_t frames[N];
    tl_track_t t;

    srand(5);
    for (unsigned round = 0; round < 50; round++) {
        unsigned ref_onsets = 0, ref_warned = 0;
        uint32_t fr = 0;

        for (int i = 0; i < N; i++) {
            /* runs of failure and of quiet, warnings sprinkled */
            fail[i] = (i > 0 && fail[i - 1]) ? (rand() % 4 != 0) : (rand() % 25 == 0);
            warn[i] = !fail[i] && (rand() % (2 + (int)(round % 7)) == 0);
            fr += fail[i] ? 0u : (uint32_t)(rand() % 60);
            frames[i] = fr;
        }
        tl_track_init(&t);
        for (int i = 0; i < N; i++) {
            unsigned ev = tl_track_update(&t, warn[i], fail[i], frames[i]);

            if (fail[i] && (i == 0 || !fail[i - 1])) {
                int first = -1;

                ref_onsets++;
                for (int k = (i >= (int)TL_MODEL_HORIZON) ? i - (int)TL_MODEL_HORIZON : 0; k < i; k++) {
                    if (warn[k]) {
                        first = k;
                        break;
                    }
                }
                CHECK(ev & TL_TRACK_ONSET);
                CHECK(t.last_warned == (first >= 0));
                if (first >= 0) {
                    ref_warned++;
                    CHECK(t.last_lead_frames == frames[i] - frames[first]);
                }
            }
        }
        CHECK(t.onsets == ref_onsets && t.onsets_warned == ref_warned);
        CHECK(t.false_warnings <= t.warnings);
    }
}

int main(void)
{
    test_features_and_eligibility();
    test_prob_reference();
    test_failure_now();
    test_track_basic();
    test_track_matches_training_rule();
    puts("test_tl_model: all passed");
    return 0;
}
