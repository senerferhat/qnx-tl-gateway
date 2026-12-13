/*
 * tl_wake.h - the ring's doorbell (QNX programs only): tl_rx rings it, tl_gw sleeps on it.
 *
 * The object is an unnamed POSIX semaphore with pshared = 1, placed in the ring header's opaque wake area
 * (lib/tl_ring.h, TL_RING_WAKE_SIZE), i.e. inside the shared memory object both processes map. Its published state is the
 * three-valued word wake_ready (TL_WAKE_*, below).
 *
 * Why a semaphore in shared memory, and not a pulse or a condvar:
 *  - a pulse needs the consumer's channel and process id; both change when slm restarts tl_gw, and the producer would have
 *    to look them up and reconnect; a semaphore in the ring needs no identity at all;
 *  - a process-shared condvar needs a mutex in shared memory; a process killed while holding it (the gate kills tl_gw and
 *    tl_rx on purpose) leaves it locked for the other side; sem_post / sem_clockwait hold no lock between calls;
 *  - posts are capped at a count of 1 (sem_getvalue before sem_post), so a producer far ahead of a stopped consumer cannot
 *    grow the count; the consumer re-reads the ring after every wake, so one post for many writes loses nothing.
 * The consumer still wakes at deadlines it computes (stall threshold, idle flush, producer liveness): those are timeouts,
 * not polling for data.
 *
 * QNX API evidence (local doc library <qnx-doc-library>/, BlackBerry copyright, read only; pages are cited, not copied):
 *   sem_init       com.qnx.doc.neutrino.lib_ref/topic/s/sem_init.md (pshared nonzero: shared between processes via a
 *                  shared mapping)
 *   sem_post       com.qnx.doc.neutrino.lib_ref/topic/s/sem_post.md
 *   sem_getvalue   com.qnx.doc.neutrino.lib_ref/topic/s/sem_getvalue.md
 *   sem_clockwait  com.qnx.doc.neutrino.lib_ref/topic/s/sem_clockwait.md (CLOCK_MONOTONIC, absolute time; EINTR,
 *                  ETIMEDOUT)
 */
#ifndef TL_WAKE_H
#define TL_WAKE_H

#include <errno.h>
#include <semaphore.h>
#include <stdint.h>
#include <time.h>

#include "tl_ring.h"

_Static_assert(sizeof(sem_t) <= TL_RING_WAKE_SIZE, "sem_t does not fit the ring's wake area");
_Static_assert(_Alignof(sem_t) <= 16, "sem_t needs more alignment than the ring's wake area has");

static inline sem_t *tl_wake_sem(tl_ring_t *r)
{
    return (sem_t *)(void *)r->h->wake;
}

/* The wake_ready word has three states (review 2026-12-09 finding 3): a producer killed after sem_init and before the
 * publish must not leave a live semaphore that the next producer initialises a second time (POSIX leaves sem_init on an
 * initialised semaphore undefined; sem_init.md). UNSET: nothing; INITIALIZING: one producer is inside sem_init (or died
 * there); READY: the semaphore is initialised and published (release store after sem_init returned). A consumer touches the
 * semaphore only in READY. */
#define TL_WAKE_UNSET 0u
#define TL_WAKE_READY 1u
#define TL_WAKE_INITIALIZING 2u

/* Producer, after tl_ring_format (or when a take-over finds no doorbell): set up the semaphore, then publish it. Returns 0
 * (READY, also if it already was), an errno if sem_init failed (back to UNSET), or EINPROGRESS if the word says INITIALIZING:
 * an earlier producer died inside the setup, so the semaphore's state is unknown; it is NOT initialised again and the
 * consumer stays on its short-sleep fallback for the life of this ring. */
static inline int tl_wake_init(tl_ring_t *r)
{
    uint32_t expected = TL_WAKE_UNSET;

    if (atomic_compare_exchange_strong_explicit(&r->h->wake_ready, &expected, TL_WAKE_INITIALIZING, memory_order_acq_rel,
                                                memory_order_acquire)) {
        if (sem_init(tl_wake_sem(r), 1, 0) != 0) {
            int err = errno;

            atomic_store_explicit(&r->h->wake_ready, TL_WAKE_UNSET, memory_order_release);
            return err;
        }
        atomic_store_explicit(&r->h->wake_ready, TL_WAKE_READY, memory_order_release);
        return 0;
    }
    return (expected == TL_WAKE_READY) ? 0 : EINPROGRESS;
}

static inline int tl_wake_ready(tl_ring_t *r)
{
    return atomic_load_explicit(&r->h->wake_ready, memory_order_acquire) == TL_WAKE_READY;
}

/* Producer: ring the bell (after a write or a state change). The sem_getvalue check keeps the count at about one; its
 * page calls it a debugging aid whose value can change at any time, so the bound does not rest on it alone: the consumer
 * drains every pending post when it wakes (tl_wake_wait), so the count stays bounded by the posts between two wakes. */
static inline void tl_wake_post(tl_ring_t *r)
{
    int v = 0;

    if (!tl_wake_ready(r)) {
        return;
    }
    if (sem_getvalue(tl_wake_sem(r), &v) == 0 && v > 0) {
        return;
    }
    (void)sem_post(tl_wake_sem(r));
}

/* Consumer: sleep until the bell rings or CLOCK_MONOTONIC reaches due_ms. Returns 1 if woken by the bell (pending posts
 * are drained with sem_trywait: one wake reads everything), 0 on the deadline (ETIMEDOUT), 2 on a signal (EINTR); -1 if
 * the doorbell is not set up yet or the wait failed otherwise (EINVAL: a broken semaphore would otherwise return at once
 * for ever): the caller then sleeps briefly instead of spinning.
 * sem_trywait: com.qnx.doc.neutrino.lib_ref/topic/s/sem_trywait.md */
static inline int tl_wake_wait(tl_ring_t *r, uint64_t due_ms)
{
    struct timespec ts;

    if (!tl_wake_ready(r)) {
        return -1;
    }
    ts.tv_sec = (time_t)(due_ms / 1000u);
    ts.tv_nsec = (long)(due_ms % 1000u) * 1000000L;
    if (sem_clockwait(tl_wake_sem(r), CLOCK_MONOTONIC, &ts) == 0) {
        while (sem_trywait(tl_wake_sem(r)) == 0) {
        }
        return 1;
    }
    if (errno == ETIMEDOUT) {
        return 0;
    }
    if (errno == EINTR) {
        return 2; /* the caller re-checks everything; not counted as a deadline */
    }
    return -1;
}

#endif /* TL_WAKE_H */
