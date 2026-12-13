#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tl_proto.h"

#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) {                                                                \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);  \
            exit(1);                                                                  \
        }                                                                             \
    } while (0)

/* Golden vectors from docs/tl-proto-v1.md. */
static const uint8_t G0_WIRE[] = {0x03, 0x01, 0x01, 0x01, 0x01, 0x03, 0xCD, 0xE9, 0x00};
static const uint8_t G1_WIRE[] = {0x0A, 0x01, 0x02, 0x12, 0x34, 0x02, 0x61, 0x62, 0x7E, 0xB1, 0x00};
static const uint8_t G2_WIRE[] = {0x06, 0x01, 0x10, 0xFF, 0xFF, 0x05, 0x02,
                                  0x11, 0x01, 0x04, 0x22, 0xC6, 0x8E, 0x00};

/* Feed n bytes; return the last status that was not CONT (CONT if there was none). */
static tl_dec_status_t feed_all(tl_decoder_t *d, const uint8_t *p, size_t n)
{
    tl_dec_status_t last = TL_DEC_CONT;
    for (size_t i = 0; i < n; i++) {
        tl_dec_status_t s = tl_decoder_feed(d, p[i]);
        if (s != TL_DEC_CONT) {
            last = s;
        }
    }
    return last;
}

/*
 * Test-side encoder: record = version type seq len_field payload crc, COBS, delimiter.
 * len_field is separate from payload_len so tests can lie about it. Returns the wire size.
 */
static size_t build_wire_crc(uint8_t version, uint8_t type, uint16_t seq, uint8_t len_field,
                             const uint8_t *payload, size_t payload_len, uint16_t crc_flip,
                             uint8_t *wire)
{
    uint8_t rec[TL_RECORD_MAX + 8];
    size_t r = 0;
    rec[r++] = version;
    rec[r++] = type;
    rec[r++] = (uint8_t)(seq >> 8);
    rec[r++] = (uint8_t)(seq & 0xFFu);
    rec[r++] = len_field;
    for (size_t i = 0; i < payload_len; i++) {
        rec[r++] = payload[i];
    }
    uint16_t crc = (uint16_t)(tl_crc16(rec, r) ^ crc_flip);
    rec[r++] = (uint8_t)(crc >> 8);
    rec[r++] = (uint8_t)(crc & 0xFFu);

    size_t code_at = 0;
    size_t o = 1;
    uint8_t code = 1;
    for (size_t i = 0; i < r; i++) {
        if (rec[i] == 0u) {
            wire[code_at] = code;
            code_at = o++;
            code = 1;
        } else {
            wire[o++] = rec[i];
            code++;
        }
    }
    wire[code_at] = code;
    wire[o++] = 0u;
    return o;
}

static size_t build_wire(uint8_t version, uint8_t type, uint16_t seq, uint8_t len_field,
                         const uint8_t *payload, size_t payload_len, uint8_t *wire)
{
    return build_wire_crc(version, type, seq, len_field, payload, payload_len, 0, wire);
}

/* Build a good frame with this seq (optionally with a wrong CRC) and feed it. */
static tl_dec_status_t send_seq(tl_decoder_t *d, uint16_t seq, uint16_t crc_flip)
{
    static const uint8_t pl[3] = {0x11, 0x00, 0x22};
    uint8_t w[TL_FRAME_WIRE_MAX + 4];
    size_t n = build_wire_crc(1, 0x02, seq, 3, pl, sizeof(pl), crc_flip, w);
    return feed_all(d, w, n);
}

static void test_crc(void)
{
    CHECK(tl_crc16((const uint8_t *)"123456789", 9) == 0x29B1u);
    CHECK(tl_crc16((const uint8_t *)"", 0) == 0xFFFFu);
}

static void test_cobs(void)
{
    uint8_t b[8] = {0x03, 0x01, 0x01, 0x01, 0x01, 0x03, 0xCD, 0xE9};
    static const uint8_t rec[7] = {0x01, 0x01, 0x00, 0x00, 0x00, 0xCD, 0xE9};
    size_t n = 0;
    CHECK(tl_cobs_decode_inplace(b, sizeof(b), &n) == 0);
    CHECK(n == 7 && memcmp(b, rec, 7) == 0);

    uint8_t bad[3] = {0x05, 0x01, 0x02};
    CHECK(tl_cobs_decode_inplace(bad, sizeof(bad), &n) == -1);
}

static void test_golden(void)
{
    tl_decoder_t d;
    tl_frame_t f;
    static const uint8_t p1[] = {0x61, 0x62};
    static const uint8_t p2[] = {0x00, 0x11, 0x00, 0x00, 0x22};

    tl_decoder_init(&d);
    CHECK(tl_decoder_frame(&d, &f) == -1);
    CHECK(feed_all(&d, G0_WIRE, sizeof(G0_WIRE)) == TL_DEC_FRAME);
    CHECK(tl_decoder_frame(&d, &f) == 0);
    CHECK(f.version == 1 && f.type == 0x01 && f.seq == 0x0000 && f.len == 0);
    CHECK(tl_decoder_stats(&d)->frames_ok == 1);

    tl_decoder_init(&d);
    CHECK(feed_all(&d, G1_WIRE, sizeof(G1_WIRE)) == TL_DEC_FRAME);
    CHECK(tl_decoder_frame(&d, &f) == 0);
    CHECK(f.version == 1 && f.type == 0x02 && f.seq == 0x1234 && f.len == 2);
    CHECK(memcmp(f.payload, p1, sizeof(p1)) == 0);

    tl_decoder_init(&d);
    CHECK(feed_all(&d, G2_WIRE, sizeof(G2_WIRE)) == TL_DEC_FRAME);
    CHECK(tl_decoder_frame(&d, &f) == 0);
    CHECK(f.version == 1 && f.type == 0x10 && f.seq == 0xFFFF && f.len == 5);
    CHECK(memcmp(f.payload, p2, sizeof(p2)) == 0);
    CHECK(tl_decoder_stats(&d)->frames_ok == 1);

    /* The test-side encoder agrees with the golden wire bytes. */
    uint8_t w[TL_FRAME_WIRE_MAX + 4];
    size_t n = build_wire(1, 0x10, 0xFFFF, 5, p2, sizeof(p2), w);
    CHECK(n == sizeof(G2_WIRE) && memcmp(w, G2_WIRE, n) == 0);
    n = build_wire(1, 0x02, 0x1234, 2, p1, sizeof(p1), w);
    CHECK(n == sizeof(G1_WIRE) && memcmp(w, G1_WIRE, n) == 0);

    /* A frame is only valid until the next feed. */
    CHECK(tl_decoder_feed(&d, 0x00) == TL_DEC_CONT);
    CHECK(tl_decoder_frame(&d, &f) == -1);
}

static void test_max_frame(void)
{
    uint8_t pl[TL_PAYLOAD_MAX];
    uint8_t w[TL_FRAME_WIRE_MAX + 4];
    tl_decoder_t d;
    tl_frame_t f;

    for (size_t i = 0; i < sizeof(pl); i++) {
        pl[i] = (uint8_t)(i % 7u); /* zeros inside */
    }
    size_t n = build_wire(1, 0x03, 7, (uint8_t)sizeof(pl), pl, sizeof(pl), w);
    CHECK(n == TL_FRAME_WIRE_MAX);
    tl_decoder_init(&d);
    CHECK(feed_all(&d, w, n) == TL_DEC_FRAME);
    CHECK(tl_decoder_frame(&d, &f) == 0);
    CHECK(f.len == TL_PAYLOAD_MAX && memcmp(f.payload, pl, sizeof(pl)) == 0);
}

static void test_corrupt_crc(void)
{
    uint8_t w[sizeof(G1_WIRE)];
    tl_decoder_t d;
    tl_decoder_init(&d);
    memcpy(w, G1_WIRE, sizeof(w));
    w[sizeof(w) - 2] ^= 0x01u; /* last CRC byte */
    CHECK(feed_all(&d, w, sizeof(w)) == TL_DEC_ERR_CRC);
    CHECK(tl_decoder_stats(&d)->err_crc == 1 && tl_decoder_stats(&d)->frames_ok == 0);
    CHECK(feed_all(&d, G1_WIRE, sizeof(G1_WIRE)) == TL_DEC_FRAME);
    CHECK(tl_decoder_stats(&d)->frames_ok == 1);
}

static void test_truncated(void)
{
    tl_decoder_t d;
    tl_decoder_init(&d);
    /* G1 cut after 6 bytes, then the delimiter: the first COBS block overruns the frame. */
    CHECK(feed_all(&d, G1_WIRE, 6) == TL_DEC_CONT);
    CHECK(tl_decoder_feed(&d, 0x00) == TL_DEC_ERR_COBS);
    CHECK(tl_decoder_stats(&d)->err_cobs == 1);
    CHECK(feed_all(&d, G1_WIRE, sizeof(G1_WIRE)) == TL_DEC_FRAME);
    CHECK(tl_decoder_stats(&d)->frames_ok == 1);
}

static void test_oversize(void)
{
    tl_decoder_t d;
    tl_decoder_init(&d);
    unsigned oversize = 0;
    for (unsigned i = 0; i < 300; i++) {
        tl_dec_status_t s = tl_decoder_feed(&d, 0x55);
        CHECK(s == TL_DEC_CONT || s == TL_DEC_ERR_OVERSIZE);
        if (s == TL_DEC_ERR_OVERSIZE) {
            CHECK(i == TL_DEC_BUF_SIZE); /* the 249th byte */
            oversize++;
        }
    }
    CHECK(oversize == 1);
    CHECK(tl_decoder_feed(&d, 0x00) == TL_DEC_CONT); /* end of the run: no second error */
    CHECK(tl_decoder_stats(&d)->err_oversize == 1);
    CHECK(feed_all(&d, G1_WIRE, sizeof(G1_WIRE)) == TL_DEC_FRAME);
    CHECK(tl_decoder_stats(&d)->frames_ok == 1);

    /* Exactly 248 bytes between delimiters is not oversize. */
    tl_decoder_init(&d);
    for (unsigned i = 0; i < TL_DEC_BUF_SIZE; i++) {
        CHECK(tl_decoder_feed(&d, 0x01) == TL_DEC_CONT);
    }
    CHECK(tl_decoder_feed(&d, 0x00) != TL_DEC_ERR_OVERSIZE);
    CHECK(tl_decoder_stats(&d)->err_oversize == 0);
}

static void test_resync(void)
{
    static const uint8_t garbage[] = {0x12, 0x34, 0x56, 0x78, 0x00};
    static const uint8_t tail[] = {0x61, 0x62, 0x7E, 0xB1, 0x00}; /* joined mid-frame */
    tl_decoder_t d;
    tl_decoder_init(&d);
    CHECK(feed_all(&d, garbage, sizeof(garbage)) == TL_DEC_ERR_COBS);
    CHECK(feed_all(&d, G1_WIRE, sizeof(G1_WIRE)) == TL_DEC_FRAME);

    tl_decoder_init(&d);
    CHECK(feed_all(&d, tail, sizeof(tail)) != TL_DEC_FRAME);
    CHECK(feed_all(&d, G0_WIRE, sizeof(G0_WIRE)) == TL_DEC_FRAME);
    CHECK(tl_decoder_stats(&d)->frames_ok == 1);
    CHECK(tl_decoder_stats(&d)->err_cobs + tl_decoder_stats(&d)->err_crc +
              tl_decoder_stats(&d)->err_short == 1);
}

static void test_short(void)
{
    /* Valid COBS, record of 6 bytes: one byte short of the minimum. */
    static const uint8_t rec6[] = {0x07, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x00};
    /* Record of 2 bytes. */
    static const uint8_t rec2[] = {0x03, 0x01, 0x01, 0x00};
    tl_decoder_t d;
    tl_decoder_init(&d);
    CHECK(feed_all(&d, rec6, sizeof(rec6)) == TL_DEC_ERR_SHORT);
    CHECK(feed_all(&d, rec2, sizeof(rec2)) == TL_DEC_ERR_SHORT);
    CHECK(tl_decoder_stats(&d)->err_short == 2);
    CHECK(feed_all(&d, G0_WIRE, sizeof(G0_WIRE)) == TL_DEC_FRAME);
}

static void test_wrong_version_and_length(void)
{
    static const uint8_t pl[4] = {1, 2, 3, 4};
    uint8_t w[TL_FRAME_WIRE_MAX + 4];
    tl_decoder_t d;
    tl_decoder_init(&d);

    size_t n = build_wire(2, 0x02, 1, 4, pl, sizeof(pl), w);
    CHECK(feed_all(&d, w, n) == TL_DEC_ERR_VERSION);
    CHECK(tl_decoder_stats(&d)->err_version == 1);

    n = build_wire(1, 0x02, 1, 5, pl, sizeof(pl), w); /* len too big for the record */
    CHECK(feed_all(&d, w, n) == TL_DEC_ERR_LENGTH);
    n = build_wire(1, 0x02, 1, 3, pl, sizeof(pl), w); /* len too small */
    CHECK(feed_all(&d, w, n) == TL_DEC_ERR_LENGTH);
    CHECK(tl_decoder_stats(&d)->err_length == 2);
    CHECK(tl_decoder_stats(&d)->err_crc == 0 && tl_decoder_stats(&d)->frames_ok == 0);

    /* Version and length are only judged after the CRC: a bad CRC wins over a bad version. */
    n = build_wire_crc(2, 0x02, 1, 4, pl, sizeof(pl), 0x0001u, w);
    CHECK(feed_all(&d, w, n) == TL_DEC_ERR_CRC);
}

static void test_sequence(void)
{
    tl_decoder_t d;
    tl_decoder_init(&d);
    const tl_stats_t *s = tl_decoder_stats(&d);

    CHECK(send_seq(&d, 10, 0) == TL_DEC_FRAME); /* first frame: no reference yet */
    CHECK(send_seq(&d, 11, 0) == TL_DEC_FRAME);
    CHECK(s->seq_lost == 0 && s->seq_unexpected == 0);

    CHECK(send_seq(&d, 14, 0) == TL_DEC_FRAME); /* 12 and 13 missing */
    CHECK(s->seq_lost == 2 && s->seq_unexpected == 0);

    CHECK(send_seq(&d, 14, 0) == TL_DEC_FRAME); /* repeat */
    CHECK(s->seq_lost == 2 && s->seq_unexpected == 1);

    CHECK(send_seq(&d, 5, 0) == TL_DEC_FRAME); /* backwards: new reference */
    CHECK(s->seq_lost == 2 && s->seq_unexpected == 2);
    CHECK(send_seq(&d, 6, 0) == TL_DEC_FRAME);
    CHECK(s->seq_lost == 2 && s->seq_unexpected == 2);

    /* Rejected frames do not move the reference. */
    CHECK(send_seq(&d, 9, 1) == TL_DEC_ERR_CRC);
    CHECK(send_seq(&d, 7, 0) == TL_DEC_FRAME);
    CHECK(s->seq_lost == 2 && s->seq_unexpected == 2);

    /* 7 -> 0xFFFF is a step of 0xFFF8 (more than 0x8000): unexpected, and 0xFFFF is the new
       reference. Then the wrap 0xFFFF -> 0x0000 is a step of 1. */
    CHECK(send_seq(&d, 0xFFFF, 0) == TL_DEC_FRAME);
    uint32_t lost = s->seq_lost;
    uint32_t unexp = s->seq_unexpected;
    CHECK(lost == 2 && unexp == 3);
    CHECK(send_seq(&d, 0x0000, 0) == TL_DEC_FRAME);
    CHECK(s->seq_lost == lost && s->seq_unexpected == unexp);

    /* A step of exactly 0x8000 is a loss of 0x7FFF; more than that is unexpected. */
    CHECK(send_seq(&d, 0x8000, 0) == TL_DEC_FRAME);
    CHECK(s->seq_lost == lost + 0x7FFFu && s->seq_unexpected == unexp);
    CHECK(send_seq(&d, 0x0000, 0) == TL_DEC_FRAME); /* step 0x8000 again */
    CHECK(s->seq_lost == lost + 0xFFFEu && s->seq_unexpected == unexp);
    CHECK(send_seq(&d, 0x8001, 0) == TL_DEC_FRAME); /* step 0x8001 */
    CHECK(s->seq_lost == lost + 0xFFFEu && s->seq_unexpected == unexp + 1);
}

/* A hello frame (type 0x01) is the sender's restart: new sequence reference, counted in sender_restarts, not as a loss.
 * A gap without a hello is still a loss. */
static void test_hello_restart(void)
{
    tl_decoder_t d;
    uint8_t w[TL_FRAME_WIRE_MAX + 4];
    static const uint8_t ver[] = {'f', 'w', '1'};
    size_t n;

    tl_decoder_init(&d);
    const tl_stats_t *s = tl_decoder_stats(&d);
    CHECK(send_seq(&d, 59367, 0) == TL_DEC_FRAME);
    CHECK(send_seq(&d, 59368, 0) == TL_DEC_FRAME);
    CHECK(tl_decoder_feed(&d, 0x00) == TL_DEC_CONT); /* the lone 0x00 before the hello */
    n = build_wire(1, TL_TYPE_HELLO, 0, sizeof ver, ver, sizeof ver, w);
    CHECK(feed_all(&d, w, n) == TL_DEC_FRAME);
    CHECK(s->sender_restarts == 1u && s->seq_lost == 0u && s->seq_unexpected == 0u);
    CHECK(send_seq(&d, 1, 0) == TL_DEC_FRAME);
    CHECK(send_seq(&d, 2, 0) == TL_DEC_FRAME);
    CHECK(s->seq_lost == 0u && s->seq_unexpected == 0u);

    /* the same jump without a hello: counted as loss, as before */
    CHECK(send_seq(&d, 6, 0) == TL_DEC_FRAME);
    CHECK(s->seq_lost == 3u && s->sender_restarts == 1u);

    /* a hello as the very first frame is counted too, and sets the reference */
    tl_decoder_init(&d);
    CHECK(feed_all(&d, G0_WIRE, sizeof G0_WIRE) == TL_DEC_FRAME);
    CHECK(send_seq(&d, 1, 0) == TL_DEC_FRAME);
    CHECK(s->sender_restarts == 1u && s->seq_lost == 0u && s->seq_unexpected == 0u);

    /* a hello with a bad CRC is rejected and is not a restart */
    n = build_wire_crc(1, TL_TYPE_HELLO, 0, 0, NULL, 0, 1, w);
    CHECK(feed_all(&d, w, n) == TL_DEC_ERR_CRC);
    CHECK(s->sender_restarts == 1u);
}

/* Review item 1: a boot frame (type 0x04) with no hello just before it is a sender restart (the hello was lost): new
 * reference, no loss. A boot frame right after its hello is that same restart, not a second one. */
static void test_boot_without_hello(void)
{
    tl_decoder_t d;
    uint8_t w[TL_FRAME_WIRE_MAX + 4];
    static const uint8_t ver[] = {'f', 'w'};
    static const uint8_t boot[TL_BOOT_PAYLOAD_LEN] = {0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    size_t n;

    tl_decoder_init(&d);
    const tl_stats_t *s = tl_decoder_stats(&d);
    CHECK(send_seq(&d, 59367, 0) == TL_DEC_FRAME);
    CHECK(send_seq(&d, 59368, 0) == TL_DEC_FRAME);
    n = build_wire_crc(1, TL_TYPE_HELLO, 0, sizeof ver, ver, sizeof ver, 1, w); /* the hello, corrupted */
    CHECK(feed_all(&d, w, n) == TL_DEC_ERR_CRC);
    n = build_wire(1, TL_TYPE_BOOT, 1, sizeof boot, boot, sizeof boot, w);
    CHECK(feed_all(&d, w, n) == TL_DEC_FRAME);
    CHECK(s->sender_restarts == 1u && s->seq_lost == 0u && s->seq_unexpected == 0u && !d.after_hello);
    CHECK(send_seq(&d, 2, 0) == TL_DEC_FRAME);
    CHECK(send_seq(&d, 3, 0) == TL_DEC_FRAME);
    CHECK(s->seq_lost == 0u && s->seq_unexpected == 0u && s->sender_restarts == 1u);

    /* hello then boot: one restart */
    n = build_wire(1, TL_TYPE_HELLO, 0, sizeof ver, ver, sizeof ver, w);
    CHECK(feed_all(&d, w, n) == TL_DEC_FRAME);
    CHECK(d.after_hello == 1u);
    n = build_wire(1, TL_TYPE_BOOT, 1, sizeof boot, boot, sizeof boot, w);
    CHECK(feed_all(&d, w, n) == TL_DEC_FRAME);
    CHECK(s->sender_restarts == 2u && s->seq_lost == 0u && s->seq_unexpected == 0u && d.after_hello == 0u);

    /* hello, a corrupted frame, then boot: the error does not clear after_hello (only valid frames move it) */
    n = build_wire(1, TL_TYPE_HELLO, 0, sizeof ver, ver, sizeof ver, w);
    CHECK(feed_all(&d, w, n) == TL_DEC_FRAME);
    CHECK(send_seq(&d, 1, 1) == TL_DEC_ERR_CRC);
    n = build_wire(1, TL_TYPE_BOOT, 1, sizeof boot, boot, sizeof boot, w);
    CHECK(feed_all(&d, w, n) == TL_DEC_FRAME);
    CHECK(s->sender_restarts == 3u && s->seq_lost == 0u);

    /* a boot frame as the very first frame (the receiver started during the sender's boot): a restart, sets the reference */
    tl_decoder_init(&d);
    CHECK(feed_all(&d, w, n) == TL_DEC_FRAME);
    CHECK(send_seq(&d, 2, 0) == TL_DEC_FRAME);
    CHECK(s->sender_restarts == 1u && s->seq_lost == 0u && s->seq_unexpected == 0u);
}

/* M4c review item 1 (b): a normal board reset, fresh decoder: data, lone 0x00, hello (seq 0), its boot frame
 * (seq 1), data (seq 2..). The hello and its boot frame are one restart, not two, and nothing is lost. */
static void test_hello_then_boot_counts_once(void)
{
    tl_decoder_t d;
    uint8_t w[TL_FRAME_WIRE_MAX + 4];
    static const uint8_t ver[] = {'f', 'w', '1'};
    static const uint8_t boot[TL_BOOT_PAYLOAD_LEN] = {0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    size_t n;

    tl_decoder_init(&d);
    const tl_stats_t *s = tl_decoder_stats(&d);
    CHECK(send_seq(&d, 59367, 0) == TL_DEC_FRAME);
    CHECK(send_seq(&d, 59368, 0) == TL_DEC_FRAME);
    CHECK(tl_decoder_feed(&d, 0x00) == TL_DEC_CONT);
    n = build_wire(1, TL_TYPE_HELLO, 0, sizeof ver, ver, sizeof ver, w);
    CHECK(feed_all(&d, w, n) == TL_DEC_FRAME);
    CHECK(s->sender_restarts == 1u);
    n = build_wire(1, TL_TYPE_BOOT, 1, sizeof boot, boot, sizeof boot, w);
    CHECK(feed_all(&d, w, n) == TL_DEC_FRAME);
    CHECK(s->sender_restarts == 1u);
    for (uint16_t q = 2; q < 50; q++) {
        CHECK(send_seq(&d, q, 0) == TL_DEC_FRAME);
    }
    CHECK(s->sender_restarts == 1u && s->seq_lost == 0u && s->seq_unexpected == 0u && s->frames_ok == 52u);
}

int main(void)
{
    test_crc();
    test_cobs();
    test_golden();
    test_max_frame();
    test_corrupt_crc();
    test_truncated();
    test_oversize();
    test_resync();
    test_short();
    test_wrong_version_and_length();
    test_sequence();
    test_hello_restart();
    test_boot_without_hello();
    test_hello_then_boot_counts_once();
    puts("test_tl_proto: ok");
    return 0;
}
