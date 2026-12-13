/* tl_cmd.c - see tl_cmd.h. */
#include "tl_cmd.h"

#include <string.h>

static void put16(uint8_t *b, uint16_t v)
{
    b[0] = (uint8_t)(v >> 8);
    b[1] = (uint8_t)v;
}

static uint16_t get16(const uint8_t *b)
{
    return (uint16_t)(((unsigned)b[0] << 8) | b[1]);
}

size_t tl_frame_encode(uint8_t type, uint16_t seq, const uint8_t *payload, uint8_t len, uint8_t *out, size_t cap)
{
    uint8_t rec[TL_RECORD_MAX];
    size_t rn = 5u + len + 2u;
    size_t o = 0, code_at = 0;
    uint8_t code = 1;
    uint16_t crc;

    if (len > TL_PAYLOAD_MAX || (len > 0 && payload == NULL) || out == NULL || cap < rn + 2u) {
        return 0; /* COBS adds one byte here (rn < 254), plus the delimiter */
    }
    rec[0] = TL_PROTO_VERSION;
    rec[1] = type;
    put16(&rec[2], seq);
    rec[4] = len;
    if (len > 0) {
        memcpy(&rec[5], payload, len);
    }
    crc = tl_crc16(rec, 5u + len);
    put16(&rec[5u + len], crc);

    /* COBS: each block = code byte (1 + number of non-zero bytes that follow) then those bytes; a record of at most 247
     * bytes never needs the 0xFF block split. */
    o = 1;
    for (size_t i = 0; i < rn; i++) {
        if (rec[i] == 0) {
            out[code_at] = code;
            code_at = o++;
            code = 1;
        } else {
            out[o++] = rec[i];
            code++;
        }
    }
    out[code_at] = code;
    out[o++] = 0x00;
    return o;
}

size_t tl_cmd_encode(uint16_t host_seq, const tl_cmd_t *c, uint8_t *out, size_t cap)
{
    uint8_t p[TL_CMD_PAYLOAD_LEN];

    put16(&p[0], c->cmd_seq);
    p[2] = c->op;
    put16(&p[3], c->arg);
    return tl_frame_encode(TL_TYPE_COMMAND, host_seq, p, (uint8_t)sizeof p, out, cap);
}

size_t tl_ack_encode(uint16_t node_seq, const tl_ack_t *a, uint8_t *out, size_t cap)
{
    uint8_t p[TL_ACK_PAYLOAD_LEN];

    put16(&p[0], a->cmd_seq);
    p[2] = a->op;
    p[3] = a->status;
    p[4] = a->mode;
    put16(&p[5], a->period_ms);
    put16(&p[7], a->rx_bad);
    return tl_frame_encode(TL_TYPE_ACK, node_seq, p, (uint8_t)sizeof p, out, cap);
}

int tl_cmd_parse(const tl_frame_t *f, tl_cmd_t *c)
{
    if (f == NULL || f->type != TL_TYPE_COMMAND || f->len != TL_CMD_PAYLOAD_LEN || f->payload == NULL) {
        return -1;
    }
    c->cmd_seq = get16(&f->payload[0]);
    c->op = f->payload[2];
    c->arg = get16(&f->payload[3]);
    return 0;
}

int tl_cmd_is_duplicate(int have_last, const tl_cmd_t *last, const tl_cmd_t *c)
{
    if (!have_last || last == NULL || c == NULL) {
        return 0;
    }
    return last->cmd_seq == c->cmd_seq && last->op == c->op && last->arg == c->arg;
}

uint8_t tl_cmd_node_status(int *have_last, tl_cmd_t *last, const tl_cmd_t *c)
{
    if (tl_cmd_is_duplicate(*have_last, last, c)) {
        return TL_ACK_DUPLICATE;
    }
    if (c->op < TL_OP_PING || c->op > TL_OP_REBOOT) {
        return TL_ACK_UNKNOWN_OP;
    }
    if ((c->op == TL_OP_SET_PERIOD && (c->arg < TL_ENV_PERIOD_MIN || c->arg > TL_ENV_PERIOD_MAX)) ||
        (c->op == TL_OP_SAFE_MODE && c->arg > 1u) || (c->op == TL_OP_REBOOT && c->arg != TL_REBOOT_MAGIC)) {
        return TL_ACK_BAD_ARG;
    }
    *have_last = 1;
    *last = *c;
    return TL_ACK_APPLIED;
}

int tl_ack_parse(const tl_frame_t *f, tl_ack_t *a)
{
    if (f == NULL || f->type != TL_TYPE_ACK || f->len != TL_ACK_PAYLOAD_LEN || f->payload == NULL) {
        return -1;
    }
    a->cmd_seq = get16(&f->payload[0]);
    a->op = f->payload[2];
    a->status = f->payload[3];
    a->mode = f->payload[4];
    a->period_ms = get16(&f->payload[5]);
    a->rx_bad = get16(&f->payload[7]);
    return 0;
}

const char *tl_verdict_name(tl_verdict_t v)
{
    static const char *const names[TL_V_COUNT] = {
        "accept", "rej_opcode", "rej_arg", "rej_rate", "rej_safe_rate", "rej_reboot_talking", "rej_reboot_alarm",
        "rej_reboot_rate", "rej_busy", "rej_queue_full", "rej_no_downlink", "rej_reboot_blind"};

    return ((unsigned)v < TL_V_COUNT) ? names[v] : "?";
}

const char *tl_op_name(uint8_t op)
{
    switch (op) {
    case TL_OP_PING:
        return "ping";
    case TL_OP_SET_PERIOD:
        return "set_period";
    case TL_OP_SAFE_MODE:
        return "safe_mode";
    case TL_OP_REBOOT:
        return "reboot";
    default:
        return "unknown";
    }
}

void tl_guard_init(tl_guard_t *g, uint16_t seed)
{
    memset(g, 0, sizeof *g);
    g->next_cmd_seq = (seed == 0) ? 1u : seed;
}

_Static_assert(sizeof(tl_guard_ckpt_t) == 160u, "tl_guard_ckpt_t: fixed layout, no implicit padding (side slot of ring version 8; a blob of another length is not restored)");
_Static_assert(TL_V_COUNT == 12, "tl_guard_ckpt_t holds rejected[TL_V_COUNT]: a new verdict changes the saved layout");

void tl_guard_save(const tl_guard_t *g, tl_guard_ckpt_t *c)
{
    memset(c, 0, sizeof *c);
    c->last_cmd_ms = g->last_cmd_ms;
    c->last_safe_ms = g->last_safe_ms;
    c->last_reboot_ms = g->last_reboot_ms;
    c->proposed = g->proposed;
    c->accepted = g->accepted;
    c->cmd_written = g->cmd_written;
    c->frames_written = g->frames_written;
    c->send_failed = g->send_failed;
    c->acked = g->acked;
    c->ack_not_applied = g->ack_not_applied;
    c->acks_stale = g->acks_stale;
    c->retries = g->retries;
    c->unresponsive = g->unresponsive;
    c->reboots_seen = g->reboots_seen;
    c->reboots_cancelled = g->reboots_cancelled;
    memcpy(c->rejected, g->rejected, sizeof c->rejected);
    c->resumes = g->resumes;
    c->inflight_dropped = g->inflight_dropped;
    c->next_cmd_seq = g->next_cmd_seq;
    c->host_seq = g->host_seq;
    c->have_cmd = g->have_cmd;
    c->have_safe = g->have_safe;
    c->have_reboot = g->have_reboot;
    c->pending = g->pending;
    c->cur_seq = g->cur.cmd_seq;
    c->cur_arg = g->cur.arg;
    c->cur_op = g->cur.op;
    c->tries = (g->tries > 255u) ? 255u : (uint8_t)g->tries;
    c->view.last_cmd_seq = -1; /* tl_gw fills the node view; unknown until then */
    c->view.last_ack_seq = -1;
    c->view.node_mode = -1;
    c->view.node_period_ms = -1;
    c->view.node_rx_bad = -1;
    c->view.last_ack_status = -1;
}

static uint64_t not_after(uint64_t t, uint64_t now)
{
    return (t > now) ? now : t;
}

void tl_guard_restore(tl_guard_t *g, const tl_guard_ckpt_t *c, uint64_t now_ms)
{
    g->last_cmd_ms = not_after(c->last_cmd_ms, now_ms);
    g->last_safe_ms = not_after(c->last_safe_ms, now_ms);
    g->last_reboot_ms = not_after(c->last_reboot_ms, now_ms);
    g->have_cmd = (c->have_cmd != 0u);
    g->have_safe = (c->have_safe != 0u);
    g->have_reboot = (c->have_reboot != 0u);
    g->proposed = c->proposed;
    g->accepted = c->accepted;
    g->cmd_written = c->cmd_written;
    g->frames_written = c->frames_written;
    g->send_failed = c->send_failed;
    g->acked = c->acked;
    g->ack_not_applied = c->ack_not_applied;
    g->acks_stale = c->acks_stale;
    g->retries = c->retries;
    g->unresponsive = c->unresponsive;
    g->reboots_seen = c->reboots_seen;
    g->reboots_cancelled = c->reboots_cancelled;
    memcpy(g->rejected, c->rejected, sizeof g->rejected);
    g->next_cmd_seq = (c->next_cmd_seq == 0u) ? 1u : c->next_cmd_seq;
    g->host_seq = c->host_seq;
    g->resumes = c->resumes + 1u;
    g->inflight_dropped = c->inflight_dropped;
    g->pending = 0;
    g->tries = 0;
    if (c->pending != 0u) {
        /* The same argument rules as at the accept (security review, run 8): a saved blob is not trusted more than a proposal. */
        int arg_ok = !((c->cur_op == TL_OP_SET_PERIOD && (c->cur_arg < TL_ENV_PERIOD_MIN || c->cur_arg > TL_ENV_PERIOD_MAX)) ||
                       (c->cur_op == TL_OP_SAFE_MODE && c->cur_arg > 1u) ||
                       (c->cur_op == TL_OP_REBOOT && c->cur_arg != TL_REBOOT_MAGIC));

        if (c->cur_op >= TL_OP_PING && c->cur_op <= TL_OP_REBOOT && c->cur_seq != 0u && arg_ok &&
            c->tries <= TL_ACK_RETRIES + 1u) {
            g->pending = 1;
            g->cur.cmd_seq = c->cur_seq;
            g->cur.op = c->cur_op;
            g->cur.arg = c->cur_arg;
            g->tries = c->tries; /* 0: the first frame was perhaps never written; tl_guard_tick sends it at once */
            g->sent_ms = now_ms;
        } else {
            g->inflight_dropped++;
        }
    }
}

void tl_guard_assume_recent(tl_guard_t *g, uint64_t now_ms)
{
    g->last_cmd_ms = now_ms;
    g->last_safe_ms = now_ms;
    g->last_reboot_ms = now_ms;
    g->have_cmd = 1;
    g->have_safe = 1;
    g->have_reboot = 1;
}

void tl_guard_distrust(tl_guard_t *g, uint64_t now_ms)
{
    uint16_t before = g->next_cmd_seq;

    tl_guard_assume_recent(g, now_ms);
    if (g->pending) {
        g->pending = 0; /* the in-flight command of an older copy may not be the one on the wire */
        g->tries = 0;
        g->inflight_dropped++;
    }
    g->next_cmd_seq = (uint16_t)(g->next_cmd_seq + TL_GUARD_SEQ_SKIP);
    if (g->next_cmd_seq < before) {
        g->next_cmd_seq = (uint16_t)(g->next_cmd_seq + 1u); /* wrapped: 0 is never used, so skip one more */
    }
}

static int within(int have, uint64_t last, uint64_t now, uint32_t gap)
{
    return have && now - last < gap; /* the clock is monotonic: now >= last */
}

tl_verdict_t tl_guard_propose(tl_guard_t *g, uint8_t op, uint16_t arg, const tl_link_t *link, uint64_t now_ms)
{
    tl_verdict_t v = TL_V_ACCEPT;

    g->proposed++;
    if (op < TL_OP_PING || op > TL_OP_REBOOT) {
        v = TL_V_REJ_OPCODE;
    } else if ((op == TL_OP_SET_PERIOD && (arg < TL_ENV_PERIOD_MIN || arg > TL_ENV_PERIOD_MAX)) ||
               (op == TL_OP_SAFE_MODE && arg > 1u) || (op == TL_OP_REBOOT && arg != TL_REBOOT_MAGIC)) {
        v = TL_V_REJ_ARG;
    } else if (op == TL_OP_REBOOT && !link->input_alive) {
        v = TL_V_REJ_REBOOT_BLIND;
    } else if (op == TL_OP_REBOOT && !link->stalled) {
        v = TL_V_REJ_REBOOT_TALKING;
    } else if (op == TL_OP_REBOOT && link->other_latched) {
        v = TL_V_REJ_REBOOT_ALARM;
    } else if (op == TL_OP_REBOOT && within(g->have_reboot, g->last_reboot_ms, now_ms, TL_ENV_REBOOT_GAP_MS)) {
        v = TL_V_REJ_REBOOT_RATE;
    } else if (g->pending) {
        v = TL_V_REJ_BUSY;
    } else if (within(g->have_cmd, g->last_cmd_ms, now_ms, TL_ENV_CMD_GAP_MS)) {
        v = TL_V_REJ_RATE;
    } else if (op == TL_OP_SAFE_MODE && within(g->have_safe, g->last_safe_ms, now_ms, TL_ENV_SAFE_GAP_MS)) {
        v = TL_V_REJ_SAFE_RATE;
    } else if (!link->downlink_ok) {
        v = TL_V_REJ_NO_DOWNLINK;
    }
    if (v != TL_V_ACCEPT) {
        g->rejected[v]++;
        return v;
    }
    g->accepted++;
    g->have_cmd = 1;
    g->last_cmd_ms = now_ms;
    if (op == TL_OP_SAFE_MODE) {
        g->have_safe = 1;
        g->last_safe_ms = now_ms;
    }
    if (op == TL_OP_REBOOT) {
        g->have_reboot = 1;
        g->last_reboot_ms = now_ms;
    }
    g->cur.cmd_seq = g->next_cmd_seq++;
    if (g->next_cmd_seq == 0) {
        g->next_cmd_seq = 1; /* 0 is never used, so a zeroed ack never matches */
    }
    g->cur.op = op;
    g->cur.arg = (op == TL_OP_PING) ? 0u : arg;
    g->pending = 1;
    g->tries = 0;
    return v;
}

size_t tl_guard_frame(tl_guard_t *g, uint64_t now_ms, uint8_t *out, size_t cap)
{
    size_t n;

    if (!g->pending) {
        return 0;
    }
    if (cap < 1u) {
        g->pending = 0;
        g->send_failed++;
        return 0;
    }
    out[0] = 0x00;
    n = tl_cmd_encode(g->host_seq, &g->cur, out + 1, cap - 1u);
    if (n == 0) {
        g->pending = 0; /* cannot go out: end it as not sent instead of leaving the guard busy for ever */
        g->send_failed++;
        return 0;
    }
    n++;
    g->host_seq++;
    g->tries++;
    g->sent_ms = now_ms;
    return n;
}

void tl_guard_sent(tl_guard_t *g, int ok)
{
    if (!g->pending || g->tries == 0) {
        return;
    }
    if (ok) {
        g->frames_written++;
        if (g->tries == 1u) {
            g->cmd_written++;
        }
    } else {
        g->pending = 0;
        g->send_failed++;
    }
}

int tl_guard_due(const tl_guard_t *g, uint64_t *due_ms)
{
    if (!g->pending) {
        return 0;
    }
    if (g->tries == 0) {
        *due_ms = g->sent_ms; /* resumed before its first frame: due now */
        return 1;
    }
    *due_ms = g->sent_ms + TL_ACK_TIMEOUT_MS; /* tl_guard_tick acts when now - sent_ms >= the timeout */
    return 1;
}

tl_guard_action_t tl_guard_tick(tl_guard_t *g, uint64_t now_ms, const tl_link_t *link)
{
    if (!g->pending || (g->tries != 0 && now_ms - g->sent_ms < TL_ACK_TIMEOUT_MS)) {
        return TL_GA_NONE;
    }
    if (g->cur.op == TL_OP_REBOOT && g->tries <= TL_ACK_RETRIES &&
        (!link->input_alive || !link->stalled || link->other_latched)) {
        /* The reboot rule holds at the send, not for ever: the node may have come back (the frame was lost and the node
         * reset for another reason), or a path alarm may have latched since the accept (code review, run 6). A resend
         * now would break the rule. */
        g->pending = 0;
        g->reboots_cancelled++;
        return TL_GA_CANCELLED;
    }
    if (g->tries == 0) {
        return TL_GA_RESEND; /* a resumed command's FIRST frame: not a retry */
    }
    if (g->tries <= TL_ACK_RETRIES) {
        g->retries++;
        return TL_GA_RESEND;
    }
    g->pending = 0;
    g->unresponsive++;
    return TL_GA_UNRESPONSIVE;
}

int tl_guard_ack(tl_guard_t *g, const tl_ack_t *a)
{
    if (!g->pending || g->tries == 0 || a->cmd_seq != g->cur.cmd_seq || a->op != g->cur.op) {
        g->acks_stale++;
        return 0;
    }
    g->pending = 0;
    g->acked++;
    if (a->status != TL_ACK_APPLIED && !(a->status == TL_ACK_DUPLICATE && g->tries > 1u)) {
        g->ack_not_applied++;
    }
    return 1;
}

tl_uplink_t tl_uplink_classify(const tl_frame_t *f, tl_ack_t *a)
{
    if (f->type == TL_TYPE_ACK) {
        return tl_ack_parse(f, a) == 0 ? TL_UP_ACK : TL_UP_OTHER;
    }
    if (f->type == TL_TYPE_BOOT && f->len == TL_BOOT_PAYLOAD_LEN) {
        /* reset cause flags u32 big-endian at payload[0..3] (docs/tl-proto-v1.md "boot"): bit 1 is in the last byte */
        return (f->payload[3] & 0x02u) != 0u ? TL_UP_BOOT_SW : TL_UP_BOOT;
    }
    return TL_UP_OTHER;
}

int tl_guard_reboot_seen(tl_guard_t *g)
{
    if (!g->pending || g->tries == 0 || g->cur.op != TL_OP_REBOOT) {
        return 0;
    }
    g->pending = 0;
    g->reboots_seen++;
    return 1;
}
