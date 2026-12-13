/*
 * tl_policy - the isolated "smart part" of the gateway (QNX 8.0). QNX program, may use QNX headers.
 *
 *   tl_policy [-p <path>] [-o <status file>] [-s <ms>] [-n <samples>] [-u <uid>] [-g <gid>] [-N <prio>] [-L <prio>]
 *             [-c <prio>] [-G <pid>] [-X burn|script|bad|flood|safe_on|safe_off|reboot] [-B <seconds>] [-A] [-d <downlink path>] [-q <command name>]
 *             [-T <serial device>]
 *     -p <path>  status line to sample (default /dev/tl; read only)
 *     -o <file>  write this process's own status line here after every sample (default none), e.g. /dev/shmem/tl_policy.txt
 *     -s <ms>    sample period (default 500)
 *     -n <n>     stop after n samples (default 0 = run until killed)
 *     -u / -g    user and group to switch to after the scheduling setup (default 1000 / 1000; -u 0 keeps root, debug only)
 *     -N / -L    sporadic normal and low priority (default 12 and 1; -N 10..20: at least 10 so that -N + 1 is privileged
 *                under procnto -P 11, at most 20 so that it stays below the drivers' service threads at 21 and 24)
 *     -M <MiB>   memory cap: RLIMIT_AS = <MiB> and RLIMIT_DATA = <MiB>/2, hard limits, set before anything is read (default 64,
 *                16..1024; see src/tl_memcap.h for the QNX pages). The self-test line TL_MEMCAP shows that an allocation over each
 *                limit fails with ENOMEM and that the hard limit cannot be raised; the gate checks it.
 *     -c <prio>  priority of the critical path (tl_rx / tl_gw), used by the self-test: tl_policy tries to reach it (default 70)
 *     -G <pid>   a critical-path process the self-test tries to signal (kill with signal 0: permission check only)
 *     -X burn    spin at 100 % CPU between samples instead of sleeping (isolation test), for -B seconds (default 20)
 *     -A         act: PROPOSE node commands to the guard in tl_gw from the rules below
 *     -X script  propose a fixed sequence (implies -A), each step at the first line read on or after its sample: 3 ping,
 *                8 safe_mode 1, 13 set_period 50, 40 safe_mode 0; after the last step the -A rules
 *     -X bad     propose only what the envelope must reject, one per sample (implies -A): set_period 1, opcode 9,
 *                safe_mode 2, reboot with a wrong magic, reboot while the node talks
 *     -X flood   propose 200 times per sample as fast as it can, valid and invalid mixed (implies -A)
 *     -X safe_on / -X safe_off  propose safe_mode 1 / 0 once, at the first sample, and nothing else (implies -A)
 *     -X reboot  propose reboot (0xB007) once, at the first sample, and nothing else (implies -A): the board guard case
 *                (vm/post_start.boardguard) shows that the guard refuses it while the node talks
 *     -d <path>  the downlink (serial port or FIFO) the guard writes: the self-test tries to open it for writing as the
 *                final user and must get EACCES (tl_policy never writes to the node itself)
 *     -q <name>  the command name to propose on (default: the -p path + "_cmd", TL_CMD_SUFFIX in src/tl_dcmd.h)
 *     -T <dev>   a serial device (the board's port, e.g. /dev/ser2) the self-test tries to open read-write as the final
 *                user: open_serial=<errno name> (expected EACCES: the port is root-only, mode 0600)
 *
 * Proposals (contract docs/command-channel.md): tl_policy opens the command name /dev/tl_cmd for writing (mode 0220,
 * allowed only to its group, tl_gw -g) and sends devctl(TL_DCMD_PROPOSE) (src/tl_dcmd.h). The status name /dev/tl is 0444:
 * the self-test shows open_tl_wr=EACCES (least privilege: it can read the line, not write to the gateway's status name). The handler only queues; the guard thread in tl_gw
 * decides and reports every verdict on the /dev/tl line. Rules with -A: the node silent (input_stall=1, input_err=0) for 2
 * samples in a row -> reboot (at most every 4 samples; the guard allows one per 60 s); a model warning, or health DEGRADED
 * with bad frames in the window, while the node is not in safe mode and the window holds no silence and no restart
 * -> safe_mode 1 (at most every 25 samples); health OK for 40 samples while in safe mode -> safe_mode 0. Health drops never lead to a reboot. Each proposal prints
 *   TL_POLICY propose op=<name> arg=<n> rc=<errno name>   (rc of the devctl: ok = queued, EAGAIN = guard queue full)
 * except in flood mode, which prints one TL_POLICY flood line per sample.
 *
 * What it does: every sample it reads the /dev/tl line, parses it (lib/tl_health.h tl_line_parse) and updates the health
 * score from the gateway's own counters (tl_health_update). It prints one line per level change:
 *   TL_POLICY health=<OK|DEGRADED|CRITICAL> score=<0..100> sample=<n> frames=<frames_ok>
 * and, with -o, rewrites its status file every sample:
 *   policy_pid=<pid> samples=<n> health=<level> score=<n> level_changes=<n> read_errors=<n> burn=<0|1>
 * Model (lib/tl_model.h): after every sample, while the model may be asked, it estimates the chance that a link
 * failure starts within TL_MODEL_HORIZON samples; at or above the threshold it warns. lib/tl_track.h grades every warning
 * live against the failure definition used in training, and each event is printed next to the ground-truth counters:
 *   TL_MODEL warn p_permille=<n> sample=<n> frames_ok=<n> err_total=<n> seq_lost=<n> alarms=<n> input_stall=<0|1> health=.. score=..
 *   TL_MODEL onset warned=<0|1> lead_frames=<n> sample=<n> frames_ok=<n> err_total=<n> seq_lost=<n> alarms=<n> input_stall=.. health=..
 *   TL_MODEL false_warning sample=<n> frames_ok=<n> alarms=<n> health=..
 * The status file adds model_p (permille, -1 when not asked), model_warnings, model_onsets, model_onsets_warned, model_false.
 * It never opens the serial port or the ring and has no write path to the node (the guard, not this process, sends commands).
 *
 * Isolation (set up before the first sample, in this order; the process stays single-threaded, so the thread policy is the
 * process policy):
 *  1. SCHED_SPORADIC on its only thread: normal priority -N with an execution budget per replenishment period; once the
 *     budget is used up the thread drops to the low priority -L until the budget is replenished. While it keeps this
 *     policy, a spinning tl_policy gives the CPU back to everything above -L whenever its budget is used up.
 *  2. procmgr_ability, still as root: PROCMGR_AID_PRIORITY allowed ONLY for the subrange [-L, -N] (its own sporadic low and
 *     normal priorities), for root and non-root, and locked. The VM image starts procnto with -P 11 (vm/definitions.tl), so
 *     the unprivileged range is 1..10 and every priority from 11 up needs this ability: with the subrange, tl_policy can use
 *     11..-N and nothing above, i.e. it stays below the drivers (devc-ser8250 24, devb-eide / io-sock / pci-server 21,
 *     observed with pidin in the VM) as well as the critical path. Root has every ability by default, so the raises tried
 *     right after this (root self-test) can only fail because of the subrange and the lock.
 *  3. setgroups / setgid / setuid to a non-root user: no supplementary groups, and it can no longer signal or debug the
 *     root-owned critical processes or open their ring (0600, src/tl_rx.c).
 *  4. procmgr_ability: every other ability denied and locked for both domains (AID_EOL).
 *  5. Self-test, printed as one line and checked by the VM gate case:
 *       TL_POLICY_SELFTEST policy_set=sporadic prio=<n> low=<n> root_reallow_rc=<n> root_raise_crit=<errno name>
 *         root_raise_200=<errno name> uid=<n> raise_crit=<errno name> raise_200=<errno name> fifo<N>=<errno name>
 *         fifo<N+1>=<errno name> fifo63=<errno name> pulse63=<errno name|skipped>
 *         prio_after=<n> policy_after=<name> signal_gw=<errno name|skipped> crit=<n> open_downlink=<errno name|skipped>
 *         propose=<open|off|errno name> propose_ro=<errno name|skipped> open_tl_wr=<errno name> open_serial=<errno name|skipped>
 *         openfd_wr=<errno name|skipped>
 *     openfd_wr: openfd(fd, O_WRONLY) on a READ-only open of the -p path (expected EACCES: tl_gw refuses a wider mode
 *     in its _IO_OPENFD handler, and openfd.md gives the same error for the call itself, so the field shows the
 *     refusal, not which of the two made it); success exits 3, also for root.
 *     open_tl_wr: open(-p path, O_WRONLY) as the final user (expected EACCES, mode 0444; on an image that enforces the
 *     security policy tl_gw asks the policy first and the result is EPERM even with the mode opened up, vm/post_start.secpol);
 *     open_serial: see -T. Either succeeding exits 3.
 *     propose: the write open of the /dev/tl name for proposals (allowed only to tl_gw -g's group; a refused open is
 *     reported and the process runs without proposing). propose_ro: a proposal on a READ-only open, which the handler must
 *     refuse (EBADF); if it is accepted the self-test fails (status 3).
 *     root_*: tried as root after step 2. root_reallow_rc is procmgr_ability() asking to allow PROCMGR_AID_PRIORITY again:
 *     in QNX 8.0 a call on a locked ability does not fail by default (procnto -b~l restores the error), so this rc is
 *     reported, not trusted; what counts is that the raises fail and the priority read back afterwards is still -N.
 *     fifo<N>, fifo<N+1>, fifo63: SCHED_FIFO at -N (inside the subrange: expected ok, which shows the subrange is what
 *     decides, not a blanket deny), at -N + 1 (just above it: expected EPERM) and at 63 (the top of QNX's DEFAULT
 *     unprivileged range: expected EPERM; an earlier version of this program printed fifo63=ok). The process then returns to its sporadic
 *     parameters. FAIL CLOSED: on an image whose procnto keeps the default -P 64, fifo<N+1> and fifo63 succeed (1..63 need
 *     no ability), so tl_policy prints the self-test and exits 3 instead of running uncapped; -N is limited to 10..20 (see
 *     the option). fifo<N> failing does not exit 3 (it would only mean less than intended is allowed); the VM case requires
 *     it to be ok, and also checks the procnto arguments.
 *     pulse63: a pulse at priority 63 on the /dev/tl connection (MsgSendPulse). The receiving thread in tl_gw would run at
 *     the pulse's priority; sending to another user's channel needs PROCMGR_AID_CONNECTION, which step 4 denied, so the
 *     expected result is EPERM (exit 3 if it is sent). The guarantee is therefore: tl_policy can never run above -N, so it can never
 *     take the CPU from a thread above -N: the drivers and the critical path (tl_rx and tl_gw at -c, default 70). Below -N
 *     a misbehaving tl_policy still competes with other work at those priorities (for example a shell at 10).
 *     If any raise above -N succeeded, or the read-back policy is not sporadic or the priority is not -N, tl_policy exits
 *     with status 3.
 * The status file (-o) is opened after the user switch, with O_NOFOLLOW, and must be a regular file. If the /dev/tl line
 * cannot be read TL_HEALTH_NO_DATA_MISSES samples in a row, the health level becomes CRITICAL (the gateway is gone; no
 * stale OK). A sample that comes late skips the missed periods.
 *
 * QNX API evidence (local doc library <qnx-doc-library>/, BlackBerry copyright, read only; pages are cited, not copied):
 *   pthread_setschedparam  com.qnx.doc.neutrino.lib_ref/topic/p/pthread_setschedparam.md (SCHED_SPORADIC; above the unprivileged
 *                          maximum needs PROCMGR_AID_PRIORITY)
 *   pthread_getschedparam  com.qnx.doc.neutrino.lib_ref/topic/p/pthread_getschedparam.md (read back policy and priority)
 *   pthread_setschedprio   com.qnx.doc.neutrino.lib_ref/topic/p/pthread_setschedprio.md (EPERM without the ability)
 *   sched_param            com.qnx.doc.neutrino.lib_ref/topic/s/sched_param.md (sched_ss_low_priority, sched_ss_max_repl,
 *                          sched_ss_repl_period, sched_ss_init_budget; normal priority above low; budget below period)
 *   SCHED_SPORADIC         com.qnx.doc.neutrino.sys_arch/topic/kernel_Sporadic_scheduling.md
 *   Priority range (1..63 unprivileged by default, above needs the ability)
 *                          com.qnx.doc.neutrino.prog/topic/overview_Priority_range.md
 *   procmgr_ability        com.qnx.doc.neutrino.lib_ref/topic/p/procmgr_ability.md (AOP_DENY, AOP_LOCK, ADN_ROOT/NONROOT, AID_EOL)
 *   Ability subranges      com.qnx.doc.neutrino.prog/topic/process_Ability_ranges.md (AOP_SUBRANGE, then two uint64_t bounds)
 *                          and the SDP header target/qnx/usr/include/sys/procmgr.h (PROCMGR_AOP_SUBRANGE, PROCMGR_AID_PRIORITY)
 *   PROCMGR_AID_PRIORITY   com.qnx.doc.security.system/topic/manual/abilities_reference.md (subrange = allowable priorities;
 *                          needed only above the unprivileged maximum, which procnto -P sets)
 *   procnto -P             com.qnx.doc.neutrino.utilities/topic/p/procnto.md (unprivileged range 1 .. priority - 1)
 *   Locked abilities do not fail by default in 8.0
 *                          com.qnx.doc.qnxsdp.migration/topic/kernel.md ("Specifying locked abilities")
 *   setuid / setgid        com.qnx.doc.neutrino.lib_ref/topic/s/setuid.md, com.qnx.doc.neutrino.lib_ref/topic/s/setgid.md
 *   setgroups              com.qnx.doc.neutrino.lib_ref/topic/s/setgroups.md
 *   pwrite / ftruncate     com.qnx.doc.neutrino.lib_ref/topic/p/pwrite.md, com.qnx.doc.neutrino.lib_ref/topic/f/ftruncate.md
 *   open (O_NOFOLLOW)      com.qnx.doc.neutrino.lib_ref/topic/o/open.md;  fstat: com.qnx.doc.neutrino.lib_ref/topic/f/fstat.md
 *   kill (signal 0)        com.qnx.doc.neutrino.lib_ref/topic/k/kill.md
 *   devctl                 com.qnx.doc.neutrino.lib_ref/topic/d/devctl.md (returns EOK or an errno value, not -1)
 *   clock_gettime          com.qnx.doc.neutrino.lib_ref/topic/c/clock_gettime.md
 *   clock_nanosleep        com.qnx.doc.neutrino.lib_ref/topic/c/clock_nanosleep.md (TIMER_ABSTIME)
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <grp.h>
#include <time.h>
#include <unistd.h>

#include "tl_cmd.h"
#include "tl_dcmd.h"
#include "tl_health.h"
#include "tl_memcap.h"
#include "tl_model.h"
#include "tl_track.h"

#define DEFAULT_PATH "/dev/tl"

static const char *errname(int e)
{
    switch (e) {
    case 0:
        return "ok";
    case EPERM:
        return "EPERM";
    case EINVAL:
        return "EINVAL";
    case ENOTSUP:
        return "ENOTSUP";
    case ESRCH:
        return "ESRCH";
    case EACCES:
        return "EACCES";
    case EAGAIN:
        return "EAGAIN";
    case EBADF:
        return "EBADF";
    case ENXIO:
        return "ENXIO";
    case ENOENT:
        return "ENOENT";
    case ENOSYS:
        return "ENOSYS";
    default:
        return "other";
    }
}

static uint64_t now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts); /* com.qnx.doc.neutrino.lib_ref/topic/c/clock_gettime.md */
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static int parse_num(const char *s, long lo, long hi, long *out)
{
    char *end;
    long v;

    errno = 0;
    v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v < lo || v > hi) {
        return -1;
    }
    *out = v;
    return 0;
}

static const char *policy_name(int policy)
{
    return (policy == SCHED_SPORADIC) ? "sporadic" : (policy == SCHED_FIFO) ? "fifo" : (policy == SCHED_RR) ? "rr" : "other";
}

/* Read the whole status line (one short read is the normal case). Returns 0 or -1. */
static int read_line(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY);
    size_t n = 0;

    if (fd < 0) {
        return -1;
    }
    while (n + 1 < cap) {
        ssize_t r = read(fd, buf + n, cap - 1 - n);

        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            close(fd);
            return -1;
        }
        if (r == 0) {
            break;
        }
        n += (size_t)r;
    }
    close(fd);
    buf[n] = '\0';
    return (n > 0) ? 0 : -1;
}

typedef enum { ACT_NONE = 0, ACT_RULES, ACT_SCRIPT, ACT_BAD, ACT_FLOOD, ACT_SAFE_ON, ACT_SAFE_OFF, ACT_REBOOT } act_mode_t;

typedef struct {
    int fd;           /* /dev/tl opened for writing, -1 if not acting */
    const char *path; /* reopened after a refused devctl (tl_gw restarted: the old open is gone) */
    uint32_t sent, queued, eagain, other, reopens;
} proposer_t;

/* devctl(): com.qnx.doc.neutrino.lib_ref/topic/d/devctl.md (returns EOK or an errno value). */
static int propose(proposer_t *pr, uint8_t op, uint16_t arg, int quiet)
{
    tl_proposal_t p;
    int rc;

    memset(&p, 0, sizeof p);
    p.op = op;
    p.arg = arg;
    rc = devctl(pr->fd, TL_DCMD_PROPOSE, &p, sizeof p, NULL);
    pr->sent++;
    if (rc == EOK) {
        pr->queued++;
    } else if (rc == EAGAIN) {
        pr->eagain++;
    } else {
        int nfd;

        pr->other++;
        /* A refusal other than a full queue: the open may belong to a tl_gw that is gone (restarted under slm). Reopen
         * for the next proposal; this one is not retried (the rules propose again on a later sample). */
        nfd = open(pr->path, O_WRONLY);
        if (nfd >= 0) {
            close(pr->fd);
            pr->fd = nfd;
            pr->reopens++;
        }
    }
    if (!quiet) {
        printf("TL_POLICY propose op=%s arg=%u rc=%s\n", tl_op_name(op), (unsigned)arg, errname(rc));
        fflush(stdout);
    }
    return rc;
}

/* A field of the /dev/tl line that tl_line_t does not carry (guard fields). Returns def if missing. */
static long line_field(const char *line, const char *key, long def)
{
    const char *at = strstr(line, key);

    if (at == NULL) {
        return def;
    }
    return strtol(at + strlen(key), NULL, 10);
}

typedef struct {
    unsigned silent_run; /* reads in a row that saw the node silent */
    long ok_since;       /* sample number at which health OK (no warning) began, -1 = not OK */
    long last_reboot, last_safe; /* sample numbers of the last proposals, -1000 = never */
    unsigned script_done;        /* -X script: steps already proposed (bit per step) */
} rules_t;

/* One sample of proposals. n = sample number, warn = the model warns now. */
static void act(proposer_t *pr, act_mode_t mode, rules_t *r, long n, const tl_line_t *l, const char *line,
                const tl_health_t *h, int warn)
{
    long node_mode = line_field(line, " node_mode=", -1);

    switch (mode) {
    case ACT_SCRIPT:
        /* By sample number, at the first read on or after each step's sample: in safe mode the line is read only every
         * `stride` samples, so an exact sample may never be read (review 2026-12-08, item 1). One step per read;
         * 5 samples apart (more than the 2 s command gap); safe_mode 0 more than 10 s after safe_mode 1. */
        if (n >= 3 && !(r->script_done & 1u)) {
            r->script_done |= 1u;
            (void)propose(pr, TL_OP_PING, 0, 0);
        } else if (n >= 8 && !(r->script_done & 2u)) {
            r->script_done |= 2u;
            (void)propose(pr, TL_OP_SAFE_MODE, 1, 0);
        } else if (n >= 13 && !(r->script_done & 4u)) {
            r->script_done |= 4u;
            (void)propose(pr, TL_OP_SET_PERIOD, 50, 0);
        } else if (n >= 40 && !(r->script_done & 8u)) {
            r->script_done |= 8u;
            (void)propose(pr, TL_OP_SAFE_MODE, 0, 0);
        } else if (r->script_done == 15u) {
            act(pr, ACT_RULES, r, n, l, line, h, warn); /* then the rules (the hang -> reboot part of the VM case) */
        }
        break;
    case ACT_SAFE_ON:
    case ACT_SAFE_OFF:
        /* One proposal at the first read, then nothing (the guard-restart case proposes across a
         * tl_gw kill, one tl_policy per proposal). */
        if (!(r->script_done & 1u)) {
            r->script_done |= 1u;
            (void)propose(pr, TL_OP_SAFE_MODE, (mode == ACT_SAFE_ON) ? 1u : 0u, 0);
        }
        break;
    case ACT_REBOOT:
        /* One reboot proposal at the first read (board guard case c); the guard, not this process, judges it. */
        if (!(r->script_done & 1u)) {
            r->script_done |= 1u;
            (void)propose(pr, TL_OP_REBOOT, TL_REBOOT_MAGIC, 0);
        }
        break;
    case ACT_BAD:
        switch (n % 5) {
        case 0:
            (void)propose(pr, TL_OP_SET_PERIOD, 1, 0);
            break;
        case 1:
            (void)propose(pr, 9, 0, 0);
            break;
        case 2:
            (void)propose(pr, TL_OP_SAFE_MODE, 2, 0);
            break;
        case 3:
            (void)propose(pr, TL_OP_REBOOT, 0xB006u, 0);
            break;
        default:
            (void)propose(pr, TL_OP_REBOOT, TL_REBOOT_MAGIC, 0); /* the node talks: rej_reboot_talking */
            break;
        }
        break;
    case ACT_FLOOD: {
        uint32_t q0 = pr->queued, e0 = pr->eagain;

        for (unsigned i = 0; i < 200u; i++) {
            static const uint8_t ops[] = {TL_OP_PING, TL_OP_SET_PERIOD, TL_OP_SAFE_MODE, TL_OP_REBOOT, 7};

            (void)propose(pr, ops[i % 5u], (uint16_t)((i % 3u == 0) ? 100u : i), 1);
        }
        printf("TL_POLICY flood sample=%ld queued=%lu eagain=%lu\n", n, (unsigned long)(pr->queued - q0),
               (unsigned long)(pr->eagain - e0));
        fflush(stdout);
        break;
    }
    case ACT_RULES:
        /* node silent: reboot is the guard's call (silent, no other alarm, once per 60 s); propose at most every 4 samples */
        /* Only while the reader is alive (review 2026-12-09 finding 1): input_alive=0 means tl_rx did not beat lately, so the
         * silence may be a hung reader, not the node. A line without the field (an older gateway) counts as alive. */
        r->silent_run = tl_line_node_silent(l, line_field(line, " input_alive=", 1)) ? r->silent_run + 1u : 0u;
        if (r->silent_run >= 2u && n - r->last_reboot >= 4) {
            r->last_reboot = n;
            (void)propose(pr, TL_OP_REBOOT, TL_REBOOT_MAGIC, 0);
        }
        /* degrading (model or rule) while not safe: safe mode; recovered for a while: leave it */
        {
            tl_hsum_t sum;

            tl_health_sum(h, TL_HEALTH_WINDOW, &sum);
            /* a degrading LINK (bad frames in the window), not the memory of a silence or a restart: empty samples are a
             * reboot matter (handled above), and right after a reboot the window still holds the silence, so the model
             * warns about what was already repaired (gate run step2-gate2: safe_mode 1 proposed after the reboot) */
            if ((warn || (h->level == TL_LEVEL_DEGRADED && sum.bad > 0u)) && node_mode != 1 && sum.empty == 0u &&
                sum.restarts == 0u && !tl_track_failure_now(h) && n - r->last_safe >= 25) {
                r->last_safe = n;
                (void)propose(pr, TL_OP_SAFE_MODE, 1, 0);
            }
        }
        /* counted in samples like last_safe (review 2026-12-08: in safe mode a read happens only every `stride` samples, so
         * counting reads made "40 samples" about 160) */
        if (h->level == TL_LEVEL_OK && !warn) {
            if (r->ok_since < 0) {
                r->ok_since = n;
            }
        } else {
            r->ok_since = -1;
        }
        if (r->ok_since >= 0 && n - r->ok_since >= 40 && node_mode == 1 && n - r->last_safe >= 25) {
            r->last_safe = n;
            (void)propose(pr, TL_OP_SAFE_MODE, 0, 0);
        }
        break;
    default:
        break;
    }
}

/* One model step after a sample: ask the model when it may be asked (lib/tl_model.h tl_model_eligible), grade it against
 * the failure definition shared with training (lib/tl_track.h), and log every warning next to the ground-truth counters. */
static int model_step(const tl_health_t *h, tl_track_t *t, const tl_line_t *l, int *p_permille)
{
    int warn = 0;
    unsigned ev;

    *p_permille = -1;
    if (tl_model_eligible(h)) {
        float x[TL_MODEL_NFEAT];
        float p;

        tl_model_features(h, x);
        p = tl_model_prob(x);
        *p_permille = (int)(p * 1000.0f + 0.5f);
        warn = p >= tl_model_threshold();
    }
    ev = tl_track_update(t, warn, tl_track_failure_now(h), l->frames_ok);
    if (ev & TL_TRACK_ONSET) {
        printf("TL_MODEL onset warned=%u lead_frames=%lu sample=%lu frames_ok=%lu err_total=%lu seq_lost=%lu alarms=%lu "
               "input_stall=%d health=%s\n",
               (unsigned)t->last_warned, t->last_warned ? (unsigned long)t->last_lead_frames : 0ul,
               (unsigned long)h->samples, (unsigned long)l->frames_ok, (unsigned long)l->err_total,
               (unsigned long)l->seq_lost, (unsigned long)l->alarms, l->input_stall, tl_level_name(h->level));
    }
    if (ev & TL_TRACK_FALSE) {
        printf("TL_MODEL false_warning sample=%lu frames_ok=%lu alarms=%lu health=%s\n", (unsigned long)h->samples,
               (unsigned long)l->frames_ok, (unsigned long)l->alarms, tl_level_name(h->level));
    }
    if (ev & TL_TRACK_WARN) {
        printf("TL_MODEL warn p_permille=%d sample=%lu frames_ok=%lu err_total=%lu seq_lost=%lu alarms=%lu input_stall=%d "
               "health=%s score=%d\n",
               *p_permille, (unsigned long)h->samples, (unsigned long)l->frames_ok, (unsigned long)l->err_total,
               (unsigned long)l->seq_lost, (unsigned long)l->alarms, l->input_stall, tl_level_name(h->level), h->score);
    }
    if (ev != TL_TRACK_NONE) {
        fflush(stdout);
    }
    return warn;
}

int main(int argc, char **argv)
{
    const char *path = DEFAULT_PATH;
    const char *out_path = NULL;
    long period_ms = 500;
    long max_samples = 0;
    long uid = 1000;
    long gid = 1000;
    long prio_normal = 12;
    long prio_low = 1;
    long prio_crit = 70;
    long cap_mib = 64;
    long gw_pid = 0;
    long burn_s = 20;
    int burn = 0;
    act_mode_t act_mode = ACT_NONE;
    const char *down_path = NULL;
    const char *cmd_path = NULL; /* -q; default path + TL_CMD_SUFFIX */
    char cmd_buf[256];
    const char *tty_path = NULL; /* -T */
    int tl_wr_rc = -1, tty_rc = -1;
    int down_rc = -1;
    proposer_t pr;
    int prop_open_rc = EOK, prop_ro_rc = EOK;
    rules_t rules;
    int warn_now = 0;
    unsigned stride = 1; /* read the line every stride-th period (slow node) */
    unsigned phase = 0;
    char cur_line[4096]; /* as large as line[]: the copy keeps its terminator (review 2026-12-08) */
    int opt;
    struct sched_param sp;
    int rc;
    int root_reallow;
    int root_crit;
    int root_200;
    int raise_crit;
    int raise_200;
    int fifo_in;    /* SCHED_FIFO at -N: inside the subrange */
    int fifo_above; /* SCHED_FIFO at -N + 1: just above it */
    int fifo63;
    int pulse63 = -1; /* -1: not tried (the /dev/tl name could not be opened) */
    int openfd_wr = -1; /* -1: not tried (same) */
    int sig_rc = -1;
    int out_fd = -1;
    tl_health_t health;
    tl_track_t track;
    tl_line_t last;
    int have_line = 0;
    uint32_t track_baselines = 0;
    int p_permille = -1;
    uint32_t read_errors = 0;
    unsigned misses = 0;
    uint64_t next;
    uint64_t burn_end = 0;

    while ((opt = getopt(argc, argv, "p:o:s:n:u:g:N:L:c:G:X:B:Ad:q:T:M:")) != -1) {
        switch (opt) {
        case 'p':
            path = optarg;
            break;
        case 'o':
            out_path = optarg;
            break;
        case 's':
            if (parse_num(optarg, 10, 60000, &period_ms) != 0) {
                return 2;
            }
            break;
        case 'n':
            if (parse_num(optarg, 0, 100000000, &max_samples) != 0) {
                return 2;
            }
            break;
        case 'u':
            if (parse_num(optarg, 0, 65535, &uid) != 0) {
                return 2;
            }
            break;
        case 'g':
            if (parse_num(optarg, 0, 65535, &gid) != 0) {
                return 2;
            }
            break;
        case 'M':
            if (parse_num(optarg, 16, 1024, &cap_mib) != 0) {
                return 2;
            }
            break;
        case 'N':
            /* 10..20: -N + 1 must be privileged under procnto -P 11 (the fifo<N+1> check), and -N below the drivers (21) */
            if (parse_num(optarg, 10, 20, &prio_normal) != 0) {
                return 2;
            }
            break;
        case 'L':
            if (parse_num(optarg, 1, 62, &prio_low) != 0) {
                return 2;
            }
            break;
        case 'c':
            if (parse_num(optarg, 64, 254, &prio_crit) != 0) {
                return 2;
            }
            break;
        case 'G':
            if (parse_num(optarg, 1, 0x7FFFFFFF, &gw_pid) != 0) {
                return 2;
            }
            break;
        case 'X':
            if (strcmp(optarg, "burn") == 0) {
                burn = 1;
            } else if (strcmp(optarg, "script") == 0) {
                act_mode = ACT_SCRIPT;
            } else if (strcmp(optarg, "bad") == 0) {
                act_mode = ACT_BAD;
            } else if (strcmp(optarg, "flood") == 0) {
                act_mode = ACT_FLOOD;
            } else if (strcmp(optarg, "safe_on") == 0) {
                act_mode = ACT_SAFE_ON;
            } else if (strcmp(optarg, "safe_off") == 0) {
                act_mode = ACT_SAFE_OFF;
            } else if (strcmp(optarg, "reboot") == 0) {
                act_mode = ACT_REBOOT;
            } else {
                fprintf(stderr, "tl_policy: unknown -X mode %s\n", optarg);
                return 2;
            }
            break;
        case 'A':
            if (act_mode == ACT_NONE) {
                act_mode = ACT_RULES;
            }
            break;
        case 'd':
            down_path = optarg;
            break;
        case 'q':
            cmd_path = optarg;
            break;
        case 'T':
            tty_path = optarg;
            break;
        case 'B':
            if (parse_num(optarg, 1, 3600, &burn_s) != 0) {
                return 2;
            }
            break;
        default:
            fprintf(stderr, "usage: %s [-p path] [-o file] [-s ms] [-n samples] [-u uid] [-g gid] [-N prio] [-L prio] "
                            "[-c prio] [-G pid] [-X burn|script|bad|flood|safe_on|safe_off|reboot] [-B s] [-A] [-d downlink] [-q cmd name] [-T serial dev] [-M MiB]\n",
                    argv[0]);
            return 2;
        }
    }
    if (prio_low >= prio_normal) {
        fprintf(stderr, "tl_policy: -L must be below -N\n");
        return 2;
    }

    /* 0. Memory cap before anything is read: RLIMIT_AS and RLIMIT_DATA as hard limits (src/tl_memcap.h). */
    rc = tl_memcap_apply((uint64_t)cap_mib * TL_MIB, (uint64_t)cap_mib * TL_MIB / 2);
    if (rc != EOK) {
        fprintf(stderr, "tl_policy: memory cap (setrlimit): %s\n", strerror(rc));
        return 1;
    }

    /* 1. Sporadic scheduling on the only thread. sched_param.md: normal priority above low priority, budget below the
     * replenishment period, max_repl below SS_REPL_MAX. Budget 20 ms per 100 ms period (a configuration, not a measurement). */
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = (int)prio_normal;
    sp.sched_ss_low_priority = (int)prio_low;
    sp.sched_ss_max_repl = 4;
    sp.sched_ss_repl_period.tv_sec = 0;
    sp.sched_ss_repl_period.tv_nsec = 100000000L;
    sp.sched_ss_init_budget.tv_sec = 0;
    sp.sched_ss_init_budget.tv_nsec = 20000000L;
    rc = pthread_setschedparam(pthread_self(), SCHED_SPORADIC, &sp);
    if (rc != EOK) {
        fprintf(stderr, "tl_policy: SCHED_SPORADIC: %s\n", strerror(rc));
        return 1;
    }

    /* 2. While still root (root holds every ability by default): keep the priority ability only for [-L, -N] and lock it.
     * Subrange bounds are two uint64_t after the descriptor (process_Ability_ranges.md). */
    rc = procmgr_ability(0,
                         PROCMGR_ADN_ROOT | PROCMGR_ADN_NONROOT | PROCMGR_AOP_ALLOW | PROCMGR_AOP_SUBRANGE | PROCMGR_AOP_LOCK |
                             PROCMGR_AID_PRIORITY,
                         (uint64_t)prio_low, (uint64_t)prio_normal, PROCMGR_AID_EOL);
    if (rc != EOK) {
        fprintf(stderr, "tl_policy: procmgr_ability priority subrange+lock: %s\n", strerror(rc));
        return 1;
    }
    /* Root self-test: only the subrange and the lock above can make these fail (root holds every ability by default). */
    root_reallow = procmgr_ability(0, PROCMGR_ADN_ROOT | PROCMGR_ADN_NONROOT | PROCMGR_AOP_ALLOW | PROCMGR_AID_PRIORITY,
                                   PROCMGR_AID_EOL);
    root_crit = pthread_setschedprio(pthread_self(), (int)prio_crit);
    root_200 = pthread_setschedprio(pthread_self(), 200);

    /* 3. Leave root: no supplementary groups, then group, then user (after setuid the others would not be allowed). */
    if (uid != 0) {
        gid_t g = (gid_t)gid;

        if (setgroups(1, &g) != 0 || setgid(g) != 0 || setuid((uid_t)uid) != 0) {
            fprintf(stderr, "tl_policy: setgroups/setgid/setuid: %s\n", strerror(errno));
            return 1;
        }
    }

    /* Status file: opened only now, as the final user, without following a symbolic link (O_NOFOLLOW,
     * com.qnx.doc.neutrino.lib_ref/topic/o/open.md), and only if it is a regular file, so a link planted in a shared
     * directory cannot make this process overwrite another file. */
    if (out_path != NULL) {
        struct stat st;

        out_fd = open(out_path, O_WRONLY | O_CREAT | O_NOFOLLOW, 0644);
        if (out_fd < 0 || fstat(out_fd, &st) != 0 || !S_ISREG(st.st_mode)) {
            fprintf(stderr, "tl_policy: status file %s: not a regular file I may write\n", out_path);
            return 1;
        }
    }

    /* Proposals: the command name <path>_cmd opened for writing as the final user (mode 0220, the policy's group); without -A not at all. */
    memset(&pr, 0, sizeof pr);
    pr.fd = -1;
    memset(&rules, 0, sizeof rules);
    rules.last_reboot = -1000;
    rules.last_safe = -1000;
    rules.ok_since = -1;
    if (cmd_path == NULL) {
        if (snprintf(cmd_buf, sizeof cmd_buf, "%s" TL_CMD_SUFFIX, path) >= (int)sizeof cmd_buf) {
            fprintf(stderr, "tl_policy: -p path too long\n");
            return 2;
        }
        cmd_path = cmd_buf;
    }
    pr.path = cmd_path;
    if (act_mode != ACT_NONE) {
        /* A refused open is reported in the self-test (propose=<errno name>) and the process goes on without proposing:
         * the VM case runs tl_policy in a group that is not tl_gw -g and expects EACCES. */
        pr.fd = open(cmd_path, O_WRONLY);
        prop_open_rc = (pr.fd >= 0) ? EOK : errno;
        /* The status name, opened read-only, may not propose: the handler accepts only a write open of the command name
         * (expected EBADF). */
        {
            int ro = open(path, O_RDONLY);

            if (ro >= 0) {
                tl_proposal_t p;

                memset(&p, 0, sizeof p);
                p.op = TL_OP_PING;
                prop_ro_rc = devctl(ro, TL_DCMD_PROPOSE, &p, sizeof p, NULL);
                close(ro);
            } else {
                prop_ro_rc = errno;
            }
        }
    }
    /* Least privilege, as the final user: the status name is read-only (0444) and the board's serial
     * port is root-only (0600). open: com.qnx.doc.neutrino.lib_ref/topic/o/open.md (EACCES: permission denied). */
    {
        int fd = open(path, O_WRONLY);

        tl_wr_rc = (fd >= 0) ? EOK : errno;
        if (fd >= 0) {
            close(fd);
        }
        if (tty_path != NULL) {
            fd = open(tty_path, O_RDWR | O_NOCTTY | O_NONBLOCK);
            tty_rc = (fd >= 0) ? EOK : errno;
            if (fd >= 0) {
                close(fd);
            }
        }
    }
    /* The downlink must stay out of reach: the guard in tl_gw is its only writer. */
    if (down_path != NULL) {
        int fd = open(down_path, O_WRONLY | O_NONBLOCK);

        down_rc = (fd >= 0) ? EOK : errno;
        if (fd >= 0) {
            close(fd);
        }
    }

    /* 4. Deny and lock every other ability, both domains. */
    rc = procmgr_ability(0, PROCMGR_ADN_ROOT | PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AID_EOL);
    if (rc != EOK) {
        fprintf(stderr, "tl_policy: procmgr_ability deny+lock all: %s\n", strerror(rc));
        return 1;
    }

    /* 4b. Memory cap self-test, abilities now locked: an allocation over each limit fails with ENOMEM, no raise. */
    if (tl_memcap_selftest("tl_policy", (uint64_t)cap_mib * TL_MIB, (uint64_t)cap_mib * TL_MIB / 2) != 0) {
        fprintf(stderr, "tl_policy: memory cap self-test failed\n");
        return 3;
    }

    /* 5. Self-test as the final user; then read back what is in force. */
    raise_crit = pthread_setschedprio(pthread_self(), (int)prio_crit);
    raise_200 = pthread_setschedprio(pthread_self(), 200);
    {
        struct sched_param fp;

        memset(&fp, 0, sizeof fp);
        fp.sched_priority = (int)prio_normal;
        fifo_in = pthread_setschedparam(pthread_self(), SCHED_FIFO, &fp);
        fp.sched_priority = (int)prio_normal + 1;
        fifo_above = pthread_setschedparam(pthread_self(), SCHED_FIFO, &fp);
        fp.sched_priority = 63;
        fifo63 = pthread_setschedparam(pthread_self(), SCHED_FIFO, &fp);
        /* back to the sporadic parameters (allowed: -L and -N are the subrange) */
        rc = pthread_setschedparam(pthread_self(), SCHED_SPORADIC, &sp);
        if (rc != EOK) {
            fprintf(stderr, "tl_policy: back to SCHED_SPORADIC: %s\n", strerror(rc));
            return 3;
        }
    }
    if (gw_pid > 0) {
        sig_rc = (kill((pid_t)gw_pid, 0) == 0) ? 0 : errno;
    }
    /* A high-priority pulse to tl_gw's channel through a read-only open of the status name. MsgSendPulse:
     * com.qnx.doc.neutrino.lib_ref/topic/m/msgsendpulse.md (a different user's channel needs PROCMGR_AID_CONNECTION;
     * returns -1 and sets errno). Code _PULSE_CODE_MINAVAIL: tl_gw has no handler for it, so if it were sent it would be
     * dropped by the dispatch layer. */
    {
        int pfd = open(path, O_RDONLY);

        if (pfd >= 0) {
            pulse63 = (MsgSendPulse(pfd, 63, _PULSE_CODE_MINAVAIL, 0) == -1) ? errno : EOK;
            /* Write access asked for through openfd() on this READ-only open: it must be refused, or the checks made
             * at open (file mode, security policy) could be walked around. openfd:
             * com.qnx.doc.neutrino.lib_ref/topic/o/openfd.md (returns -1 and sets errno; EACCES for a mode wider
             * than the source fd's). */
            {
                int wfd = openfd(pfd, O_WRONLY);

                openfd_wr = (wfd >= 0) ? EOK : errno;
                if (wfd >= 0) {
                    close(wfd);
                }
            }
            close(pfd);
        }
    }
    {
        struct sched_param now;
        int pol_now = -1;
        int prio_after = -1;

        if (pthread_getschedparam(pthread_self(), &pol_now, &now) == EOK) {
            prio_after = now.sched_priority;
        }
        printf("TL_POLICY_SELFTEST policy_set=sporadic prio=%ld low=%ld root_reallow_rc=%d root_raise_crit=%s "
               "root_raise_200=%s uid=%ld raise_crit=%s raise_200=%s fifo%ld=%s fifo%ld=%s fifo63=%s pulse63=%s "
               "prio_after=%d policy_after=%s signal_gw=%s crit=%ld open_downlink=%s propose=%s propose_ro=%s open_tl_wr=%s "
               "open_serial=%s openfd_wr=%s\n",
               prio_normal, prio_low, root_reallow, errname(root_crit), errname(root_200), (long)getuid(),
               errname(raise_crit), errname(raise_200), prio_normal, errname(fifo_in), prio_normal + 1,
               errname(fifo_above), errname(fifo63), (pulse63 == -1) ? "skipped" : errname(pulse63), prio_after,
               policy_name(pol_now),
               (gw_pid > 0) ? errname(sig_rc) : "skipped", prio_crit, (down_path != NULL) ? errname(down_rc) : "skipped",
               (act_mode == ACT_NONE) ? "off" : (pr.fd >= 0) ? "open" : errname(prop_open_rc),
               (act_mode == ACT_NONE) ? "skipped" : errname(prop_ro_rc), errname(tl_wr_rc),
               (tty_path != NULL) ? errname(tty_rc) : "skipped", (openfd_wr == -1) ? "skipped" : errname(openfd_wr));
        fflush(stdout);
        /* Any raise that succeeded means the isolation is broken, even though the thread is back at -N now. */
        if (pol_now != SCHED_SPORADIC || prio_after != (int)prio_normal || root_crit == EOK || root_200 == EOK ||
            raise_crit == EOK || raise_200 == EOK || fifo_above == EOK || fifo63 == EOK || pulse63 == EOK ||
            /* the denied opens are a least-privilege check of the final user; -u 0 (debug) keeps root, which may open */
            (uid != 0 && tl_wr_rc == EOK) || (uid != 0 && tty_path != NULL && tty_rc == EOK) ||
            (down_path != NULL && down_rc == EOK) || openfd_wr == EOK ||
            (act_mode != ACT_NONE && prop_ro_rc == EOK)) {
            fprintf(stderr, "tl_policy: self-test failed: a priority raise above -N (fifo, FIFO 63), the pulse at 63, the "
                            "downlink, status-name write or serial open, write access through openfd on a read-only "
                            "open, or a read-only proposal succeeded, or the policy is not as set\n");
            return 3;
        }
    }

    tl_health_init(&health);
    tl_track_init(&track);
    memset(&last, 0, sizeof last);
    next = now_ms();
    if (burn) {
        burn_end = next + (uint64_t)burn_s * 1000u;
        printf("TL_POLICY burn start (%ld s)\n", burn_s);
        fflush(stdout);
    }
    for (long n = 0; max_samples == 0 || n < max_samples; n++) {
        char line[sizeof cur_line]; /* the tl_gw line is under TL_SNAPSHOT_SIZE (2048); twice that leaves room */
        tl_line_t l;

        if (stride > 1) {
            phase++;
        }
        if (stride == 1 || phase % stride == 0) {
            if (read_line(path, line, sizeof line) == 0 && tl_line_parse(line, &l) == 0) {
                misses = 0;
                memcpy(cur_line, line, sizeof cur_line);
                last = l;
                have_line = 1;
                if (tl_health_update(&health, &l)) {
                    printf("TL_POLICY health=%s score=%d sample=%lu frames=%lu\n", tl_level_name(health.level), health.score,
                           (unsigned long)health.samples, (unsigned long)l.frames_ok);
                    fflush(stdout);
                }
            } else {
                read_errors++;
                misses++;
                /* the gateway cannot be read: after TL_HEALTH_NO_DATA_MISSES in a row the level is CRITICAL (no stale OK) */
                if (tl_health_no_data(&health, misses)) {
                    printf("TL_POLICY health=%s score=%d sample=%lu no_data=%u\n", tl_level_name(health.level), health.score,
                           (unsigned long)health.samples, misses);
                    fflush(stdout);
                }
            }
            if (health.baselines != track_baselines) {
                /* The gateway restarted (new pid): its frames_ok starts again. Keep the totals, drop the per-process history;
                 * this line only set the new baseline (nothing added to the window), so it is not graded. */
                track_baselines = health.baselines;
                tl_track_rebase(&track, tl_track_failure_now(&health));
            } else if (have_line && misses == 0) {
                /* Only a fresh line is a sample for the model: a failed read leaves the window unchanged, and training never
                 * saw the gateway itself missing (that is the health score's no_data, not a node silence). */
                if (stride == 1) {
                    warn_now = model_step(&health, &track, &last, &p_permille);
                } else {
                    warn_now = 0;
                    p_permille = -1; /* paused: the node's period is longer than half a sample (safe mode) */
                }
                if (pr.fd >= 0) {
                    act(&pr, act_mode, &rules, n, &last, cur_line, &health, warn_now);
                }
                /* Slow node (safe mode: 1000 ms): a 500 ms sample would often hold no frame and read as a silence. Sample every
                 * `stride` periods so a sample spans about two node periods, and pause the model (trained at the nominal rate). */
                {
                    long np = line_field(cur_line, " node_period_ms=", -1);
                    unsigned want = 1;

                    if (np > 0 && np * 2 > period_ms) {
                        want = (unsigned)((2 * np + period_ms - 1) / period_ms);
                    }
                    if (want != stride) {
                        stride = want;
                        phase = 0;
                        tl_track_rebase(&track, tl_track_failure_now(&health));
                        printf("TL_POLICY sample_stride=%u node_period_ms=%ld model=%s\n", stride, np,
                               stride == 1 ? "on" : "paused");
                        fflush(stdout);
                    }
                }
            }
        }
        if (out_fd >= 0) {
            char st[512];
            int len = snprintf(st, sizeof st,
                               "policy_pid=%ld samples=%lu health=%s score=%d level_changes=%lu read_errors=%lu burn=%d "
                               "model_p=%d model_warnings=%lu model_onsets=%lu model_onsets_warned=%lu model_false=%lu "
                               "prop_sent=%lu prop_queued=%lu prop_eagain=%lu prop_err=%lu prop_reopens=%lu\n",
                               (long)getpid(), (unsigned long)health.samples, tl_level_name(health.level), health.score,
                               (unsigned long)health.level_changes, (unsigned long)read_errors,
                               (burn && now_ms() < burn_end) ? 1 : 0, p_permille, (unsigned long)track.warnings,
                               (unsigned long)track.onsets, (unsigned long)track.onsets_warned,
                               (unsigned long)track.false_warnings, (unsigned long)pr.sent, (unsigned long)pr.queued,
                               (unsigned long)pr.eagain, (unsigned long)pr.other, (unsigned long)pr.reopens);

            if (len > 0 && (size_t)len < sizeof st) {
                /* write first, then cut to the new length: a reader never sees an empty file */
                (void)pwrite(out_fd, st, (size_t)len, 0);
                (void)ftruncate(out_fd, (off_t)len);
            }
        }

        next += (uint64_t)period_ms;
        if (next < now_ms()) {
            /* Delayed past the next sample (starved at -L, or preempted): skip the missed periods instead of taking
             * several samples back to back, which would see no new frames and score them as silences. */
            next = now_ms() + (uint64_t)period_ms;
        }
        if (burn && now_ms() < burn_end) {
            /* Spin: 100 % CPU at the sporadic priority until the next sample (the budget drops it to -L meanwhile). */
            volatile uint64_t spins = 0;

            while (now_ms() < next) {
                spins++;
            }
            if (now_ms() >= burn_end) {
                printf("TL_POLICY burn end\n");
                fflush(stdout);
            }
        } else {
            struct timespec ts;

            ts.tv_sec = (time_t)(next / 1000u);
            ts.tv_nsec = (long)((next % 1000u) * 1000000u);
            /* clock_nanosleep: com.qnx.doc.neutrino.lib_ref/topic/c/clock_nanosleep.md (returns the error number) */
            while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {
            }
        }
    }
    return 0;
}
