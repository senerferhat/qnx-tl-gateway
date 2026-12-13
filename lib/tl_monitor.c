/* tl_monitor.c - see tl_monitor.h. */
#include "tl_monitor.h"

#include <stdio.h>
#include <string.h>

/* Sum of every error counter. Counters only grow, so a change of the (wrapping) sum means some counter increased. */
static uint32_t error_sum(const tl_stats_t *s)
{
    return s->err_oversize + s->err_cobs + s->err_short + s->err_crc + s->err_version + s->err_length + s->seq_lost +
           s->seq_unexpected;
}

void tl_monitor_init(tl_monitor_t *m)
{
    tl_decoder_init(&m->dec);
    m->alarms = 0;
    m->sync_discarded = 0;
    m->first_seq = -1;
    m->last_seq = -1;
    m->input_err = 0;
    m->reset_cause = 0;
    m->cause_known = 0;
    m->prev_fault = 0;
    m->restart_pending = 0;
    m->synced = 0;
    m->in_incident = 0;
    m->alarm_held = 0;
    m->input_stall = 0;
    memset(&m->bat, 0, sizeof m->bat);
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

int tl_battery_parse(const uint8_t *payload, size_t len, tl_battery_sample_t *out)
{
    uint32_t cur;
    uint16_t t;

    if (payload == NULL || len != TL_BATTERY_PAYLOAD_LEN) {
        return -1;
    }
    out->pack_mv = be32(payload);
    cur = be32(payload + 4);
    /* two's complement on the wire; converted without implementation-defined casts */
    out->current_ma = (cur & 0x80000000u) ? -(int32_t)(~cur) - 1 : (int32_t)cur;
    out->soc_pct = payload[8];
    t = (uint16_t)(((uint16_t)payload[9] << 8) | payload[10]);
    out->temp_cdeg = (t & 0x8000u) ? (int16_t)(-(int32_t)(uint16_t)(~t) - 1) : (int16_t)t;
    out->alarm_bits = (uint16_t)(((uint16_t)payload[11] << 8) | payload[12]);
    return 0;
}

unsigned tl_battery_take(tl_battery_t *b, const tl_battery_sample_t *s)
{
    uint16_t before = b->have ? b->last.alarm_bits : 0u;
    uint16_t rose = (uint16_t)(s->alarm_bits & (uint16_t)~before);
    unsigned n = 0;

    for (uint16_t v = rose; v != 0u; v = (uint16_t)(v & (v - 1u))) {
        n++;
    }
    b->last = *s;
    b->have = 1u;
    b->frames++;
    b->alarm_edges += n;
    return n;
}

int tl_other_alarm_latched(int input_err, int overrun_active)
{
    return input_err != 0 || overrun_active != 0;
}

int tl_overrun_latch_seen(tl_overrun_latch_t *l, uint64_t write_pos, uint64_t next_pos)
{
    if (!l->open || write_pos > l->until) {
        l->until = write_pos;
    }
    l->open = 1u;
    return tl_overrun_latch_pos(l, next_pos);
}

int tl_overrun_latch_pos(tl_overrun_latch_t *l, uint64_t next_pos)
{
    if (l->open && next_pos >= l->until) {
        l->open = 0;
    }
    return l->open;
}

int tl_battery_stale(const tl_battery_t *bat, int input_stall, int input_err)
{
    return bat != NULL && bat->have && (input_stall != 0 || input_err != 0);
}

void tl_stall_init(tl_stall_t *s, uint32_t threshold_ms, uint64_t now_ms)
{
    s->last_ms = now_ms;
    s->threshold_ms = threshold_ms;
    s->stalled = 0;
}

tl_stall_event_t tl_stall_byte(tl_stall_t *s, uint64_t now_ms)
{
    s->last_ms = now_ms;
    if (s->stalled) {
        s->stalled = 0;
        return TL_STALL_END;
    }
    return TL_STALL_NONE;
}

tl_stall_event_t tl_stall_check(tl_stall_t *s, uint64_t now_ms)
{
    /* A clock that went backwards (it should not: the caller uses a monotonic clock) counts as no gap. */
    uint64_t gap = (now_ms > s->last_ms) ? now_ms - s->last_ms : 0u;

    if (s->stalled || s->threshold_ms == 0u || gap <= (uint64_t)s->threshold_ms) {
        return TL_STALL_NONE;
    }
    s->stalled = 1u;
    return TL_STALL_START;
}

int tl_stall_due(const tl_stall_t *s, uint64_t *due_ms)
{
    if (s->stalled || s->threshold_ms == 0u) {
        return 0;
    }
    *due_ms = s->last_ms + (uint64_t)s->threshold_ms + 1u; /* tl_stall_check reports when gap > threshold */
    return 1;
}

void tl_stall_restart(tl_stall_t *s, uint64_t now_ms)
{
    s->last_ms = now_ms;
}

unsigned tl_monitor_stall(tl_monitor_t *m, tl_stall_event_t ev)
{
    if (ev == TL_STALL_START) {
        m->input_stall = 1u;
        m->alarms++;
        return 1;
    }
    if (ev == TL_STALL_END) {
        m->input_stall = 0;
    }
    return 0;
}

void tl_quiet_init(tl_quiet_t *q, uint32_t min_ms)
{
    q->min_ms = min_ms;
    q->early = 0;
}

int tl_quiet_zero(tl_quiet_t *q, uint64_t elapsed_ms)
{
    if (elapsed_ms >= (uint64_t)q->min_ms) {
        q->early = 0; /* a real timeout: the line is quiet, not gone */
        return 0;
    }
    if (q->early < TL_QUIET_EARLY_MAX) {
        q->early++;
    }
    if (q->early >= TL_QUIET_EARLY_MAX) {
        q->early = 0; /* reported once; the caller reopens */
        return 1;
    }
    return 0;
}

void tl_quiet_data(tl_quiet_t *q)
{
    q->early = 0;
}

void tl_monitor_open(tl_monitor_t *m)
{
    /* Drop the partial frame only: statistics and the sequence reference survive a reopen. */
    m->dec.n = 0;
    m->dec.overflow = 0;
    m->dec.frame_ready = 0;
    m->synced = 0;
}

int tl_monitor_at_boundary(const tl_monitor_t *m)
{
    return m->synced && m->dec.n == 0u && !m->dec.overflow;
}

int tl_monitor_ckpt_due(const tl_monitor_t *m, uint8_t byte, uint64_t uncommitted, uint64_t limit)
{
    return m->dec.n == 0u && (byte == 0u || uncommitted >= limit);
}

void tl_monitor_save(const tl_monitor_t *m, tl_monitor_ckpt_t *c)
{
    memset(c, 0, sizeof *c); /* padding too: the blob is checksummed byte for byte */
    c->stats = m->dec.stats;
    c->alarms = m->alarms;
    c->sync_discarded = m->sync_discarded;
    c->first_seq = (int32_t)m->first_seq;
    c->last_seq = (int32_t)m->last_seq;
    c->dec_last_seq = m->dec.last_seq;
    c->dec_have_ref = m->dec.have_ref;
    c->in_incident = m->in_incident;
    c->synced = m->synced;
    c->dec_overflow = m->dec.overflow;
    c->cause_known = m->cause_known;
    c->prev_fault = m->prev_fault;
    c->restart_pending = m->restart_pending;
    c->reset_cause = m->reset_cause;
    c->dec_after_hello = m->dec.after_hello;
    c->alarm_held = m->alarm_held;
    c->bat_frames = m->bat.frames;
    c->bat_alarm_edges = m->bat.alarm_edges;
    c->bat_bad = m->bat.bad;
    c->bat_mv = m->bat.last.pack_mv;
    c->bat_ma = m->bat.last.current_ma;
    c->bat_temp_cdeg = m->bat.last.temp_cdeg;
    c->bat_alarm_bits = m->bat.last.alarm_bits;
    c->bat_soc = m->bat.last.soc_pct;
    c->bat_have = m->bat.have;
}

void tl_monitor_restore(tl_monitor_t *m, const tl_monitor_ckpt_t *c)
{
    tl_monitor_init(m);
    m->dec.stats = c->stats;
    m->dec.last_seq = c->dec_last_seq;
    m->dec.have_ref = c->dec_have_ref ? 1u : 0u;
    m->alarms = c->alarms;
    m->sync_discarded = c->sync_discarded;
    m->first_seq = (long)c->first_seq;
    m->last_seq = (long)c->last_seq;
    m->in_incident = c->in_incident ? 1u : 0u;
    m->synced = c->synced ? 1u : 0u;
    m->dec.overflow = c->dec_overflow ? 1u : 0u;
    m->cause_known = c->cause_known ? 1u : 0u;
    m->prev_fault = c->prev_fault ? 1u : 0u;
    m->restart_pending = c->restart_pending ? 1u : 0u;
    m->reset_cause = c->reset_cause;
    m->dec.after_hello = c->dec_after_hello ? 1u : 0u;
    m->alarm_held = c->alarm_held ? 1u : 0u;
    m->bat.frames = c->bat_frames;
    m->bat.alarm_edges = c->bat_alarm_edges;
    m->bat.bad = c->bat_bad;
    m->bat.last.pack_mv = c->bat_mv;
    m->bat.last.current_ma = c->bat_ma;
    m->bat.last.temp_cdeg = c->bat_temp_cdeg;
    m->bat.last.alarm_bits = c->bat_alarm_bits;
    m->bat.last.soc_pct = c->bat_soc;
    m->bat.have = c->bat_have ? 1u : 0u;
}

/* A hello's restart alarm that has not been raised yet is raised now. Returns 1 if it was. */
static unsigned raise_restart(tl_monitor_t *m)
{
    if (!m->restart_pending) {
        return 0;
    }
    m->restart_pending = 0;
    m->alarms++;
    return 1;
}

/* A held error alarm is raised now. Returns 1 if it was. */
static unsigned raise_held(tl_monitor_t *m)
{
    if (!m->alarm_held) {
        return 0;
    }
    m->alarm_held = 0;
    m->alarms++;
    return 1;
}

/* Boot payload, big-endian: reset cause flags u32, previous-boot fault u8, reason u32, uptime ms u32. */
static void take_boot(tl_monitor_t *m, const tl_frame_t *fr)
{
    if (fr->type == TL_TYPE_BOOT && fr->len == TL_BOOT_PAYLOAD_LEN) {
        m->reset_cause = ((uint32_t)fr->payload[0] << 24) | ((uint32_t)fr->payload[1] << 16) |
                         ((uint32_t)fr->payload[2] << 8) | (uint32_t)fr->payload[3];
        m->prev_fault = fr->payload[4] ? 1u : 0u;
        m->cause_known = 1u;
    }
}

unsigned tl_monitor_feed(tl_monitor_t *m, uint8_t byte)
{
    uint32_t err_before;
    uint32_t restarts_before;
    tl_dec_status_t st;
    tl_frame_t fr;
    unsigned alarms = 0;

    if (!m->synced) {
        m->sync_discarded++;
        if (byte == 0u) {
            m->synced = 1u; /* the next byte starts a frame */
        }
        return 0;
    }

    err_before = error_sum(&m->dec.stats);
    restarts_before = m->dec.stats.sender_restarts;
    st = tl_decoder_feed(&m->dec, byte);
    if (st == TL_DEC_CONT) {
        return 0;
    }
    if (st != TL_DEC_FRAME || tl_decoder_frame(&m->dec, &fr) != 0) {
        /* A frame error. A hello whose boot frame this should have been is announced now, without a cause. The error's
         * own alarm is held: if the next valid frame is a restart, this frame was the one the reset cut short. */
        alarms += raise_restart(m);
        if (!m->in_incident) {
            m->in_incident = 1u;
            m->alarm_held = 1u;
        }
        return alarms;
    }

    if (m->first_seq < 0) {
        m->first_seq = (long)fr.seq;
    }
    m->last_seq = (long)fr.seq;

    if (m->dec.stats.sender_restarts != restarts_before) {
        /* The sender restarted (the decoder took this frame as the new reference). A frame error just before it is part
         * of this restart: its held alarm is dropped, the restart is the one alarm. An earlier hello not yet announced
         * (two hellos in a row) gets its own alarm. The old cause is forgotten. */
        alarms += raise_restart(m);
        m->alarm_held = 0;
        m->in_incident = 0;
        m->cause_known = 0;
        m->reset_cause = 0;
        m->prev_fault = 0;
        if (fr.type == TL_TYPE_HELLO) {
            m->restart_pending = 1u; /* announced with the boot frame that follows */
        } else {
            take_boot(m, &fr); /* a boot frame after a lost hello: the restart and its cause at once */
            m->alarms++;
            alarms++;
        }
        return alarms;
    }

    take_boot(m, &fr);
    if (fr.type == TL_TYPE_BATTERY) {
        tl_battery_sample_t bs;

        if (tl_battery_parse(fr.payload, fr.len, &bs) == 0) {
            unsigned e = tl_battery_take(&m->bat, &bs);

            m->alarms += e;
            alarms += e;
        } else {
            m->bat.bad++;
        }
    }
    if (error_sum(&m->dec.stats) != err_before) {
        /* A sequence error on this valid frame: it starts an incident (alarm now) or belongs to the open one. */
        if (!m->in_incident) {
            m->in_incident = 1u;
            m->alarms++;
            alarms++;
        } else {
            alarms += raise_held(m);
        }
    } else {
        alarms += raise_held(m); /* the incident was not a restart */
        m->in_incident = 0;
    }
    alarms += raise_restart(m); /* the hello's alarm, with this (boot) frame's cause */
    return alarms;
}

unsigned tl_monitor_flush(tl_monitor_t *m)
{
    unsigned alarms = raise_held(m);

    return alarms + raise_restart(m);
}

unsigned long tl_restarts_new(unsigned long *baseline, unsigned long now)
{
    unsigned long base = (now < *baseline) ? 0ul : *baseline;

    *baseline = now;
    return now - base;
}

size_t tl_reset_cause_str(uint32_t flags, int known, char *buf, size_t cap)
{
    static const struct {
        uint32_t bit;
        const char *name;
    } names[] = {{TL_RESET_PIN, "pin"},
                 {TL_RESET_SOFTWARE, "software"},
                 {TL_RESET_BROWNOUT, "brownout"},
                 {TL_RESET_POWERON, "poweron"},
                 {TL_RESET_WATCHDOG, "watchdog"}};
    uint32_t known_bits = 0;
    size_t len = 0;

    if (cap == 0u) {
        return 0;
    }
    buf[0] = '\0';
    if (!known) {
        (void)snprintf(buf, cap, "-");
        return strlen(buf);
    }
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        known_bits |= names[i].bit;
        if (flags & names[i].bit) {
            int n = snprintf(buf + len, cap - len, "%s%s", len ? "+" : "", names[i].name);
            if (n < 0 || (size_t)n >= cap - len) {
                return strlen(buf);
            }
            len += (size_t)n;
        }
    }
    if (flags & ~known_bits) {
        int n = snprintf(buf + len, cap - len, "%s%s", len ? "+" : "", "other");
        if (n < 0 || (size_t)n >= cap - len) {
            return strlen(buf);
        }
        len += (size_t)n;
    }
    if (len == 0u) {
        (void)snprintf(buf, cap, "none");
        len = strlen(buf);
    }
    return len;
}

unsigned tl_monitor_input_failed(tl_monitor_t *m, int err)
{
    unsigned alarm = (m->input_err == 0) ? 1u : 0u;

    m->input_err = err;
    m->alarms += alarm;
    return alarm;
}

void tl_monitor_input_ok(tl_monitor_t *m)
{
    m->input_err = 0;
}

int tl_snapshot_stale(const tl_snapshot_t *s, size_t offset)
{
    return offset == 0u || s->len == 0u;
}

size_t tl_snapshot_chunk(const tl_snapshot_t *s, size_t offset, size_t nbytes)
{
    size_t left;

    if (offset >= s->len) {
        return 0;
    }
    left = s->len - offset;
    return (nbytes < left) ? nbytes : left;
}
