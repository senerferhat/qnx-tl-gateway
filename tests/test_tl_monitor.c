#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tl_cmd.h"
#include "tl_monitor.h"

#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) {                                                                \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);  \
            exit(1);                                                                  \
        }                                                                             \
    } while (0)

/* Feed n bytes; return the number of alarms raised. */
static unsigned feed(tl_monitor_t *m, const uint8_t *p, size_t n)
{
    unsigned alarms = 0;
    for (size_t i = 0; i < n; i++) {
        alarms += tl_monitor_feed(m, p[i]);
    }
    return alarms;
}

/* Send one frame with an empty payload; crc_flip != 0 corrupts it. */
static unsigned send(tl_monitor_t *m, uint16_t seq, uint16_t crc_flip)
{
    uint8_t rec[7] = {0x01, 0x02, (uint8_t)(seq >> 8), (uint8_t)(seq & 0xFFu), 0x00, 0, 0};
    uint8_t wire[10];
    uint16_t crc = (uint16_t)(tl_crc16(rec, 5) ^ crc_flip);
    size_t code_at = 0;
    size_t o = 1;
    uint8_t code = 1;

    rec[5] = (uint8_t)(crc >> 8);
    rec[6] = (uint8_t)(crc & 0xFFu);
    for (size_t i = 0; i < sizeof rec; i++) {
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
    return feed(m, wire, o);
}

/* Send one frame of any type and payload. */
static unsigned send_frame(tl_monitor_t *m, uint8_t type, uint16_t seq, const uint8_t *pl, uint8_t len)
{
    uint8_t rec[TL_RECORD_MAX];
    uint8_t wire[TL_FRAME_WIRE_MAX];
    size_t r = 0;
    size_t code_at = 0;
    size_t o = 1;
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
    return feed(m, wire, o);
}

/* Boot payload: reset cause flags u32, previous-boot fault u8, reason u32, uptime ms u32 (big-endian). */
static unsigned send_boot(tl_monitor_t *m, uint16_t seq, uint32_t cause, uint8_t fault)
{
    uint8_t pl[TL_BOOT_PAYLOAD_LEN] = {(uint8_t)(cause >> 24), (uint8_t)(cause >> 16), (uint8_t)(cause >> 8),
                                       (uint8_t)cause, fault, 0, 0, 0, 3, 0, 0, 0x4E, 0x20};
    return send_frame(m, TL_TYPE_BOOT, seq, pl, sizeof pl);
}

static void start(tl_monitor_t *m)
{
    tl_monitor_init(m);
    CHECK(tl_monitor_feed(m, 0x00) == 0); /* satisfies the start-up sync */
}

static void test_join_mid_frame(void)
{
    static const uint8_t tail[] = {0x61, 0x62, 0x7E, 0xB1, 0x00};
    tl_monitor_t m;

    tl_monitor_init(&m);
    CHECK(m.first_seq == -1 && m.last_seq == -1);
    CHECK(feed(&m, tail, sizeof tail) == 0);
    CHECK(send(&m, 7, 0) == 0);
    CHECK(m.sync_discarded == sizeof tail);
    CHECK(m.dec.stats.frames_ok == 1 && m.dec.stats.err_cobs == 0 && m.dec.stats.err_short == 0);
    CHECK(m.alarms == 0 && m.first_seq == 7 && m.last_seq == 7);
}

static void test_incidents(void)
{
    tl_monitor_t m;

    start(&m);
    CHECK(send(&m, 1, 0) == 0);
    CHECK(send(&m, 2, 1) == 0); /* first bad frame: its alarm is held until the next valid frame */
    CHECK(send(&m, 3, 1) == 0); /* back to back: same incident */
    CHECK(send(&m, 4, 0) == 1); /* valid, not a restart: the alarm; its sequence gap belongs to the incident */
    CHECK(m.alarms == 1 && m.dec.stats.seq_lost == 2);
    CHECK(send(&m, 5, 0) == 0); /* clean frame: recovered */
    CHECK(send(&m, 6, 1) == 0); /* second incident, held */
    CHECK(m.alarms == 1 && m.alarm_held == 1u);
    CHECK(tl_monitor_flush(&m) == 1u); /* quiet input: raised */
    CHECK(m.alarms == 2 && tl_monitor_flush(&m) == 0u);
    CHECK(send(&m, 7, 0) == 0); /* already raised: not again */
    CHECK(m.alarms == 2);
}

static void test_pure_gap(void)
{
    tl_monitor_t m;

    start(&m);
    CHECK(send(&m, 1, 0) == 0);
    CHECK(send(&m, 5, 0) == 1);
    CHECK(send(&m, 6, 0) == 0);
    CHECK(send(&m, 9, 0) == 1);
    CHECK(m.alarms == 2 && m.dec.stats.seq_lost == 5);
}

static void test_oversize_and_recovery(void)
{
    tl_monitor_t m;
    unsigned alarms = 0;

    start(&m);
    CHECK(send(&m, 1, 0) == 0);
    for (unsigned i = 0; i < 300; i++) {
        alarms += tl_monitor_feed(&m, 0x55);
    }
    CHECK(alarms == 0); /* the oversize error is held */
    CHECK(tl_monitor_feed(&m, 0x00) == 0);
    CHECK(send(&m, 2, 0) == 1); /* the next valid frame raises it */
    CHECK(send(&m, 3, 1) == 0);
    CHECK(tl_monitor_flush(&m) == 1u);
    CHECK(m.alarms == 2);
}

static void test_input_outage(void)
{
    tl_monitor_t m;

    start(&m);
    CHECK(send(&m, 1, 0) == 0);
    CHECK(tl_monitor_feed(&m, 0x33) == 0); /* partial frame, then the input dies */
    CHECK(tl_monitor_input_failed(&m, 5) == 1);
    CHECK(tl_monitor_input_failed(&m, 2) == 0); /* failed retry: same outage */
    CHECK(m.input_err == 2 && m.alarms == 1);

    tl_monitor_open(&m);
    CHECK(feed(&m, (const uint8_t *)"\x44\x00", 2) == 0); /* dropped by the new sync */
    tl_monitor_input_ok(&m);
    CHECK(send(&m, 2, 0) == 0);
    CHECK(m.input_err == 0 && m.dec.stats.frames_ok == 2 && m.dec.stats.err_cobs == 0);
    CHECK(m.first_seq == 1 && m.last_seq == 2);
    CHECK(tl_monitor_input_failed(&m, 5) == 1); /* next outage alarms again */
    CHECK(m.alarms == 2);
}

static void test_snapshot(void)
{
    tl_snapshot_t s;
    memset(&s, 0, sizeof s);
    CHECK(tl_snapshot_stale(&s, 0) && tl_snapshot_stale(&s, 3));
    CHECK(tl_snapshot_chunk(&s, 0, 10) == 0);

    memcpy(s.data, "abcdefg\n", 8);
    s.len = 8;
    CHECK(tl_snapshot_stale(&s, 0));
    CHECK(!tl_snapshot_stale(&s, 3)); /* a continued read keeps its copy */
    CHECK(tl_snapshot_chunk(&s, 0, 3) == 3);
    CHECK(tl_snapshot_chunk(&s, 6, 3) == 2);
    CHECK(tl_snapshot_chunk(&s, 8, 3) == 0);
    CHECK(tl_snapshot_chunk(&s, 100, 3) == 0);
}

/* A board reset: a frame cut short, a lone 0x00, hello (seq 0), boot (seq 1), then seq 2.. . No loss, one sender restart and
 * exactly one alarm: the cut frame's error is folded into the restart, which is raised at the boot frame with its cause. */
static void test_sender_restart(void)
{
    tl_monitor_t m;
    static const uint8_t ver[] = {'f', 'w'};
    static const uint8_t cut[] = {0x09, 0x01, 0x02, 0xE7, 0xE8, 0x08};
    char cause[64];

    start(&m);
    CHECK(send(&m, 59367, 0) == 0);
    CHECK(send(&m, 59368, 0) == 0);
    CHECK(tl_reset_cause_str(m.reset_cause, m.cause_known, cause, sizeof cause) == 1u && strcmp(cause, "-") == 0);
    CHECK(feed(&m, cut, sizeof cut) == 0);          /* the reset cut this frame */
    CHECK(feed(&m, (const uint8_t *)"", 1) == 0);   /* lone 0x00: the cut frame is an error, its alarm held */
    CHECK(m.alarm_held == 1u && m.alarms == 0u && m.dec.stats.err_cobs + m.dec.stats.err_crc + m.dec.stats.err_short == 1u);
    CHECK(send_frame(&m, TL_TYPE_HELLO, 0, ver, sizeof ver) == 0); /* restart noted, the held error folded into it */
    CHECK(m.restart_pending == 1u && m.alarm_held == 0u && m.dec.stats.sender_restarts == 1u && m.cause_known == 0u);
    CHECK(send_boot(&m, 1, TL_RESET_PIN, 1) == 1);  /* the one alarm of the reset, cause known */
    CHECK(m.restart_pending == 0u && m.cause_known == 1u && m.reset_cause == TL_RESET_PIN && m.prev_fault == 1u);
    CHECK(send(&m, 2, 0) == 0);
    CHECK(send(&m, 3, 0) == 0);
    CHECK(tl_monitor_flush(&m) == 0u);
    CHECK(m.dec.stats.seq_lost == 0u && m.dec.stats.seq_unexpected == 0u);
    CHECK(m.alarms == 1u && m.last_seq == 3);
    CHECK(tl_reset_cause_str(m.reset_cause, m.cause_known, cause, sizeof cause) == 3u && strcmp(cause, "pin") == 0);

    /* hello followed by a non-boot frame: the alarm comes with that frame, the cause stays unknown */
    CHECK(send_frame(&m, TL_TYPE_HELLO, 0, ver, sizeof ver) == 0);
    CHECK(send(&m, 1, 0) == 1);
    CHECK(m.dec.stats.sender_restarts == 2u && m.cause_known == 0u && m.alarms == 2u && m.dec.stats.seq_lost == 0u);

    /* a gap without a hello is still a loss and an incident, raised at once */
    CHECK(send(&m, 9, 0) == 1);
    CHECK(m.dec.stats.seq_lost == 7u && m.alarms == 3u);
    CHECK(send(&m, 10, 0) == 0);

    /* checkpoint round trip between hello and boot keeps the pending restart, and the boot frame after it is not a second
     * restart (the decoder's after_hello is in the checkpoint) */
    {
        tl_monitor_ckpt_t ck;
        tl_monitor_t r;
        CHECK(send_frame(&m, TL_TYPE_HELLO, 0, ver, sizeof ver) == 0);
        tl_monitor_save(&m, &ck);
        tl_monitor_restore(&r, &ck);
        CHECK(r.restart_pending == 1u && r.dec.stats.sender_restarts == 3u && r.cause_known == 0u && r.dec.after_hello);
        CHECK(send_boot(&r, 1, TL_RESET_SOFTWARE, 0) == 1);
        CHECK(r.reset_cause == TL_RESET_SOFTWARE && r.cause_known == 1u && r.dec.stats.sender_restarts == 3u);
        CHECK(r.alarms == 4u && r.dec.stats.seq_lost == 7u);
    }
}

/* Review item 1: the hello is lost (corrupted here). The boot frame with no hello before it is the restart: no false loss
 * (seq 1 after 59368 would otherwise count 6167 frames), one restart, one alarm, with the cause. */
static void test_lost_hello(void)
{
    tl_monitor_t m;
    static const uint8_t cut[] = {0x09, 0x01, 0x02, 0xE7, 0xE8, 0x08};
    char cause[64];

    start(&m);
    CHECK(send(&m, 59367, 0) == 0);
    CHECK(send(&m, 59368, 0) == 0);
    CHECK(feed(&m, cut, sizeof cut) == 0);
    CHECK(feed(&m, (const uint8_t *)"", 1) == 0);  /* the cut frame: held */
    CHECK(send(&m, 0, 1) == 0);                     /* the hello, corrupted: same incident, still held */
    CHECK(m.dec.stats.sender_restarts == 0u && m.alarm_held == 1u && m.alarms == 0u);
    CHECK(send_boot(&m, 1, TL_RESET_PIN, 0) == 1);  /* the restart, its one alarm, the held error folded in */
    CHECK(m.dec.stats.sender_restarts == 1u && m.alarm_held == 0u && m.restart_pending == 0u && m.alarms == 1u);
    CHECK(m.cause_known == 1u && m.reset_cause == TL_RESET_PIN && m.prev_fault == 0u);
    for (uint16_t s = 2; s < 100; s++) {
        CHECK(send(&m, s, 0) == 0);
    }
    CHECK(tl_monitor_flush(&m) == 0u);
    CHECK(m.dec.stats.seq_lost == 0u && m.dec.stats.seq_unexpected == 0u && m.alarms == 1u);
    CHECK(tl_reset_cause_str(m.reset_cause, m.cause_known, cause, sizeof cause) == 3u && strcmp(cause, "pin") == 0);

    /* the hello eaten by a start-up sync (tl_gw reopened the port while the board rebooted): the boot frame is the restart */
    tl_monitor_open(&m);
    CHECK(send_frame(&m, TL_TYPE_HELLO, 0, (const uint8_t *)"fw", 2) == 0); /* dropped by the sync up to its 0x00 */
    CHECK(m.dec.stats.sender_restarts == 1u && m.synced == 1u);
    CHECK(send_boot(&m, 1, TL_RESET_WATCHDOG, 1) == 1);
    CHECK(send(&m, 2, 0) == 0);
    CHECK(m.dec.stats.sender_restarts == 2u && m.dec.stats.seq_lost == 0u && m.alarms == 2u);
    CHECK(m.reset_cause == TL_RESET_WATCHDOG && m.prev_fault == 1u);

    /* hello and boot both lost: not detectable, still counted as loss (documented limit) */
    CHECK(send(&m, 3, 0) == 0);
    CHECK(send(&m, 0, 1) == 0); /* hello corrupted */
    CHECK(send(&m, 1, 1) == 0); /* boot corrupted */
    CHECK(send(&m, 2, 0) == 1); /* seq 2 after 3: unexpected, the held alarm */
    CHECK(m.dec.stats.sender_restarts == 2u && m.dec.stats.seq_unexpected == 1u && m.alarms == 3u);
}

/* Review item 3: every sender restart gets exactly one alarm, whatever follows its hello. */
static void test_restart_alarm_consistent(void)
{
    tl_monitor_t m;
    static const uint8_t ver[] = {'f', 'w'};

    /* a hello with nothing after it: the flush (quiet input, end of input, input failure) raises its alarm */
    start(&m);
    CHECK(send(&m, 5, 0) == 0);
    CHECK(send_frame(&m, TL_TYPE_HELLO, 0, ver, sizeof ver) == 0);
    CHECK(m.restart_pending == 1u && m.alarms == 0u);
    CHECK(tl_monitor_flush(&m) == 1u);
    CHECK(m.restart_pending == 0u && m.alarms == 1u && m.dec.stats.sender_restarts == 1u);
    CHECK(tl_monitor_flush(&m) == 0u);
    CHECK(send_boot(&m, 1, TL_RESET_PIN, 0) == 0); /* its late boot frame: the cause, no second alarm or restart */
    CHECK(m.cause_known == 1u && m.alarms == 1u && m.dec.stats.sender_restarts == 1u && m.dec.stats.seq_lost == 0u);

    /* two hellos in a row: two restarts, two alarms */
    start(&m);
    CHECK(send(&m, 5, 0) == 0);
    CHECK(send_frame(&m, TL_TYPE_HELLO, 0, ver, sizeof ver) == 0);
    CHECK(send_frame(&m, TL_TYPE_HELLO, 0, ver, sizeof ver) == 1); /* the first hello's alarm */
    CHECK(send_boot(&m, 1, TL_RESET_SOFTWARE, 0) == 1);             /* the second's, with the cause */
    CHECK(m.dec.stats.sender_restarts == 2u && m.alarms == 2u && m.dec.stats.seq_lost == 0u);
    CHECK(m.dec.stats.seq_unexpected == 0u && m.reset_cause == TL_RESET_SOFTWARE);

    /* a hello whose boot frame is corrupted: the restart alarm at the error, then the lost boot frame is a real gap */
    start(&m);
    CHECK(send(&m, 5, 0) == 0);
    CHECK(send_frame(&m, TL_TYPE_HELLO, 0, ver, sizeof ver) == 0);
    CHECK(send(&m, 1, 1) == 1);  /* the restart alarm (cause unknown); the error is held */
    CHECK(m.cause_known == 0u && m.alarms == 1u);
    CHECK(send(&m, 2, 0) == 1);  /* seq 2 after hello 0: seq_lost 1, the held alarm of that incident */
    CHECK(m.dec.stats.sender_restarts == 1u && m.dec.stats.seq_lost == 1u && m.alarms == 2u);

    /* alarms == sender_restarts over a run of restarts with and without boot frames */
    start(&m);
    CHECK(send(&m, 7, 0) == 0);
    for (unsigned k = 0; k < 50; k++) {
        CHECK(send_frame(&m, TL_TYPE_HELLO, 0, ver, sizeof ver) == 0);
        if (k % 3 == 0) {
            CHECK(send_boot(&m, 1, TL_RESET_PIN, 0) == 1); /* hello, boot, data */
            CHECK(send(&m, 2, 0) == 0);
        } else if (k % 3 == 1) {
            CHECK(tl_monitor_flush(&m) == 1u); /* hello, then quiet */
        } else {
            CHECK(send(&m, 1, 0) == 1); /* hello, data without a boot frame */
        }
    }
    CHECK(tl_monitor_flush(&m) == 0u);
    CHECK(m.dec.stats.sender_restarts == 50u && m.alarms == 50u && m.dec.stats.seq_lost == 0u);
    CHECK(m.dec.stats.seq_unexpected == 0u);
}

/* Held alarms survive a checkpoint, so a tl_gw killed between a frame error and the next frame neither loses nor doubles it. */
static void test_held_alarm_checkpoint(void)
{
    tl_monitor_t m;
    tl_monitor_t r;
    tl_monitor_ckpt_t ck;

    start(&m);
    CHECK(send(&m, 1, 0) == 0);
    CHECK(send(&m, 2, 1) == 0);
    tl_monitor_save(&m, &ck);
    tl_monitor_restore(&r, &ck);
    CHECK(r.alarm_held == 1u && r.in_incident == 1u && r.alarms == 0u);
    CHECK(send(&r, 3, 0) == 1);
    CHECK(r.alarms == 1u && r.alarm_held == 0u && r.dec.stats.seq_lost == 1u); /* the corrupted frame 2 */
    CHECK(sizeof ck == 100u);
}

/* The protocol's example battery payload (docs/tl-proto-v1.md): 51.200 V, -12.500 A, 32 %, 21.50 degC, battery silent and
 * under-voltage. */
static const uint8_t BAT_EXAMPLE[TL_BATTERY_PAYLOAD_LEN] = {0x00, 0x00, 0xC8, 0x00, 0xFF, 0xFF, 0xCF,
                                                            0x2C, 0x20, 0x08, 0x66, 0x00, 0x05};

static void bat_payload(uint8_t *pl, uint32_t mv, int32_t ma, uint8_t soc, int16_t t, uint16_t bits)
{
    uint32_t u = (uint32_t)ma;
    uint16_t tu = (uint16_t)t;

    pl[0] = (uint8_t)(mv >> 24);
    pl[1] = (uint8_t)(mv >> 16);
    pl[2] = (uint8_t)(mv >> 8);
    pl[3] = (uint8_t)mv;
    pl[4] = (uint8_t)(u >> 24);
    pl[5] = (uint8_t)(u >> 16);
    pl[6] = (uint8_t)(u >> 8);
    pl[7] = (uint8_t)u;
    pl[8] = soc;
    pl[9] = (uint8_t)(tu >> 8);
    pl[10] = (uint8_t)tu;
    pl[11] = (uint8_t)(bits >> 8);
    pl[12] = (uint8_t)bits;
}

static void test_battery_parse(void)
{
    tl_battery_sample_t s;
    uint8_t pl[TL_BATTERY_PAYLOAD_LEN];

    memset(&s, 0x5A, sizeof s);
    CHECK(tl_battery_parse(BAT_EXAMPLE, sizeof BAT_EXAMPLE, &s) == 0);
    CHECK(s.pack_mv == 51200u && s.current_ma == -12500 && s.soc_pct == 32u && s.temp_cdeg == 2150 &&
          s.alarm_bits == (TL_BAT_SILENT | TL_BAT_UNDER_V));
    /* extremes of the signed fields */
    bat_payload(pl, 0xFFFFFFFFu, INT32_MIN, 255u, INT16_MIN, 0xFFFFu);
    CHECK(tl_battery_parse(pl, sizeof pl, &s) == 0);
    CHECK(s.pack_mv == 0xFFFFFFFFu && s.current_ma == INT32_MIN && s.soc_pct == 255u && s.temp_cdeg == INT16_MIN &&
          s.alarm_bits == 0xFFFFu);
    bat_payload(pl, 1u, INT32_MAX, 0u, INT16_MAX, 0u);
    CHECK(tl_battery_parse(pl, sizeof pl, &s) == 0);
    CHECK(s.current_ma == INT32_MAX && s.temp_cdeg == INT16_MAX);
    bat_payload(pl, 1u, -1, 0u, -1, 0u);
    CHECK(tl_battery_parse(pl, sizeof pl, &s) == 0);
    CHECK(s.current_ma == -1 && s.temp_cdeg == -1);
    /* any other length is refused and leaves the sample alone */
    s.pack_mv = 7u;
    CHECK(tl_battery_parse(BAT_EXAMPLE, 12u, &s) == -1);
    CHECK(tl_battery_parse(BAT_EXAMPLE, 14u, &s) == -1);
    CHECK(tl_battery_parse(NULL, 13u, &s) == -1);
    CHECK(s.pack_mv == 7u);
    printf("battery parse: example 51200 mV -12500 mA 32 %% 2150 cdeg bits 0x0005; extremes; lengths 12 and 14 refused\n");
}

static void test_battery_edges(void)
{
    tl_battery_t b;
    tl_battery_sample_t s;

    memset(&b, 0, sizeof b);
    memset(&s, 0, sizeof s);
    s.alarm_bits = 0x0005u;
    CHECK(tl_battery_take(&b, &s) == 2u); /* first frame: both bits rise from "all 0" */
    CHECK(tl_battery_take(&b, &s) == 0u); /* held high: no edge */
    s.alarm_bits = 0x0004u;
    CHECK(tl_battery_take(&b, &s) == 0u); /* a bit falling is no edge */
    s.alarm_bits = 0x0024u;
    CHECK(tl_battery_take(&b, &s) == 1u); /* over-current rises */
    s.alarm_bits = 0x0025u;
    CHECK(tl_battery_take(&b, &s) == 1u); /* silent rises again */
    s.alarm_bits = 0x0000u;
    CHECK(tl_battery_take(&b, &s) == 0u);
    CHECK(b.frames == 6u && b.alarm_edges == 4u && b.have == 1u && b.last.alarm_bits == 0u);
}

/* Design decision: only the gateway's own path alarms count for the reboot rule, never the battery alarm bits
 * (2026-12-08 22:30); once the node is silent, only path faults still ACTIVE count, never a past incident or a past ring
 * overrun and the cut frame it left (2026-12-09 00:55 b). */
static void test_other_alarm_latched(void)
{
    tl_battery_t b;
    tl_battery_sample_t s;
    tl_overrun_latch_t ov;
    tl_monitor_t m;

    CHECK(tl_other_alarm_latched(0, 0) == 0);
    CHECK(tl_other_alarm_latched(5, 0) == 1); /* input outage of the reader: active */
    CHECK(tl_other_alarm_latched(0, 1) == 1); /* ring overrun in progress */

    /* a broken last frame, then silence: the incident stays open (its alarm is raised), but it is past, so it is not an
     * input of the reboot rule any more (design decision b) */
    start(&m);
    CHECK(send(&m, 1, 0) == 0);
    CHECK(send(&m, 2, 1) == 0);
    CHECK(tl_monitor_flush(&m) == 1u);
    CHECK(m.in_incident == 1u && tl_other_alarm_latched(m.input_err, 0) == 0);

    /* overrun latch: in progress until the consumer's next read position reaches the write position seen with it */
    memset(&ov, 0, sizeof ov);
    CHECK(tl_overrun_latch_pos(&ov, 10) == 0);          /* no overrun: nothing to drain */
    CHECK(tl_overrun_latch_seen(&ov, 100, 40) == 1);    /* consumer at 40, producer at 100: in progress */
    CHECK(tl_overrun_latch_pos(&ov, 99) == 1);          /* one stored byte still unread */
    CHECK(tl_overrun_latch_seen(&ov, 150, 99) == 1);    /* a second overrun while draining: the later position holds */
    CHECK(ov.until == 150u && tl_overrun_latch_pos(&ov, 120) == 1);
    CHECK(tl_overrun_latch_pos(&ov, 150) == 0 && ov.open == 0u); /* drained: the overrun is past, even if the tail of the
                                                                  * node's last burst was dropped and no delimiter came */
    CHECK(tl_overrun_latch_seen(&ov, 200, 200) == 0);  /* seen with the consumer already caught up: not in progress */
    CHECK(tl_overrun_latch_seen(&ov, 260, 230) == 1 && ov.until == 260u); /* a fresh overrun after a drained one */
    CHECK(tl_overrun_latch_pos(&ov, 300) == 0);

    /* battery bits never latch; they are only shown stale while the node is silent */
    memset(&b, 0, sizeof b);
    memset(&s, 0, sizeof s);
    CHECK(tl_battery_stale(&b, 1, 0) == 0); /* no battery frame yet: nothing to be stale */
    s.alarm_bits = TL_BAT_OVER_T;
    (void)tl_battery_take(&b, &s);
    CHECK(tl_battery_stale(&b, 0, 0) == 0); /* talking (also in safe mode): current, not stale */
    CHECK(tl_battery_stale(&b, 1, 0) == 1 && tl_battery_stale(&b, 0, 5) == 1 && tl_battery_stale(NULL, 1, 0) == 0);

    /* The guard's verdict on a SILENT node (input stall, input alive), the link view built as tl_gw's guard thread builds it:
     * (1) an active path fault (input outage, then an overrun still draining) -> rej_reboot_alarm each, nothing written;
     * (2) a past incident (broken last frame), a drained overrun and a stale battery bit -> the reboot is accepted. */
    {
        tl_guard_t g;
        tl_link_t link = {1, 0, 1, 1}; /* stalled, other_latched, downlink_ok, input_alive */
        uint8_t w[TL_FRAME_WIRE_MAX];

        tl_guard_init(&g, 9);
        link.other_latched = tl_other_alarm_latched(3, 0); /* the reader's input is out */
        CHECK(tl_guard_propose(&g, TL_OP_REBOOT, TL_REBOOT_MAGIC, &link, 1000) == TL_V_REJ_REBOOT_ALARM);
        CHECK(g.rejected[TL_V_REJ_REBOOT_ALARM] == 1u && g.accepted == 0u && !g.pending);
        CHECK(tl_guard_frame(&g, 1000, w, sizeof w) == 0u && g.cmd_written == 0u);
        link.other_latched = tl_other_alarm_latched(0, 1); /* an overrun still draining */
        CHECK(tl_guard_propose(&g, TL_OP_REBOOT, TL_REBOOT_MAGIC, &link, 3500) == TL_V_REJ_REBOOT_ALARM);
        CHECK(g.rejected[TL_V_REJ_REBOOT_ALARM] == 2u && g.accepted == 0u);

        /* the silent node whose last frame was broken (m above: incident open) and whose last battery bit is set */
        CHECK(b.have && b.last.alarm_bits == TL_BAT_OVER_T && tl_battery_stale(&b, link.stalled, 0) == 1);
        link.other_latched = tl_other_alarm_latched(m.input_err, ov.open); /* past incident, drained overrun, bat bit */
        CHECK(m.in_incident == 1u && link.other_latched == 0);
        CHECK(tl_guard_propose(&g, TL_OP_REBOOT, TL_REBOOT_MAGIC, &link, 6000) == TL_V_ACCEPT);
        CHECK(g.accepted == 1u && g.rejected[TL_V_REJ_REBOOT_ALARM] == 2u && g.pending);
    }
    /* the same incident while the node TALKS: refused as talking, never reaches the latch */
    {
        tl_guard_t g;
        tl_link_t link = {0, 0, 1, 1};

        tl_guard_init(&g, 9);
        CHECK(tl_guard_propose(&g, TL_OP_REBOOT, TL_REBOOT_MAGIC, &link, 1000) == TL_V_REJ_REBOOT_TALKING);
    }
    printf("other alarm latched: only active path faults (input outage, ring overrun still draining); a silent node "
           "after a broken last frame or a drained overrun is rebooted (accept); battery bits never latch, stale only "
           "while silent\n");
}

static void test_battery_monitor(void)
{
    tl_monitor_t m;
    tl_monitor_t r;
    tl_monitor_ckpt_t ck;
    uint8_t pl[TL_BATTERY_PAYLOAD_LEN];

    start(&m);
    CHECK(send(&m, 1, 0) == 0);
    /* the example: two alarm bits high -> two alarms, on the same counter as every other alarm */
    CHECK(send_frame(&m, TL_TYPE_BATTERY, 2, BAT_EXAMPLE, sizeof BAT_EXAMPLE) == 2u);
    CHECK(m.alarms == 2u && m.bat.frames == 1u && m.bat.alarm_edges == 2u && m.bat.have == 1u);
    CHECK(m.bat.last.pack_mv == 51200u && m.bat.last.current_ma == -12500 && m.bat.last.soc_pct == 32u &&
          m.bat.last.temp_cdeg == 2150 && m.bat.last.alarm_bits == 0x0005u);
    CHECK(m.dec.stats.frames_ok == 2u && m.dec.stats.seq_lost == 0u && m.in_incident == 0u);
    /* the same bits again: no new alarm */
    CHECK(send_frame(&m, TL_TYPE_BATTERY, 3, BAT_EXAMPLE, sizeof BAT_EXAMPLE) == 0u);
    /* a valid frame with a wrong battery payload length: bad += 1, nothing else */
    CHECK(send_frame(&m, TL_TYPE_BATTERY, 4, BAT_EXAMPLE, 12u) == 0u);
    CHECK(m.bat.bad == 1u && m.bat.frames == 2u && m.alarms == 2u && m.bat.last.alarm_bits == 0x0005u);
    /* checkpoint while the bits are high, restore (a restarted tl_gw): the next frame with the same bits is no edge, and
     * every battery field and count survived */
    tl_monitor_save(&m, &ck);
    tl_monitor_restore(&r, &ck);
    CHECK(r.bat.have == 1u && r.bat.frames == 2u && r.bat.alarm_edges == 2u && r.bat.bad == 1u &&
          r.bat.last.pack_mv == 51200u && r.bat.last.current_ma == -12500 && r.bat.last.soc_pct == 32u &&
          r.bat.last.temp_cdeg == 2150 && r.bat.last.alarm_bits == 0x0005u);
    CHECK(send_frame(&r, TL_TYPE_BATTERY, 5, BAT_EXAMPLE, sizeof BAT_EXAMPLE) == 0u);
    /* over-temperature rises after the restart: exactly one alarm */
    bat_payload(pl, 51000u, -100, 31u, 6100, (uint16_t)(0x0005u | TL_BAT_OVER_T));
    CHECK(send_frame(&r, TL_TYPE_BATTERY, 6, pl, sizeof pl) == 1u);
    CHECK(r.alarms == 3u && r.bat.alarm_edges == 3u && r.bat.frames == 4u && r.bat.last.temp_cdeg == 6100);
    /* a sender restart keeps the battery state (a bit still high after a node reboot is not a new edge) */
    CHECK(send_frame(&r, TL_TYPE_HELLO, 0, (const uint8_t *)"fw", 2u) == 0u);
    CHECK(send_boot(&r, 1, TL_RESET_SOFTWARE, 0) == 1u);
    CHECK(send_frame(&r, TL_TYPE_BATTERY, 2, pl, sizeof pl) == 0u);
    CHECK(r.bat.frames == 5u && r.dec.stats.sender_restarts == 1u && r.dec.stats.seq_lost == 0u);
    printf("battery monitor: example frame -> 2 alarms, same bits -> 0, bad length counted, checkpoint keeps the bits "
           "(no edge after restore), over-temperature -> 1, node restart keeps the state\n");
}

/* Review item 4: tl_watch's sender_restarts baseline across tl_gw restarts. */
static void test_restarts_new(void)
{
    unsigned long base = 0;

    CHECK(tl_restarts_new(&base, 0) == 0ul && base == 0ul);
    CHECK(tl_restarts_new(&base, 1) == 1ul && base == 1ul);
    CHECK(tl_restarts_new(&base, 1) == 0ul);
    CHECK(tl_restarts_new(&base, 3) == 2ul && base == 3ul);
    /* a new tl_gw without a usable checkpoint starts from 0: the baseline follows it down */
    CHECK(tl_restarts_new(&base, 0) == 0ul && base == 0ul);
    CHECK(tl_restarts_new(&base, 1) == 1ul && base == 1ul); /* its next restart is announced */
    base = 5;
    CHECK(tl_restarts_new(&base, 2) == 2ul && base == 2ul); /* it already counted 2 since its start */
}

static void test_reset_cause_str(void)
{
    char b[64];
    char tiny[4];

    CHECK(tl_reset_cause_str(0, 0, b, sizeof b) == 1u && strcmp(b, "-") == 0);
    CHECK(tl_reset_cause_str(0, 1, b, sizeof b) == 4u && strcmp(b, "none") == 0);
    CHECK(tl_reset_cause_str(TL_RESET_PIN | TL_RESET_WATCHDOG, 1, b, sizeof b) > 0u && strcmp(b, "pin+watchdog") == 0);
    CHECK(tl_reset_cause_str(TL_RESET_BROWNOUT | 0x80u, 1, b, sizeof b) > 0u && strcmp(b, "brownout+other") == 0);
    CHECK(tl_reset_cause_str(TL_RESET_SOFTWARE, 1, tiny, sizeof tiny) == 3u && strcmp(tiny, "sof") == 0); /* truncated */
    CHECK(tl_reset_cause_str(TL_RESET_PIN, 1, tiny, sizeof tiny) == 3u && strcmp(tiny, "pin") == 0);
    CHECK(tl_reset_cause_str(TL_RESET_PIN, 1, b, 0) == 0u);
}

/* Input stall: below the threshold no alarm; exactly at the threshold no alarm; 1 ms over it the one START. */
static void test_stall_threshold(void)
{
    tl_stall_t s;
    tl_monitor_t m;

    start(&m);
    tl_stall_init(&s, TL_STALL_DEFAULT_MS, 1000);
    CHECK(TL_STALL_DEFAULT_MS == 2000u);
    CHECK(tl_stall_byte(&s, 1000) == TL_STALL_NONE);
    for (uint64_t t = 1000; t <= 3000; t += 50) {
        CHECK(tl_stall_check(&s, t) == TL_STALL_NONE); /* gap 0 .. 2000 ms: not over the threshold */
    }
    CHECK(tl_stall_check(&s, 2999) == TL_STALL_NONE);
    CHECK(tl_stall_check(&s, 3000) == TL_STALL_NONE); /* gap == threshold: boundary, no stall */
    CHECK(s.stalled == 0u);
    CHECK(tl_monitor_stall(&m, tl_stall_check(&s, 3001)) == 1u); /* gap threshold + 1: the edge */
    CHECK(m.alarms == 1u && m.input_stall == 1u);

    /* a byte just before the threshold restarts the gap: still no stall afterwards within the threshold */
    tl_stall_init(&s, 2000, 0);
    CHECK(tl_stall_check(&s, 1999) == TL_STALL_NONE);
    CHECK(tl_stall_byte(&s, 1999) == TL_STALL_NONE);
    CHECK(tl_stall_check(&s, 3998) == TL_STALL_NONE);
    CHECK(tl_stall_check(&s, 3999) == TL_STALL_NONE); /* gap 2000 from the byte at 1999: boundary */
    CHECK(tl_stall_check(&s, 4000) == TL_STALL_START); /* gap 2001 */

    /* threshold 0: detection off */
    tl_stall_init(&s, 0, 0);
    CHECK(tl_stall_check(&s, 1000000) == TL_STALL_NONE && s.stalled == 0u);
    /* a clock that went backwards is no gap */
    tl_stall_init(&s, 2000, 50000);
    CHECK(tl_stall_check(&s, 10) == TL_STALL_NONE);
}

/* One long gap is exactly one alarm; the next byte ends it; a second, separate stall is a second alarm. */
static void test_stall_single_end_repeat(void)
{
    tl_stall_t s;
    tl_monitor_t m;
    unsigned starts = 0;

    start(&m);
    CHECK(send(&m, 1, 0) == 0);
    tl_stall_init(&s, 2000, 0);
    for (uint64_t t = 0; t <= 60000; t += 10) { /* 60 s without a byte, checked every 10 ms */
        tl_stall_event_t ev = tl_stall_check(&s, t);
        CHECK(ev != TL_STALL_END);
        starts += tl_monitor_stall(&m, ev);
    }
    CHECK(starts == 1u && m.alarms == 1u && m.input_stall == 1u);
    CHECK(tl_monitor_stall(&m, tl_stall_check(&s, 60010)) == 0u); /* still quiet: no second alarm */

    /* the next byte ends it, without an alarm and without touching the decoder counters */
    CHECK(tl_monitor_stall(&m, tl_stall_byte(&s, 60500)) == 0u);
    CHECK(m.input_stall == 0u && m.alarms == 1u && s.stalled == 0u);
    CHECK(send(&m, 2, 0) == 0);
    CHECK(m.dec.stats.seq_lost == 0u && m.dec.stats.frames_ok == 2u);
    CHECK(tl_stall_byte(&s, 60600) == TL_STALL_NONE); /* more bytes: nothing */
    CHECK(tl_stall_check(&s, 62600) == TL_STALL_NONE); /* 2000 ms after the last byte: boundary */

    /* a second, separate stall: a second alarm */
    CHECK(tl_monitor_stall(&m, tl_stall_check(&s, 62601)) == 1u);
    CHECK(m.alarms == 2u && m.input_stall == 1u);
    CHECK(tl_monitor_stall(&m, tl_stall_byte(&s, 70000)) == 0u && m.input_stall == 0u);
    CHECK(m.alarms == 2u);
    CHECK(tl_monitor_stall(&m, TL_STALL_NONE) == 0u && m.alarms == 2u && m.input_stall == 0u);
}

/* tl_stall_restart (after an outage or a reopen): the gap counts from then, and a stall that is on stays one incident. */
static void test_stall_restart(void)
{
    tl_stall_t s;
    tl_monitor_t m;
    tl_monitor_ckpt_t ck;

    start(&m);
    tl_stall_init(&s, 2000, 0);
    tl_stall_restart(&s, 5000); /* the input came back at 5 s without a byte */
    CHECK(tl_stall_check(&s, 7000) == TL_STALL_NONE);
    CHECK(tl_monitor_stall(&m, tl_stall_check(&s, 7001)) == 1u);
    tl_stall_restart(&s, 8000); /* reopened while stalled: no second START */
    CHECK(tl_stall_check(&s, 20000) == TL_STALL_NONE && s.stalled == 1u);
    CHECK(tl_stall_byte(&s, 20001) == TL_STALL_END);
    CHECK(m.alarms == 1u);

    /* the stall alarm is a counted alarm (it goes into the checkpoint); input_stall itself does not survive a restore */
    tl_monitor_save(&m, &ck);
    {
        tl_monitor_t r;
        tl_monitor_restore(&r, &ck);
        CHECK(r.alarms == 1u && r.input_stall == 0u);
    }
}

/* The consumer sleeps until tl_stall_due; a check at that time (not one tick later) reports the stall. */
static void test_stall_due(void)
{
    tl_stall_t s;
    uint64_t due = 0;

    tl_stall_init(&s, 2000, 1000);
    CHECK(tl_stall_due(&s, &due) == 1 && due == 3001u);
    CHECK(tl_stall_check(&s, due - 1u) == TL_STALL_NONE); /* not before */
    CHECK(tl_stall_check(&s, due) == TL_STALL_START);     /* exactly at the deadline */
    CHECK(tl_stall_due(&s, &due) == 0);                   /* stalled: nothing more to wait for */
    CHECK(tl_stall_byte(&s, 4000) == TL_STALL_END);
    CHECK(tl_stall_due(&s, &due) == 1 && due == 6001u);   /* the gap counts from the byte */
    tl_stall_restart(&s, 9000);
    CHECK(tl_stall_due(&s, &due) == 1 && due == 11001u);
    tl_stall_init(&s, 0, 0); /* detection off */
    CHECK(tl_stall_due(&s, &due) == 0);
    puts("stall due: deadline = last byte + threshold + 1, START exactly there, none while stalled or off");
}

/* Serial zero-byte reads: timeout vs hangup (src/tl_gw.c -i on a serial device, MIN 0 / TIME 5, min 400 ms). */
static void test_quiet_hangup(void)
{
    tl_quiet_t q;

    tl_quiet_init(&q, 400);
    /* timeouts of the quiet line, also at the boundary: never a hangup */
    for (int i = 0; i < 100; i++) {
        CHECK(tl_quiet_zero(&q, 500) == 0);
    }
    CHECK(tl_quiet_zero(&q, 400) == 0);
    /* a hung-up device returns 0 at once on every read: the third early read in a row is the hangup */
    CHECK(tl_quiet_zero(&q, 0) == 0);
    CHECK(tl_quiet_zero(&q, 399) == 0);
    CHECK(tl_quiet_zero(&q, 1) == 1);
    /* reported once, then counted again (the caller reopens after one hangup) */
    CHECK(tl_quiet_zero(&q, 0) == 0 && q.early == 1u);
    /* a timeout between early reads clears the count */
    CHECK(tl_quiet_zero(&q, 0) == 0);
    CHECK(tl_quiet_zero(&q, 500) == 0 && q.early == 0u);
    CHECK(tl_quiet_zero(&q, 0) == 0 && tl_quiet_zero(&q, 0) == 0);
    /* data clears it too */
    tl_quiet_data(&q);
    CHECK(q.early == 0u);
    CHECK(tl_quiet_zero(&q, 0) == 0 && tl_quiet_zero(&q, 0) == 0 && tl_quiet_zero(&q, 0) == 1);
    /* a spin of early reads gives a hangup every third read, never an unbounded loop without one */
    {
        unsigned hangups = 0;

        tl_quiet_init(&q, 400);
        for (int i = 0; i < 30; i++) {
            hangups += (unsigned)tl_quiet_zero(&q, 0);
        }
        CHECK(hangups == 10u);
    }
}

int main(void)
{
    test_join_mid_frame();
    test_incidents();
    test_pure_gap();
    test_oversize_and_recovery();
    test_input_outage();
    test_snapshot();
    test_sender_restart();
    test_lost_hello();
    test_restart_alarm_consistent();
    test_held_alarm_checkpoint();
    test_battery_parse();
    test_battery_edges();
    test_other_alarm_latched();
    test_battery_monitor();
    test_restarts_new();
    test_reset_cause_str();
    test_stall_threshold();
    test_stall_single_end_repeat();
    test_stall_restart();
    test_stall_due();
    test_quiet_hangup();
    puts("test_tl_monitor: ok");
    return 0;
}
