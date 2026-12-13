/*
 * tl_cmd.h - tl-proto v1 downlink (host -> node commands, node -> host acks) and the guard's envelope (portable C11, no QNX
 * headers, no heap). Contract: docs/command-channel.md (design decisions 2026-12-08 08:45 and 09:40); the node repo's protocol.md (branch downlink) holds the wire format and golden vectors.
 *
 * Every envelope constant is here and nowhere else. The guard (src/tl_gw.c guard thread) calls tl_guard_check() for each
 * proposal; only an ACCEPT leads to a command frame on the wire.
 */
#ifndef TL_CMD_H
#define TL_CMD_H

#include <stddef.h>
#include <stdint.h>

#include "tl_proto.h"

#define TL_TYPE_ACK 0x07u
#define TL_TYPE_COMMAND 0x10u
#define TL_CMD_PAYLOAD_LEN 5u /* cmd_seq u16, opcode u8, arg u16 */
#define TL_ACK_PAYLOAD_LEN 9u /* cmd_seq u16, opcode u8, status u8, mode u8, period_ms u16, rx_bad u16 */

#define TL_OP_PING 0x01u
#define TL_OP_SET_PERIOD 0x02u
#define TL_OP_SAFE_MODE 0x03u
#define TL_OP_REBOOT 0x04u
#define TL_REBOOT_MAGIC 0xB007u

#define TL_ACK_APPLIED 0u
#define TL_ACK_UNKNOWN_OP 1u
#define TL_ACK_BAD_ARG 2u
#define TL_ACK_DUPLICATE 3u

/* Envelope (spec "Gateway rules"). Times in ms on the gateway's monotonic clock. */
#define TL_ENV_PERIOD_MIN 10u
#define TL_ENV_PERIOD_MAX 1000u
#define TL_ENV_CMD_GAP_MS 2000u     /* at most one command per 2 s */
#define TL_ENV_SAFE_GAP_MS 10000u   /* safe_mode enter/leave not more than once per 10 s */
#define TL_ENV_REBOOT_GAP_MS 60000u /* reboot at most once per 60 s */
#define TL_ACK_TIMEOUT_MS 500u
#define TL_ACK_RETRIES 2u /* resends with the same cmd_seq after the first send; then node_unresponsive */

/* Encode one frame (COBS(record) 0x00) into out. Returns the wire length, 0 if cap is too small or len > TL_PAYLOAD_MAX. */
size_t tl_frame_encode(uint8_t type, uint16_t seq, const uint8_t *payload, uint8_t len, uint8_t *out, size_t cap);

typedef struct {
    uint16_t cmd_seq;
    uint8_t op;
    uint16_t arg;
} tl_cmd_t;

typedef struct {
    uint16_t cmd_seq;
    uint8_t op;
    uint8_t status;
    uint8_t mode;
    uint16_t period_ms;
    uint16_t rx_bad;
} tl_ack_t;

/* Command frame: record seq = host frame counter, payload per the spec. Returns the wire length (0 on error). */
size_t tl_cmd_encode(uint16_t host_seq, const tl_cmd_t *c, uint8_t *out, size_t cap);
size_t tl_ack_encode(uint16_t node_seq, const tl_ack_t *a, uint8_t *out, size_t cap);
/* Parse a decoded frame. 0 = ok, -1 = wrong type or length. */
int tl_cmd_parse(const tl_frame_t *f, tl_cmd_t *c);
int tl_ack_parse(const tl_frame_t *f, tl_ack_t *a);

/* The node's duplicate rule (docs/command-channel.md design decision 2026-12-08 19:55; protocol.md "Downlink", node rules): a command
 * is a duplicate only when its cmd_seq, opcode AND argument all equal the last applied command (the ping argument too).
 * A different command under a reused cmd_seq is judged on its own. have_last = 0 (nothing applied since boot, or no
 * retained reboot record) is never a duplicate. Only an applied command becomes "last"; a rejected one (unknown opcode,
 * bad arg) does not, so its retry is judged again. Used by the fake node; the guard never relies on it (fresh cmd_seq). */
int tl_cmd_is_duplicate(int have_last, const tl_cmd_t *last, const tl_cmd_t *c);

/* The node's answer to one valid command frame (protocol.md "Downlink": status codes, node rules): TL_ACK_DUPLICATE first
 * (tl_cmd_is_duplicate), then TL_ACK_UNKNOWN_OP (opcode not 1..4), then TL_ACK_BAD_ARG (set_period outside 10..1000,
 * safe_mode not 0/1, reboot without the magic), else TL_ACK_APPLIED. On APPLIED it stores *c as the last applied command
 * (*have_last = 1); any other status leaves the last applied command as it was. The fake node obeys through this function,
 * so the host test of the rule is the fake node's rule. */
uint8_t tl_cmd_node_status(int *have_last, tl_cmd_t *last, const tl_cmd_t *c);

typedef enum {
    TL_V_ACCEPT = 0,
    TL_V_REJ_OPCODE,        /* not 1..4 */
    TL_V_REJ_ARG,           /* set_period out of 10..1000, safe_mode not 0/1, reboot without the magic */
    TL_V_REJ_RATE,          /* less than TL_ENV_CMD_GAP_MS since the last accepted command */
    TL_V_REJ_SAFE_RATE,     /* safe_mode less than TL_ENV_SAFE_GAP_MS after the last accepted safe_mode */
    TL_V_REJ_REBOOT_TALKING, /* reboot while the node is not silent (no input stall) */
    TL_V_REJ_REBOOT_ALARM,  /* reboot while a gateway path fault is still active (input outage, ring overrun in progress;
                             * design decisions 2026-12-08 22:30, 2026-12-09 00:55) */
    TL_V_REJ_REBOOT_RATE,   /* reboot less than TL_ENV_REBOOT_GAP_MS after the last accepted reboot */
    TL_V_REJ_BUSY,          /* a command is still waiting for its ack */
    TL_V_REJ_QUEUE_FULL,    /* the proposal queue was full (counted by the devctl handler, never reaches the guard) */
    TL_V_REJ_NO_DOWNLINK,   /* the envelope allows it, but there is no open downlink to send it on */
    TL_V_REJ_REBOOT_BLIND,  /* reboot while the gateway's own input is not running (tl_rx hung or restarting): the stall
                             * says nothing about the node, which may be talking (review 2026-12-08) */
    TL_V_COUNT
} tl_verdict_t;

const char *tl_verdict_name(tl_verdict_t v);
const char *tl_op_name(uint8_t op);

/* What the guard knows about the link when it checks a proposal (from lib/tl_monitor.h). */
typedef struct {
    int stalled;       /* input_stall is on: the node is silent */
    int other_latched; /* a gateway path alarm is latched (lib/tl_monitor.h tl_other_alarm_latched; never a battery bit) */
    int downlink_ok;   /* the guard has the downlink (serial port or FIFO) open */
    int input_alive;   /* the gateway's input runs (ring mode: tl_rx's beat moved recently; direct mode: always 1). Only then
                        * does a stall mean the node is silent. */
} tl_link_t;

typedef struct {
    /* envelope state */
    uint64_t last_cmd_ms, last_safe_ms, last_reboot_ms;
    uint8_t have_cmd, have_safe, have_reboot;
    /* the command in flight */
    uint8_t pending;
    tl_cmd_t cur;
    uint64_t sent_ms;
    unsigned tries; /* sends so far for cur */
    uint16_t next_cmd_seq;
    uint16_t host_seq;
    /* counters for the stats line */
    uint32_t proposed;     /* proposals that reached the guard */
    uint32_t accepted;     /* ACCEPT verdicts (the only way a command becomes in flight) */
    uint32_t cmd_written;  /* commands whose first frame the downlink took (tl_guard_sent ok on the first send) */
    uint32_t frames_written; /* command frames the downlink took, resends included (tl_guard_sent ok) */
    uint32_t send_failed;  /* commands ended because the downlink refused a frame (not asked: no node_unresponsive) */
    uint32_t acked;        /* in-flight commands that got their ack */
    uint32_t ack_not_applied; /* acks with a status other than applied: unknown op, bad arg, and duplicate on the first
                               * send (this send was not applied: the node had already applied the same cmd_seq,
                               * opcode and argument, design decision 2026-12-08 19:55); a duplicate after a resend means the
                               * first send was applied and its ack was lost */
    uint32_t acks_stale;   /* acks that matched no command in flight */
    uint32_t retries;      /* resends after an ack timeout */
    uint32_t unresponsive; /* node_unresponsive alarms */
    uint32_t reboots_seen; /* reboots in flight completed by the node's software-reset boot frame (no ack seen) */
    uint32_t reboots_cancelled; /* reboots in flight not resent because the node was no longer silent at the resend */
    uint32_t rejected[TL_V_COUNT];
    uint32_t resumes;          /* starts that continued from a saved guard state (tl_guard_restore) */
    uint32_t inflight_dropped; /* commands in flight when the previous instance stopped that could NOT be resumed (an
                                * impossible opcode, or an older copy of the saved state): dropped, no node_unresponsive
                                * alarm. A command in flight is normally resumed (tl_guard_restore) */
} tl_guard_t;

/*
 * Saved guard state, kept in the ring's side slot (lib/tl_ring.h) by tl_gw in ring mode, so a killed and
 * restarted tl_gw keeps the envelope: the cooldowns (last accepted command, safe_mode, reboot), the counters (rate
 * buckets: the rejected[] per verdict; node_unresponsive = the guard's alarm count) and the next cmd_seq. Fixed-width
 * fields only, no padding. The times are the gateway's CLOCK_MONOTONIC ms, which a restarted process on the same boot
 * shares (the ring lives in RAM, so it does not outlive a boot).
 */
/* What the gateway last learned from the node (from its acks and boot frames), kept with the guard state so the policy's view
 * of the node survives a tl_gw restart (review 2026-12-09 finding 4). -1 = not known. The guard library only stores it: tl_gw
 * fills it before a save and reads it after a restore. */
typedef struct {
    int32_t last_cmd_seq;    /* cmd_seq of the last accepted command */
    int32_t last_ack_seq;    /* cmd_seq of the last matched ack */
    int16_t node_mode;       /* from the last ack: 0 normal, 1 safe */
    int16_t node_period_ms;
    int16_t node_rx_bad;     /* the node's own count of bad command frames, from the last ack (saturated at 32767) */
    int16_t last_ack_status;
} tl_node_view_t;

typedef struct {
    uint64_t last_cmd_ms, last_safe_ms, last_reboot_ms;
    uint32_t proposed, accepted, cmd_written, frames_written, send_failed, acked, ack_not_applied, acks_stale, retries,
        unresponsive, reboots_seen, reboots_cancelled;
    uint32_t rejected[TL_V_COUNT];
    uint32_t resumes, inflight_dropped;
    uint16_t next_cmd_seq;
    uint16_t host_seq;
    uint8_t have_cmd, have_safe, have_reboot;
    uint8_t pending; /* a command was in flight; the fields below describe it */
    uint16_t cur_seq, cur_arg;
    uint8_t cur_op;
    uint8_t tries; /* sends so far, 0 if it was accepted but its first frame was not yet written when this was saved */
    uint16_t pad; /* explicit, so that view is 4-aligned and the struct a multiple of 8 */
    tl_node_view_t view;
} tl_guard_ckpt_t; /* 160 bytes */

/* Take the guard's state for saving. */
void tl_guard_save(const tl_guard_t *g, tl_guard_ckpt_t *c);

/*
 * Continue from a saved state at now_ms (the guard must be freshly initialised). The envelope and every counter continue;
 * a saved time after now_ms (impossible on one monotonic clock: a corrupt or foreign state) is taken as now_ms, so the
 * cooldown applies in full rather than not at all. A command that was in flight IS resumed (review 2026-12-09 finding 4): it
 * was probably written, the node applied it and its ack is on the way, so the same cmd_seq stays awaited and the ack matches.
 * Its ack timeout runs from now_ms, so a lost ack gives the usual resends (the node treats a repeat as a duplicate) and a reboot
 * is resent only if the reboot rule still holds. A command saved before its first frame (tries 0) stays unsent: tl_guard_due is now and tl_guard_tick returns TL_GA_RESEND, which makes
 * tl_guard_frame build its first frame (counted as cmd_written; a reboot passes the reboot rule first): a
 * resend is harmless, a dropped ack is not. A pending command with an impossible opcode is dropped (inflight_dropped).
 * next_cmd_seq continues from the saved value. Counts resumes.
 */
void tl_guard_restore(tl_guard_t *g, const tl_guard_ckpt_t *c, uint64_t now_ms);

/* A saved state existed but cannot be read (both copies corrupt): act as if a command, a safe_mode and a reboot had just
 * been accepted at now_ms, so every cooldown applies in full (the same choice as for a saved time from the future). */
void tl_guard_assume_recent(tl_guard_t *g, uint64_t now_ms);

/* The state was restored from an OLDER copy (the current one was corrupt, code review): a command may have been
 * accepted and sent after that copy was saved. So every cooldown starts in full at now_ms (tl_guard_assume_recent),
 * next_cmd_seq skips TL_GUARD_SEQ_SKIP values, so a cmd_seq that may already have reached the node is never reused, and a
 * command in flight in that old copy is dropped (inflight_dropped): it may not be the one on the wire. */
#define TL_GUARD_SEQ_SKIP 16u
void tl_guard_distrust(tl_guard_t *g, uint64_t now_ms);

/* seed: first cmd_seq (0 is taken as 1). tl_gw seeds from the monotonic clock and its pid, so a restarted gateway does not
 * start where the previous one did. Since the design decision of 2026-12-08 19:55 the node calls a command a duplicate only when
 * cmd_seq, opcode and argument all match its last applied command (tl_cmd_is_duplicate), so a reused cmd_seq with another
 * command is applied, not dropped; a fresh cmd_seq still keeps the duplicate protection of every command. */
void tl_guard_init(tl_guard_t *g, uint16_t seed);

/* Check a proposal against the envelope at now_ms. Counts it (proposed, accepted or rejected[v]). On ACCEPT the command
 * becomes the one in flight (cmd_seq assigned) and the caller must send it: tl_guard_frame(). */
tl_verdict_t tl_guard_propose(tl_guard_t *g, uint8_t op, uint16_t arg, const tl_link_t *link, uint64_t now_ms);

/* Encode the in-flight command for sending (first send or resend, same cmd_seq): a lone 0x00 (ends a frame the node may
 * still be inside after line damage; contract design decision 2026-12-08 09:40) then the frame. Counts the try and stamps sent_ms.
 * Returns the number of bytes to write. The caller writes them and then MUST report the result with tl_guard_sent().
 * Returns 0 if nothing is in flight, or if cap is too small: the command then ends as not sent (send_failed), so the guard
 * is never left busy with a command that cannot go out. */
size_t tl_guard_frame(tl_guard_t *g, uint64_t now_ms, uint8_t *out, size_t cap);

/* The result of writing the frame from tl_guard_frame(): ok != 0 counts it as written (frames_written, and cmd_written on
 * the first send). ok == 0 ends the command (send_failed): the node was not asked, so no ack is awaited and no
 * node_unresponsive alarm follows. The written counters therefore count what the downlink took, not what was prepared. */
void tl_guard_sent(tl_guard_t *g, int ok);

typedef enum {
    TL_GA_NONE = 0,
    TL_GA_RESEND = 1,       /* ack timeout, retries left: call tl_guard_frame() again */
    TL_GA_UNRESPONSIVE = 2, /* retries used up: raise one node_unresponsive alarm; nothing in flight any more */
    TL_GA_CANCELLED = 3     /* a reboot was due for a resend, but the node is no longer silent (or the gateway's input is
                             * not running): the reboot rule is checked again at every resend, so it is dropped
                             * (reboots_cancelled); a talking node is never rebooted by a resend */
} tl_guard_action_t;

/* When tl_guard_tick() next has work (the guard thread sleeps until then instead of a 20 ms tick):
 * returns 1 and sets *due_ms (the ack timeout of the command in flight) if a sent command waits for its ack, else 0. */
int tl_guard_due(const tl_guard_t *g, uint64_t *due_ms);

/* Time passes: ack timeout handling. link: the link now (a reboot is resent only while the reboot rule still holds). */
tl_guard_action_t tl_guard_tick(tl_guard_t *g, uint64_t now_ms, const tl_link_t *link);

/* An ack arrived. Returns 1 if it acknowledged the command in flight (which is then done), 0 otherwise (stale/unknown). */
int tl_guard_ack(tl_guard_t *g, const tl_ack_t *a);

/* What a decoded uplink frame means to the guard. Acks are matched by cmd_seq, not by position: the node may send sensor
 * frames between a command and its ack (contract design decision 2026-12-08 09:40), so every frame of the stream goes through here
 * and only acks and boot frames matter. */
typedef enum {
    TL_UP_OTHER = 0,  /* sensor, hello, CAN test, or a frame of a known type with a bad length: nothing for the guard */
    TL_UP_ACK,        /* *a filled: hand it to tl_guard_ack() */
    TL_UP_BOOT,       /* boot frame, reset cause without the software bit: the node restarted on its own */
    TL_UP_BOOT_SW     /* boot frame with reset cause bit 1 (software): may complete a reboot in flight (tl_guard_reboot_seen);
                       * the pin bit may be set too, bit 1 is what counts (design decision 2026-12-08 09:40) */
} tl_uplink_t;

tl_uplink_t tl_uplink_classify(const tl_frame_t *f, tl_ack_t *a);

/* The node restarted with reset cause software (boot frame bit 1). If a reboot is in flight, that is its ack (contract: a
 * lost reboot ack may be taken from the next boot). Returns 1 if it completed the reboot in flight. */
int tl_guard_reboot_seen(tl_guard_t *g);

#endif /* TL_CMD_H */
