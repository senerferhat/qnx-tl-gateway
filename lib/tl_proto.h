/*
 * tl_proto.h - tl-proto v1 streaming decoder (portable C11, no QNX headers, no heap).
 *
 * Wire format and decoder rules: docs/tl-proto-v1.md. Written new for this repo.
 *
 *   wire   = COBS(record) 0x00
 *   record = version(1) type(1) seq(2, big-endian) len(1) payload(len) crc16(2, big-endian)
 *
 * The CRC is CRC-16/CCITT-FALSE over record bytes 0 .. 4 + len.
 */
#ifndef TL_PROTO_H
#define TL_PROTO_H

#include <stddef.h>
#include <stdint.h>

#define TL_PROTO_VERSION     0x01u
#define TL_DEC_BUF_SIZE      248u /* bytes between two delimiters; also the in-place COBS buffer */
#define TL_RECORD_MIN        7u   /* header (5) + crc (2) */
#define TL_RECORD_MAX        247u
#define TL_PAYLOAD_MAX       240u
#define TL_FRAME_WIRE_MAX    249u /* largest frame on the wire, delimiter included */

/* Frame types this repo interprets (docs/tl-proto-v1.md, "Frame types"). */
#define TL_TYPE_HELLO        0x01u /* sent once after the sender booted, with seq 0, after a lone 0x00 */
#define TL_TYPE_BOOT         0x04u /* sent once after hello: reset cause and previous-boot fault; a valid boot frame with
                                    * no hello just before it is taken as a sender restart too (the hello was lost) */
#define TL_BOOT_PAYLOAD_LEN  13u
#define TL_TYPE_BATTERY      0x03u /* optional, about once a second: pack voltage, current, SoC, temperature, alarm bits */
#define TL_BATTERY_PAYLOAD_LEN 13u

typedef enum {
    TL_DEC_CONT = 0,      /* nothing to report yet (also an idle 0x00) */
    TL_DEC_FRAME,         /* valid frame: read it with tl_decoder_frame() before the next feed */
    TL_DEC_ERR_OVERSIZE,  /* more than 248 bytes between two delimiters */
    TL_DEC_ERR_COBS,      /* a COBS block runs past the end of the frame */
    TL_DEC_ERR_SHORT,     /* record shorter than 7 bytes */
    TL_DEC_ERR_CRC,       /* CRC mismatch */
    TL_DEC_ERR_VERSION,   /* CRC valid, version is not 0x01 */
    TL_DEC_ERR_LENGTH     /* CRC valid, len does not match the record size */
} tl_dec_status_t;

/* One counter per outcome. 32-bit, they wrap. */
typedef struct {
    uint32_t frames_ok;
    uint32_t err_oversize;
    uint32_t err_cobs;
    uint32_t err_short;
    uint32_t err_crc;
    uint32_t err_version;
    uint32_t err_length;
    uint32_t seq_lost;       /* sum of (step - 1) over forward steps of 1 .. 0x8000 */
    uint32_t seq_unexpected; /* repeated seq, or a step of more than 0x8000 */
    uint32_t sender_restarts; /* valid hello frames, and valid boot frames with no hello just before them (hello lost):
                               * each one is the new sequence reference, not a loss */
} tl_stats_t;

/* A decoded frame. payload points into the decoder buffer: valid until the next feed. */
typedef struct {
    uint8_t version;
    uint8_t type;
    uint16_t seq;
    uint8_t len;
    const uint8_t *payload;
} tl_frame_t;

typedef struct {
    uint8_t buf[TL_DEC_BUF_SIZE];
    size_t n;               /* bytes collected for the current frame */
    size_t rec_len;         /* record length of the frame last handed out */
    uint8_t overflow;       /* oversize already reported, discard to the next 0x00 */
    uint8_t frame_ready;    /* last feed returned TL_DEC_FRAME */
    uint8_t have_ref;       /* a valid frame has been seen */
    uint8_t after_hello;    /* the last valid frame was a hello: a boot frame now is that restart's, not a new one */
    uint16_t last_seq;      /* sequence reference */
    tl_stats_t stats;
} tl_decoder_t;

/* CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, no reflection, no final XOR. */
uint16_t tl_crc16(const uint8_t *data, size_t len);

/*
 * Decode COBS in place. buf holds n bytes (no 0x00 inside) and the decoded record is written to the
 * start of buf, never past the read position. Returns 0 and sets *out_len, or -1 if a block runs past
 * the end (or a 0x00 is found); buf is then unspecified.
 */
int tl_cobs_decode_inplace(uint8_t *buf, size_t n, size_t *out_len);

void tl_decoder_init(tl_decoder_t *d);

/* Feed one received byte. Each frame attempt ends in exactly one status and one counter. */
tl_dec_status_t tl_decoder_feed(tl_decoder_t *d, uint8_t byte);

/* Fill *out with the frame from the last feed. Returns 0, or -1 if the last feed was not TL_DEC_FRAME. */
int tl_decoder_frame(const tl_decoder_t *d, tl_frame_t *out);

const tl_stats_t *tl_decoder_stats(const tl_decoder_t *d);

#endif /* TL_PROTO_H */
