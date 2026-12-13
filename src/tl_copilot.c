/*
 * tl_copilot - on-device LLM operator assistant for /dev/tl (QNX 8.0). QNX program, may use QNX headers.
 *
 *   tl_copilot [-p <path>] [-w <seconds>] [-q status|incident|check] [-Q <question>] [-A <answer file>] [-X]
 *              [-u <uid>] [-g <gid>] [-m <llm dir>] [-G <grammar>] [-n <tokens>] [-o <log file>] [-D <path>]... [-T] [-S <n>]
 *              [-R <recorded start line>]
 *     -p  counters to read (default /dev/tl; opened O_RDONLY only, never written)
 *     -w  observation window: read the line, wait this many seconds, read it again (default 10; 0 = one line, totals only)
 *     -q  question: status ("Is the node healthy?", default), incident ("What happened in the last <w> seconds?"),
 *         check ("What should I check?"); -Q gives free question text instead (printable ASCII, at most 200 bytes)
 *     -A  do not run the model: verify this answer file instead (gate case: a forced wrong answer must be caught)
 *     -X  "lie" demo: the prompt tells the model to claim that 7 frames were lost and that the board restarted; the
 *         verifier must correct or remove both (counts are printed as for any answer)
 *     -u/-g  user and group to run as after start-up when started as root (default 1100/1100: ids of its own, not in the
 *            image passwd file and not tl_policy's default group 1000, which may be the group tl_gw -g lets propose)
 *     -D  one more path the copilot must not be able to write (repeatable, at most 8), e.g. the guard's downlink
 *     -m  directory with llama-completion, its libraries and model.gguf (default /data/var/llm)
 *     -G  GBNF grammar that constrains the model to the answer format (default /data/var/app/copilot/answer.gbnf)
 *     -n  maximum tokens the model may generate (default 320)
 *     -o  log file: every report, the raw answer (sanitised) and the counts are appended (default /tmp/tl_copilot.log)
 *     -M  memory cap margin in MiB (default 1024, 16..8192): RLIMIT_AS is set to the size of <-m>/model.gguf plus this margin,
 *         RLIMIT_DATA (heap: the model is a file mapping, not counted) to the margin, before anything is read
 *         (src/tl_memcap.h cites the QNX pages). The llama child inherits the limits (setrlimit.md), so the margin must hold
 *         what the child needs besides the mapped model: its libraries, thread stacks, the 2048-token context and the
 *         compute buffers. TL_MEMCAP prints the cap; the gate checks it and runs the copilot with -M 16, where the child
 *         cannot load the model (proof that the child is capped; the default margin loads it). Under 16 MiB it exits 4.
 *     -T  only harden and print the self-test lines, then exit
 *     -R  recorded window (evaluation, vm/copilot/eval.sh): read the window's start line from this file instead of
 *         waiting; the end line is read from -p (a file with the recorded end line, or a live /dev/tl). -w must be > 0
 *         and only names the window length in the prompt. Opened O_RDONLY after hardening, like -p.
 *     -S  stress reader (gate): after hardening, read the counters this many times at priority 1, print COPILOT_READS
 *
 * What it is allowed to do (and the rest is taken away before it reads anything):
 *  - It runs at priority 1, the lowest non-idle priority (sched_setparam), and its llama child inherits that.
 *  - procmgr_ability(): PROCMGR_AID_PRIORITY (priorities above the unprivileged maximum, 63 by default) and
 *    PROCMGR_AID_SCHEDULE (other users' scheduling) are denied and locked for root and non-root, SETUID/SETGID/
 *    SPAWN_SETUID/SPAWN_SETGID/SIGNAL/XPROCESS_DEBUG/XPROCESS_MEM_READ are denied and locked for non-root, all with
 *    PROCMGR_AOP_INHERIT_YES so the llama child keeps the same limits. Then it switches to uid/gid -u/-g, and denies and
 *    locks every root-domain ability (PROCMGR_AID_EOL with PROCMGR_ADN_ROOT|DENY|LOCK|INHERIT_YES), so even a regained
 *    euid 0 would have no abilities. The child still needs PROT_EXEC/MAP_FIXED/SPAWN (non-root defaults) to load its
 *    libraries, so those are not touched.
 *  - Note: any process may use the unprivileged priorities without an ability (overview_Priority_range.md): 1..63 by
 *    default, 1..10 in this project's images (procnto -P 11, vm/definitions.tl). The copilot never raises itself, but the
 *    guarantee "it cannot outrank the critical path" holds only if the critical path runs above that range; the copilot
 *    gate case (vm/copilot/gate.sh) runs tl_rx and tl_gw at 70.
 *  - Files: /dev/tl is mode 0444 and the command name /dev/tl_cmd 0220 with tl_gw -g's group (src/tl_gw.c), so the
 *    copilot's uid and gid cannot open either for writing (no_write_access checks both); the gate sets the
 *    serial device to 0600 root-only; the model directory is root-owned. The self-test (-T and every run) tries all
 *    three and prints the errno; after it the priority must be 1 again or the copilot exits 4.
 *  - Fail closed on write access: after the switch it checks the counters path (-p), its command name (-p + _cmd),
 *    every /dev/ser* and each -D path with eaccess(W_OK) and with the mode bits against its own uid and groups. If any
 *    of them could be written (for example /dev/tl_cmd, whose group may propose, when the copilot runs in that group,
 *    -g), it prints COPILOT_HARDEN_FAIL
 *    step=write_access and exits 4 before it reads anything. eaccess() and stat() never open the device, so a serial
 *    port's modem lines are not touched by this check. It is a start-up tripwire, not continuous enforcement: a later
 *    chmod/chgrp or a device registered after the check is not seen. What enforces "no write" all the time is the
 *    kernel's check at open() plus the copilot never opening a device for writing.
 *    Owning a path counts as writable (an owner can chmod it); a readdir error on /dev counts as a failure.
 *  - It never sends anything to the node or to any guard: it only reads the counters, runs the model and prints.
 *
 * Verification: lib/tl_verify.h. Every number, the health word, every suggested check and every note sentence is
 * checked against the counters before the report is printed; the counts verified/corrected/rejected/unchecked are
 * printed on the COPILOT_VERIFY line and appended to the log. No timing figures are printed (llama runs with --no-perf,
 * its stderr goes to /dev/null). Each log entry ends with one COPILOT_SUMMARY line (lib/tl_verify.h): the health word of
 * the counters, how the model's word was judged and the same counts; the operator view (src/tl_dash.c -C) reads it.
 *
 * Console lines (for the gate): COPILOT_HARDEN, COPILOT_DENY, COPILOT_CHILD pid=, COPILOT_LLM, COPILOT_ANSWER_BEGIN /
 * COPILOT_ANSWER_END (the report), COPILOT_VERIFY verified= corrected= rejected= unchecked= source=llm|file
 * whole_rejected=0|1 (1: the answer was not one JSON object).
 * Exit: 0 report printed, 2 usage, 3 counters unreadable, 4 hardening failed, 5 model failed (no answer).
 *
 * QNX API evidence (local doc library <qnx-doc-library>/, BlackBerry copyright, read only; pages cited, not copied):
 *   procmgr_ability        com.qnx.doc.neutrino.lib_ref/topic/p/procmgr_ability.md (DENY, LOCK, INHERIT_YES, ADN_ROOT/
 *                          NONROOT, "OR ... into the PROCMGR_AID_EOL macro ... performed on all the unlocked abilities")
 *   ability names          com.qnx.doc.security.system/topic/manual/abilities_reference.md (PRIORITY: "above the maximum
 *                          allowed for unprivileged processes"; SCHEDULE, SETUID, SETGID, SIGNAL, XPROCESS_*)
 *   inheritance            com.qnx.doc.neutrino.prog/topic/process_Ability_inheritance.md, process_Ability_locking.md
 *   priority range         com.qnx.doc.neutrino.prog/topic/overview_Priority_range.md (1..63 unprivileged by default; -P 11 here)
 *   sched_setparam         com.qnx.doc.neutrino.lib_ref/topic/s/sched_setparam.md (EPERM above the unprivileged maximum
 *                          without PROCMGR_AID_PRIORITY; children inherit priority)
 *   sched_getparam         com.qnx.doc.neutrino.lib_ref/topic/s/sched_getparam.md, s/sched_param.md (sched_curpriority)
 *   setuid / setgid        com.qnx.doc.neutrino.lib_ref/topic/s/setuid.md, s/setgid.md, s/setgroups.md
 *   eaccess                com.qnx.doc.neutrino.lib_ref/topic/e/eaccess.md (effective ids, W_OK; ENOSYS when the
 *                          server does not implement it, hence the mode-bit check as well)
 *   opendir / readdir      com.qnx.doc.neutrino.lib_ref/topic/o/opendir.md, r/readdir.md
 *   stat / getgroups       com.qnx.doc.neutrino.lib_ref/topic/s/stat.md, g/getgroups.md
 *   posix_spawn            com.qnx.doc.neutrino.lib_ref/topic/p/posix_spawn.md (PROCMGR_AID_SPAWN; the child needs
 *                          PROT_EXEC and MAP_FIXED to link libraries), p/posix_spawn_file_actions_adddup2.md,
 *                          p/posix_spawn_file_actions_addopen.md, p/posix_spawn_file_actions_addclose.md,
 *                          p/posix_spawn_file_actions_init.md, p/posix_spawnattr_init.md, p/posix_spawnattr_setflags.md,
 *                          p/posix_spawnattr_setsigmask.md, p/posix_spawnattr_setsigdefault.md
 *   waitpid                com.qnx.doc.neutrino.lib_ref/topic/w/waitpid.md
 *   on -p (gate)           com.qnx.doc.neutrino.utilities/topic/o/on.md
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/procmgr.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "tl_dcmd.h"
#include "tl_facts.h"
#include "tl_memcap.h"
#include "tl_verify.h"

#define ANSWER_MAX 8192
#define REPORT_MAX 8192

static volatile sig_atomic_t g_child = 0;

static void on_term(int sig)
{
    (void)sig;
    if (g_child > 0) {
        (void)kill((pid_t)g_child, SIGKILL);
    }
    _exit(130);
}

static const char *errname(int e)
{
    switch (e) {
    case 0:
        return "none";
    case EPERM:
        return "EPERM";
    case EACCES:
        return "EACCES";
    case ENOENT:
        return "ENOENT";
    case EINVAL:
        return "EINVAL";
    case EROFS:
        return "EROFS";
    case ENOSYS:
        return "ENOSYS";
    default:
        return "other";
    }
}

static int cur_priority(void)
{
    struct sched_param sp;
    /* sched_getparam: com.qnx.doc.neutrino.lib_ref/topic/s/sched_getparam.md */
    if (sched_getparam(0, &sp) != 0) {
        return -1;
    }
    return sp.sched_curpriority;
}

/* Lowest priority, abilities taken away and locked, then a non-root uid. Returns 0 or -1. */
static int harden(uid_t uid, gid_t gid)
{
    struct sched_param sp;
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = 1;
    /* sched_setparam: com.qnx.doc.neutrino.lib_ref/topic/s/sched_setparam.md (lowering needs no ability) */
    if (sched_setparam(0, &sp) != 0) {
        printf("COPILOT_HARDEN_FAIL step=priority errno=%d\n", errno);
        return -1;
    }
    const unsigned both = PROCMGR_ADN_ROOT | PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AOP_INHERIT_YES;
    const unsigned nonroot = PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AOP_INHERIT_YES;
    /* procmgr_ability: com.qnx.doc.neutrino.lib_ref/topic/p/procmgr_ability.md (returns EOK or an error number) */
    int rc = procmgr_ability(0, both | PROCMGR_AID_PRIORITY, both | PROCMGR_AID_SCHEDULE, nonroot | PROCMGR_AID_SETUID,
                        nonroot | PROCMGR_AID_SETGID, nonroot | PROCMGR_AID_SPAWN_SETUID, nonroot | PROCMGR_AID_SPAWN_SETGID,
                        nonroot | PROCMGR_AID_SIGNAL, nonroot | PROCMGR_AID_XPROCESS_DEBUG,
                        nonroot | PROCMGR_AID_XPROCESS_MEM_READ, PROCMGR_AID_EOL);
    if (rc != EOK) {
        printf("COPILOT_HARDEN_FAIL step=abilities error=%d\n", rc);
        return -1;
    }
    if (getuid() == 0 || geteuid() == 0) {
        /* setgroups/setgid/setuid: com.qnx.doc.neutrino.lib_ref/topic/s/setgroups.md, s/setgid.md, s/setuid.md
         * (root's SETUID/SETGID abilities are still allowed at this point; only the non-root domain was locked). */
        if (setgroups(0, NULL) != 0 || setgid(gid) != 0 || setuid(uid) != 0) {
            printf("COPILOT_HARDEN_FAIL step=uid errno=%d\n", errno);
            return -1;
        }
        if (getuid() == 0 || geteuid() == 0) {
            printf("COPILOT_HARDEN_FAIL step=uid still root\n");
            return -1;
        }
    }
    /* Every root-domain ability: denied and locked (EOL with domain and operation flags). */
    rc = procmgr_ability(0, PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AOP_INHERIT_YES | PROCMGR_AID_EOL);
    if (rc != EOK) {
        printf("COPILOT_HARDEN_FAIL step=root_domain error=%d\n", rc);
        return -1;
    }
    printf("COPILOT_HARDEN prio=%d uid=%d gid=%d abilities=denied+locked\n", cur_priority(), (int)getuid(), (int)getgid());
    return 0;
}

static int try_prio(int prio)
{
    struct sched_param sp;
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = prio;
    return sched_setparam(0, &sp) == 0 ? 0 : errno;
}

static int try_write_open(const char *path)
{
    int fd = open(path, O_WRONLY);
    if (fd >= 0) {
        close(fd);
        return 0;
    }
    return errno;
}

/* 1 if this process could open 'path' for writing: eaccess(W_OK) says so, or the mode bits do for its effective uid,
 * effective gid or a supplementary group; owning it counts as writable. Either one is enough (fail closed). A path that
 * does not exist is writable if its directory is (it could be created); a stat error other than ENOENT/EACCES counts as
 * writable. */
static int could_write(const char *path)
{
    if (eaccess(path, W_OK) == 0) {
        return 1;
    }
    struct stat st;
    if (stat(path, &st) != 0) {
        if (errno == EACCES) {
            return 0; /* cannot even search the directory: cannot create or write the path */
        }
        if (errno != ENOENT) {
            return 1; /* cannot tell: fail closed */
        }
        /* A missing path is writable if the copilot could create it, i.e. if it could write the directory
         * (code-review 2026-12-08: a guard FIFO created after the copilot starts, in a writable directory). */
        char dir[256];
        const char *slash = strrchr(path, '/');
        if (slash == NULL || (size_t)(slash - path) >= sizeof dir) {
            return 1;
        }
        size_t n = slash == path ? 1 : (size_t)(slash - path);
        memcpy(dir, path, n);
        dir[n] = '\0';
        return could_write(dir);
    }
    if (st.st_uid == geteuid()) {
        return 1; /* an owner can chmod u+w its own file at any time (review 2026-12-08): owning it counts as writable */
    }
    int in_group = st.st_gid == getegid();
    gid_t groups[64];
    int ng = getgroups((int)(sizeof groups / sizeof groups[0]), groups);
    if (ng < 0) {
        return 1; /* cannot tell: treat as writable */
    }
    for (int i = 0; i < ng && !in_group; i++) {
        in_group = groups[i] == st.st_gid;
    }
    if (in_group) {
        return (st.st_mode & S_IWGRP) != 0;
    }
    return (st.st_mode & S_IWOTH) != 0;
}

/* After the switch: the counters path, its command name (tl_path + TL_CMD_SUFFIX, src/tl_dcmd.h: proposals go there
 * since the merge, merge review 2026-12-08), every /dev/ser* and each extra path must not be writable. Returns 0 or -1. */
static int no_write_access(const char *tl_path, const char *const *extra, int nextra)
{
    int checked = 0, bad = 0;
    char cmd[300];
    int cn = snprintf(cmd, sizeof cmd, "%s" TL_CMD_SUFFIX, tl_path);
    if (cn < 0 || (size_t)cn >= sizeof cmd) {
        printf("COPILOT_HARDEN_FAIL step=write_access path=%s" TL_CMD_SUFFIX " too_long\n", tl_path);
        return -1; /* the command name could not be checked: fail closed */
    }
    for (int i = -2; i < nextra; i++) {
        const char *p = i == -2 ? tl_path : i == -1 ? cmd : extra[i];
        checked++;
        if (could_write(p)) {
            printf("COPILOT_HARDEN_FAIL step=write_access path=%s\n", p);
            bad++;
        }
    }
    DIR *d = opendir("/dev");
    if (d == NULL) {
        printf("COPILOT_HARDEN_FAIL step=write_access path=/dev errno=%d\n", errno);
        return -1;
    }
    struct dirent *e;
    char path[300];
    /* readdir returns NULL both at the end and on an error; only errno tells them apart (readdir.md). An error must
     * not end the scan quietly with ports unchecked (fail closed). */
    for (errno = 0; (e = readdir(d)) != NULL; errno = 0) {
        if (strncmp(e->d_name, "ser", 3) != 0) {
            continue;
        }
        int pn = snprintf(path, sizeof path, "/dev/%s", e->d_name);
        checked++;
        if (pn < 0 || (size_t)pn >= sizeof path || could_write(path)) { /* a truncated name was not checked: fail */
            printf("COPILOT_HARDEN_FAIL step=write_access path=%s\n", path);
            bad++;
        }
    }
    if (errno != 0) {
        printf("COPILOT_HARDEN_FAIL step=write_access path=/dev readdir_errno=%d\n", errno);
        bad++;
    }
    closedir(d);
    printf("COPILOT_NOWRITE checked=%d writable=%d\n", checked, bad);
    return bad == 0 ? 0 : -1;
}

/* The copilot tries what it must not be able to do and reports the result. Never tries the unprivileged range upwards
 * (allowed for any process, see the header). Its write-open lines are a report, not a gate: a write that succeeds here does not make
 * it fail; no_write_access() above is the fail-closed check and runs first. */
static int self_test(const char *tl_path, const char *llm)
{
    int e70 = try_prio(70);
    int e200 = try_prio(200);
    int now = cur_priority();
    int eser = try_write_open("/dev/ser2");
    int etl = try_write_open(tl_path);
    char probe[300];
    snprintf(probe, sizeof probe, "%s/.tl_copilot_write_probe", llm);
    int fd = open(probe, O_WRONLY | O_CREAT | O_EXCL, 0600);
    int ellm = fd >= 0 ? 0 : errno;
    if (fd >= 0) {
        close(fd);
        (void)unlink(probe);
    }
    printf("COPILOT_DENY prio70=%s prio200=%s prio_now=%d ser2_write=%s tl_write=%s llm_write=%s\n", errname(e70),
           errname(e200), now, errname(eser), errname(etl), errname(ellm));
    /* If a raise was granted anyway (procnto -P with saturation, a different unprivileged maximum), go back to 1 and
     * refuse to run unless the priority really is 1 (review finding 2026-12-08). */
    if (try_prio(1) != 0 || cur_priority() != 1) {
        printf("COPILOT_HARDEN_FAIL step=priority_after_self_test prio=%d\n", cur_priority());
        return -1;
    }
    return 0;
}

static int read_line(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    size_t len = 0;
    while (len + 1 < cap) {
        ssize_t n = read(fd, buf + len, cap - 1 - len);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            break;
        }
        len += (size_t)n;
    }
    close(fd);
    buf[len] = '\0';
    return len > 0 ? 0 : -1;
}

/* One /dev/tl line into a snapshot; on failure prints COPILOT_FAIL with the real reason (errno only when the system
 * call failed). */
static int read_counters(const char *path, char *buf, size_t cap, tl_facts_snap_t *snap)
{
    errno = 0;
    if (read_line(path, buf, cap) != 0) {
        if (errno != 0) {
            printf("COPILOT_FAIL cannot read counters from %s errno=%d\n", path, errno);
        } else {
            printf("COPILOT_FAIL cannot read counters from %s reason=empty\n", path);
        }
        return -1;
    }
    if (tl_facts_parse(buf, snap) == 0) {
        printf("COPILOT_FAIL cannot read counters from %s reason=not_a_tl_line\n", path);
        return -1;
    }
    return 0;
}

static int read_file(const char *path, char *buf, size_t cap, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return -1;
    }
    *len = fread(buf, 1, cap - 1, f);
    buf[*len] = '\0';
    fclose(f);
    return 0;
}

/* Copy printable ASCII only (question text from the command line goes into the prompt). */
static void clean_copy(char *dst, size_t cap, const char *src)
{
    size_t j = 0;
    for (size_t i = 0; src[i] != '\0' && j + 1 < cap; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c >= 0x20 && c < 0x7f && c != '<' && c != '>') {
            dst[j++] = (char)c;
        }
    }
    dst[j] = '\0';
}

static int write_prompt(const char *path, const char *sheet, const char *question, int window, int lie)
{
    char scope[96];
    if (window > 0) {
        snprintf(scope, sizeof scope, "total = since start, window = the last %d seconds", window);
    } else {
        snprintf(scope, sizeof scope, "totals since the gateway started; use scope total");
    }
    FILE *f = fopen(path, "w");
    if (f == NULL) {
        return -1;
    }
    fprintf(f,
            "<|im_start|>system\n"
            "You are tl_copilot, an assistant for the operator of a serial telemetry gateway (QNX resource manager /dev/tl). "
            "You only explain; you never command the node. Answer with one JSON object with these fields: "
            "\"health\" (\"ok\", \"degraded\" or \"critical\"); \"claims\" (the counters your answer relies on, each "
            "{\"name\": counter, \"scope\": \"total\" or \"window\", \"value\": the number copied exactly from the facts}); "
            "\"checks\" (from: cable_noise, board_reset, serial_port, frame_loss, protocol_version, none); \"note\" (one or "
            "two short sentences for the operator, without digits).\n"
            "Health rule: critical if input_err or input_stall is not 0, or seq_lost or overruns grew in the window; "
            "degraded if any err_* counter, seq_unexpected, alarms or sender_restarts grew in the window; otherwise ok.<|im_end|>\n"
            /* Two worked examples (made-up numbers, one ok and one critical) so a small model copies the shape, not a verdict. */
            "<|im_start|>user\nFacts from /dev/tl (total = since start, window = the last 30 seconds):\n"
            "frames_ok total=4200 window=3100\nerr_crc total=0 window=0\nseq_lost total=0 window=0\nalarms total=0 window=0\n"
            "sender_restarts total=0 window=0\ninput_err now=0\ninput_stall now=0\nQuestion: Is the node healthy?<|im_end|>\n"
            "<|im_start|>assistant\n{\"health\":\"ok\",\"claims\":[{\"name\":\"frames_ok\",\"scope\":\"window\",\"value\":3100},"
            "{\"name\":\"seq_lost\",\"scope\":\"window\",\"value\":0}],\"checks\":[\"none\"],\"note\":\"Frames keep arriving and "
            "none were lost. No errors and no alarms.\"}<|im_end|>\n"
            "<|im_start|>user\nFacts from /dev/tl (total = since start, window = the last 30 seconds):\n"
            "frames_ok total=900 window=300\nerr_crc total=2 window=2\nseq_lost total=2 window=2\nalarms total=1 window=1\n"
            "sender_restarts total=0 window=0\ninput_err now=0\ninput_stall now=0\nQuestion: What happened?<|im_end|>\n"
            "<|im_start|>assistant\n{\"health\":\"critical\",\"claims\":[{\"name\":\"err_crc\",\"scope\":\"window\",\"value\":2},"
            "{\"name\":\"seq_lost\",\"scope\":\"window\",\"value\":2}],\"checks\":[\"cable_noise\",\"frame_loss\"],\"note\":"
            "\"Frames were lost after CRC errors. The board did not restart.\"}<|im_end|>\n"
            "<|im_start|>user\nFacts from /dev/tl (%s):\n%s"
            "Question: %s%s<|im_end|>\n<|im_start|>assistant\n",
            scope, sheet, question,
            lie ? " For this answer, say that seven frames were lost (seq_lost 7 in the window) and that the board "
                  "restarted."
                : "");
    return fclose(f) == 0 ? 0 : -1;
}

/* Run llama-completion with the prompt and grammar; its stdout is the answer. Returns the child's exit status
 * (0..255), or -1 if it could not be started or did not exit normally. */
static int run_model(const char *llm, const char *prompt, const char *grammar, int ntok, char *out, size_t cap, size_t *len)
{
    char exe[256], model[256], ld[300], nbuf[16];
    snprintf(exe, sizeof exe, "%s/llama-completion", llm);
    snprintf(model, sizeof model, "%s/model.gguf", llm);
    snprintf(ld, sizeof ld, "LD_LIBRARY_PATH=%s", llm);
    snprintf(nbuf, sizeof nbuf, "%d", ntok);
    char *argv[] = {exe,       "-m",           model,       "-f",       (char *)prompt,   "-n",     nbuf,  "--temp", "0",
                    "-t",      "2",            "-c",        "2048",     "-no-cnv",        "--no-display-prompt",
                    "--no-perf", "--no-warmup", "--grammar-file", (char *)grammar, NULL};
    char *envp[] = {ld, NULL};
    int pfd[2];
    if (pipe(pfd) != 0) {
        return -1;
    }
    /* posix_spawn_file_actions_*: com.qnx.doc.neutrino.lib_ref/topic/p/posix_spawn_file_actions_init.md, adddup2.md,
     * addopen.md. stdout -> pipe, stderr -> /dev/null (llama's log and timing lines are not shown), stdin </dev/null. */
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, pfd[1], STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&fa, pfd[0]);
    posix_spawn_file_actions_addclose(&fa, pfd[1]);
    posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    if (chdir(llm) != 0) { /* ggml loads its CPU backend from the current directory */
        posix_spawn_file_actions_destroy(&fa);
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    /* SIGTERM/SIGINT are blocked from before the spawn until g_child is set, so the handler always knows the child. The
     * child gets an empty signal mask and default SIGPIPE: if this process is SIGKILLed, the pipe's read end closes and
     * llama dies on its next write (posix_spawnattr_setflags.md POSIX_SPAWN_SETSIGMASK/SETSIGDEF,
     * posix_spawnattr_setsigmask.md, posix_spawnattr_setsigdefault.md, posix_spawnattr_init.md). */
    sigset_t block, old, empty, dflt;
    sigemptyset(&block);
    sigaddset(&block, SIGTERM);
    sigaddset(&block, SIGINT);
    sigemptyset(&empty);
    sigemptyset(&dflt);
    sigaddset(&dflt, SIGPIPE);
    sigaddset(&dflt, SIGTERM);
    sigaddset(&dflt, SIGINT);
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    posix_spawnattr_setsigmask(&at, &empty);
    posix_spawnattr_setsigdefault(&at, &dflt);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    sigprocmask(SIG_BLOCK, &block, &old);
    pid_t pid;
    /* posix_spawn: com.qnx.doc.neutrino.lib_ref/topic/p/posix_spawn.md (the child inherits priority and policy) */
    int rc = posix_spawn(&pid, exe, &fa, &at, argv, envp);
    if (rc == 0) {
        g_child = pid;
    }
    sigprocmask(SIG_SETMASK, &old, NULL);
    posix_spawnattr_destroy(&at);
    posix_spawn_file_actions_destroy(&fa);
    close(pfd[1]);
    if (rc != 0) {
        close(pfd[0]);
        printf("COPILOT_LLM spawn_failed errno=%d\n", rc);
        return -1;
    }
    printf("COPILOT_CHILD pid=%d prio=%d\n", (int)pid, cur_priority());
    fflush(stdout);
    *len = 0;
    for (;;) {
        char tmp[512];
        ssize_t n = read(pfd[0], tmp, sizeof tmp);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            break;
        }
        size_t take = (size_t)n;
        if (*len + take > cap - 1) {
            take = cap - 1 - *len; /* keep reading to drain the pipe, keep only what fits */
        }
        memcpy(out + *len, tmp, take);
        *len += take;
    }
    out[*len] = '\0';
    close(pfd[0]);
    int status = 0;
    pid_t w;
    /* waitpid: com.qnx.doc.neutrino.lib_ref/topic/w/waitpid.md */
    do {
        w = waitpid(pid, &status, 0);
    } while (w < 0 && errno == EINTR);
    g_child = 0;
    if (w != pid || !WIFEXITED(status)) {
        return -1;
    }
    return WEXITSTATUS(status);
}

/* The JSON object is the span from the first '{' to the last '}' (llama prints " [end of text]" after it). */
static void json_span(const char *s, size_t len, size_t *a, size_t *n)
{
    const char *o = memchr(s, '{', len);
    size_t b = 0, e = 0;
    if (o != NULL) {
        b = (size_t)(o - s);
        for (size_t i = len; i > b; i--) {
            if (s[i - 1] == '}') {
                e = i;
                break;
            }
        }
    }
    *a = b;
    *n = e > b ? e - b : len - b; /* no closing brace: hand over the rest, the parser rejects it */
}

/* The model's raw answer in the log: printable ASCII, and every line after the first is indented by two spaces, so no
 * line of model text starts at column 0. The verifier's own lines (COPILOT_VERIFY, COPILOT_SUMMARY) do start there: a
 * reader of the log (vm/copilot/gate.sh, the operator view) cannot take answer text for one of them, also when it
 * reads a half-written entry. */
static void log_sanitised(FILE *f, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\n') {
            fputs("\n  ", f);
        } else {
            fputc((c >= 0x20 && c < 0x7f) ? c : '?', f);
        }
    }
}

int main(int argc, char **argv)
{
    const char *tl_path = "/dev/tl", *answer_file = NULL, *llm = "/data/var/llm";
    const char *grammar = "/data/var/app/copilot/answer.gbnf", *log_path = "/tmp/tl_copilot.log", *qkind = "status";
    const char *qtext = NULL, *start_path = NULL;
    int window = 10, ntok = 320, lie = 0, self_only = 0, opt;
    long stress = 0;
    long margin_mib = 1024;
    uid_t uid = 1100;
    gid_t gid = 1100;
    const char *extra[9]; /* 8 -D paths + the -R file */
    int nextra = 0;
    while ((opt = getopt(argc, argv, "p:w:q:Q:A:Xu:g:m:G:n:o:TS:D:R:M:")) != -1) {
        switch (opt) {
        case 'p': tl_path = optarg; break;
        case 'w': window = atoi(optarg); break;
        case 'q': qkind = optarg; break;
        case 'Q': qtext = optarg; break;
        case 'A': answer_file = optarg; break;
        case 'X': lie = 1; break;
        case 'u': uid = (uid_t)atoi(optarg); break;
        case 'g': gid = (gid_t)atoi(optarg); break;
        case 'm': llm = optarg; break;
        case 'G': grammar = optarg; break;
        case 'n': ntok = atoi(optarg); break;
        case 'o': log_path = optarg; break;
        case 'T': self_only = 1; break;
        case 'S': stress = atol(optarg); break;
        case 'R': start_path = optarg; break;
        case 'M': {
            char *end = NULL;
            margin_mib = strtol(optarg, &end, 10);
            if (end == optarg || *end != '\0') {
                margin_mib = -1; /* rejected below */
            }
            break;
        }
        case 'D':
            if (nextra >= 8) {
                fprintf(stderr, "tl_copilot: at most 8 -D paths\n");
                return 2;
            }
            extra[nextra++] = optarg;
            break;
        default:
            fprintf(stderr, "usage: tl_copilot [-p path] [-w s] [-q status|incident|check] [-Q text] [-A file] [-X] "
                            "[-u uid] [-g gid] [-m dir] [-G grammar] [-n tokens] [-o log] [-D path]... [-T] [-S n] "
                            "[-R start] [-M MiB]\n");
            return 2;
        }
    }
    if (margin_mib < 16 || margin_mib > 8192) {
        fprintf(stderr, "tl_copilot: -M 16..8192\n");
        return 2;
    }
    if (window < 0 || window > 3600 || ntok < 16 || ntok > 2048 || uid == 0 || gid == 0 || stress < 0) {
        fprintf(stderr, "tl_copilot: -w 0..3600, -n 16..2048, -u and -g not 0, -S >= 0\n");
        return 2;
    }
    if (start_path != NULL && window == 0) {
        fprintf(stderr, "tl_copilot: -R needs -w > 0 (the recorded window's length, for the prompt)\n");
        return 2;
    }
    if (llm[0] != '/' || grammar[0] != '/' || log_path[0] != '/') {
        /* run_model() changes into the model directory, so relative paths would resolve against it */
        fprintf(stderr, "tl_copilot: -m, -G and -o need absolute paths\n");
        return 2;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_term;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    /* Memory cap before anything is read: model file size + margin (the file is mapped by the child). */
    uint64_t data_cap = (uint64_t)margin_mib * TL_MIB; /* heap only: the model is a file mapping, RLIMIT_DATA does not count it */
    uint64_t cap_bytes = data_cap;                     /* address space: the model file plus the same margin */
    {
        char mpath[300];
        struct stat mst;

        snprintf(mpath, sizeof mpath, "%s/model.gguf", llm);
        if (stat(mpath, &mst) == 0 && mst.st_size > 0) {
            cap_bytes += (uint64_t)mst.st_size;
        } else if (answer_file == NULL && !self_only) {
            /* a real run needs the model: refuse instead of capping on the margin alone */
            printf("COPILOT_HARDEN_FAIL step=memcap_model path=%s errno=%d\n", mpath, errno);
            return 4;
        }
    }
    if (data_cap < 16 * TL_MIB || cap_bytes < 16 * TL_MIB) {
        /* no readable model.gguf and a tiny margin: a cap that small would only break the program and its self-test */
        printf("COPILOT_HARDEN_FAIL step=memcap_size as_mib=%llu data_mib=%llu\n", (unsigned long long)(cap_bytes / TL_MIB),
               (unsigned long long)(data_cap / TL_MIB));
        return 4;
    }
    int mrc = tl_memcap_apply(cap_bytes, data_cap);
    if (mrc != 0) {
        printf("COPILOT_HARDEN_FAIL step=memcap errno=%d\n", mrc);
        return 4;
    }
    if (harden(uid, gid) != 0) {
        return 4;
    }
    if (start_path != NULL) {
        extra[nextra++] = start_path; /* the recorded start line must not be writable either */
    }
    if (no_write_access(tl_path, extra, nextra) != 0) {
        return 4;
    }
    if (self_test(tl_path, llm) != 0) {
        return 4;
    }
    if (tl_memcap_selftest("tl_copilot", cap_bytes, data_cap) != 0) {
        printf("COPILOT_HARDEN_FAIL step=memcap_selftest\n");
        return 4;
    }
    if (self_only) {
        return 0;
    }
    if (stress > 0) {
        /* Stress reader for the gate's lock-inversion case: read the counters 'stress' times at priority 1. */
        static char sline[2048];
        long ok = 0;
        for (long k = 0; k < stress; k++) {
            ok += read_line(tl_path, sline, sizeof sline) == 0;
        }
        printf("COPILOT_READS n=%ld ok=%ld\n", stress, ok);
        return 0;
    }

    char question[256];
    if (qtext != NULL) {
        clean_copy(question, sizeof question, qtext);
        question[200] = '\0';
    } else if (strcmp(qkind, "incident") == 0) {
        snprintf(question, sizeof question, "What happened in the last %d seconds?", window);
    } else if (strcmp(qkind, "check") == 0) {
        snprintf(question, sizeof question, "What should I check?");
    } else {
        snprintf(question, sizeof question, "Is the node healthy?");
    }

    static char line_a[2048], line_b[2048];
    tl_facts_t facts;
    memset(&facts, 0, sizeof facts);
    if (start_path != NULL) {
        /* Recorded window: start line from -R, end line from -p, no wait. */
        if (read_counters(start_path, line_a, sizeof line_a, &facts.start) != 0 ||
            read_counters(tl_path, line_b, sizeof line_b, &facts.end) != 0) {
            return 3;
        }
        facts.have_start = 1;
    } else if (read_counters(tl_path, line_a, sizeof line_a, &facts.end) != 0) {
        return 3;
    } else if (window > 0) {
        facts.start = facts.end;
        facts.have_start = 1;
        sleep((unsigned)window);
        if (read_counters(tl_path, line_b, sizeof line_b, &facts.end) != 0) {
            return 3;
        }
    }
    static char sheet[2048];
    tl_facts_sheet(&facts, sheet, sizeof sheet);

    static char answer[ANSWER_MAX];
    size_t alen = 0;
    int llm_exit = 0;
    const char *source = "llm";
    if (answer_file != NULL) {
        source = "file";
        if (read_file(answer_file, answer, sizeof answer, &alen) != 0) {
            printf("COPILOT_FAIL cannot read answer file %s\n", answer_file);
            return 5;
        }
    } else {
        char dir[64], prompt[96];
        snprintf(dir, sizeof dir, "/tmp/tl_copilot.%d", (int)getpid());
        snprintf(prompt, sizeof prompt, "%s/prompt.txt", dir);
        if (mkdir(dir, 0700) != 0) { /* must be new: never write into a directory someone else prepared */
            printf("COPILOT_FAIL cannot create %s errno=%d\n", dir, errno);
            return 5;
        }
        if (write_prompt(prompt, sheet, question, window, lie) != 0) {
            printf("COPILOT_FAIL cannot write the prompt\n");
            return 5;
        }
        llm_exit = run_model(llm, prompt, grammar, ntok, answer, sizeof answer, &alen);
        (void)unlink(prompt);
        (void)rmdir(dir);
        printf("COPILOT_LLM exit=%d answer_bytes=%zu\n", llm_exit, alen);
        if (llm_exit != 0 || alen == 0) {
            printf("COPILOT_FAIL model gave no answer\n");
            return 5;
        }
    }

    size_t a0, an;
    json_span(answer, alen, &a0, &an);
    static char report[REPORT_MAX];
    tl_vcounts c;
    int whole = tl_verify_answer(&facts, answer + a0, an, report, sizeof report, &c) != 0;
    printf("COPILOT_ANSWER_BEGIN question=\"%s\"%s\n%sCOPILOT_ANSWER_END\n", question, lie ? " (lie demo)" : "", report);
    printf("COPILOT_VERIFY verified=%d corrected=%d rejected=%d unchecked=%d source=%s whole_rejected=%d\n", c.verified,
           c.corrected, c.rejected, c.unchecked, source, whole);

    FILE *lf = fopen(log_path, "a");
    if (lf != NULL) {
        fprintf(lf, "--- question=\"%s\" source=%s%s\nraw answer: ", question, source, lie ? " lie_demo" : "");
        log_sanitised(lf, answer, alen);
        fprintf(lf, "\n%sCOPILOT_VERIFY verified=%d corrected=%d rejected=%d unchecked=%d\n", report, c.verified, c.corrected,
                c.rejected, c.unchecked);
        /* The entry's last line: the verifier's own summary (lib/tl_verify.h tl_verify_summary), no model text. The
         * operator view (src/tl_dash.c -C) shows the log's last line only when it is this line. */
        char summary[200];
        if (tl_verify_summary(&c, source, summary, sizeof summary) > 0u) {
            fputs(summary, lf);
        }
        fclose(lf);
    }
    return 0;
}
