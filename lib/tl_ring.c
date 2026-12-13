/* tl_ring.c - see tl_ring.h. */
#include "tl_ring.h"

#include <string.h>

static uint32_t fnv1a(uint32_t h, const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

static uint32_t slot_check(uint64_t pos, uint32_t len, const uint8_t *blob)
{
    uint8_t b[12];
    uint32_t h = 2166136261u;

    for (unsigned i = 0; i < 8u; i++) {
        b[i] = (uint8_t)(pos >> (8u * i));
    }
    for (unsigned i = 0; i < 4u; i++) {
        b[8u + i] = (uint8_t)(len >> (8u * i));
    }
    h = fnv1a(h, b, sizeof b);
    return fnv1a(h, blob, len);
}

static int pow2_ok(uint32_t n)
{
    return n >= TL_RING_MIN_DATA && (n & (n - 1u)) == 0u;
}

size_t tl_ring_hdr_size(void)
{
    return (sizeof(tl_ring_hdr_t) + TL_RING_HDR_ALIGN - 1u) & ~(size_t)(TL_RING_HDR_ALIGN - 1u);
}

size_t tl_ring_mem_size(uint32_t data_size)
{
    if (!pow2_ok(data_size)) {
        return 0;
    }
    return tl_ring_hdr_size() + data_size;
}

int tl_ring_format(tl_ring_t *r, void *mem, size_t mem_len, uint32_t data_size)
{
    tl_ring_hdr_t *h = (tl_ring_hdr_t *)mem;
    size_t need = tl_ring_mem_size(data_size);

    if (need == 0u || mem_len < need) {
        return TL_RING_ESIZE;
    }
    atomic_store_explicit(&h->magic, 0u, memory_order_relaxed);
    h->version = TL_RING_VERSION;
    h->hdr_size = (uint32_t)tl_ring_hdr_size();
    h->data_size = data_size;
    atomic_store_explicit(&h->write_pos, 0u, memory_order_relaxed);
    atomic_store_explicit(&h->commit_pos, 0u, memory_order_relaxed);
    atomic_store_explicit(&h->overruns, 0u, memory_order_relaxed);
    atomic_store_explicit(&h->overrun_bytes, 0u, memory_order_relaxed);
    atomic_store_explicit(&h->eof, 0u, memory_order_relaxed);
    atomic_store_explicit(&h->ckpt_gen, 0u, memory_order_relaxed);
    atomic_store_explicit(&h->resumes, 0u, memory_order_relaxed);
    atomic_store_explicit(&h->input_err, 0u, memory_order_relaxed);
    atomic_store_explicit(&h->owner, 0u, memory_order_relaxed);
    atomic_store_explicit(&h->producer_restarts, 0u, memory_order_relaxed);
    atomic_store_explicit(&h->producer, 0u, memory_order_relaxed);
    atomic_store_explicit(&h->producer_beat, 0u, memory_order_relaxed);
    atomic_store_explicit(&h->wake_ready, 0u, memory_order_relaxed);
    atomic_store_explicit(&h->producer_beat_ms, 0u, memory_order_relaxed);
    atomic_store_explicit(&h->owner_gen, 0u, memory_order_relaxed);
    memset(h->wake, 0, sizeof h->wake);
    memset(h->slot, 0, sizeof h->slot);
    atomic_store_explicit(&h->side_gen, 0u, memory_order_relaxed);
    memset(h->side, 0, sizeof h->side);
    /* Everything above happens-before a consumer's acquire load that sees the magic. */
    atomic_store_explicit(&h->magic, TL_RING_MAGIC, memory_order_release);

    r->h = h;
    r->data = (uint8_t *)mem + h->hdr_size;
    r->size = data_size;
    return TL_RING_OK;
}

int tl_ring_attach(tl_ring_t *r, void *mem, size_t mem_len)
{
    tl_ring_hdr_t *h = (tl_ring_hdr_t *)mem;

    if (mem_len < tl_ring_hdr_size()) {
        return TL_RING_ESIZE;
    }
    if (atomic_load_explicit(&h->magic, memory_order_acquire) != TL_RING_MAGIC) {
        return TL_RING_EMAGIC;
    }
    if (h->version != TL_RING_VERSION) {
        return TL_RING_EVERSION;
    }
    if (h->hdr_size != tl_ring_hdr_size() || !pow2_ok(h->data_size) || mem_len < (size_t)h->hdr_size + h->data_size) {
        return TL_RING_ESIZE;
    }
    if (atomic_load_explicit(&h->commit_pos, memory_order_acquire) >
        atomic_load_explicit(&h->write_pos, memory_order_acquire)) {
        return TL_RING_ESIZE; /* inconsistent positions: treat as a damaged header */
    }
    r->h = h;
    r->data = (uint8_t *)mem + h->hdr_size;
    r->size = h->data_size;
    return TL_RING_OK;
}

void tl_ring_set_producer(tl_ring_t *r, uint32_t me)
{
    atomic_store_explicit(&r->h->producer, me, memory_order_release);
}

int tl_ring_reattach(tl_ring_t *r, void *mem, size_t mem_len, uint32_t data_size, uint32_t expected, uint32_t me,
                     uint32_t *holder)
{
    tl_ring_t t;
    uint32_t cur = expected;
    int rc = tl_ring_attach(&t, mem, mem_len);

    if (holder != NULL) {
        *holder = 0u;
    }
    if (rc != TL_RING_OK) {
        return rc;
    }
    if (t.size != data_size) {
        return TL_RING_ESIZE;
    }
    if (atomic_load_explicit(&t.h->eof, memory_order_acquire) != 0u) {
        return TL_RING_EEOF;
    }
    if (!atomic_compare_exchange_strong_explicit(&t.h->producer, &cur, me, memory_order_acq_rel, memory_order_acquire)) {
        if (holder != NULL) {
            *holder = cur;
        }
        return TL_RING_EBUSY;
    }
    /* The positions were written by the earlier producer, another process. An acquire load of write_pos synchronizes with
     * its last release store, so this producer's later relaxed loads of write_pos and overrun_bytes are not older than
     * what it published (review 2026-12-08: weakly ordered cores, the aarch64le build). */
    (void)atomic_load_explicit(&t.h->write_pos, memory_order_acquire);
    atomic_fetch_add_explicit(&t.h->producer_restarts, 1u, memory_order_relaxed);
    *r = t;
    return TL_RING_OK;
}

int tl_producer_fresh(uint64_t beat_ms, uint64_t now_ms)
{
    if (beat_ms == 0u) {
        return 0;
    }
    return (now_ms <= beat_ms) ? (beat_ms - now_ms <= TL_PRODUCER_AHEAD_MS) : (now_ms - beat_ms < TL_PRODUCER_FRESH_MS);
}

int tl_stall_threshold_ok(uint32_t stall_ms)
{
    return stall_ms == 0u || stall_ms > TL_PRODUCER_FRESH_MS;
}

void tl_ring_beat(tl_ring_t *r)
{
    atomic_fetch_add_explicit(&r->h->producer_beat, 1u, memory_order_relaxed);
}

uint32_t tl_ring_producer_beat(const tl_ring_t *r)
{
    return atomic_load_explicit(&r->h->producer_beat, memory_order_acquire);
}

void tl_ring_beat_at(tl_ring_t *r, uint64_t now_ms)
{
    atomic_store_explicit(&r->h->producer_beat_ms, now_ms, memory_order_relaxed);
    /* release: a consumer that sees this count (acquire in tl_ring_producer_beat) sees this stamp or a newer one */
    atomic_fetch_add_explicit(&r->h->producer_beat, 1u, memory_order_release);
}

uint64_t tl_ring_producer_beat_ms(const tl_ring_t *r)
{
    return atomic_load_explicit(&r->h->producer_beat_ms, memory_order_relaxed);
}

uint32_t tl_ring_producer_restarts(const tl_ring_t *r)
{
    return atomic_load_explicit(&r->h->producer_restarts, memory_order_relaxed);
}

uint64_t tl_ring_consumed(const tl_ring_t *r)
{
    return atomic_load_explicit(&r->h->write_pos, memory_order_acquire) +
           atomic_load_explicit(&r->h->overrun_bytes, memory_order_relaxed);
}

size_t tl_ring_free(const tl_ring_t *r)
{
    /* The producer is the only writer of write_pos, so a relaxed load of its own value is enough (after a take-over,
     * tl_ring_reattach made the earlier producer's value visible with an acquire load). */
    uint64_t w = atomic_load_explicit(&r->h->write_pos, memory_order_relaxed);
    uint64_t c = atomic_load_explicit(&r->h->commit_pos, memory_order_acquire);
    uint64_t used = w - c;

    return (used >= r->size) ? 0u : (size_t)(r->size - used);
}

size_t tl_ring_write(tl_ring_t *r, const uint8_t *p, size_t n)
{
    uint64_t w = atomic_load_explicit(&r->h->write_pos, memory_order_relaxed);
    size_t room = tl_ring_free(r);
    size_t take = (n < room) ? n : room;
    size_t idx = (size_t)(w & (r->size - 1u));
    size_t first = r->size - idx;

    if (first > take) {
        first = take;
    }
    memcpy(r->data + idx, p, first);
    memcpy(r->data, p + first, take - first);
    /* Release: the bytes are visible before the new write position. */
    atomic_store_explicit(&r->h->write_pos, w + take, memory_order_release);
    if (take < n) {
        /* Release: a consumer that sees the new count (acquire, tl_ring_overruns) also sees the write position stored
         * above, which lies at or after the dropped bytes (the overrun latch in tl_gw relies on it). */
        atomic_fetch_add_explicit(&r->h->overruns, 1u, memory_order_release);
        atomic_fetch_add_explicit(&r->h->overrun_bytes, (uint64_t)(n - take), memory_order_relaxed);
    }
    return take;
}

void tl_ring_owner_beat(tl_ring_t *r)
{
    atomic_fetch_add_explicit(&r->h->owner_gen, 1u, memory_order_release);
}

uint32_t tl_ring_owner_gen(const tl_ring_t *r)
{
    return atomic_load_explicit(&r->h->owner_gen, memory_order_acquire);
}

int tl_claim_decide(tl_claim_watch_t *w, uint32_t owner, uint32_t gen, int pid_exists)
{
    if (owner == 0u || !pid_exists) {
        w->seen = 0;
        return 0; /* nobody, or the owner's process is gone */
    }
    if (w->seen && w->owner == owner && w->gen == gen) {
        w->same++;
    } else {
        w->seen = 1;
        w->owner = owner;
        w->gen = gen;
        w->same = 0u;
    }
    return w->same < TL_CLAIM_STALE_POLLS;
}

uint32_t tl_ring_owner(const tl_ring_t *r)
{
    return atomic_load_explicit(&r->h->owner, memory_order_acquire);
}

int tl_ring_claim(tl_ring_t *r, uint32_t expected, uint32_t me)
{
    /* atomic_compare_exchange_strong: com.qnx.doc.neutrino.prog/topic/freedom_Atomic_operations.md (C11 list) */
    return atomic_compare_exchange_strong(&r->h->owner, &expected, me) ? 1 : 0;
}

void tl_ring_set_input_err(tl_ring_t *r, int err)
{
    atomic_store_explicit(&r->h->input_err, (uint32_t)err, memory_order_release);
}

int tl_ring_input_err(const tl_ring_t *r)
{
    return (int)atomic_load_explicit(&r->h->input_err, memory_order_acquire);
}

void tl_ring_set_eof(tl_ring_t *r)
{
    atomic_store_explicit(&r->h->eof, 1u, memory_order_release);
}

size_t tl_ring_read(const tl_ring_t *r, uint64_t pos, uint8_t *out, size_t cap)
{
    uint64_t w = atomic_load_explicit(&r->h->write_pos, memory_order_acquire);
    uint64_t avail;
    size_t take;
    size_t idx;
    size_t first;

    if (pos >= w || pos < atomic_load_explicit(&r->h->commit_pos, memory_order_acquire)) {
        return 0;
    }
    avail = w - pos;
    if (avail > r->size) {
        return 0; /* pos is older than the ring holds: a caller bug, never served */
    }
    take = (avail < cap) ? (size_t)avail : cap;
    idx = (size_t)(pos & (r->size - 1u));
    first = r->size - idx;
    if (first > take) {
        first = take;
    }
    memcpy(out, r->data + idx, first);
    memcpy(out + first, r->data, take - first);
    return take;
}

int tl_ring_at_end(const tl_ring_t *r, uint64_t pos)
{
    /* eof first (acquire): every write before tl_ring_set_eof is then visible in write_pos. */
    if (atomic_load_explicit(&r->h->eof, memory_order_acquire) == 0u) {
        return 0;
    }
    return pos >= atomic_load_explicit(&r->h->write_pos, memory_order_acquire);
}

int tl_ring_resume(tl_ring_t *r, void *out, size_t cap, size_t *len, uint64_t *pos)
{
    uint32_t gen = atomic_load_explicit(&r->h->ckpt_gen, memory_order_acquire);
    const tl_ring_slot_t *s;
    uint64_t w;

    *len = 0;
    *pos = atomic_load_explicit(&r->h->commit_pos, memory_order_acquire);
    if (gen == 0u) {
        return 0;
    }
    s = &r->h->slot[gen & 1u];
    w = atomic_load_explicit(&r->h->write_pos, memory_order_acquire);
    if (s->len > TL_RING_CKPT_MAX || s->len > cap || s->pos > w || w - s->pos > r->size ||
        s->check != slot_check(s->pos, s->len, s->blob)) {
        return -1;
    }
    memcpy(out, s->blob, s->len);
    *len = s->len;
    *pos = s->pos;
    /* A kill between publishing the slot and storing commit_pos leaves commit_pos behind: bring it up to the slot. */
    atomic_store_explicit(&r->h->commit_pos, s->pos, memory_order_release);
    atomic_fetch_add_explicit(&r->h->resumes, 1u, memory_order_relaxed);
    return 1;
}

int tl_ring_commit(tl_ring_t *r, uint64_t pos, const void *blob, size_t len)
{
    uint32_t gen = atomic_load_explicit(&r->h->ckpt_gen, memory_order_relaxed);
    tl_ring_slot_t *s = &r->h->slot[(gen + 1u) & 1u];

    if (len > TL_RING_CKPT_MAX || pos < atomic_load_explicit(&r->h->commit_pos, memory_order_relaxed) ||
        pos > atomic_load_explicit(&r->h->write_pos, memory_order_acquire)) {
        return -1;
    }
    s->pos = pos;
    s->len = (uint32_t)len;
    if (len > 0u) {
        memcpy(s->blob, blob, len);
    }
    s->check = slot_check(pos, (uint32_t)len, s->blob);
    /* Publish the slot (release), then free the bytes before pos for the producer. */
    atomic_store_explicit(&r->h->ckpt_gen, gen + 1u == 0u ? 2u : gen + 1u, memory_order_release);
    atomic_store_explicit(&r->h->commit_pos, pos, memory_order_release);
    return 0;
}

static uint32_t side_check(uint32_t len, const uint8_t *blob)
{
    uint8_t b[4];

    b[0] = (uint8_t)len;
    b[1] = (uint8_t)(len >> 8);
    b[2] = (uint8_t)(len >> 16);
    b[3] = (uint8_t)(len >> 24);
    return fnv1a(fnv1a(2166136261u, b, sizeof b), blob, len);
}

int tl_ring_side_save(tl_ring_t *r, const void *blob, size_t len)
{
    uint32_t gen = atomic_load_explicit(&r->h->side_gen, memory_order_relaxed);
    tl_ring_side_t *s = &r->h->side[(gen + 1u) & 1u];

    if (len > TL_RING_SIDE_MAX) {
        return -1;
    }
    s->len = (uint32_t)len;
    if (len > 0u) {
        memcpy(s->blob, blob, len);
    }
    s->check = side_check((uint32_t)len, s->blob);
    atomic_store_explicit(&r->h->side_gen, gen + 1u == 0u ? 2u : gen + 1u, memory_order_release);
    return 0;
}

int tl_ring_side_load(const tl_ring_t *r, void *out, size_t cap, size_t *len)
{
    uint32_t gen = atomic_load_explicit(&r->h->side_gen, memory_order_acquire);
    const tl_ring_side_t *s;

    *len = 0;
    if (gen == 0u) {
        return 0;
    }
    for (uint32_t k = 0; k < 2u; k++) {
        s = &r->h->side[(gen + k) & 1u];
        if (s->len <= TL_RING_SIDE_MAX && s->len <= cap && s->check == side_check(s->len, s->blob)) {
            memcpy(out, s->blob, s->len);
            *len = s->len;
            return (k == 0u) ? 1 : 2;
        }
    }
    return -1;
}

uint64_t tl_ring_write_pos(const tl_ring_t *r)
{
    return atomic_load_explicit(&r->h->write_pos, memory_order_acquire);
}

uint64_t tl_ring_commit_pos(const tl_ring_t *r)
{
    return atomic_load_explicit(&r->h->commit_pos, memory_order_acquire);
}

uint64_t tl_ring_overruns(const tl_ring_t *r)
{
    return atomic_load_explicit(&r->h->overruns, memory_order_acquire);
}

uint64_t tl_ring_overrun_bytes(const tl_ring_t *r)
{
    return atomic_load_explicit(&r->h->overrun_bytes, memory_order_relaxed);
}

uint32_t tl_ring_resumes(const tl_ring_t *r)
{
    return atomic_load_explicit(&r->h->resumes, memory_order_relaxed);
}
