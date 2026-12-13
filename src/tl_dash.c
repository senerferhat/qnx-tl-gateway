/*
 * tl_dash - the operator view of the gateway: one screen (QNX 8.0). QNX program, may use QNX headers.
 *
 *   tl_dash [-p <path>] [-s <policy status file>] [-a <tl_watch output>] [-g <tl_gw log>] [-C <copilot log>]
 *           [-c <count>] [-i <ms>] [-n]
 *   tl_dash -B [-p <path>]
 *     -p <path>  the gateway's name to read (default /dev/tl): frames, lost, errors, alarms, guard counts, last verdict,
 *                the command in flight
 *     -s <file>  tl_policy's status file (tl_policy -o, e.g. /dev/shmem/tl_policy.txt): health level and score, model
 *                verdicts, proposals. Default none (the HEALTH and MODEL rows then say so).
 *     -a <file>  tl_watch's output kept in a file (tl_watch ... > file): the ALARMS rows show its last three alarms
 *     -g <file>  tl_gw's log (its stderr kept in a file): the GUARD rows show the last four verdicts it logged
 *     -C <file>  the copilot's log (tl_copilot -o, default /tmp/tl_copilot.log): the COPILOT row shows the verifier's last
 *                summary line, only when that is the last line of the log
 *     -c <count> refresh this many times, then exit 0 (default 0 = until killed)
 *     -i <ms>    refresh period (default 1000)
 *     -n         plain text: no colours and no screen clearing, also on a terminal (what a log or a pipe always gets)
 *     -B         print the battery state once, read with devctl(TL_DCMD_BATTERY) on <path> (src/tl_dcmd.h), as one line
 *                "TL_DASH_BATTERY have= frames= pack_mv= current_ma= soc_pct= temp_cdeg= alarm_bits=0x.... alarm_edges= bad= stale="
 *                and exit 0 (1 if the devctl fails: "TL_DASH_BATTERY devctl=<errno name or number>")
 *
 * Read only: it opens every file O_RDONLY, so it can neither propose nor change anything, and nothing reads its output
 * back. The copilot's summary is shown, never acted on: the copilot gets no path to the guard or the node through this
 * program. Every refresh reads one line from the gateway and from the policy file and the tail of the three optional
 * files, and prints lib/tl_view.h tl_dash_render_view(): counts only, no rates or timing. The view replaces every byte
 * outside printable ASCII in what it read with '?', so a file written by an untrusted process (tl_policy, the copilot)
 * cannot send an escape sequence to the operator's terminal. On a terminal each refresh clears the screen first (ANSI
 * home + clear) and the view is coloured (SGR sequences); with -n, or when the output is not a terminal (a log, a pipe),
 * the text is plain and the blocks are separated by a line "--".
 * Usage errors print the usage line and exit 2.
 *
 * QNX API evidence (local doc library <qnx-doc-library>/, BlackBerry copyright, read only; pages are cited, not copied):
 *   open     com.qnx.doc.neutrino.lib_ref/topic/o/open.md (O_RDONLY)
 *   read     com.qnx.doc.neutrino.lib_ref/topic/r/read.md (a resource manager name returns the line, then 0)
 *   open     same page, O_NONBLOCK for the three tail files: a read-only open of a FIFO "returns without delay", so a
 *            wrong path given to -a/-g/-C cannot hang the view
 *   lseek    com.qnx.doc.neutrino.lib_ref/topic/l/lseek.md (SEEK_END gives the file size; SEEK_SET to the tail;
 *            ESPIPE for a pipe, FIFO or socket: such a path has no tail to show and is read as empty)
 *   isatty   com.qnx.doc.neutrino.lib_ref/topic/i/isatty.md
 *   usleep   com.qnx.doc.neutrino.lib_ref/topic/u/usleep.md
 *   getopt   com.qnx.doc.neutrino.lib_ref/topic/g/getopt.md
 *   devctl   com.qnx.doc.neutrino.lib_ref/topic/d/devctl.md (returns EOK or an error number; the data comes back in
 *            dev_data_ptr; __DIOF: com.qnx.doc.neutrino.resmgr/topic/messages_Sample_IO_DEVCTL.md)
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tl_dcmd.h"
#include "tl_view.h"

/* The tail of a text file: its last cap-1 bytes at most, starting at a line start (a first line that was cut is dropped).
 * Returns buf, or NULL if path is NULL (the option was not given). A file that cannot be read gives "", and so does a
 * path that cannot seek (a FIFO, a pipe): the view never waits for a writer. */
static const char *read_tail(const char *path, char *buf, size_t cap)
{
    size_t n = 0;
    int cut = 0;
    off_t size;
    int fd;

    if (path == NULL) {
        return NULL;
    }
    buf[0] = '\0';
    fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) {
        return buf;
    }
    size = lseek(fd, 0, SEEK_END);
    if (size < 0) {
        close(fd);
        return buf;
    }
    if (size > (off_t)(cap - 1u)) {
        cut = (lseek(fd, size - (off_t)(cap - 1u), SEEK_SET) >= 0);
    } else {
        (void)lseek(fd, 0, SEEK_SET);
    }
    while (n + 1u < cap) {
        ssize_t r = read(fd, buf + n, cap - 1u - n);

        if (r < 0 && errno == EINTR) {
            continue;
        }
        if (r <= 0) {
            break;
        }
        n += (size_t)r;
    }
    close(fd);
    buf[n] = '\0';
    if (memchr(buf, '\0', n) != NULL) {
        n = strlen(buf); /* a NUL byte in a text file: the view sees the text before it */
    }
    if (cut) {
        char *nl = strchr(buf, '\n');

        if (nl == NULL) {
            buf[0] = '\0';
        } else {
            memmove(buf, nl + 1, n - (size_t)(nl + 1 - buf) + 1u);
        }
    }
    return buf;
}

/* One line from path (up to cap-1 bytes); "" if it cannot be read. */
static void read_line(const char *path, char *buf, size_t cap)
{
    size_t n = 0;
    int fd;

    buf[0] = '\0';
    if (path == NULL) {
        return;
    }
    fd = open(path, O_RDONLY);
    if (fd < 0) {
        return;
    }
    while (n + 1u < cap) {
        ssize_t r = read(fd, buf + n, cap - 1u - n);

        if (r < 0 && errno == EINTR) {
            continue;
        }
        if (r <= 0) {
            break;
        }
        n += (size_t)r;
        if (memchr(buf, '\n', n) != NULL) {
            break;
        }
    }
    close(fd);
    buf[n] = '\0';
}

static int num(const char *s, long lo, long hi, long *out)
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

/* -B: one devctl, one line. */
static int battery_once(const char *path)
{
    tl_battery_info_t b;
    int fd = open(path, O_RDONLY);
    int rc;

    if (fd < 0) {
        printf("TL_DASH_BATTERY open=%s\n", strerror(errno));
        return 1;
    }
    memset(&b, 0, sizeof b);
    rc = devctl(fd, TL_DCMD_BATTERY, &b, sizeof b, NULL);
    close(fd);
    if (rc != EOK) {
        printf("TL_DASH_BATTERY devctl=%s\n", strerror(rc));
        return 1;
    }
    printf("TL_DASH_BATTERY have=%u frames=%lu pack_mv=%lu current_ma=%ld soc_pct=%u temp_cdeg=%d alarm_bits=0x%04x "
           "alarm_edges=%lu bad=%lu stale=%u\n",
           (unsigned)b.have, (unsigned long)b.frames, (unsigned long)b.pack_mv, (long)b.current_ma, (unsigned)b.soc_pct,
           (int)b.temp_cdeg, (unsigned)b.alarm_bits, (unsigned long)b.alarm_edges, (unsigned long)b.bad, (unsigned)b.stale);
    return 0;
}

int main(int argc, char **argv)
{
    const char *path = "/dev/tl";
    const char *pol = NULL, *watch = NULL, *gwlog = NULL, *cplog = NULL;
    long count = 0, period = 1000;
    int opt;
    int tty = isatty(STDOUT_FILENO);
    int bat = 0, plain = 0;

    while ((opt = getopt(argc, argv, "p:s:a:g:C:c:i:nB")) != -1) {
        switch (opt) {
        case 'p':
            path = optarg;
            break;
        case 's':
            pol = optarg;
            break;
        case 'a':
            watch = optarg;
            break;
        case 'g':
            gwlog = optarg;
            break;
        case 'C':
            cplog = optarg;
            break;
        case 'c':
            if (num(optarg, 0, 100000000, &count) != 0) {
                goto usage;
            }
            break;
        case 'i':
            if (num(optarg, 100, 60000, &period) != 0) {
                goto usage;
            }
            break;
        case 'n':
            plain = 1;
            break;
        case 'B':
            bat = 1;
            break;
        default:
            goto usage;
        }
    }
    if (optind != argc) {
        goto usage;
    }
    if (bat) {
        return battery_once(path);
    }
    if (plain) {
        tty = 0;
    }
    for (long k = 0; count == 0 || k < count; k++) {
        static char gw[4096], st[1024], wt[16384], gl[8192], cl[1024], out[8192];
        tl_dash_in_t in;

        read_line(path, gw, sizeof gw);
        read_line(pol, st, sizeof st);
        in.gw_line = gw;
        in.pol_line = (pol != NULL) ? st : NULL;
        in.watch_text = read_tail(watch, wt, sizeof wt);
        in.gwlog_text = read_tail(gwlog, gl, sizeof gl);
        in.copilot_text = read_tail(cplog, cl, sizeof cl);
        in.ansi = tty;
        (void)tl_dash_render_view(&in, out, sizeof out);
        if (tty) {
            fputs("\033[H\033[2J", stdout);
        } else if (k > 0) {
            fputs("--\n", stdout);
        }
        fputs(out, stdout);
        fflush(stdout);
        if (count == 0 || k + 1 < count) {
            usleep((useconds_t)period * 1000u);
        }
    }
    return 0;
usage:
    fprintf(stderr,
            "usage: %s [-p <path>] [-s <policy status file>] [-a <tl_watch output>] [-g <tl_gw log>] [-C <copilot log>] "
            "[-c <count>] [-i <ms>] [-n] | -B [-p <path>]\n",
            argv[0]);
    return 2;
}
