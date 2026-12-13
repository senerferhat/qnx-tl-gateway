#define _GNU_SOURCE /* glibc: sem_clockwait, clock_gettime under -std=c11 (QNX has them without it) */
/* Host test of src/tl_wake.h (the ring's doorbell; POSIX semaphores, so it builds on the host too): the three-state
 * wake_ready word (review 2026-12-09 finding 3). */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "../src/tl_wake.h"

#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) {                                                                \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);  \
            exit(1);                                                                  \
        }                                                                             \
    } while (0)

static _Alignas(64) uint8_t g_mem[4096 + 2048];

static uint64_t mono_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

int main(void)
{
    tl_ring_t r;
    int v = -1;

    /* fresh ring: nothing set up, the consumer falls back (-1), a post is a no-op */
    CHECK(tl_ring_format(&r, g_mem, sizeof g_mem, 1024u) == TL_RING_OK);
    CHECK(atomic_load(&r.h->wake_ready) == TL_WAKE_UNSET && !tl_wake_ready(&r));
    CHECK(tl_wake_wait(&r, mono_ms() + 10u) == -1);
    tl_wake_post(&r);

    /* init: unset -> ready, the bell works (post wakes, no post times out) */
    CHECK(tl_wake_init(&r) == 0);
    CHECK(atomic_load(&r.h->wake_ready) == TL_WAKE_READY && tl_wake_ready(&r));
    CHECK(tl_wake_wait(&r, mono_ms() + 20u) == 0); /* deadline */
    tl_wake_post(&r);
    CHECK(tl_wake_wait(&r, mono_ms() + 1000u) == 1); /* bell */

    /* a second init (a take-over that finds the doorbell ready) does not touch the semaphore: a pending post survives */
    tl_wake_post(&r);
    CHECK(tl_wake_init(&r) == 0);
    CHECK(sem_getvalue(tl_wake_sem(&r), &v) == 0 && v == 1);
    CHECK(tl_wake_wait(&r, mono_ms() + 1000u) == 1);

    /* a producer killed inside the setup (word INITIALIZING): the next producer neither initialises the semaphore again nor
     * publishes it; the consumer stays on the fallback and a post stays a no-op */
    CHECK(tl_ring_format(&r, g_mem, sizeof g_mem, 1024u) == TL_RING_OK);
    atomic_store(&r.h->wake_ready, TL_WAKE_INITIALIZING);
    CHECK(tl_wake_init(&r) == EINPROGRESS);
    CHECK(atomic_load(&r.h->wake_ready) == TL_WAKE_INITIALIZING && !tl_wake_ready(&r));
    CHECK(tl_wake_wait(&r, mono_ms() + 10u) == -1);
    tl_wake_post(&r);
    CHECK(!tl_wake_ready(&r));

    /* a re-formatted ring starts again from unset */
    CHECK(tl_ring_format(&r, g_mem, sizeof g_mem, 1024u) == TL_RING_OK);
    CHECK(atomic_load(&r.h->wake_ready) == TL_WAKE_UNSET && tl_wake_init(&r) == 0 && tl_wake_ready(&r));

    printf("test_tl_wake: ready after init, a second init leaves the semaphore alone, INITIALIZING is never re-initialised\n");
    return 0;
}
