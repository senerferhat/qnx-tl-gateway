/*
 * tl_dcmd.h - the devctl that tl_policy uses to PROPOSE a node command to the guard in tl_gw (QNX programs only).
 *
 * The proposal is only queued by tl_gw's devctl handler (it runs at the caller's priority: a resource manager serves a
 * message at the priority of the client, docs/command-channel.md "Gateway rules"); the guard thread decides later and reports
 * the verdict on the /dev/tl line. The devctl returns EOK when queued, EAGAIN when the queue is full (counted as
 * rej_queue_full), EBADF unless it comes on a WRITE open of the command name, EINVAL for a short message.
 *
 * Who may propose: tl_gw attaches two names. The status name (/dev/tl) is 0444: everybody reads the line, nobody but root
 * can open it for writing. The command name (/dev/tl_cmd, TL_CMD_SUFFIX) is 0220 with the group given by tl_gw -g (the
 * policy's group): only root and that group can open it, and only for writing.
 *
 * TL_DCMD_BATTERY reads the last decoded battery frame (type 0x03, lib/tl_monitor.h) and its counts. It is allowed on any
 * open of the status name and returns EBADF on the command name; the payload is copied back after the devctl header like
 * the GET example of the devctl sample (__DIOF: data flows from the server).
 *
 * QNX API evidence (local doc library <qnx-doc-library>/, BlackBerry copyright, read only; pages are cited, not copied):
 *   __DIOT, _DCMD_MISC     com.qnx.doc.neutrino.resmgr/topic/messages_Sample_IO_DEVCTL.md
 *   devctl()               com.qnx.doc.neutrino.lib_ref/topic/d/devctl.md
 */
#ifndef TL_DCMD_H
#define TL_DCMD_H

#include <devctl.h>
#include <stdint.h>

typedef struct {
    uint8_t op;
    uint8_t reserved; /* 0 */
    uint16_t arg;     /* host byte order */
} tl_proposal_t;

#define TL_DCMD_PROPOSE __DIOT(_DCMD_MISC, 0x71, tl_proposal_t)

/* Battery state, host byte order. have = 0: no valid battery frame came yet (the sample fields are 0). */
typedef struct {
    uint32_t frames;      /* battery frames decoded */
    uint32_t alarm_edges; /* alarm bits that went from 0 to 1 (each raised one alarm) */
    uint32_t bad;         /* battery frames with a wrong payload length */
    uint32_t pack_mv;
    int32_t current_ma;   /* positive = charge */
    int16_t temp_cdeg;    /* 0.01 degC */
    uint16_t alarm_bits;  /* lib/tl_monitor.h TL_BAT_* */
    uint8_t soc_pct;
    uint8_t have;
    uint8_t stale;        /* 1: the values are the node's last report and the node is silent now (input_stall=1) or the
                           * input is out (input_err != 0); the line's bat_stale=, lib/tl_monitor.h tl_battery_stale.
                           * Was reserved (0) before run 7, so the struct size and every other offset are unchanged. */
    uint8_t reserved;     /* 0 */
} tl_battery_info_t;
_Static_assert(sizeof(tl_battery_info_t) == 28u, "tl_battery_info_t layout is the devctl ABI (stale took a reserved byte)");

#define TL_DCMD_BATTERY __DIOF(_DCMD_MISC, 0x72, tl_battery_info_t)
#define TL_CMD_SUFFIX "_cmd" /* the command name is the status name with this suffix */

#endif /* TL_DCMD_H */
