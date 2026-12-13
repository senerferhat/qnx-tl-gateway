/*
 * tl_propose - test equipment for the opt-in board guard case (vm/post_start.boardguard, scripts/board-guard.ps1). QNX
 * program. NOT part of the gateway and not a policy: it runs as root in the test script only, proposes ONE command to the
 * guard in tl_gw (the same devctl as tl_policy, src/tl_dcmd.h) and, with -K, kills a process right after the devctl
 * returned. Nothing here bypasses the guard: the proposal is judged by the guard thread like every other one.
 *
 *   tl_propose -q <command name> -o ping|set_period|safe_mode|reboot [-a <arg>] [-K <pid>]
 *     -q <name>  the guard's command name, e.g. /dev/tl_bg_cmd (opened for writing; root, or tl_gw -g's group)
 *     -o <op>    the opcode to propose; -a its argument (default 0; reboot needs 45063 = 0xB007)
 *     -K <pid>   after the devctl returned, send SIGKILL to this pid (the tl_gw that serves -q)
 * Prints: TL_PROPOSE op=<name> arg=<n> rc=<ok|errno name> kill=<ok|errno name|skipped>. Exit 0 if the devctl queued the
 * proposal (and the kill, if asked, was sent), 1 otherwise, 2 on a usage error.
 *
 * Why -K (board guard case e, "kill tl_gw with a command in flight"): the test runs on ONE vCPU and this tool runs at a
 * priority below the guard thread (the script uses on -p 69; decoder 70, guard 71). The devctl handler queues the proposal
 * and signals the guard thread under g_gmx; the guard thread (71) takes the mutex (priority inheritance), decides the
 * proposal, saves its state, writes the frame and saves again. On one vCPU that is EXPECTED to happen before the handler,
 * serving at this tool's priority (69), replies, so the command is normally written before the kill is sent; the order
 * comes from the scheduler's priorities, not from any lock. It is still in flight at the kill only if its ack has
 * not been decoded in the short reply path: the ack must cross the UART, the node and the input path, and threads at 70
 * (tl_rx, the decoder) would have to run that whole way first. That is ordered by priority and relies on the ack taking
 * longer than the reply; it is not guaranteed. What the script checks after the restart (review 2026-12-09 finding 4:
 * the restarted guard resumes a command in flight): inflight_dropped=0, acked = before + 1, acks_stale unchanged and
 * last_ack_seq = last_cmd_seq, so the ack was matched by the new instance or, if it ever won the race, by the old one
 * (both count it once; a command lost at the kill fails by name on acked).
 *
 * QNX API evidence (local doc library <qnx-doc-library>/, BlackBerry copyright, read only; pages are cited, not copied):
 *   open                 com.qnx.doc.neutrino.lib_ref/topic/o/open.md
 *   devctl               com.qnx.doc.neutrino.lib_ref/topic/d/devctl.md (returns EOK or an errno value, not -1)
 *   kill                 com.qnx.doc.neutrino.lib_ref/topic/k/kill.md (SIGKILL; EPERM / ESRCH)
 *   resmgr priority      a message is served at the client's priority: docs/command-channel.md "Gateway rules" (revision
 *                        2026-12-08 08:45), the reason the guard is its own thread
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>
#include "tl_cmd.h"
#include "tl_dcmd.h"

static const char *errname(int e)
{
    switch (e) {
    case EOK:
        return "ok";
    case EACCES:
        return "EACCES";
    case EPERM:
        return "EPERM";
    case EBADF:
        return "EBADF";
    case EAGAIN:
        return "EAGAIN";
    case EINVAL:
        return "EINVAL";
    case ENOENT:
        return "ENOENT";
    case ESRCH:
        return "ESRCH";
    default:
        return "other";
    }
}

static int parse_u16(const char *s, unsigned *out)
{
    char *end;
    unsigned long v;

    errno = 0;
    v = strtoul(s, &end, 0);
    if (errno != 0 || end == s || *end != '\0' || v > 0xFFFFul) {
        return -1;
    }
    *out = (unsigned)v;
    return 0;
}

int main(int argc, char **argv)
{
    const char *name = NULL;
    const char *ops = NULL;
    unsigned arg = 0;
    long pid = 0;
    uint8_t op;
    int c, fd, rc;
    const char *kill_res = "skipped";
    tl_proposal_t p;

    while ((c = getopt(argc, argv, "q:o:a:K:")) != -1) {
        switch (c) {
        case 'q':
            name = optarg;
            break;
        case 'o':
            ops = optarg;
            break;
        case 'a':
            if (parse_u16(optarg, &arg) != 0) {
                fprintf(stderr, "tl_propose: bad -a %s\n", optarg);
                return 2;
            }
            break;
        case 'K': {
            char *end;

            errno = 0;
            pid = strtol(optarg, &end, 10);
            if (errno != 0 || end == optarg || *end != '\0' || pid <= 0) {
                fprintf(stderr, "tl_propose: bad -K %s\n", optarg);
                return 2;
            }
            break;
        }
        default:
            return 2;
        }
    }
    if (name == NULL || ops == NULL) {
        fprintf(stderr, "usage: tl_propose -q <command name> -o ping|set_period|safe_mode|reboot [-a arg] [-K pid]\n");
        return 2;
    }
    if (strcmp(ops, "ping") == 0) {
        op = TL_OP_PING;
    } else if (strcmp(ops, "set_period") == 0) {
        op = TL_OP_SET_PERIOD;
    } else if (strcmp(ops, "safe_mode") == 0) {
        op = TL_OP_SAFE_MODE;
    } else if (strcmp(ops, "reboot") == 0) {
        op = TL_OP_REBOOT;
    } else {
        fprintf(stderr, "tl_propose: unknown -o %s\n", ops);
        return 2;
    }
    fd = open(name, O_WRONLY);
    if (fd < 0) {
        printf("TL_PROPOSE op=%s arg=%u rc=%s kill=skipped\n", tl_op_name(op), arg, errname(errno));
        return 1;
    }
    memset(&p, 0, sizeof p);
    p.op = op;
    p.arg = (uint16_t)arg;
    rc = devctl(fd, TL_DCMD_PROPOSE, &p, sizeof p, NULL);
    /* the kill comes first, before any output or close: nothing between the reply and the signal */
    if (rc == EOK && pid > 0) {
        kill_res = (kill((pid_t)pid, SIGKILL) == 0) ? "ok" : errname(errno);
    }
    (void)close(fd);
    printf("TL_PROPOSE op=%s arg=%u rc=%s kill=%s\n", tl_op_name(op), arg, errname(rc), kill_res);
    return (rc == EOK && (pid == 0 || strcmp(kill_res, "ok") == 0)) ? 0 : 1;
}
