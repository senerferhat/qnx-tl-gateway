/* tl_track.c - see tl_track.h. */
#include "tl_track.h"

#include <string.h>

void tl_track_init(tl_track_t *t)
{
    memset(t, 0, sizeof *t);
}

unsigned tl_track_update(tl_track_t *t, int warn, int failure_now, uint32_t frames_ok)
{
    unsigned ev = TL_TRACK_NONE;

    if (t->episode_open && t->age <= TL_MODEL_HORIZON) {
        t->age++;
    }
    if (failure_now && !t->fail_prev) {
        t->onsets++;
        t->last_warned = 0;
        /* warned = a warning in the previous TL_MODEL_HORIZON samples (scripts/model/train.py grade()); lead from the
         * oldest of them. Slot hist_pos is the oldest. */
        for (unsigned k = 0; k < TL_MODEL_HORIZON; k++) {
            unsigned i = (unsigned)((t->hist_pos + k) % TL_MODEL_HORIZON);

            if (t->hist_warn[i]) {
                t->last_lead_frames = frames_ok - t->hist_frames[i]; /* modular: frames_ok wraps */
                t->last_warned = 1;
                break;
            }
        }
        if (t->last_warned) {
            t->onsets_warned++;
            t->episode_open = 0; /* the episode came true: not a false warning */
        }
        ev |= TL_TRACK_ONSET;
    }
    if (t->episode_open && t->age > TL_MODEL_HORIZON) {
        t->false_warnings++;
        t->episode_open = 0;
        ev |= TL_TRACK_FALSE;
    }
    warn = warn && !failure_now;
    t->hist_frames[t->hist_pos] = frames_ok;
    t->hist_warn[t->hist_pos] = (uint8_t)(warn != 0);
    t->hist_pos = (t->hist_pos + 1u) % TL_MODEL_HORIZON;
    if (warn) {
        if (!t->episode_open) {
            t->episode_open = 1;
            t->warnings++;
            ev |= TL_TRACK_WARN;
        }
        t->age = 0;
    }
    t->fail_prev = (uint8_t)(failure_now != 0);
    return ev;
}

void tl_track_rebase(tl_track_t *t, int failure_now)
{
    memset(t->hist_frames, 0, sizeof t->hist_frames);
    memset(t->hist_warn, 0, sizeof t->hist_warn);
    t->hist_pos = 0;
    t->episode_open = 0;
    t->age = 0;
    t->fail_prev = (uint8_t)(failure_now != 0);
}

int tl_track_failure_now(const tl_health_t *h)
{
    const tl_hsample_t *newest;

    if (h->input_bad) {
        return 1; /* input stall, input outage, or no data from the gateway (tl_health_no_data) */
    }
    newest = tl_health_at(h, h->count - 1u);
    return newest != NULL && newest->empty;
}
