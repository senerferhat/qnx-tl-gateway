/*
 * tl_ring.h - single-producer single-consumer byte ring for a shared memory object (portable C11, no QNX headers, no heap).
 *
 * The producer (src/tl_rx.c) owns the input and only copies bytes in. The consumer (src/tl_gw.c -r) decodes them and, after
 * each frame delimiter, commits a checkpoint: its position in the stream plus an opaque state blob (the decoder counters).
 * A consumer that is killed and restarted resumes from the last checkpoint, so it neither skips nor counts twice a byte.
 *
 * Positions are monotonic 64-bit byte counts since the ring was formatted (they do not wrap in practice: 2^64 bytes).
 * The producer never overwrites bytes at or after commit_pos. When a write does not fit, the bytes that do not fit are
 * dropped and counted (overruns = write calls that dropped bytes, overrun_bytes = bytes dropped): loss is never silent.
 *
 * Checkpoints are double-buffered: the consumer writes the slot that is not current, then publishes it by incrementing
 * ckpt_gen with a release store. A consumer killed in the middle of a commit leaves the previous checkpoint intact (a torn
 * slot is never current). Each slot also carries a checksum, so a corrupted current slot is detected rather than used.
 *
 * Shared fields are C11 atomics (<stdatomic.h>). They must be lock-free to be usable between processes; this header
 * refuses to compile otherwise. QNX 8.0 documents C11 <stdatomic.h> (atomic_load / atomic_store / atomic_fetch_add,
 * atomic_is_lock_free): com.qnx.doc.neutrino.prog/topic/freedom_Atomic_operations.md,
 * com.qnx.doc.neutrino.lib_ref/topic/a/atomic_load.md, .../a/atomic_store.md, .../a/atomic_fetch_add.md,
 * .../a/atomic_is_lock_free.md.
 */
#ifndef TL_RING_H
#define TL_RING_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

#if ATOMIC_INT_LOCK_FREE != 2 || ATOMIC_LONG_LOCK_FREE != 2 || ATOMIC_LLONG_LOCK_FREE != 2
#error "tl_ring needs lock-free 32- and 64-bit atomics (shared between processes)"
#endif

#define TL_RING_MAGIC     0x544C5231u /* "TLR1" */
#define TL_RING_VERSION   9u          /* 2: tl_monitor_ckpt_t gained the sender-restart fields (M4c), 72 bytes;
                                         3: the reserved word became producer_restarts;
                                         4: the header gained `producer` (one producer at a time on a take-over);
                                         5: the header gained `producer_beat` (review 2026-12-08);
                                         6: tl_monitor_ckpt_t gained the battery state, 100 bytes;
                                         7: the header gained the wake area and wake_ready;
                                         8: the header gained the side slots (guard state);
                                         9: the header gained owner_gen, the consumer's liveness counter (review 2026-12-09, finding 6) */
#define TL_RING_WAKE_SIZE 64u         /* bytes of the opaque wake area (src/tl_wake.h puts a process-shared sem_t there) */
#define TL_RING_CKPT_MAX  128u
#define TL_RING_SIDE_MAX  192u        /* bytes of a side slot's blob (tl_ring_side_save) */
#define TL_RING_MIN_DATA  256u        /* data size: a power of two, at least this */
#define TL_RING_HDR_ALIGN 64u

/* Return codes of tl_ring_format / tl_ring_attach. */
#define TL_RING_OK        0
#define TL_RING_EMAGIC    (-1) /* not formatted (yet), or garbage */
#define TL_RING_EVERSION  (-2)
#define TL_RING_ESIZE     (-3) /* sizes in the header do not match the memory, or a bad data size */
#define TL_RING_EEOF      (-4) /* tl_ring_reattach: the earlier producer had finished its input (eof set) */
#define TL_RING_EBUSY     (-5) /* tl_ring_reattach: another producer holds the ring (see *holder) */

typedef struct {
    uint64_t pos;   /* stream position just after the last committed byte */
    uint32_t len;   /* bytes used in blob */
    uint32_t check; /* FNV-1a over pos, len and blob[0 .. len) */
    uint8_t blob[TL_RING_CKPT_MAX];
} tl_ring_slot_t;

/* Side state of the consumer that is not tied to a stream position (the guard's envelope). */
typedef struct {
    uint32_t len;   /* bytes used in blob */
    uint32_t check; /* FNV-1a over len and blob[0 .. len) */
    uint8_t blob[TL_RING_SIDE_MAX];
} tl_ring_side_t;

typedef struct {
    _Atomic uint32_t magic; /* stored last by tl_ring_format (release): a half-formatted ring is rejected */
    uint32_t version;
    uint32_t hdr_size;      /* bytes before the data area */
    uint32_t data_size;     /* power of two */
    _Atomic uint64_t write_pos;
    _Atomic uint64_t commit_pos;
    _Atomic uint64_t overruns;
    _Atomic uint64_t overrun_bytes;
    _Atomic uint32_t eof;      /* producer reached the end of its input (file replay) */
    _Atomic uint32_t ckpt_gen; /* 0 = no checkpoint yet; slot[ckpt_gen & 1] is current */
    _Atomic uint32_t resumes;  /* consumer starts that resumed from a checkpoint */
    _Atomic uint32_t input_err; /* producer's input state: 0 = fine, else the errno of the current outage */
    _Atomic uint32_t owner;     /* consumer that holds the ring (a process id), 0 = none; see tl_ring_claim */
    _Atomic uint32_t producer_restarts; /* producer starts that kept this ring (tl_ring_reattach), see below */
    _Atomic uint32_t producer;          /* the producer that writes this ring (a process id), 0 = none */
    _Atomic uint32_t producer_beat;     /* the producer counts it up from every wait of its loop, input or not: a consumer
                                         * tells "the node is silent" (beat moves, no bytes) from "the producer is hung"
                                         * (beat stops), see tl_ring_beat */
    /* Wake-up: the producer rings a doorbell after each write and each change a consumer must see
     * (input_err, eof); the consumer sleeps on it instead of polling. The doorbell object lives in `wake`, which this
     * library never interprets (it holds no QNX or POSIX type, so lib stays portable): src/tl_wake.h. tl_ring_format
     * zeroes both; the producer moves wake_ready 0 -> 2 (initializing), initialises the object, then stores 1 (ready, release).
     * A consumer uses the doorbell only while wake_ready is 1; before that, and for good if a producer died while it was 2,
     * it falls back to a short sleep (review 2026-12-09 finding 3). */
    _Atomic uint32_t wake_ready;
    _Atomic uint64_t producer_beat_ms; /* CLOCK_MONOTONIC ms of the latest beat (tl_ring_beat_at); 0 = none yet. Both
                                        * processes read the same monotonic clock, so a consumer can tell how old the beat
                                        * is without having watched it move (review finding 1) */
    _Atomic uint32_t owner_gen; /* the consumer that holds the ring counts it up at least once a second (tl_ring_owner_beat): a
                                 * pid that exists but whose count stands still is not that consumer (a reused pid), see
                                 * tl_claim_watch_t */
    _Alignas(16) unsigned char wake[TL_RING_WAKE_SIZE];
    tl_ring_slot_t slot[2];
    /* Side state (version 8): double-buffered like the checkpoint, side[side_gen & 1] is current, 0 = none. Written by the
     * consumer that holds the ring whenever that state changes, independently of the stream commits. */
    _Atomic uint32_t side_gen;
    tl_ring_side_t side[2];
} tl_ring_hdr_t;

typedef struct {
    tl_ring_hdr_t *h;
    uint8_t *data;
    uint32_t size;
} tl_ring_t;

/* Header size rounded up to TL_RING_HDR_ALIGN. */
size_t tl_ring_hdr_size(void);

/* Bytes of memory needed for a ring with this data size; 0 if data_size is not a power of two >= TL_RING_MIN_DATA. */
size_t tl_ring_mem_size(uint32_t data_size);

/* Producer: format mem (mem_len bytes, at least tl_ring_mem_size) as an empty ring. Returns TL_RING_OK or TL_RING_ESIZE. */
int tl_ring_format(tl_ring_t *r, void *mem, size_t mem_len, uint32_t data_size);

/* Consumer: check the header of a formatted ring in mem. Returns TL_RING_OK or a negative TL_RING_E* code. */
int tl_ring_attach(tl_ring_t *r, void *mem, size_t mem_len);

/* Producer: record who writes this ring (after tl_ring_format; a process id). */
void tl_ring_set_producer(tl_ring_t *r, uint32_t me);

/*
 * Producer restart (a hung tl_rx is restarted by its heartbeat supervisor). A new producer takes over a ring an
 * earlier producer formatted instead of formatting a new one, so the consumer keeps its stream, its checkpoint and its
 * totals. The header must be valid (as tl_ring_attach), hold exactly data_size bytes of data, and the earlier producer must
 * not have finished (eof set: TL_RING_EEOF; the consumer stops at eof, so there is nothing to continue).
 * Only one producer may write at a time: the ring is taken only if its producer is still `expected` (compare-and-swap to
 * `me`); otherwise TL_RING_EBUSY with the current producer in *holder. The caller decides whether that producer is gone
 * (as tl_ring_claim for consumers) and calls again with expected = *holder.
 * On TL_RING_OK the write position is kept and producer_restarts is incremented. Any other result: format a new ring or
 * give up.
 */
int tl_ring_reattach(tl_ring_t *r, void *mem, size_t mem_len, uint32_t data_size, uint32_t expected, uint32_t me,
                     uint32_t *holder);

/* Producer: "I am alive", from every wait of the input loop (also while the input is quiet). */
void tl_ring_beat(tl_ring_t *r);
/* Consumer: the beat counter; a value that stops changing means the producer is not running its loop. */
uint32_t tl_ring_producer_beat(const tl_ring_t *r);
/* Producer: a beat stamped with the caller's monotonic time in ms (counts like tl_ring_beat). */
void tl_ring_beat_at(tl_ring_t *r, uint64_t now_ms);
/* Consumer: the stamp of the latest tl_ring_beat_at, 0 if none. */
uint64_t tl_ring_producer_beat_ms(const tl_ring_t *r);

/* "tl_rx runs its loop" for the reboot rule (review 2026-12-09 finding 1). A producer's read returns after one read timeout
 * (0.5 s) at the latest and beats then, so a beat older than TL_PRODUCER_FRESH_MS (read timeout + slack) means the reader
 * is hung or restarting and the bytes that would show the node talking may sit unread. */
#define TL_PRODUCER_FRESH_MS 750u
/* 1 if a beat stamped beat_ms (0 = none yet: never fresh) is younger than the limit at now_ms (same monotonic clock). A stamp
 * a little ahead of now_ms (the reader stored it between the caller's two clock reads) is fresh; one more than
 * TL_PRODUCER_AHEAD_MS ahead is a corrupt or foreign value and is not (it would make a hung reader look alive for as long as
 * the stamp stays ahead of the clock). */
#define TL_PRODUCER_AHEAD_MS 250u
int tl_producer_fresh(uint64_t beat_ms, uint64_t now_ms);
/* 1 if a stall threshold (ms, 0 = stall detection off) may be used with a reboot: it must exceed the freshness limit, or a
 * hung reader could pass for a silent node. */
int tl_stall_threshold_ok(uint32_t stall_ms);

/* Producers that took over this ring (tl_ring_reattach). */
uint32_t tl_ring_producer_restarts(const tl_ring_t *r);

/*
 * Input bytes the producers have consumed so far: stored (write_pos) plus dropped (overrun_bytes). For a replayed file this
 * is the file offset at which a restarted producer continues. Bytes an old producer read but had not stored yet are not
 * counted, so they are read again: none is skipped. A kill between storing the bytes and counting the dropped rest of the
 * same write counts those dropped bytes as not consumed: they are read again and stored later (still in order).
 */
uint64_t tl_ring_consumed(const tl_ring_t *r);

/* Producer: bytes that can be written now without overwriting uncommitted data. */
size_t tl_ring_free(const tl_ring_t *r);

/* Producer: store up to n bytes. Returns the number stored; the rest is dropped and counted as one overrun. */
size_t tl_ring_write(tl_ring_t *r, const uint8_t *p, size_t n);

/* Producer: report the input state (0 = data flowing, else an errno), so the consumer can show and alarm an outage. */
void tl_ring_set_input_err(tl_ring_t *r, int err);

/* Consumer: the producer's input state. */
int tl_ring_input_err(const tl_ring_t *r);

/* Producer: no more bytes will come (end of a replayed file). */
void tl_ring_set_eof(tl_ring_t *r);

/* Consumer: copy up to cap bytes from stream position pos. Returns the count; 0 if pos is before the committed position
 * (the producer may be overwriting those bytes) or not yet written. */
size_t tl_ring_read(const tl_ring_t *r, uint64_t pos, uint8_t *out, size_t cap);

/* Consumer: the producer has set eof and every byte before pos has been read. */
int tl_ring_at_end(const tl_ring_t *r, uint64_t pos);

/*
 * Consumer start. Returns 1 with the current checkpoint (blob copied to out, *len, *pos) and counts a resume; 0 if there is
 * no checkpoint yet (*pos = commit_pos, *len = 0); -1 if the current checkpoint is corrupt (bad checksum, length, or a
 * position outside the written data; *pos = commit_pos, *len = 0).
 */
int tl_ring_resume(tl_ring_t *r, void *out, size_t cap, size_t *len, uint64_t *pos);

/* Consumer: the current owner (0 = none). */
uint32_t tl_ring_owner(const tl_ring_t *r);

/*
 * Consumer: take the ring for `me` if its owner is still `expected` (compare-and-swap). Returns 1 if taken. Only one
 * consumer may commit into a ring; the caller decides whether `expected` (a previous owner) is gone before taking over.
 */
int tl_ring_claim(tl_ring_t *r, uint32_t expected, uint32_t me);

/* Consumer: count the liveness counter up (the owner does this from its main loop, at least every TL_OWNER_BEAT_MS). */
void tl_ring_owner_beat(tl_ring_t *r);
uint32_t tl_ring_owner_gen(const tl_ring_t *r);
#define TL_OWNER_BEAT_MS 1000u

/*
 * Is the recorded owner still the consumer? (review 2026-12-09 finding 6) kill(pid, 0) alone says only that SOME process has
 * that pid: after the old consumer was reaped the pid can belong to anything, and the new consumer would wait for ever while
 * the ring overran. So a pid that exists counts as the owner only while its owner_gen keeps moving. The claimant calls
 * tl_claim_decide once per retry (the retries are about a second apart) with what it just read; the owner is taken as
 * gone after TL_CLAIM_STALE_POLLS polls in a row that saw the same owner and the same count. State persists in `w` (zero it
 * before the first call). Returns 1 = the owner is live, wait (EBUSY); 0 = take the ring (tl_ring_claim with `owner`).
 */
#define TL_CLAIM_STALE_POLLS 3u
typedef struct {
    uint32_t owner, gen;
    unsigned same; /* polls in a row with this owner and count */
    int seen;
} tl_claim_watch_t;
int tl_claim_decide(tl_claim_watch_t *w, uint32_t owner, uint32_t gen, int pid_exists);

/* Consumer: commit position pos with state blob (len <= TL_RING_CKPT_MAX). Returns 0, or -1 if len or pos is invalid. */
int tl_ring_commit(tl_ring_t *r, uint64_t pos, const void *blob, size_t len);

/*
 * Consumer side state: state that must survive a consumer restart but is not tied to a stream position,
 * e.g. the guard's cooldowns. Written into the slot that is not current, then published with a release store of side_gen,
 * so a consumer killed in the middle of a save leaves the previous state intact. One writer: the consumer holding the ring.
 * tl_ring_side_save: 0, or -1 if len > TL_RING_SIDE_MAX.
 * tl_ring_side_load: 1 with the current blob copied to out and *len set; 2 if the current slot is corrupt (bad checksum or
 * length, or len > cap) but the other slot, the save before it, is valid: that one is copied (review finding
 * 4: an older state still keeps the cooldowns); 0 if nothing was saved since the ring was formatted; -1 if neither slot
 * is usable. *len = 0 unless 1 or 2 is returned.
 */
int tl_ring_side_save(tl_ring_t *r, const void *blob, size_t len);
int tl_ring_side_load(const tl_ring_t *r, void *out, size_t cap, size_t *len);

uint64_t tl_ring_write_pos(const tl_ring_t *r);
uint64_t tl_ring_commit_pos(const tl_ring_t *r);
uint64_t tl_ring_overruns(const tl_ring_t *r);
uint64_t tl_ring_overrun_bytes(const tl_ring_t *r);
uint32_t tl_ring_resumes(const tl_ring_t *r);

#endif /* TL_RING_H */
