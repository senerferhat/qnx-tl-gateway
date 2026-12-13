/*
 * tl_monitor.h - link monitor on top of tl_proto (portable C11, no QNX headers, no heap): start-up sync, alarm incidents,
 * input failures, first/last sequence number, and the per-reader snapshot of the status line.
 */
#ifndef TL_MONITOR_H
#define TL_MONITOR_H

#include <stddef.h>
#include <stdint.h>

#include "tl_proto.h"

#define TL_SNAPSHOT_SIZE 2048u

/* Reset cause flags of the boot frame (docs/tl-proto-v1.md, type 0x04: reset cause flags u32). */
#define TL_RESET_PIN      0x01u
#define TL_RESET_SOFTWARE 0x02u
#define TL_RESET_BROWNOUT 0x04u
#define TL_RESET_POWERON  0x08u
#define TL_RESET_WATCHDOG 0x10u

/* Battery frame (docs/tl-proto-v1.md, type 0x03; 13 bytes, big-endian): pack voltage mV u32, current mA i32 (negative while
 * discharging), state of charge % u8, temperature 0.01 degC i16, alarm bits u16. The values are whatever the node sends
 * (today a synthetic replay on the node); the gateway checks only the layout. */
#define TL_BAT_SILENT     0x0001u
#define TL_BAT_OVER_V     0x0002u
#define TL_BAT_UNDER_V    0x0004u
#define TL_BAT_OVER_T     0x0008u
#define TL_BAT_UNDER_T    0x0010u
#define TL_BAT_OVER_I     0x0020u

typedef struct {
    uint32_t pack_mv;
    int32_t current_ma;
    int16_t temp_cdeg;
    uint16_t alarm_bits;
    uint8_t soc_pct;
} tl_battery_sample_t;

/* Decode a battery payload. Returns 0, or -1 if len is not TL_BATTERY_PAYLOAD_LEN (*out unchanged). */
int tl_battery_parse(const uint8_t *payload, size_t len, tl_battery_sample_t *out);

typedef struct {
    tl_battery_sample_t last; /* valid if have */
    uint32_t frames;          /* battery frames decoded (layout valid) */
    uint32_t alarm_edges;     /* alarm bits that went from 0 to 1, one per bit (the first frame counts from all bits 0) */
    uint32_t bad;             /* battery frames whose payload length is wrong (the frame itself was valid) */
    uint8_t have;
} tl_battery_t;

/* Take one decoded sample: updates last, frames, and returns the number of alarm bits that rose (added to alarm_edges). */
unsigned tl_battery_take(tl_battery_t *b, const tl_battery_sample_t *s);

/* "Another alarm is latched", the guard's reboot rule (docs/command-channel.md "Gateway rules"). Design decisions:
 * 2026-12-08 22:30, only the gateway's OWN path alarms count, never the battery alarm bits (they describe the battery as
 * last reported by the node and go stale while it is silent); 2026-12-09 00:55 (a) "reader input stall" is an outage of
 * tl_rx's own input, never the node-silent condition, and (b) once the node has been silent for the reboot rule's window,
 * past incidents (CRC/COBS/sequence incidents, a past ring overrun and the cut frame it left) no longer block a reboot;
 * only path faults still ACTIVE at decision time do. The guard checks this only after it has seen the node silent
 * (lib/tl_cmd.c tl_guard_propose: rej_reboot_talking first), so an open error incident is not an input here: a damaged
 * last frame followed by silence is the hung-node case the reboot exists for. Active path faults:
 *   input_err != 0     an outage of the reader's input (tl_rx's read side failing);
 *   overrun_active     a ring overrun still in progress: the consumer has not yet read up to the producer position seen
 *                      with the overrun (tl_overrun_latch_t below).
 * A hung reader (tl_rx not beating) is the third active fault of the design decision; the guard refuses a reboot for it with its
 * own verdict, rej_reboot_blind (lib/tl_cmd.h). Returns 1 if a fault is active. */
int tl_other_alarm_latched(int input_err, int overrun_active);

/* A ring overrun is in progress until the consumer has read every byte the producer had stored when the overrun was
 * seen: until the consumer's next read position reaches `until`, the producer's write position at that moment. The
 * dropped bytes lie before that position (tl_rx drops new bytes when the ring is full; lib/tl_ring.c tl_ring_write).
 * While the consumer drains, it keeps reading bytes, so the node cannot look silent then either. Once drained, the
 * overrun is a past incident (design decision 2026-12-09 00:55 b): its cut frame may stay unjudged if the node fell silent, and
 * that no longer blocks a reboot. Not checkpointed: a restarted tl_gw takes the overrun count at attach as its baseline
 * and re-reads from its last commit, so it is draining (reading bytes, not silent) until it has caught up; a new
 * overrun while it drains is seen and latched again. */
typedef struct {
    uint64_t until; /* producer write position when the overrun was seen; valid if open */
    uint8_t open;   /* 1 while the overrun is in progress */
} tl_overrun_latch_t;

/* New overruns seen while the producer's write position was write_pos (read after the overrun counter, with acquire
 * ordering: lib/tl_ring.h tl_ring_overruns); next_pos is the consumer's next read position. A second overrun before the
 * first drained moves `until` forward. Returns l->open (0 if the consumer is already at write_pos). */
int tl_overrun_latch_seen(tl_overrun_latch_t *l, uint64_t write_pos, uint64_t next_pos);

/* The consumer's next read position is next_pos: reaching `until` ends the overrun. Returns l->open. */
int tl_overrun_latch_pos(tl_overrun_latch_t *l, uint64_t next_pos);

/* The battery values on the status line are stale (design decision 2026-12-08 22:30: /dev/tl shows them as stale while the node
 * is silent): a battery frame was decoded (have) and the node is silent now (input_stall) or the input is out
 * (input_err != 0). Safe mode alone is not stale: the node talks, it only stopped sending battery frames. */
int tl_battery_stale(const tl_battery_t *bat, int input_stall, int input_err);

typedef struct {
    tl_decoder_t dec;
    uint32_t alarms;         /* error incidents plus input outages */
    uint32_t sync_discarded; /* bytes dropped by the start-up sync, delimiter included */
    long first_seq;          /* -1 = no frame decoded yet */
    long last_seq;
    int input_err;           /* 0 = input fine, otherwise the errno of the current outage */
    uint32_t reset_cause;    /* flags of the last boot frame (TL_RESET_*), valid if cause_known */
    uint8_t cause_known;     /* a boot frame has been decoded since the last hello (or since the start) */
    uint8_t prev_fault;      /* previous-boot fault flag of that boot frame */
    uint8_t restart_pending; /* a hello was decoded; its alarm is raised at the next frame attempt (normally the boot frame) */
    uint8_t synced;          /* 0 until the first 0x00 after an open has been dropped */
    uint8_t in_incident;
    uint8_t alarm_held;      /* a frame error opened an incident whose alarm waits for the next valid frame (see feed) */
    uint8_t input_stall;     /* 1 while an input stall is on (tl_monitor_stall); not in the checkpoint */
    tl_battery_t bat;        /* last battery frame and its counts (in the checkpoint, so a restart cannot re-raise an edge) */
} tl_monitor_t;

/*
 * Input stall: no byte for longer than a threshold while the input itself is fine (no outage). Pure logic on millisecond
 * times from the caller's monotonic clock; no OS calls. One STALL_START edge when the gap since the last byte first goes
 * over the threshold (gap > threshold_ms, so a gap of exactly the threshold is no stall), nothing while it goes on,
 * STALL_END at the next byte. The caller must call tl_stall_check() while the input is quiet (a timed read or a poll);
 * a gap that no check saw is not reported.
 */
#define TL_STALL_DEFAULT_MS 2000u

typedef enum {
    TL_STALL_NONE = 0,
    TL_STALL_START = 1,
    TL_STALL_END = 2
} tl_stall_event_t;

typedef struct {
    uint64_t last_ms;      /* time of the last byte (or of init / restart) */
    uint32_t threshold_ms; /* 0 = stall detection off */
    uint8_t stalled;
} tl_stall_t;

/* Start with no stall; the gap is counted from now_ms. threshold_ms 0 turns the detection off. */
void tl_stall_init(tl_stall_t *s, uint32_t threshold_ms, uint64_t now_ms);

/* Bytes arrived at now_ms: TL_STALL_END if a stall was on, else TL_STALL_NONE. */
tl_stall_event_t tl_stall_byte(tl_stall_t *s, uint64_t now_ms);

/* Periodic check while no byte arrives: TL_STALL_START once when the gap first exceeds the threshold, else TL_STALL_NONE. */
tl_stall_event_t tl_stall_check(tl_stall_t *s, uint64_t now_ms);

/* When a tl_stall_check() could next report a stall (a consumer that sleeps until something is due
 * instead of polling): returns 1 and sets *due_ms (the first time at which the gap exceeds the threshold) if detection is
 * on and no stall is on, else 0 (nothing to wait for). */
int tl_stall_due(const tl_stall_t *s, uint64_t *due_ms);

/* Count the gap from now_ms again (after an input outage or a reopen) without ending a stall that is on. */
void tl_stall_restart(tl_stall_t *s, uint64_t now_ms);

/*
 * Apply a stall event to the monitor: TL_STALL_START sets input_stall and raises one alarm (returns 1); TL_STALL_END clears
 * input_stall (returns 0); TL_STALL_NONE changes nothing (returns 0).
 */
unsigned tl_monitor_stall(tl_monitor_t *m, tl_stall_event_t ev);

/*
 * Zero-byte reads on a timed serial read (MIN 0, TIME T): a read that returns 0 after about T * 0.1 s is the timeout (the
 * line is quiet); a read that returns 0 much sooner is end of file, which a hung-up or vanished device returns at once and
 * again on every read. tl_quiet_zero() classifies each zero-byte read by how long it took: at least min_ms is a timeout
 * (returns 0 and clears the count); shorter is "early", and TL_QUIET_EARLY_MAX early reads in a row are a hangup (returns 1,
 * the caller reports an input failure and reopens). A single early read (a timer edge, a signal) is not a hangup. Data
 * (tl_quiet_data) clears the count. Pure logic: the caller measures elapsed_ms with a monotonic clock.
 */
#define TL_QUIET_EARLY_MAX 3u

typedef struct {
    uint32_t min_ms; /* a zero-byte read that took at least this long is a timeout */
    uint8_t early;   /* early zero-byte reads in a row */
} tl_quiet_t;

void tl_quiet_init(tl_quiet_t *q, uint32_t min_ms);

/* A read returned 0 bytes after elapsed_ms: 1 = hangup (TL_QUIET_EARLY_MAX early reads in a row), 0 = timeout or not yet. */
int tl_quiet_zero(tl_quiet_t *q, uint64_t elapsed_ms);

/* A read returned data: the early-read count starts again. */
void tl_quiet_data(tl_quiet_t *q);

/* One reader's copy of the status line, so that several short reads see one consistent line. */
typedef struct {
    char data[TL_SNAPSHOT_SIZE];
    size_t len; /* 0 = nothing taken yet */
} tl_snapshot_t;

/*
 * Checkpoint of the monitor when it holds no partial frame (decoder buffer empty: at a frame boundary, while discarding an
 * oversize frame, or before the start-up sync): every counter, the decoder's sequence reference and those two states, so a
 * restarted consumer continues the same totals and detects a sequence gap across the restart.
 * Fixed-width fields only; stored as an opaque blob in the ring (lib/tl_ring.h).
 */
typedef struct {
    tl_stats_t stats;
    uint32_t alarms;
    uint32_t sync_discarded;
    int32_t first_seq;
    int32_t last_seq;
    uint16_t dec_last_seq;
    uint8_t dec_have_ref;
    uint8_t in_incident;
    uint8_t synced;
    uint8_t dec_overflow; /* discarding an oversize frame up to the next 0x00 */
    uint8_t cause_known;
    uint8_t prev_fault;
    uint8_t restart_pending;
    uint8_t reserved;
    uint8_t dec_after_hello; /* the decoder's last valid frame was a hello */
    uint8_t alarm_held;      /* a frame error's alarm waits for the next valid frame */
    uint32_t reset_cause;
    /* battery (TL_RING_VERSION 6) */
    uint32_t bat_frames;
    uint32_t bat_alarm_edges;
    uint32_t bat_bad;
    uint32_t bat_mv;
    int32_t bat_ma;
    int16_t bat_temp_cdeg;
    uint16_t bat_alarm_bits;
    uint8_t bat_soc;
    uint8_t bat_have;
    uint8_t reserved2[2];
} tl_monitor_ckpt_t;         /* 100 bytes, no padding */

void tl_monitor_init(tl_monitor_t *m);

/* 1 if the monitor holds no partial frame (synced, decoder empty and not discarding): a checkpoint may be taken. */
int tl_monitor_at_boundary(const tl_monitor_t *m);

/*
 * A checkpoint should be committed after the byte just fed: the decoder holds no partial frame, and either that byte was a
 * 0x00 or `uncommitted` (bytes fed since the last commit) has reached `limit`. The second case keeps the commit position
 * moving through a long stretch without any 0x00 (line noise), so the producer never waits on a consumer that cannot commit.
 */
int tl_monitor_ckpt_due(const tl_monitor_t *m, uint8_t byte, uint64_t uncommitted, uint64_t limit);

/* Take a checkpoint. Only meaningful when the decoder buffer is empty (tl_monitor_ckpt_due() returned 1). */
void tl_monitor_save(const tl_monitor_t *m, tl_monitor_ckpt_t *c);

/* Continue from a checkpoint: counters, sequence reference, sync and discard state restored, no partial frame, input_err 0. */
void tl_monitor_restore(tl_monitor_t *m, const tl_monitor_ckpt_t *c);

/* The input has been (re)opened: drop any partial frame and discard up to the next 0x00. Counters are kept. */
void tl_monitor_open(tl_monitor_t *m);

/*
 * Feed one received byte. Returns the number of alarms it raised (alarms was incremented by as much). One alarm per error
 * incident and one per sender restart, so a board reset is exactly one alarm:
 * - A sender restart (a hello frame, or a boot frame with no hello just before it because the hello was lost;
 *   docs/tl-proto-v1.md) is not a loss: the decoder takes it as the new sequence reference and counts it in
 *   stats.sender_restarts. A hello's alarm is raised at the next frame attempt (normally the boot frame, so its reset cause
 *   and previous-boot fault are already decoded when a client reads the line); a second hello, a frame error or
 *   tl_monitor_flush() raise it too, with the cause unknown. A boot frame that is itself the restart raises it at once.
 * - An error incident starts at the first error after a clean frame. If it starts with a frame error (a frame that failed
 *   to decode), its alarm is held until the next valid frame: a hello or restart boot frame then folds the incident into
 *   the restart (the frame the reset cut short is part of the restart, not a second alarm), any other valid frame raises
 *   it. A sequence error on a valid frame raises its incident's alarm at once. tl_monitor_flush() raises a held alarm when
 *   the input goes quiet.
 * - A valid battery frame (type 0x03) is decoded into bat; each of its alarm bits that went from 0 to 1 is one alarm (the
 *   same counter, so the same notification as every other alarm). A battery frame with a wrong payload length counts in
 *   bat.bad and changes nothing else.
 */
unsigned tl_monitor_feed(tl_monitor_t *m, uint8_t byte);

/*
 * The input went quiet (or ended, or failed): raise a held error alarm and a pending restart alarm now instead of waiting
 * for the next frame. Returns the number of alarms raised (0 if none was waiting). Call it from the reader after an idle
 * period, at end of input and before reporting an input failure.
 */
unsigned tl_monitor_flush(tl_monitor_t *m);

/*
 * For a client that follows sender_restarts on the status line across restarts of the server: returns how many restarts
 * `now` holds that `*baseline` has not seen, and moves the baseline to `now`. A value below the baseline means a new server
 * started its counters from 0 (no usable checkpoint): then every restart it counted is new.
 */
unsigned long tl_restarts_new(unsigned long *baseline, unsigned long now);

/*
 * Reset cause as one token for a status line: "-" if no boot frame since the last hello (or the start), "none" for no flag,
 * else the set flags joined by '+' (pin, software, brownout, poweron, watchdog, other). Returns the length written
 * (truncated to cap - 1, always terminated when cap > 0).
 */
size_t tl_reset_cause_str(uint32_t flags, int known, char *buf, size_t cap);

/* The input failed (err != 0). Returns 1 for the first failure of an outage (alarms was incremented), else 0. */
unsigned tl_monitor_input_failed(tl_monitor_t *m, int err);

/* Data arrived: the outage, if any, is over. */
void tl_monitor_input_ok(tl_monitor_t *m);

/* A new snapshot is due for a read at this offset. */
int tl_snapshot_stale(const tl_snapshot_t *s, size_t offset);

/* Bytes to return for a read of up to nbytes at offset (0 = end of the line). */
size_t tl_snapshot_chunk(const tl_snapshot_t *s, size_t offset, size_t nbytes);

#endif /* TL_MONITOR_H */
