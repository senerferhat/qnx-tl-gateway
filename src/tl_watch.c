/*
 * tl_watch - wait for alarm pulses from the tl_gw resource manager (QNX 8.0). QNX program, may use QNX headers.
 *
 *   tl_watch [-p <path>] [-c <count>] [-t <seconds>]
 *     -p <path>     tl_gw name to watch (default /dev/tl); opened with retries until it exists or the timeout ends
 *     -c <count>    exit 0 after this many alarms (default 1)
 *     -t <seconds>  give up after this many seconds and exit 2 (default 0 = wait forever)
 *
 * It creates its own channel, attaches a connection to it, builds a pulse sigevent on that connection and arms it on the
 * tl_gw file descriptor with ionotify(_NOTIFY_ACTION_POLLARM, _NOTIFY_COND_INPUT). tl_gw delivers the event once per alarm
 * burst (iofunc_notify_trigger); on each pulse tl_watch reads the current status line, prints
 *   TL_ALARM n=<alarms seen by this watcher> <status line>
 * and re-arms. An alarm raised between a pulse and the re-arm is not seen (a one-shot arm); the alarms= counter in the line
 * still counts it. When the line's sender_restarts= grew since the last line this watcher read (the board restarted: tl_gw
 * saw a hello frame), the reason is printed before the line:
 *   TL_ALARM n=<k> board restarted (cause: <reset_cause> reset) <status line>
 * with the cause from the line's reset_cause= field ("unknown" if no boot frame came). Exit codes: 0 done, 1 error, 2 timeout.
 *
 * Following a restarted server: an armed event belongs to the open of one tl_gw process, and a killed tl_gw takes it with
 * it (seen in the demo rehearsal: no pulse after the supervisor restarted tl_gw). A 1 s timer pulse on the same channel reads
 * the line; when its pid= changed, tl_watch unregisters the old event, opens the name again, registers and arms a fresh
 * copy of the event, and prints 'TL_WATCH_REARMED pid=<new>'. A sender restart that happened while it was not armed is
 * printed from the sender_restarts= difference as one TL_ALARM line.
 *
 * QNX API evidence (local doc library <qnx-doc-library>/, BlackBerry copyright, read only; pages are cited, not copied):
 *   ChannelCreate          com.qnx.doc.neutrino.lib_ref/topic/c/channelcreate.md
 *   ConnectAttach          com.qnx.doc.neutrino.lib_ref/topic/c/connectattach.md
 *   SIGEV_PULSE_INIT, struct sigevent   com.qnx.doc.neutrino.lib_ref/topic/s/sigevent.md
 *   ionotify               com.qnx.doc.neutrino.lib_ref/topic/i/ionotify.md
 *   MsgReceivePulse        com.qnx.doc.neutrino.lib_ref/topic/m/msgreceivepulse.md
 *   MsgRegisterEvent       com.qnx.doc.neutrino.lib_ref/topic/m/msgregisterevent.md (EXTRA, beyond the M4 list; keep a copy
 *                          of the original event to register it again)
 *   MsgUnregisterEvent     com.qnx.doc.neutrino.lib_ref/topic/m/msgunregisterevent.md
 *   timer_create (CLOCK_MONOTONIC, SIGEV_PULSE)  com.qnx.doc.neutrino.lib_ref/topic/t/timer_create.md
 *   timer_settime (it_interval: periodic)        com.qnx.doc.neutrino.lib_ref/topic/t/timer_settime.md
 * Everything else is POSIX (open, read, close, usleep, alarm, sigaction).
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <sys/iomsg.h>
#include <sys/neutrino.h>

#include "tl_monitor.h"

#define DEFAULT_PATH "/dev/tl"
#define TL_WATCH_PULSE_CODE (_PULSE_CODE_MINAVAIL + 1)
#define TL_WATCH_TICK_CODE  (_PULSE_CODE_MINAVAIL + 2)

static volatile sig_atomic_t g_timed_out;

static void on_alarm(int sig)
{
    (void)sig;
    g_timed_out = 1;
}

/* Read the current status line with a fresh open (the line is returned whole by the first read). */
static void read_line(const char *path, char *out, size_t cap)
{
    ssize_t r = 0;
    int fd;

    fd = open(path, O_RDONLY);
    if (fd >= 0) {
        r = read(fd, out, cap - 1);
        close(fd);
    }
    if (r < 0) {
        r = 0;
    }
    out[r] = '\0';
    if (r == 0 || out[r - 1] != '\n') {
        if ((size_t)r < cap - 1) {
            out[r] = '\n';
            out[r + 1] = '\0';
        } else {
            out[r - 1] = '\n';
        }
    }
}

/* Value of " key=" in a status line as a number; 0 if the field is missing. */
static unsigned long field_ul(const char *line, const char *key)
{
    const char *p = strstr(line, key);

    return p ? strtoul(p + strlen(key), NULL, 10) : 0ul;
}

/* Value of " key=" as one token (up to a space or line end), copied into out; "" if missing. */
static void field_str(const char *line, const char *key, char *out, size_t cap)
{
    const char *p = strstr(line, key);
    size_t n = 0;

    if (p) {
        p += strlen(key);
        while (p[n] != '\0' && p[n] != ' ' && p[n] != '\n' && n + 1u < cap) {
            n++;
        }
        memcpy(out, p, n);
    }
    out[n] = '\0';
}

/* Print one alarm: with the restart reason if sender_restarts grew since *restarts (tl_restarts_new, lib/tl_monitor.h: a
 * value below the baseline means a tl_gw that started from 0, and then its own count is what is new). */
static void print_alarm(unsigned long seen, const char *line, unsigned long *restarts)
{
    char cause[64];

    if (tl_restarts_new(restarts, field_ul(line, " sender_restarts=")) > 0ul) {
        field_str(line, " reset_cause=", cause, sizeof cause);
        if (strcmp(cause, "-") == 0 || cause[0] == '\0') {
            printf("TL_ALARM n=%lu board restarted (cause: unknown) %s", seen, line);
        } else if (strcmp(cause, "none") == 0) {
            printf("TL_ALARM n=%lu board restarted (cause: no flag set) %s", seen, line);
        } else {
            printf("TL_ALARM n=%lu board restarted (cause: %s reset) %s", seen, cause, line);
        }
    } else {
        printf("TL_ALARM n=%lu %s", seen, line);
    }
}

static int parse_ul(const char *s, unsigned long *out)
{
    char *end;

    errno = 0;
    *out = strtoul(s, &end, 10);
    return (errno != 0 || end == s || *end != '\0') ? -1 : 0;
}

static int usage(const char *prog)
{
    fprintf(stderr, "usage: %s [-p <path>] [-c <count>] [-t <seconds>]\n", prog);
    return 1;
}

static int arm(int fd, const struct sigevent *ev)
{
    int rc;

    /* ionotify: com.qnx.doc.neutrino.lib_ref/topic/i/ionotify.md
     * POLLARM returns the conditions already met (then nothing is armed) or 0 when the event is armed. tl_gw reports no
     * standing condition, so a non-zero result is unexpected and treated as an error. */
    rc = ionotify(fd, _NOTIFY_ACTION_POLLARM, _NOTIFY_COND_INPUT, ev);
    if (rc == -1) {
        fprintf(stderr, "tl_watch: ionotify: %s\n", strerror(errno));
        return -1;
    }
    if (rc & _NOTIFY_COND_INPUT) {
        fprintf(stderr, "tl_watch: ionotify: condition already met, not armed\n");
        return -1;
    }
    return 0;
}

/*
 * Open the name (retrying every 50 ms until it exists or the timeout fires), register a fresh copy of the pulse event for this
 * connection, read the baseline line (pid and sender_restarts) and arm. Returns 0, 1 on error, 2 on timeout.
 */
static int watch_connect(const char *path, const struct sigevent *orig, struct sigevent *ev, int *fd, char *line,
                         size_t cap, unsigned long *pid)
{
    for (;;) {
        *fd = open(path, O_RDONLY);
        if (*fd >= 0) {
            break;
        }
        if (g_timed_out) {
            printf("TL_WATCH_TIMEOUT open %s\n", path);
            return 2;
        }
        usleep(50000);
    }
    /* Register the event for the server connection (fd is the connection to tl_gw) before arming it: in the round 1 VM run
     * an unregistered pulse was armed and triggered but never delivered (TL_WATCH_TIMEOUT with alarms=1 on the server).
     * MsgRegisterEvent: com.qnx.doc.neutrino.lib_ref/topic/m/msgregisterevent.md (EXTRA, not in the M4 list).
     * It replaces the event with a registered handle, so a copy of the original is registered for every connection. */
    *ev = *orig;
    if (MsgRegisterEvent(ev, *fd) == -1) {
        fprintf(stderr, "tl_watch: MsgRegisterEvent: %s\n", strerror(errno));
        return 1;
    }
    read_line(path, line, cap);
    *pid = field_ul(line, " pid=");
    return arm(*fd, ev) != 0 ? 1 : 0;
}

/* The server at fd is gone (its pid changed): drop the old registration and connection, connect to the new one. */
static int watch_reconnect(const char *path, const struct sigevent *orig, struct sigevent *ev, int *fd, char *line,
                           size_t cap, unsigned long *pid)
{
    /* MsgUnregisterEvent: com.qnx.doc.neutrino.lib_ref/topic/m/msgunregisterevent.md (errors ignored: the server is gone) */
    (void)MsgUnregisterEvent(ev);
    close(*fd);
    return watch_connect(path, orig, ev, fd, line, cap, pid);
}

int main(int argc, char **argv)
{
    const char *path = DEFAULT_PATH;
    unsigned long count = 1;
    unsigned long timeout_s = 0;
    unsigned long seen = 0;
    unsigned long restarts;
    struct sigaction sa;
    struct sigevent orig;
    struct sigevent ev;
    struct sigevent tick;
    struct itimerspec period;
    timer_t timer;
    unsigned long pid = 0;
    struct _pulse pulse;
    char line[2048]; /* TL_SNAPSHOT_SIZE */
    int opt;
    int fd;
    int chid;
    int coid;

    while ((opt = getopt(argc, argv, "p:c:t:")) != -1) {
        switch (opt) {
        case 'p':
            path = optarg;
            break;
        case 'c':
            if (parse_ul(optarg, &count) != 0 || count == 0) {
                return usage(argv[0]);
            }
            break;
        case 't':
            if (parse_ul(optarg, &timeout_s) != 0 || timeout_s > 86400) {
                return usage(argv[0]);
            }
            break;
        default:
            return usage(argv[0]);
        }
    }

    /* Timeout: SIGALRM interrupts the blocking calls (EINTR) and sets the flag. POSIX sigaction + alarm. */
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_alarm;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    if (sigaction(SIGALRM, &sa, NULL) != 0) {
        fprintf(stderr, "tl_watch: sigaction: %s\n", strerror(errno));
        return 1;
    }
    if (timeout_s > 0) {
        alarm((unsigned)timeout_s);
    }

    /* ChannelCreate: com.qnx.doc.neutrino.lib_ref/topic/c/channelcreate.md (a private channel for our own pulses) */
    chid = ChannelCreate(0);
    if (chid == -1) {
        fprintf(stderr, "tl_watch: ChannelCreate: %s\n", strerror(errno));
        return 1;
    }
    /* ConnectAttach: com.qnx.doc.neutrino.lib_ref/topic/c/connectattach.md
     * nd 0 = local node, pid 0 = this process, a side-channel connection so it does not collide with file descriptors. */
    coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) {
        fprintf(stderr, "tl_watch: ConnectAttach: %s\n", strerror(errno));
        return 1;
    }
    /* SIGEV_PULSE_INIT, struct sigevent: com.qnx.doc.neutrino.lib_ref/topic/s/sigevent.md */
    memset(&orig, 0, sizeof orig);
    SIGEV_PULSE_INIT(&orig, coid, SIGEV_PULSE_PRIO_INHERIT, TL_WATCH_PULSE_CODE, 0);
    /* The resource manager may not have attached its name yet: watch_connect retries the open. The baseline for the restart
     * reason is read before arming: a restart after this read is announced by the next pulse. */
    opt = watch_connect(path, &orig, &ev, &fd, line, sizeof line, &pid);
    if (opt != 0) {
        return opt;
    }
    restarts = field_ul(line, " sender_restarts=");

    /* 1 s tick on our own channel to notice a restarted server (pid change). Our own timer, so no registration is needed.
     * timer_create: com.qnx.doc.neutrino.lib_ref/topic/t/timer_create.md (CLOCK_MONOTONIC, SIGEV_PULSE)
     * timer_settime: com.qnx.doc.neutrino.lib_ref/topic/t/timer_settime.md (it_interval makes it periodic) */
    memset(&tick, 0, sizeof tick);
    SIGEV_PULSE_INIT(&tick, coid, SIGEV_PULSE_PRIO_INHERIT, TL_WATCH_TICK_CODE, 0);
    if (timer_create(CLOCK_MONOTONIC, &tick, &timer) == -1) {
        fprintf(stderr, "tl_watch: timer_create: %s\n", strerror(errno));
        return 1;
    }
    memset(&period, 0, sizeof period);
    period.it_value.tv_sec = 1;
    period.it_interval.tv_sec = 1;
    if (timer_settime(timer, 0, &period, NULL) == -1) {
        fprintf(stderr, "tl_watch: timer_settime: %s\n", strerror(errno));
        return 1;
    }
    printf("TL_WATCH_ARMED %s\n", path);
    fflush(stdout);

    for (;;) {
        if (g_timed_out) {
            printf("TL_WATCH_TIMEOUT alarms=%lu\n", seen);
            return 2;
        }
        /* MsgReceivePulse: com.qnx.doc.neutrino.lib_ref/topic/m/msgreceivepulse.md */
        if (MsgReceivePulse(chid, &pulse, sizeof pulse, NULL) == -1) {
            if (errno == EINTR) {
                if (g_timed_out) {
                    printf("TL_WATCH_TIMEOUT alarms=%lu\n", seen);
                    return 2;
                }
                continue;
            }
            fprintf(stderr, "tl_watch: MsgReceivePulse: %s\n", strerror(errno));
            return 1;
        }
        if (pulse.code == TL_WATCH_TICK_CODE) {
            unsigned long now;

            read_line(path, line, sizeof line);
            now = field_ul(line, " pid=");
            if (now == 0ul || now == pid) {
                continue;
            }
            /* A new tl_gw serves the name: connect to it. A sender restart it decoded while we were not armed is reported
             * from its line, read by watch_connect; if it started from 0 (no usable checkpoint), the baseline restarts
             * from its count (tl_restarts_new), so its next restart is still announced as one. */
            opt = watch_reconnect(path, &orig, &ev, &fd, line, sizeof line, &pid);
            if (opt != 0) {
                return opt;
            }
            printf("TL_WATCH_REARMED pid=%lu\n", pid);
            {
                unsigned long base = restarts;

                if (tl_restarts_new(&base, field_ul(line, " sender_restarts=")) > 0ul) {
                    seen++;
                    print_alarm(seen, line, &restarts);
                } else {
                    restarts = base;
                }
            }
            fflush(stdout);
            if (seen >= count) {
                close(fd);
                return 0;
            }
            continue;
        }
        if (pulse.code != TL_WATCH_PULSE_CODE) {
            continue;
        }
        seen++;
        read_line(path, line, sizeof line);
        print_alarm(seen, line, &restarts);
        fflush(stdout);
        if (seen >= count) {
            close(fd);
            return 0;
        }
        if (arm(fd, &ev) != 0) {
            return 1;
        }
    }
}
