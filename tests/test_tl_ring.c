/* Host tests for lib/tl_ring (and the monitor checkpoint it carries). */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tl_monitor.h"
#include "tl_ring.h"

#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) {                                                                \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);  \
            exit(1);                                                                  \
        }                                                                             \
    } while (0)

#define CAPTURE "tests/data/board-2026-12-06-110s.bin"
#define RESTART_CAPTURE "tests/data/restart-splice.bin" /* scripts/make-restart-capture.py */
#define NOHELLO_CAPTURE "tests/data/restart-nohello.bin" /* the same, hello corrupted */

/* Memory for a ring: 64-byte aligned like a mapping (the header holds 64-bit atomics). */
static _Alignas(64) uint8_t g_mem[4096 + 2048];

static uint32_t g_rng = 12345u;
static uint32_t rnd(uint32_t n)
{
    g_rng = g_rng * 1103515245u + 12345u;
    return (g_rng >> 8) % n;
}

static void test_sizes_and_header(void)
{
    tl_ring_t r;
    tl_ring_hdr_t *h = (tl_ring_hdr_t *)g_mem;

    CHECK(tl_ring_mem_size(0) == 0);
    CHECK(tl_ring_mem_size(300) == 0);  /* not a power of two */
    CHECK(tl_ring_mem_size(128) == 0);  /* below the minimum */
    CHECK(tl_ring_mem_size(256) == tl_ring_hdr_size() + 256u);
    CHECK(tl_ring_hdr_size() % TL_RING_HDR_ALIGN == 0u);

    /* zeroed memory: not formatted */
    memset(g_mem, 0, sizeof g_mem);
    CHECK(tl_ring_attach(&r, g_mem, sizeof g_mem) == TL_RING_EMAGIC);
    /* garbage */
    for (size_t i = 0; i < sizeof g_mem; i++) {
        g_mem[i] = (uint8_t)(i * 37u + 11u);
    }
    CHECK(tl_ring_attach(&r, g_mem, sizeof g_mem) == TL_RING_EMAGIC);
    /* memory too small for the header */
    CHECK(tl_ring_attach(&r, g_mem, 8) == TL_RING_ESIZE);

    CHECK(tl_ring_format(&r, g_mem, sizeof g_mem, 1000) == TL_RING_ESIZE);
    CHECK(tl_ring_format(&r, g_mem, tl_ring_hdr_size() + 255u, 256) == TL_RING_ESIZE);
    CHECK(tl_ring_format(&r, g_mem, sizeof g_mem, 4096) == TL_RING_OK);
    /* the wake area and its flag are cleared by format (the memory held garbage just before): a consumer never uses a
     * doorbell the producer has not set up */
    CHECK(atomic_load(&r.h->wake_ready) == 0u);
    for (size_t i = 0; i < TL_RING_WAKE_SIZE; i++) {
        CHECK(r.h->wake[i] == 0u);
    }
    CHECK(((uintptr_t)r.h->wake % 16u) == 0u);
    CHECK(tl_ring_attach(&r, g_mem, sizeof g_mem) == TL_RING_OK);
    CHECK(r.size == 4096u);
    /* the mapping is shorter than the header says */
    CHECK(tl_ring_attach(&r, g_mem, tl_ring_hdr_size() + 100u) == TL_RING_ESIZE);

    h->version = TL_RING_VERSION + 1u;
    CHECK(tl_ring_attach(&r, g_mem, sizeof g_mem) == TL_RING_EVERSION);
    h->version = TL_RING_VERSION;

    /* Review item 5: version 2 is the 72-byte tl_monitor_ckpt_t blob (version 3 kept it and named the reserved word
     * producer_restarts). A ring left by a version-1 producer (56-byte blob, M4b layout) is rejected at attach, before its
     * checkpoint is read. */
    CHECK(TL_RING_VERSION == 9u); /* 7: the wake area (doorbell); 8: the side slots; 9: owner_gen */
    CHECK(sizeof(tl_monitor_ckpt_t) == 100u);
    {
        uint8_t old_blob[56];
        memset(old_blob, 0x5A, sizeof old_blob);
        CHECK(tl_ring_commit(&r, 0u, old_blob, sizeof old_blob) == 0);
        h->version = 1u;
        CHECK(tl_ring_attach(&r, g_mem, sizeof g_mem) == TL_RING_EVERSION);
        h->version = TL_RING_VERSION;
        CHECK(tl_ring_attach(&r, g_mem, sizeof g_mem) == TL_RING_OK);
    }
    h->data_size = 3000u;
    CHECK(tl_ring_attach(&r, g_mem, sizeof g_mem) == TL_RING_ESIZE);
    h->data_size = 4096u;
    h->hdr_size = 0u;
    CHECK(tl_ring_attach(&r, g_mem, sizeof g_mem) == TL_RING_ESIZE);
    h->hdr_size = (uint32_t)tl_ring_hdr_size();
    atomic_store(&h->commit_pos, 10u); /* commit ahead of write: damaged */
    CHECK(tl_ring_attach(&r, g_mem, sizeof g_mem) == TL_RING_ESIZE);
    atomic_store(&h->commit_pos, 0u);
    CHECK(tl_ring_attach(&r, g_mem, sizeof g_mem) == TL_RING_OK);
}

/* The side slot (guard state) is double-buffered and checked like the checkpoint. */
static void test_side_slot(void)
{
    tl_ring_t r;
    uint8_t a[TL_RING_SIDE_MAX], b[40], out[TL_RING_SIDE_MAX];
    size_t len = 99;

    memset(g_mem, 0xA5, sizeof g_mem); /* garbage before the format */
    CHECK(tl_ring_format(&r, g_mem, sizeof g_mem, 4096) == TL_RING_OK);
    CHECK(tl_ring_side_load(&r, out, sizeof out, &len) == 0 && len == 0u);
    for (size_t i = 0; i < sizeof a; i++) {
        a[i] = (uint8_t)(i * 7u + 1u);
    }
    memset(b, 0x3C, sizeof b);
    CHECK(tl_ring_side_save(&r, a, sizeof a) == 0);
    CHECK(tl_ring_side_load(&r, out, sizeof out, &len) == 1 && len == sizeof a && memcmp(out, a, sizeof a) == 0);
    CHECK(tl_ring_side_save(&r, b, sizeof b) == 0);
    CHECK(tl_ring_side_load(&r, out, sizeof out, &len) == 1 && len == sizeof b && memcmp(out, b, sizeof b) == 0);
    /* a save killed half-way writes only the slot that is not current: the current one still loads */
    memset(&r.h->side[(atomic_load(&r.h->side_gen) + 1u) & 1u], 0xEE, sizeof r.h->side[0]);
    CHECK(tl_ring_side_load(&r, out, sizeof out, &len) == 1 && len == sizeof b && memcmp(out, b, sizeof b) == 0);
    /* too large, or a caller buffer too small */
    CHECK(tl_ring_side_save(&r, a, TL_RING_SIDE_MAX + 1u) == -1);
    CHECK(tl_ring_side_load(&r, out, sizeof b - 1u, &len) == -1 && len == 0u);
    /* a damaged current slot is not used: the previous save is returned (2) while it is valid, else -1 */
    CHECK(tl_ring_side_save(&r, a, 16u) == 0); /* current = a[0..16), previous = b */
    r.h->side[atomic_load(&r.h->side_gen) & 1u].blob[3] ^= 1u;
    CHECK(tl_ring_side_load(&r, out, sizeof out, &len) == 2 && len == sizeof b && memcmp(out, b, sizeof b) == 0);
    r.h->side[(atomic_load(&r.h->side_gen) + 1u) & 1u].blob[0] ^= 1u;
    CHECK(tl_ring_side_load(&r, out, sizeof out, &len) == -1 && len == 0u);
    /* generation wrap: 0 means "none", so the counter skips it and keeps alternating slots */
    atomic_store(&r.h->side_gen, 0xFFFFFFFFu);
    CHECK(tl_ring_side_save(&r, b, sizeof b) == 0);
    CHECK(atomic_load(&r.h->side_gen) == 2u);
    CHECK(tl_ring_side_load(&r, out, sizeof out, &len) == 1 && len == sizeof b && memcmp(out, b, sizeof b) == 0);
    /* the stream checkpoint is independent of the side slot */
    CHECK(tl_ring_commit(&r, 0u, b, sizeof b) == 0);
    {
        uint64_t pos = 1;

        CHECK(tl_ring_resume(&r, out, sizeof out, &len, &pos) == 1 && len == sizeof b && pos == 0u);
    }
    /* a new format forgets it */
    CHECK(tl_ring_format(&r, g_mem, sizeof g_mem, 4096) == TL_RING_OK);
    CHECK(tl_ring_side_load(&r, out, sizeof out, &len) == 0);
    printf("side slot: save/load, torn save keeps the current slot, corrupt slot falls back to the previous one, wrap, format clears it\n");
}

static void test_wrap(void)
{
    tl_ring_t r;
    uint8_t in[200];
    uint8_t out[200];
    uint64_t pos = 0;
    uint8_t next = 0;
    uint8_t expect = 0;

    CHECK(tl_ring_format(&r, g_mem, sizeof g_mem, 256) == TL_RING_OK);
    for (int round = 0; round < 2000; round++) {
        size_t n = 1u + rnd(sizeof in);
        size_t got;
        size_t rd;

        for (size_t i = 0; i < n; i++) {
            in[i] = next++;
        }
        got = tl_ring_write(&r, in, n);
        next = (uint8_t)(next - (uint8_t)(n - got)); /* bytes not stored are offered again next round */
        rd = tl_ring_read(&r, pos, out, 1u + rnd(sizeof out));
        for (size_t i = 0; i < rd; i++) {
            CHECK(out[i] == expect);
            expect++;
        }
        pos += rd;
        CHECK(tl_ring_commit(&r, pos, NULL, 0) == 0);
    }
    CHECK(tl_ring_write_pos(&r) > 10u * 256u); /* wrapped many times */
    /* the drops above came from a full ring: they are counted, never silent */
    CHECK(tl_ring_overruns(&r) > 0u);
    CHECK(tl_ring_overrun_bytes(&r) >= tl_ring_overruns(&r));
}

static void test_overrun(void)
{
    tl_ring_t r;
    uint8_t buf[300];
    uint8_t out[300];

    memset(buf, 0xA5, sizeof buf);
    CHECK(tl_ring_format(&r, g_mem, sizeof g_mem, 256) == TL_RING_OK);
    CHECK(tl_ring_free(&r) == 256u);
    CHECK(tl_ring_write(&r, buf, 200) == 200u);
    CHECK(tl_ring_overruns(&r) == 0u);
    /* 56 bytes fit, 44 are dropped and counted */
    CHECK(tl_ring_write(&r, buf, 100) == 56u);
    CHECK(tl_ring_overruns(&r) == 1u);
    CHECK(tl_ring_overrun_bytes(&r) == 44u);
    CHECK(tl_ring_free(&r) == 0u);
    CHECK(tl_ring_write(&r, buf, 1) == 0u);
    CHECK(tl_ring_overruns(&r) == 2u);
    CHECK(tl_ring_overrun_bytes(&r) == 45u);
    /* reading does not free space; committing does */
    CHECK(tl_ring_read(&r, 0, out, sizeof out) == 256u);
    CHECK(tl_ring_free(&r) == 0u);
    CHECK(tl_ring_commit(&r, 100, NULL, 0) == 0);
    CHECK(tl_ring_free(&r) == 100u);
    /* bytes before the committed position may already be overwritten: never served */
    CHECK(tl_ring_read(&r, 50, out, sizeof out) == 0u);
    /* a position older than the ring holds is never served */
    CHECK(tl_ring_write(&r, buf, 100) == 100u);
    CHECK(tl_ring_read(&r, 0, out, sizeof out) == 0u);
    CHECK(tl_ring_read(&r, 100, out, sizeof out) == 256u);
}

static void test_commit_and_resume(void)
{
    tl_ring_t r;
    tl_ring_hdr_t *h = (tl_ring_hdr_t *)g_mem;
    uint8_t buf[64];
    uint8_t blob[TL_RING_CKPT_MAX + 1];
    uint8_t got[TL_RING_CKPT_MAX];
    size_t len;
    uint64_t pos;
    tl_ring_slot_t *spare;

    memset(buf, 1, sizeof buf);
    memset(blob, 0x3C, sizeof blob);
    CHECK(tl_ring_format(&r, g_mem, sizeof g_mem, 256) == TL_RING_OK);
    CHECK(tl_ring_resume(&r, got, sizeof got, &len, &pos) == 0);
    CHECK(len == 0u && pos == 0u);
    CHECK(tl_ring_resumes(&r) == 0u);
    CHECK(tl_ring_write(&r, buf, sizeof buf) == sizeof buf);

    CHECK(tl_ring_commit(&r, 65, blob, 4) == -1);                   /* past write_pos */
    CHECK(tl_ring_commit(&r, 10, blob, TL_RING_CKPT_MAX + 1) == -1); /* blob too long */
    blob[0] = 0x11;
    CHECK(tl_ring_commit(&r, 20, blob, 4) == 0);
    CHECK(tl_ring_commit(&r, 19, blob, 4) == -1); /* backwards */
    CHECK(tl_ring_commit_pos(&r) == 20u);

    CHECK(tl_ring_resume(&r, got, sizeof got, &len, &pos) == 1);
    CHECK(len == 4u && pos == 20u && got[0] == 0x11);
    CHECK(tl_ring_resumes(&r) == 1u);

    /* torn commit: a consumer killed while writing the spare slot (ckpt_gen not yet incremented) */
    spare = &h->slot[(atomic_load(&h->ckpt_gen) + 1u) & 1u];
    spare->pos = 40u;
    spare->len = 4u;
    spare->blob[0] = 0x22;
    CHECK(tl_ring_resume(&r, got, sizeof got, &len, &pos) == 1);
    CHECK(len == 4u && pos == 20u && got[0] == 0x11);

    /* killed after publishing the slot but before commit_pos was stored: resume uses the slot and fixes commit_pos */
    blob[0] = 0x33;
    CHECK(tl_ring_commit(&r, 30, blob, 4) == 0);
    atomic_store(&h->commit_pos, 20u);
    CHECK(tl_ring_resume(&r, got, sizeof got, &len, &pos) == 1);
    CHECK(pos == 30u && got[0] == 0x33);
    CHECK(tl_ring_commit_pos(&r) == 30u);

    /* a corrupted current slot is rejected, not used */
    h->slot[atomic_load(&h->ckpt_gen) & 1u].blob[1] ^= 0x01u;
    CHECK(tl_ring_resume(&r, got, sizeof got, &len, &pos) == -1);
    CHECK(len == 0u && pos == 30u);
    h->slot[atomic_load(&h->ckpt_gen) & 1u].blob[1] ^= 0x01u;
    CHECK(tl_ring_resume(&r, got, sizeof got, &len, &pos) == 1);
    /* a blob bigger than the caller's buffer is rejected */
    CHECK(tl_ring_resume(&r, got, 2, &len, &pos) == -1);

    /* producer input state */
    CHECK(tl_ring_input_err(&r) == 0);
    tl_ring_set_input_err(&r, 5);
    CHECK(tl_ring_input_err(&r) == 5);
    tl_ring_set_input_err(&r, 0);
    CHECK(tl_ring_input_err(&r) == 0);

    /* end of input */
    CHECK(tl_ring_at_end(&r, 64) == 0);
    tl_ring_set_eof(&r);
    CHECK(tl_ring_at_end(&r, 63) == 0);
    CHECK(tl_ring_at_end(&r, 64) == 1);
}

/* ---- kill and resume over the recorded board stream ---- */

typedef struct {
    uint16_t *seq;
    size_t n;
    size_t cap;
} seqlog_t;

static void log_add(seqlog_t *l, uint16_t s)
{
    if (l->n == l->cap) {
        uint16_t *p;
        l->cap = l->cap ? l->cap * 2u : 1024u;
        p = realloc(l->seq, l->cap * sizeof *p);
        CHECK(p != NULL);
        l->seq = p;
    }
    l->seq[l->n++] = s;
}

typedef struct {
    tl_monitor_t mon;
    uint64_t pos;
    uint64_t committed;
} consumer_t;

static int consumer_start(consumer_t *c, tl_ring_t *r)
{
    tl_monitor_ckpt_t ck;
    size_t len;
    int rc = tl_ring_resume(r, &ck, sizeof ck, &len, &c->pos);

    if (rc == 1) {
        CHECK(len == sizeof ck);
        tl_monitor_restore(&c->mon, &ck);
    } else {
        CHECK(rc == 0);
        tl_monitor_init(&c->mon);
        tl_monitor_open(&c->mon);
    }
    c->committed = c->pos;
    return rc;
}

/* Consume up to max bytes. kill_at: index of the byte after whose feed (before its commit) the consumer dies, or -1.
 * Frames are logged only once their commit is done. Returns 1 if killed. */
static int consumer_step(consumer_t *c, tl_ring_t *r, size_t max, long kill_at, seqlog_t *log)
{
    uint8_t buf[512];
    size_t n = tl_ring_read(r, c->pos, buf, max < sizeof buf ? max : sizeof buf);

    for (size_t i = 0; i < n; i++) {
        uint32_t before = c->mon.dec.stats.frames_ok;
        tl_monitor_ckpt_t ck;

        tl_monitor_feed(&c->mon, buf[i]);
        c->pos++;
        if ((long)i == kill_at) {
            return 1;
        }
        if (tl_monitor_ckpt_due(&c->mon, buf[i], c->pos - c->committed, r->size / 4u)) {
            tl_monitor_save(&c->mon, &ck);
            CHECK(tl_ring_commit(r, c->pos, &ck, sizeof ck) == 0);
            c->committed = c->pos;
            if (c->mon.dec.stats.frames_ok != before) {
                log_add(log, (uint16_t)c->mon.last_seq);
            }
        }
    }
    return 0;
}

/* Run the capture through a ring; kills > 0 kills the consumer about that many times. */
static void run_ring_sz(const uint8_t *data, size_t size, uint32_t ring_size, unsigned kills_wanted, seqlog_t *log,
                        tl_monitor_t *final, unsigned *kills_done, unsigned *resumes)
{
    tl_ring_t r;
    consumer_t c;
    size_t fed = 0;
    unsigned kills = 0;

    unsigned long rounds = 0;

    CHECK(tl_ring_format(&r, g_mem, sizeof g_mem, ring_size) == TL_RING_OK);
    *resumes = 0;
    consumer_start(&c, &r);
    for (;;) {
        size_t want;
        size_t room;
        long kill_at = -1;

        CHECK(++rounds < 20000000ul); /* a consumer that cannot commit would stall the producer forever */

        if (fed < size) {
            want = 1u + rnd(300);
            if (want > size - fed) {
                want = size - fed;
            }
            room = tl_ring_free(&r); /* read once; the test producer waits instead of overrunning */
            if (want > room) {
                want = room;
            }
            CHECK(tl_ring_write(&r, data + fed, want) == want);
            fed += want;
            if (fed == size) {
                tl_ring_set_eof(&r);
            }
        }
        want = 1u + rnd(200);
        if (kills_wanted > 0 && rnd(size / 300u / kills_wanted + 1u) == 0) {
            kill_at = (long)rnd((uint32_t)want);
        }
        if (consumer_step(&c, &r, want, kill_at, log)) {
            kills++;
            /* the process died: everything in c is lost; a new instance starts from the ring alone */
            memset(&c, 0xEE, sizeof c);
            if (consumer_start(&c, &r) == 1) {
                (*resumes)++;
            }
        }
        if (tl_ring_at_end(&r, c.pos)) {
            break;
        }
    }
    CHECK(tl_ring_overruns(&r) == 0u);
    CHECK(tl_ring_resumes(&r) == *resumes);
    *final = c.mon;
    *kills_done = kills;
}

static void run_ring(const uint8_t *data, size_t size, unsigned kills_wanted, seqlog_t *log, tl_monitor_t *final,
                     unsigned *kills_done, unsigned *resumes)
{
    run_ring_sz(data, size, 512, kills_wanted, log, final, kills_done, resumes);
}

/* Direct decode (no ring) of data: the reference result. */
static void decode_direct(const uint8_t *data, size_t size, tl_monitor_t *m, seqlog_t *log)
{
    tl_monitor_init(m);
    tl_monitor_open(m);
    for (size_t i = 0; i < size; i++) {
        uint32_t before = m->dec.stats.frames_ok;
        tl_monitor_feed(m, data[i]);
        if (m->dec.stats.frames_ok != before) {
            log_add(log, (uint16_t)m->last_seq);
        }
    }
}

static uint8_t *read_file(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    uint8_t *p;
    long n;

    CHECK(f != NULL);
    CHECK(fseek(f, 0, SEEK_END) == 0);
    n = ftell(f);
    CHECK(n > 0);
    CHECK(fseek(f, 0, SEEK_SET) == 0);
    p = malloc((size_t)n);
    CHECK(p != NULL);
    CHECK(fread(p, 1, (size_t)n, f) == (size_t)n);
    fclose(f);
    *size = (size_t)n;
    return p;
}

static uint8_t *read_capture(size_t *size)
{
    return read_file(CAPTURE, size);
}

static void test_kill_resume_capture(void)
{
    size_t size;
    uint8_t *data = read_capture(&size);
    tl_monitor_t direct;
    tl_monitor_t clean;
    tl_monitor_t killed;
    seqlog_t direct_log = {0};
    seqlog_t clean_log = {0};
    seqlog_t killed_log = {0};
    unsigned kills;
    unsigned resumes;

    /* reference: the monitor fed directly, no ring */
    decode_direct(data, size, &direct, &direct_log);
    CHECK(direct.dec.stats.frames_ok == 11429u); /* same as the gate's file replay */
    CHECK(direct.sync_discarded == 17u);

    run_ring(data, size, 0, &clean_log, &clean, &kills, &resumes);
    CHECK(kills == 0u && resumes == 0u);
    CHECK(memcmp(&clean.dec.stats, &direct.dec.stats, sizeof direct.dec.stats) == 0);
    CHECK(clean_log.n == direct_log.n);
    CHECK(memcmp(clean_log.seq, direct_log.seq, direct_log.n * sizeof *direct_log.seq) == 0);

    run_ring(data, size, 2000, &killed_log, &killed, &kills, &resumes);
    printf("kill/resume: kills=%u resumes=%u frames_ok=%u seq_lost=%u\n", kills, resumes,
           (unsigned)killed.dec.stats.frames_ok, (unsigned)killed.dec.stats.seq_lost);
    CHECK(kills >= 1000u);
    CHECK(resumes >= kills - 1u); /* only a kill before the very first commit has nothing to resume */
    CHECK(memcmp(&killed.dec.stats, &direct.dec.stats, sizeof direct.dec.stats) == 0);
    CHECK(killed.alarms == direct.alarms);
    CHECK(killed.sync_discarded == direct.sync_discarded);
    CHECK(killed.first_seq == direct.first_seq && killed.last_seq == direct.last_seq);
    CHECK(killed_log.n == direct_log.n);
    CHECK(memcmp(killed_log.seq, direct_log.seq, direct_log.n * sizeof *direct_log.seq) == 0);

    free(direct_log.seq);
    free(clean_log.seq);
    free(killed_log.seq);
    free(data);
}

/* Append one tl-proto v1 frame (COBS + delimiter) to out at *o. */
static void put_frame(uint8_t *out, size_t *o, uint8_t type, uint16_t seq, const uint8_t *pl, uint8_t len)
{
    uint8_t rec[TL_RECORD_MAX];
    size_t r = 0;
    size_t code_at = *o;
    size_t w = *o + 1u;
    uint8_t code = 1;
    uint16_t crc;

    rec[r++] = 0x01;
    rec[r++] = type;
    rec[r++] = (uint8_t)(seq >> 8);
    rec[r++] = (uint8_t)(seq & 0xFFu);
    rec[r++] = len;
    for (uint8_t i = 0; i < len; i++) {
        rec[r++] = pl[i];
    }
    crc = tl_crc16(rec, r);
    rec[r++] = (uint8_t)(crc >> 8);
    rec[r++] = (uint8_t)(crc & 0xFFu);
    for (size_t i = 0; i < r; i++) {
        if (rec[i] == 0u) {
            out[code_at] = code;
            code_at = w++;
            code = 1;
        } else {
            out[w++] = rec[i];
            code++;
        }
    }
    out[code_at] = code;
    out[w++] = 0u;
    *o = w;
}

/*
 * The recorded stream with a board reset spliced in (what scripts/make-restart-capture.py writes for the VM gate):
 * the first `keep` frames of the capture, the first 8 bytes of the next frame (cut by the reset), a lone 0x00, a hello
 * (seq 0), a boot frame (seq 1, pin reset, previous-boot fault 0), then `after` sensor frames from seq 2. With
 * corrupt_hello != 0 one payload byte of the hello is changed, so its CRC fails (the hello is lost).
 */
static uint8_t *restart_capture(const uint8_t *cap, size_t keep, unsigned after, int corrupt_hello, size_t *size)
{
    static const uint8_t ver[] = {'t', 'e', 's', 't'};
    static const uint8_t boot[TL_BOOT_PAYLOAD_LEN] = {0, 0, 0, TL_RESET_PIN, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    uint8_t *out = malloc(keep * 17u + 8u + 1u + 64u + (size_t)after * 17u);
    size_t o;

    CHECK(out != NULL);
    memcpy(out, cap, keep * 17u + 8u);
    o = keep * 17u + 8u;
    out[o++] = 0u;
    {
        size_t h = o;
        put_frame(out, &o, TL_TYPE_HELLO, 0, ver, sizeof ver);
        if (corrupt_hello) {
            while (out[h] != 's') { /* a payload byte: 's' ^ 1 = 'r', still not 0x00, so only the CRC fails */
                h++;
            }
            out[h] ^= 0x01u;
        }
    }
    put_frame(out, &o, TL_TYPE_BOOT, 1, boot, sizeof boot);
    for (unsigned i = 0; i < after; i++) {
        uint8_t pl[8] = {(uint8_t)(i >> 24), (uint8_t)(i >> 16), (uint8_t)(i >> 8), (uint8_t)i, 0x09, 0x29, 0x0C, 0xE4};
        put_frame(out, &o, 0x02, (uint16_t)(2u + i), pl, sizeof pl);
    }
    *size = o;
    return out;
}

/* A sender restart in the stream: no loss, one restart with its cause, and the same result through kill/resume. */
static void test_restart_capture(void)
{
    size_t cap_size;
    uint8_t *cap = read_capture(&cap_size);
    size_t size;
    uint8_t *data = restart_capture(cap, 3000, 2000, 0, &size);
    tl_monitor_t direct;
    tl_monitor_t killed;
    seqlog_t direct_log = {0};
    seqlog_t killed_log = {0};
    unsigned kills;
    unsigned resumes;
    const tl_stats_t *s = &direct.dec.stats;
    uint32_t errs;

    /* the VM gate's replay file is this same splice, byte for byte */
    {
        size_t fsize;
        uint8_t *file = read_file(RESTART_CAPTURE, &fsize);
        CHECK(fsize == size && memcmp(file, data, size) == 0);
        free(file);
    }
    decode_direct(data, size, &direct, &direct_log);
    errs = s->err_oversize + s->err_cobs + s->err_short + s->err_crc + s->err_version + s->err_length;
    printf("restart: frames_ok=%u errs=%u seq_lost=%u seq_unexpected=%u sender_restarts=%u alarms=%u\n",
           (unsigned)s->frames_ok, (unsigned)errs, (unsigned)s->seq_lost, (unsigned)s->seq_unexpected,
           (unsigned)s->sender_restarts, (unsigned)direct.alarms);
    CHECK(s->frames_ok == 2999u + 2u + 2000u); /* the start-up sync drops the first frame */
    CHECK(errs == 1u);                         /* the frame the reset cut */
    CHECK(s->seq_lost == 0u && s->seq_unexpected == 0u && s->sender_restarts == 1u);
    CHECK(direct.cause_known == 1u && direct.reset_cause == TL_RESET_PIN && direct.prev_fault == 0u);
    CHECK(direct.alarms == 1u && direct.last_seq == 2001); /* one alarm: the cut frame is folded into the restart */

    run_ring(data, size, 2000, &killed_log, &killed, &kills, &resumes);
    printf("restart kill/resume: kills=%u resumes=%u frames_ok=%u seq_lost=%u sender_restarts=%u\n", kills, resumes,
           (unsigned)killed.dec.stats.frames_ok, (unsigned)killed.dec.stats.seq_lost,
           (unsigned)killed.dec.stats.sender_restarts);
    CHECK(kills >= 500u);
    CHECK(memcmp(&killed.dec.stats, s, sizeof *s) == 0);
    CHECK(killed.alarms == direct.alarms);
    CHECK(killed.reset_cause == direct.reset_cause && killed.cause_known == direct.cause_known);
    CHECK(killed_log.n == direct_log.n);
    CHECK(memcmp(killed_log.seq, direct_log.seq, direct_log.n * sizeof *direct_log.seq) == 0);

    /* the same splice without the hello and boot frames is a loss again */
    {
        size_t n = 3000u * 17u;
        uint8_t *gap = malloc(n + 2000u * 17u);
        tl_monitor_t g;
        seqlog_t glog = {0};
        CHECK(gap != NULL);
        memcpy(gap, cap, n);
        for (unsigned i = 0; i < 2000u; i++) {
            uint8_t pl[8] = {0, 0, (uint8_t)(i >> 8), (uint8_t)i, 0x09, 0x29, 0x0C, 0xE4};
            put_frame(gap, &n, 0x02, (uint16_t)(2u + i), pl, sizeof pl);
        }
        decode_direct(gap, n, &g, &glog);
        CHECK(g.dec.stats.sender_restarts == 0u);
        CHECK(g.dec.stats.seq_lost + g.dec.stats.seq_unexpected > 0u);
        free(glog.seq);
        free(gap);
    }

    free(direct_log.seq);
    free(killed_log.seq);
    free(data);
    free(cap);
}

/*
 * Review item 1: the same reset with the hello lost (CRC error). The boot frame with no hello before it is the restart: no
 * false loss (the live run's seq_lost 6167 came from this kind of comparison with the old reference), one restart, one
 * alarm (the cut frame and the bad hello are folded into it), the cause from the boot frame; the same through kill/resume.
 */
static void test_restart_capture_lost_hello(void)
{
    size_t cap_size;
    uint8_t *cap = read_capture(&cap_size);
    size_t size;
    uint8_t *data = restart_capture(cap, 3000, 2000, 1, &size);
    tl_monitor_t direct;
    tl_monitor_t killed;
    seqlog_t direct_log = {0};
    seqlog_t killed_log = {0};
    unsigned kills;
    unsigned resumes;
    const tl_stats_t *s = &direct.dec.stats;
    uint32_t errs;

    /* the VM gate's lost-hello replay file is this splice, byte for byte */
    {
        size_t fsize;
        uint8_t *file = read_file(NOHELLO_CAPTURE, &fsize);
        CHECK(fsize == size && memcmp(file, data, size) == 0);
        free(file);
    }

    decode_direct(data, size, &direct, &direct_log);
    errs = s->err_oversize + s->err_cobs + s->err_short + s->err_crc + s->err_version + s->err_length;
    printf("restart, hello lost: frames_ok=%u errs=%u err_crc=%u seq_lost=%u seq_unexpected=%u sender_restarts=%u "
           "alarms=%u\n",
           (unsigned)s->frames_ok, (unsigned)errs, (unsigned)s->err_crc, (unsigned)s->seq_lost,
           (unsigned)s->seq_unexpected, (unsigned)s->sender_restarts, (unsigned)direct.alarms);
    CHECK(s->frames_ok == 2999u + 1u + 2000u); /* no hello */
    CHECK(errs == 2u && s->err_crc >= 1u);     /* the cut frame and the hello */
    CHECK(s->seq_lost == 0u && s->seq_unexpected == 0u && s->sender_restarts == 1u);
    CHECK(direct.cause_known == 1u && direct.reset_cause == TL_RESET_PIN && direct.prev_fault == 0u);
    CHECK(direct.alarms == 1u && direct.alarm_held == 0u && direct.restart_pending == 0u && direct.last_seq == 2001);

    run_ring(data, size, 2000, &killed_log, &killed, &kills, &resumes);
    printf("restart, hello lost, kill/resume: kills=%u resumes=%u frames_ok=%u seq_lost=%u sender_restarts=%u alarms=%u\n",
           kills, resumes, (unsigned)killed.dec.stats.frames_ok, (unsigned)killed.dec.stats.seq_lost,
           (unsigned)killed.dec.stats.sender_restarts, (unsigned)killed.alarms);
    CHECK(kills >= 500u);
    CHECK(memcmp(&killed.dec.stats, s, sizeof *s) == 0);
    CHECK(killed.alarms == direct.alarms);
    CHECK(killed.reset_cause == direct.reset_cause && killed.cause_known == direct.cause_known);
    CHECK(killed_log.n == direct_log.n);
    CHECK(memcmp(killed_log.seq, direct_log.seq, direct_log.n * sizeof *direct_log.seq) == 0);

    free(direct_log.seq);
    free(killed_log.seq);
    free(data);
    free(cap);
}

/* A checkpoint taken across a sequence gap and an error incident restores both. */
static void test_monitor_ckpt_fields(void)
{
    tl_monitor_t a;
    tl_monitor_t b;
    tl_monitor_ckpt_t ck;

    tl_monitor_init(&a);
    CHECK(tl_monitor_at_boundary(&a) == 0); /* not synced */
    tl_monitor_feed(&a, 0x00);
    CHECK(tl_monitor_at_boundary(&a) == 1);
    tl_monitor_feed(&a, 0x05);
    CHECK(tl_monitor_at_boundary(&a) == 0); /* partial frame */
    tl_monitor_feed(&a, 0x00);              /* short frame: error incident */
    CHECK(tl_monitor_at_boundary(&a) == 1);
    CHECK(a.in_incident == 1u && a.alarm_held == 1u && a.alarms == 0u); /* its alarm waits for the next valid frame */
    a.dec.have_ref = 1u;
    a.dec.last_seq = 0x1234u;
    a.first_seq = 7;
    a.last_seq = 0x1234;
    tl_monitor_save(&a, &ck);
    memset(&b, 0x5A, sizeof b);
    tl_monitor_restore(&b, &ck);
    CHECK(memcmp(&b.dec.stats, &a.dec.stats, sizeof a.dec.stats) == 0);
    CHECK(b.dec.have_ref == 1u && b.dec.last_seq == 0x1234u && b.dec.n == 0u && b.dec.overflow == 0u);
    CHECK(b.alarms == 0u && b.alarm_held == 1u && b.in_incident == 1u && b.first_seq == 7 && b.last_seq == 0x1234);
    CHECK(b.synced == 1u && b.input_err == 0);
    CHECK(sizeof ck <= TL_RING_CKPT_MAX);
    /* the sync and discard states survive a checkpoint too */
    tl_monitor_init(&a);
    tl_monitor_save(&a, &ck);
    tl_monitor_restore(&b, &ck);
    CHECK(b.synced == 0u);
    a.synced = 1u;
    a.dec.overflow = 1u;
    tl_monitor_save(&a, &ck);
    tl_monitor_restore(&b, &ck);
    CHECK(b.synced == 1u && b.dec.overflow == 1u);
}

/*
 * Review finding (M4b): a long stretch without any 0x00 (line noise) must not stop the commit position. Before the fix the
 * consumer committed only after a 0x00, so more than a ring of noise left the producer with no room forever. Here 70 KiB
 * of 0x01 go through a 4 KiB ring, before and after the start-up sync, then the whole capture; with kills on top, the
 * result must equal a direct decode and nothing may be dropped (the test producer waits for room, so a stuck commit would
 * hang it: the loop bound below turns that into a failure).
 */
static void test_noise_without_delimiter(void)
{
    size_t cap_size;
    uint8_t *cap = read_capture(&cap_size);
    size_t noise = 70u * 1024u;
    size_t size = noise + 17u + noise + cap_size;
    uint8_t *data = malloc(size);
    tl_monitor_t direct;
    tl_monitor_t got;
    seqlog_t direct_log = {0};
    seqlog_t got_log = {0};
    unsigned kills;
    unsigned resumes;

    CHECK(data != NULL);
    memset(data, 0x01, noise);                         /* before the start-up sync: no 0x00 at all */
    memcpy(data + noise, cap + 17u * 100u, 17u);       /* one whole frame with its 0x00: sync */
    memset(data + noise + 17u, 0x01, noise);           /* after the sync: oversize, discarded to the next 0x00 */
    memcpy(data + 2u * noise + 17u, cap, cap_size);
    decode_direct(data, size, &direct, &direct_log);
    CHECK(direct.dec.stats.err_oversize >= 1u);

    run_ring_sz(data, size, 4096, 0, &got_log, &got, &kills, &resumes);
    CHECK(memcmp(&got.dec.stats, &direct.dec.stats, sizeof direct.dec.stats) == 0);
    CHECK(got.sync_discarded == direct.sync_discarded);
    CHECK(got_log.n == direct_log.n);
    got_log.n = 0;
    run_ring_sz(data, size, 4096, 500, &got_log, &got, &kills, &resumes);
    printf("noise kill/resume: kills=%u frames_ok=%u err_oversize=%u\n", kills, (unsigned)got.dec.stats.frames_ok,
           (unsigned)got.dec.stats.err_oversize);
    CHECK(kills >= 100u);
    CHECK(memcmp(&got.dec.stats, &direct.dec.stats, sizeof direct.dec.stats) == 0);
    CHECK(got.sync_discarded == direct.sync_discarded && got.alarms == direct.alarms);
    CHECK(got_log.n == direct_log.n);
    CHECK(memcmp(got_log.seq, direct_log.seq, direct_log.n * sizeof *direct_log.seq) == 0);
    free(direct_log.seq);
    free(got_log.seq);
    free(data);
    free(cap);
}

static void test_claim(void)
{
    tl_ring_t r;

    CHECK(tl_ring_format(&r, g_mem, sizeof g_mem, 256) == TL_RING_OK);
    CHECK(tl_ring_owner(&r) == 0u);
    CHECK(tl_ring_claim(&r, 0u, 100u) == 1);
    CHECK(tl_ring_owner(&r) == 100u);
    CHECK(tl_ring_claim(&r, 0u, 200u) == 0);   /* someone else holds it */
    CHECK(tl_ring_owner(&r) == 100u);
    CHECK(tl_ring_claim(&r, 100u, 200u) == 1); /* take over from a known (dead) owner */
    CHECK(tl_ring_owner(&r) == 200u);
}

/* Review 2026-12-09 finding 6: a pid that exists is the owner only while its liveness counter moves. */
static void test_claim_decide(void)
{
    tl_ring_t r;
    tl_claim_watch_t w;

    memset(&w, 0, sizeof w);
    CHECK(tl_ring_format(&r, g_mem, sizeof g_mem, 256) == TL_RING_OK);
    CHECK(tl_ring_owner_gen(&r) == 0u);
    tl_ring_owner_beat(&r);
    tl_ring_owner_beat(&r);
    CHECK(tl_ring_owner_gen(&r) == 2u);
    CHECK(tl_claim_decide(&w, 0u, 0u, 0) == 0);                 /* no owner: take it */
    CHECK(tl_claim_decide(&w, 100u, 2u, 0) == 0);               /* its process is gone: take it (kill said ESRCH) */
    /* a LIVE owner keeps bumping: always busy, however long the claimant waits */
    memset(&w, 0, sizeof w);
    for (uint32_t g = 2u; g < 40u; g++) {
        CHECK(tl_claim_decide(&w, 100u, g, 1) == 1);
    }
    /* the pid exists but is another process (reused): the counter stands still; busy for the first polls, then the claimant
     * takes the ring and the CAS on the owner word hands it over */
    memset(&w, 0, sizeof w);
    CHECK(tl_claim_decide(&w, 100u, 7u, 1) == 1); /* first sight */
    for (unsigned i = 1; i < TL_CLAIM_STALE_POLLS; i++) {
        CHECK(tl_claim_decide(&w, 100u, 7u, 1) == 1);
    }
    CHECK(tl_claim_decide(&w, 100u, 7u, 1) == 0);
    CHECK(tl_ring_claim(&r, 0u, 100u) == 1 && tl_ring_claim(&r, 100u, 200u) == 1 && tl_ring_owner(&r) == 200u);
    /* a counter that moved once in the middle restarts the wait; a different owner too */
    memset(&w, 0, sizeof w);
    CHECK(tl_claim_decide(&w, 100u, 7u, 1) == 1 && tl_claim_decide(&w, 100u, 7u, 1) == 1 && tl_claim_decide(&w, 100u, 7u, 1) == 1);
    CHECK(tl_claim_decide(&w, 100u, 8u, 1) == 1 && w.same == 0u);
    CHECK(tl_claim_decide(&w, 300u, 8u, 1) == 1 && w.same == 0u);
    /* the counter wraps like any u32 */
    tl_ring_owner_beat(&r);
    atomic_store(&r.h->owner_gen, 0xFFFFFFFFu);
    tl_ring_owner_beat(&r);
    CHECK(tl_ring_owner_gen(&r) == 0u);
}

/* Two threads, the real concurrency between tl_rx and tl_gw: the producer feeds the capture in random chunks (waiting for
 * room), the consumer decodes and commits. The result must equal a direct decode. */
static tl_ring_t g_tr;
static const uint8_t *g_tdata;
static size_t g_tsize;

static void *producer_thread(void *arg)
{
    size_t fed = 0;
    uint32_t seed = 777u;

    (void)arg;
    while (fed < g_tsize) {
        size_t want;
        size_t room;
        seed = seed * 1103515245u + 12345u;
        want = 1u + (seed >> 8) % 300u;
        /* Read the free space once: the consumer commits concurrently, so a second call can return more than the
         * first, and more than the data left. Clamp to the data left last. */
        room = tl_ring_free(&g_tr);
        if (want > room) {
            want = room;
        }
        if (want > g_tsize - fed) {
            want = g_tsize - fed;
        }
        fed += tl_ring_write(&g_tr, g_tdata + fed, want);
    }
    tl_ring_set_eof(&g_tr);
    return NULL;
}

/* Review: one producer at a time. Two new producers race for a ring whose producer is gone: exactly one wins, the
 * other is told who holds it. A ring whose producer reached eof is not taken over (nothing left to continue). */
static void test_producer_exclusive(void)
{
    tl_ring_t a;
    tl_ring_t b;
    tl_ring_t c;
    uint32_t holder = 7u;

    memset(g_mem, 0, sizeof g_mem);
    CHECK(tl_ring_format(&a, g_mem, sizeof g_mem, 4096u) == TL_RING_OK);
    tl_ring_set_producer(&a, 10u);
    CHECK(tl_ring_write(&a, (const uint8_t *)"abc", 3u) == 3u);
    /* 10 is gone; 11 and 12 both saw holder 10 */
    CHECK(tl_ring_reattach(&b, g_mem, sizeof g_mem, 4096u, 10u, 11u, &holder) == TL_RING_OK);
    CHECK(holder == 0u);
    CHECK(tl_ring_reattach(&c, g_mem, sizeof g_mem, 4096u, 10u, 12u, &holder) == TL_RING_EBUSY);
    CHECK(holder == 11u);
    CHECK(tl_ring_producer_restarts(&b) == 1u); /* the loser did not count */
    CHECK(tl_ring_write_pos(&b) == 3u);
    /* a ring with no producer recorded (0) is taken with expected 0 */
    memset(g_mem, 0, sizeof g_mem);
    CHECK(tl_ring_format(&a, g_mem, sizeof g_mem, 4096u) == TL_RING_OK);
    CHECK(tl_ring_reattach(&b, g_mem, sizeof g_mem, 4096u, 0u, 20u, NULL) == TL_RING_OK);
    /* eof: refused, holder untouched by the caller's guess, nothing counted */
    tl_ring_set_eof(&b);
    CHECK(tl_ring_reattach(&c, g_mem, sizeof g_mem, 4096u, 20u, 21u, &holder) == TL_RING_EEOF);
    CHECK(holder == 0u);
    CHECK(tl_ring_producer_restarts(&b) == 1u);
    /* the beat counter: formatted at 0, counts every beat, survives a take-over */
    CHECK(tl_ring_producer_beat(&b) == 0u);
    tl_ring_beat(&b);
    tl_ring_beat(&b);
    CHECK(tl_ring_attach(&c, g_mem, sizeof g_mem) == TL_RING_OK && tl_ring_producer_beat(&c) == 2u);
    /* the stamped beat: 0 until the first, then the producer's time; it counts as a beat too */
    CHECK(tl_ring_producer_beat_ms(&c) == 0u);
    tl_ring_beat_at(&b, 123456u);
    CHECK(tl_ring_producer_beat_ms(&c) == 123456u && tl_ring_producer_beat(&c) == 3u);
    printf("producer exclusive: race winner=11 loser told 11, eof refused\n");
}

/* A hung producer is killed and a new one takes over the same ring (tl_ring_reattach) and continues the input at
 * tl_ring_consumed(). Kills land between a read of the input and its store (the read bytes die with the process). The
 * consumer must see every input byte exactly once and in order; with a small ring and a slow consumer some writes drop
 * bytes, and stored + dropped must still equal the input. */
static void test_producer_restart(void)
{
    static uint8_t input[60000];
    tl_ring_t prod;
    tl_ring_t cons;
    uint64_t off = 0;      /* producer's file offset */
    uint64_t pos = 0;      /* consumer position */
    uint64_t seen = 0;     /* bytes the consumer checked */
    uint64_t in_pos = 0;   /* input index the next stored byte must come from */
    uint32_t restarts = 0;
    int drop_phase;

    for (size_t i = 0; i < sizeof input; i++) {
        input[i] = (uint8_t)(i * 131u + (i >> 8));
    }
    for (drop_phase = 0; drop_phase < 2; drop_phase++) {
        uint32_t size = drop_phase ? 256u : 4096u;

        memset(g_mem, 0, sizeof g_mem);
        CHECK(tl_ring_reattach(&prod, g_mem, sizeof g_mem, size, 0u, 100u, NULL) == TL_RING_EMAGIC); /* nothing yet */
        CHECK(tl_ring_format(&prod, g_mem, sizeof g_mem, size) == TL_RING_OK);
        tl_ring_set_producer(&prod, 100u); /* producer "pids" are 100, 101, ... */
        CHECK(tl_ring_attach(&cons, g_mem, sizeof g_mem) == TL_RING_OK);
        CHECK(tl_ring_producer_restarts(&cons) == 0u);
        off = pos = seen = in_pos = 0;
        restarts = 0;
        while (off < sizeof input || pos < tl_ring_write_pos(&cons)) {
            uint8_t out[300];
            size_t rd;

            if (off < sizeof input) {
                size_t n = 1u + rnd(200);
                if (n > sizeof input - off) {
                    n = (size_t)(sizeof input - off);
                }
                off += n; /* read */
                if (rnd(25) == 0) {
                    /* killed before the store: a new producer takes over and continues where the ring says */
                    uint32_t holder = 0u;
                    uint32_t me = 101u + restarts;

                    CHECK(tl_ring_reattach(&prod, g_mem, sizeof g_mem, size == 256u ? 4096u : 256u, me - 1u, me, NULL) ==
                          TL_RING_ESIZE);
                    /* the caller does not know who holds it: refused, told the holder; then replaces exactly that one */
                    CHECK(tl_ring_reattach(&prod, g_mem, sizeof g_mem, size, 0u, me, &holder) == TL_RING_EBUSY);
                    CHECK(holder == me - 1u);
                    CHECK(tl_ring_reattach(&prod, g_mem, sizeof g_mem, size, holder, me, &holder) == TL_RING_OK);
                    CHECK(holder == 0u);
                    restarts++;
                    off = tl_ring_consumed(&prod);
                } else if (drop_phase == 0) {
                    /* no drops: wait for room like tl_rx without -P (store everything) */
                    size_t done = 0;
                    while (done < n) {
                        done += tl_ring_write(&prod, input + off - n + done, n - done);
                        if (done < n) {
                            rd = tl_ring_read(&cons, pos, out, sizeof out);
                            for (size_t i = 0; i < rd; i++) {
                                CHECK(out[i] == input[in_pos]);
                                in_pos++;
                            }
                            pos += rd;
                            seen += rd;
                            CHECK(tl_ring_commit(&cons, pos, NULL, 0) == 0);
                        }
                    }
                } else {
                    size_t got = tl_ring_write(&prod, input + off - n, n); /* like -P: a full ring drops the rest */
                    (void)got;
                }
            }
            /* slow consumer in the drop phase */
            rd = tl_ring_read(&cons, pos, out, drop_phase ? 1u + rnd(40) : sizeof out);
            for (size_t i = 0; i < rd; i++) {
                if (drop_phase == 0) {
                    CHECK(out[i] == input[in_pos]);
                    in_pos++;
                }
            }
            pos += rd;
            seen += rd;
            CHECK(tl_ring_commit(&cons, pos, NULL, 0) == 0);
        }
        CHECK(restarts > 10u);
        CHECK(tl_ring_producer_restarts(&cons) == restarts);
        CHECK(tl_ring_consumed(&cons) == sizeof input);
        CHECK(seen == tl_ring_write_pos(&cons));
        if (drop_phase == 0) {
            CHECK(seen == sizeof input);
            CHECK(tl_ring_overrun_bytes(&cons) == 0u);
        } else {
            CHECK(tl_ring_overrun_bytes(&cons) > 0u);
            CHECK(seen + tl_ring_overrun_bytes(&cons) == sizeof input);
        }
        printf("producer restart: ring=%u restarts=%u stored=%llu dropped=%llu\n", (unsigned)size, (unsigned)restarts,
               (unsigned long long)seen, (unsigned long long)tl_ring_overrun_bytes(&cons));
    }
}

static void test_two_threads(void)
{
    size_t size;
    uint8_t *data = read_capture(&size);
    tl_monitor_t direct;
    seqlog_t direct_log = {0};
    seqlog_t log = {0};
    consumer_t c;
    pthread_t t;

    decode_direct(data, size, &direct, &direct_log);
    CHECK(tl_ring_format(&g_tr, g_mem, sizeof g_mem, 1024) == TL_RING_OK);
    g_tdata = data;
    g_tsize = size;
    consumer_start(&c, &g_tr);
    CHECK(pthread_create(&t, NULL, producer_thread, NULL) == 0);
    while (!tl_ring_at_end(&g_tr, c.pos)) {
        consumer_step(&c, &g_tr, 1u + rnd(200), -1, &log);
    }
    CHECK(pthread_join(t, NULL) == 0);
    CHECK(tl_ring_overruns(&g_tr) == 0u);
    CHECK(memcmp(&c.mon.dec.stats, &direct.dec.stats, sizeof direct.dec.stats) == 0);
    CHECK(log.n == direct_log.n);
    CHECK(memcmp(log.seq, direct_log.seq, direct_log.n * sizeof *direct_log.seq) == 0);
    free(direct_log.seq);
    free(log.seq);
    free(data);
}

/* Review 2026-12-09 finding 1: the reboot rule's "reader alive" is a beat younger than one read timeout plus slack, and a stall
 * threshold must exceed that limit. A beat never seen is not fresh (the guard starts blind until the first beat). */
static void test_producer_fresh(void)
{
    CHECK(tl_producer_fresh(0u, 100u) == 0);                              /* no beat yet */
    CHECK(tl_producer_fresh(1000u, 1000u) == 1);                          /* just beat */
    CHECK(tl_producer_fresh(1000u, 1000u + TL_PRODUCER_FRESH_MS - 1u) == 1);
    CHECK(tl_producer_fresh(1000u, 1000u + TL_PRODUCER_FRESH_MS) == 0);   /* a hung reader: the beat stopped */
    CHECK(tl_producer_fresh(1000u, 1000u + 1500u) == 0);                  /* the old 1.5 s window is no longer enough */
    CHECK(tl_producer_fresh(1100u, 1000u) == 1);                          /* stored between the caller's two clock reads */
    CHECK(tl_producer_fresh(1000u + TL_PRODUCER_AHEAD_MS, 1000u) == 1 && tl_producer_fresh(1001u + TL_PRODUCER_AHEAD_MS, 1000u) == 0);
    CHECK(tl_producer_fresh(2000u, 1500u) == 0);                          /* a stamp far ahead is not a beat */
    CHECK(TL_PRODUCER_FRESH_MS > 500u);                                   /* longer than the 0.5 s serial read timeout */
    CHECK(tl_stall_threshold_ok(0u) == 1);                                /* stall detection off */
    CHECK(tl_stall_threshold_ok(TL_PRODUCER_FRESH_MS) == 0);
    CHECK(tl_stall_threshold_ok(500u) == 0 && tl_stall_threshold_ok(1u) == 0);
    CHECK(tl_stall_threshold_ok(TL_PRODUCER_FRESH_MS + 1u) == 1 && tl_stall_threshold_ok(2000u) == 1);
    /* a ring never beaten has no stamp (the guard starts blind); a beat gives one that is fresh at once */
    {
        tl_ring_t r;

        CHECK(tl_ring_format(&r, g_mem, sizeof g_mem, 1024u) == TL_RING_OK);
        CHECK(tl_ring_producer_beat_ms(&r) == 0u && tl_producer_fresh(tl_ring_producer_beat_ms(&r), 5000u) == 0);
        tl_ring_beat_at(&r, 5000u);
        CHECK(tl_producer_fresh(tl_ring_producer_beat_ms(&r), 5000u + 100u) == 1);
        CHECK(tl_producer_fresh(tl_ring_producer_beat_ms(&r), 5000u + 900u) == 0);
    }
}

int main(void)
{
    test_producer_fresh();
    test_sizes_and_header();
    test_side_slot();
    test_wrap();
    test_overrun();
    test_commit_and_resume();
    test_monitor_ckpt_fields();
    test_kill_resume_capture();
    test_restart_capture();
    test_restart_capture_lost_hello();
    test_noise_without_delimiter();
    test_claim();
    test_claim_decide();
    test_producer_restart();
    test_producer_exclusive();
    test_two_threads();
    printf("test_tl_ring: all passed\n");
    return 0;
}
