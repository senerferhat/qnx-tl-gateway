/* tl_proto.c - tl-proto v1 streaming decoder. See tl_proto.h and docs/tl-proto-v1.md. */
#include "tl_proto.h"

#include <string.h>

uint16_t tl_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc = (uint16_t)(crc ^ (uint16_t)((uint16_t)data[i] << 8));
        for (int bit = 0; bit < 8; bit++) {
            if ((crc & 0x8000u) != 0u) {
                crc = (uint16_t)((uint16_t)(crc << 1) ^ 0x1021u);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

int tl_cobs_decode_inplace(uint8_t *buf, size_t n, size_t *out_len)
{
    size_t in = 0;
    size_t out = 0;

    while (in < n) {
        size_t code = buf[in++];
        if (code == 0u) {
            return -1;
        }
        if (code - 1u > n - in) { /* block runs past the end of the frame */
            return -1;
        }
        /* out <= in - 1 here, so the copy never overwrites bytes not yet read. */
        for (size_t j = 1; j < code; j++) {
            buf[out++] = buf[in++];
        }
        if (code < 0xFFu && in < n) {
            buf[out++] = 0u; /* the zero this block stood for; none after the last block */
        }
    }
    *out_len = out;
    return 0;
}

void tl_decoder_init(tl_decoder_t *d)
{
    memset(d, 0, sizeof(*d));
}

/* Judge one collected frame (n bytes, no delimiter). Checks run in the spec's order. */
static tl_dec_status_t finish_frame(tl_decoder_t *d)
{
    size_t n = d->n;
    size_t rec = 0;
    d->n = 0;

    if (tl_cobs_decode_inplace(d->buf, n, &rec) != 0) {
        d->stats.err_cobs++;
        return TL_DEC_ERR_COBS;
    }
    if (rec < TL_RECORD_MIN) {
        d->stats.err_short++;
        return TL_DEC_ERR_SHORT;
    }

    uint16_t want = (uint16_t)(((unsigned)d->buf[rec - 2u] << 8) | d->buf[rec - 1u]);
    if (tl_crc16(d->buf, rec - 2u) != want) {
        d->stats.err_crc++;
        return TL_DEC_ERR_CRC;
    }
    if (d->buf[0] != TL_PROTO_VERSION) {
        d->stats.err_version++;
        return TL_DEC_ERR_VERSION;
    }
    if ((size_t)d->buf[4] + TL_RECORD_MIN != rec) {
        d->stats.err_length++;
        return TL_DEC_ERR_LENGTH;
    }

    /* Sequence tracking: only valid frames move the reference. A hello frame says the sender restarted
     * (docs/tl-proto-v1.md: the receiver takes it as the new sequence reference instead of counting a loss). The sender
     * sends a boot frame only right after its hello, so a boot frame without a hello just before it also says the sender
     * restarted: the hello was lost (corrupted, or eaten by a start-up sync). Otherwise the boot frame's seq 1 would be
     * compared with the old reference and count thousands of frames as lost. */
    uint16_t seq = (uint16_t)(((unsigned)d->buf[2] << 8) | d->buf[3]);
    uint8_t type = d->buf[1];
    if (type == TL_TYPE_HELLO || (type == TL_TYPE_BOOT && !d->after_hello)) {
        d->stats.sender_restarts++;
    } else if (d->have_ref) {
        uint16_t step = (uint16_t)(seq - d->last_seq);
        if (step >= 1u && step <= 0x8000u) {
            d->stats.seq_lost += (uint32_t)(step - 1u);
        } else {
            d->stats.seq_unexpected++;
        }
    }
    d->have_ref = 1u;
    d->last_seq = seq;
    d->after_hello = (type == TL_TYPE_HELLO) ? 1u : 0u;

    d->rec_len = rec;
    d->stats.frames_ok++;
    d->frame_ready = 1u;
    return TL_DEC_FRAME;
}

tl_dec_status_t tl_decoder_feed(tl_decoder_t *d, uint8_t byte)
{
    d->frame_ready = 0u;

    if (byte != 0u) {
        if (d->overflow) {
            return TL_DEC_CONT; /* discarding up to the next delimiter */
        }
        if (d->n >= TL_DEC_BUF_SIZE) {
            d->overflow = 1u;
            d->n = 0;
            d->stats.err_oversize++;
            return TL_DEC_ERR_OVERSIZE;
        }
        d->buf[d->n++] = byte;
        return TL_DEC_CONT;
    }

    /* delimiter */
    if (d->overflow) {
        d->overflow = 0u;
        d->n = 0;
        return TL_DEC_CONT; /* the oversize error was already reported */
    }
    if (d->n == 0u) {
        return TL_DEC_CONT; /* idle delimiter */
    }
    return finish_frame(d);
}

int tl_decoder_frame(const tl_decoder_t *d, tl_frame_t *out)
{
    if (!d->frame_ready) {
        return -1;
    }
    out->version = d->buf[0];
    out->type = d->buf[1];
    out->seq = (uint16_t)(((unsigned)d->buf[2] << 8) | d->buf[3]);
    out->len = d->buf[4];
    out->payload = &d->buf[5];
    return 0;
}

const tl_stats_t *tl_decoder_stats(const tl_decoder_t *d)
{
    return &d->stats;
}
