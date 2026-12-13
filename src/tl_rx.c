/*
 * tl_rx - input owner for the ring mode (QNX 8.0). QNX program, may use QNX headers.
 *
 *   tl_rx -i <path> [-o <shm name>] [-s <bytes>] [-P <bytes per second>] [-K] [-h]
 *     -i <path>  input: a serial device (/dev/serN, set raw, 115200 8N1, no hardware flow control) or a regular file
 *     -o <name>  shared memory object for the ring (default /tl_ring, i.e. /dev/shmem/tl_ring)
 *     -s <bytes> ring data size, a power of two >= 256 (default 65536: room for 3 855 sensor frames of 17 bytes on the wire)
 *     -P <rate>  file replay only: feed the file at this many bytes per second, like a live port (a full ring then drops
 *                bytes and counts an overrun). Without -P a file is fed as fast as the consumer commits (it waits for room).
 *     -K         keep the ring: if a valid ring of the same size exists (left by a tl_rx that was killed), take it over
 *                (lib/tl_ring.h tl_ring_reattach) instead of creating a new one, so tl_gw -r keeps its stream and totals;
 *                a replayed file then continues at the offset the ring says was consumed (tl_ring_consumed). Without -K, or
 *                if there is no usable ring, a new ring is created as before.
 *     -h         heartbeat: connect to plms (the QNX process launch and monitor service, which started this
 *                process) and send a heartbeat from the main loop, at least every HB_NS; a tl_rx that hangs stops beating
 *                and plms stops and restarts it (vm/plms-tl.conf: task "monitor", task "recovery" RESTART). The loop
 *                beats while it waits for input too: a serial read returns after 0.5 s without a byte (termios MIN 0,
 *                TIME 5), and the end-of-file wait sleeps in steps, so a quiet line or a finished file is not a hang.
 *
 * Why plms and not HAM: the task asked for a HAM heartbeat. QNX SDP 8.0 as installed here ships no HAM (no ha/ham.h, no
 * libham, no ham binary; only its documentation), but ships plms, libplms and plmsctrl; the QNX guide "Migrate from HAF to
 * QPLMS" (com.qnx.doc.plms/topic/plms_migration_guide.md, scenario 2: "self-monitor with heartbeat handling") maps
 * ham_attach_self() + ham_heartbeat() to a plms component with a monitor task + fsp_plms_WatchdogHeartbeat(). plms can only
 * monitor a process it launched, so plms (not slm) launches tl_rx; slm launches only tl_gw. One supervisor per process:
 * they cannot fight over tl_rx (vm/post_start.guard, case HANG, checks it).
 *
 * tl_rx only copies bytes into lib/tl_ring.h; it decodes nothing. The decoder (tl_gw -r) can be killed and restarted
 * without losing a byte, because the bytes it had not committed are still in the ring. Without -K, tl_rx creates the ring
 * afresh at start (an old object of the same name is unlinked first), so a restart of tl_rx loses whatever was in flight;
 * with -K a restarted tl_rx takes the ring over and only the bytes it had read but not stored are lost (none for
 * a replayed file, which continues at the consumed offset). After the end of a file it sets eof in the ring and waits (beating) instead of exiting, so a
 * supervisor does not restart it. Serial input errors are logged, published in the ring header (input_err, shown and alarmed
 * by tl_gw -r) and the port is reopened every second. A /dev path that cannot be opened at start (board not attached yet)
 * is treated as a serial port and retried, not as a fatal error.
 *
 * QNX API evidence (local doc library <qnx-doc-library>/, BlackBerry copyright, read only; pages are cited, not copied):
 *   shm_unlink       com.qnx.doc.neutrino.lib_ref/topic/s/shm_unlink.md
 *   shm_open         com.qnx.doc.neutrino.lib_ref/topic/s/shm_open.md ("/entry" -> /dev/shmem/entry)
 *   ftruncate        com.qnx.doc.neutrino.lib_ref/topic/f/ftruncate.md
 *   mmap             com.qnx.doc.neutrino.lib_ref/topic/m/mmap.md (MAP_SHARED, MAP_FAILED)
 *   tcsetattr        com.qnx.doc.neutrino.lib_ref/topic/t/tcsetattr.md
 *   tcgetattr        com.qnx.doc.neutrino.lib_ref/topic/t/tcgetattr.md
 *   tcflush          com.qnx.doc.neutrino.lib_ref/topic/t/tcflush.md (TCIFLUSH, once at the first open)
 *   cfsetispeed / cfsetospeed  com.qnx.doc.neutrino.lib_ref/topic/c/cfsetispeed.md, .../c/cfsetospeed.md
 *   isatty           com.qnx.doc.neutrino.lib_ref/topic/i/isatty.md
 *   IHFLOW / OHFLOW  com.qnx.doc.neutrino.lib_ref/topic/t/termios.md (QNX c_cflag hardware flow control bits)
 *   cfmakeraw        com.qnx.doc.neutrino.lib_ref/topic/c/cfmakeraw.md
 *   clock_gettime    com.qnx.doc.neutrino.lib_ref/topic/c/clock_gettime.md
 *   clock_nanosleep  com.qnx.doc.neutrino.lib_ref/topic/c/clock_nanosleep.md (TIMER_ABSTIME; returns the error number)
 *   usleep           com.qnx.doc.neutrino.lib_ref/topic/u/usleep.md
 *   lseek            com.qnx.doc.neutrino.lib_ref/topic/l/lseek.md (-K: continue a replayed file)
 *   fstat            com.qnx.doc.neutrino.lib_ref/topic/f/fstat.md (-K: the existing object's size)
 *   kill(pid, 0)     com.qnx.doc.neutrino.lib_ref/topic/k/kill.md (-K: is the earlier producer gone; ESRCH = no process)
 *   poll             com.qnx.doc.neutrino.lib_ref/topic/p/poll.md (FIFO input: wait for input with a timeout, then beat)
 *   S_ISREG          com.qnx.doc.neutrino.lib_ref/topic/s/stat_struct.md (a regular file continues at an offset; a FIFO not)
 *   termios VMIN/VTIME com.qnx.doc.neutrino.lib_ref/topic/t/termios.md (-h: a read returns after TIME tenths without a byte)
 *   fsp_plms_Connect com.qnx.doc.plms/topic/fsp_plms_connect.md (FSP_PLMS_SETUP_PROCESS_HB; NULL = the default instance;
 *                    link with -l plms)
 *   fsp_plms_WatchdogHeartbeat com.qnx.doc.plms/topic/fsp_plms_watchdogheartbeat.md (FSP_PLMS_STATUS_EOK)
 *   plms monitor task com.qnx.doc.plms/topic/monitor_task.md (only a process started by the main task's exec() may beat)
 *   C11 atomics in the ring: see lib/tl_ring.h
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <poll.h>
#include <signal.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <fsp/plms.h>

#include "tl_ring.h"
#include "tl_wake.h" /* the doorbell tl_gw sleeps on (sem_* pages cited there) */

/* A beat this long after the previous one rings the doorbell: the consumer may have marked the producer stale (TL_PRODUCER_FRESH_MS,
 * 750 ms, lib/tl_ring.h) and be asleep until its next deadline. Below that limit, so a beat that follows a gap almost as long
 * as the limit still wakes it (review 2026-12-09, finding 1 review). */
#define BEAT_GAP_RING_MS 600u

#define DEFAULT_SHM "/tl_ring"
#define DEFAULT_SIZE 65536u
#define TICK_NS 10000000L /* pacing tick: 10 ms */
#define RETRY_SECONDS 1
#define HB_NS 200000000LL /* -h: beat at most this often (the plms monitor interval is several times longer) */

static tl_ring_t g_ring;
static int g_ring_mine; /* this process is the ring's producer (created or took it over) */
static int g_beat_only; /* -K found the ring at eof: keep it mapped and beat into it, write nothing else (review 2026-12-09 finding 5) */
static fsp_plms_HandleType *g_plms; /* -h */
static int64_t g_hb_last;
static unsigned long g_hb_sent, g_hb_fail;

static int64_t now_ns(void);

/* One beat into the ring header (every call: the consumer reads "the producer runs its loop" from it, so a node that is
 * silent is told from a tl_rx that is hung) and, with -h, one heartbeat to plms if HB_NS has passed since the last one.
 * Called from every wait in the loop. */
static void hb(void)
{
    int64_t t;

    if (g_ring.h != NULL && (g_ring_mine || g_beat_only)) {
        static uint64_t last_beat_ms;
        uint64_t ms = (uint64_t)(now_ns() / 1000000);

        tl_ring_beat_at(&g_ring, ms); /* CLOCK_MONOTONIC, as tl_gw reads it */
        /* After a gap (this process was stopped or blocked) the consumer may have marked the producer dead and sleep
         * until a deadline: ring the doorbell so it sees the fresh beat now. Regular beats do
         * not ring: they would wake the consumer on a quiet line for nothing. */
        if (last_beat_ms != 0u && ms - last_beat_ms >= BEAT_GAP_RING_MS) {
            tl_wake_post(&g_ring);
        }
        last_beat_ms = ms;
    }
    if (g_plms == NULL) {
        return;
    }
    t = now_ns();
    if (t - g_hb_last < HB_NS) {
        return;
    }
    g_hb_last = t;
    if (fsp_plms_WatchdogHeartbeat(g_plms) == FSP_PLMS_STATUS_EOK) {
        g_hb_sent++;
    } else if (g_hb_fail++ == 0) {
        fprintf(stderr, "tl_rx: heartbeat refused by plms\n");
    }
}

/* sleep() that keeps beating (-h). */
static void hb_sleep_ms(unsigned ms)
{
    while (ms > 0) {
        unsigned step = (ms > 100u) ? 100u : ms;

        hb();
        usleep(step * 1000u);
        ms -= step;
    }
    hb();
}

/* Raw mode, 115200, hardware and software flow control off. The program only reads: nothing may go back to the board.
 * cfmakeraw clears IXON but not IXOFF (cfmakeraw.md), and with IXOFF on the driver sends STOP/START characters to the
 * board when its input buffer fills (termios.md: IXOFF, software input flow control), so both are cleared here.
 * cfmakeraw: com.qnx.doc.neutrino.lib_ref/topic/c/cfmakeraw.md   tcsetattr: com.qnx.doc.neutrino.lib_ref/topic/t/tcsetattr.md
 * IXON / IXOFF / IHFLOW / OHFLOW: com.qnx.doc.neutrino.lib_ref/topic/t/termios.md */
static int serial_setup(int fd, int timed)
{
    struct termios t;

    if (tcgetattr(fd, &t) != 0) {
        return -1;
    }
    cfmakeraw(&t);
    cfsetispeed(&t, B115200);
    cfsetospeed(&t, B115200);
    t.c_cflag |= (CLOCAL | CREAD);
    t.c_cflag &= ~(tcflag_t)(IHFLOW | OHFLOW);
    t.c_iflag &= ~(tcflag_t)(IXON | IXOFF);
    /* -h: MIN 0 TIME 5, a read returns after 0.5 s without a byte, so the loop beats on a quiet line; else block. */
    t.c_cc[VMIN] = timed ? 0 : 1;
    t.c_cc[VTIME] = timed ? 5 : 0;
    return tcsetattr(fd, TCSANOW, &t);
}

/* A producer pid that no longer exists. kill(pid, 0) sends no signal and fails with ESRCH if there is no such process
 * (com.qnx.doc.neutrino.lib_ref/topic/k/kill.md); EPERM means it exists. */
static int producer_gone(uint32_t pid)
{
    return pid == 0u || (kill((pid_t)pid, 0) != 0 && errno == ESRCH);
}

/* -K: take the mapped ring only from a producer that is gone (one producer at a time). The earlier tl_rx was stopped by
 * its supervisor, but it may not be reaped yet (a zombie still answers kill(pid, 0)), so wait up to TAKEOVER_POLLS x 50 ms
 * for it to disappear. A producer that stays alive keeps the ring: TL_RING_EBUSY (the caller then creates a new ring). */
#define TAKEOVER_POLLS 40
static int take_over_mapped(void *mem, size_t len, uint32_t size)
{
    uint32_t me = (uint32_t)getpid();
    uint32_t expected = 0u;
    uint32_t holder = 0u;
    int polls = 0;
    int rc;

    for (;;) {
        rc = tl_ring_reattach(&g_ring, mem, len, size, expected, me, &holder);
        if (rc != TL_RING_EBUSY) {
            return rc;
        }
        if (producer_gone(holder)) {
            expected = holder; /* the next try replaces it, unless another producer took the ring meanwhile */
            continue;
        }
        if (++polls > TAKEOVER_POLLS) {
            fprintf(stderr, "tl_rx: -K: producer %u still exists\n", (unsigned)holder);
            return TL_RING_EBUSY;
        }
        hb();
        usleep(50000); /* com.qnx.doc.neutrino.lib_ref/topic/u/usleep.md */
    }
}

/* -K: take over a ring an earlier tl_rx left (same name, same size, valid header). Returns 1 if taken; 0 if there is none
 * usable (no object, wrong size, unformatted or damaged header: then a new one is created); TAKE_BUSY if a producer that
 * still exists holds it, TAKE_EOF if its producer had finished its input. In both of those a consumer may hold the ring,
 * and creating a new object under the same name would leave it reading a ring nobody writes (tl_gw -r maps it once), so
 * the caller does not create one (review 2026-12-08). */
#define TAKE_BUSY (-1)
#define TAKE_EOF 2
static int ring_take_over(const char *name, uint32_t size)
{
    size_t len = tl_ring_mem_size(size);
    struct stat st;
    void *mem;
    int rc;
    int fd = shm_open(name, O_RDWR, 0);

    if (fd < 0) {
        return 0;
    }
    if (fstat(fd, &st) != 0 || st.st_size != (off_t)len) {
        close(fd);
        return 0;
    }
    mem = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (mem == MAP_FAILED) {
        return 0;
    }
    rc = take_over_mapped(mem, len, size);
    if (rc == TL_RING_EEOF && tl_ring_attach(&g_ring, mem, len) == TL_RING_OK) {
        /* The earlier producer finished the input. A consumer that has not yet seen eof judges the producer by its beat, so
         * keep the mapping and keep beating (the beat, and the doorbell after a gap, are all that is written; the ring and its owner stay as they are). */
        g_beat_only = 1;
        return TAKE_EOF;
    }
    if (rc != TL_RING_OK) {
        munmap(mem, len); /* com.qnx.doc.neutrino.lib_ref/topic/m/munmap.md */
        if (rc == TL_RING_EBUSY) {
            return TAKE_BUSY;
        }
        if (rc == TL_RING_EEOF) {
            return TAKE_EOF;
        }
        fprintf(stderr, "tl_rx: -K: ring %s not usable (%d), creating a new one\n", name, rc);
        return 0;
    }
    g_ring_mine = 1;
    /* A producer killed between format and tl_wake_init left no doorbell: set it up now (no consumer touches the semaphore
     * before wake_ready). Then ring once, so a sleeping consumer re-reads the header at once. */
    if (!tl_wake_ready(&g_ring)) {
        int wrc = tl_wake_init(&g_ring);

        if (wrc == EINPROGRESS) {
            fprintf(stderr, "tl_rx: ring doorbell: an earlier producer died while setting it up; not initialised again "
                            "(tl_gw stays on the short sleep)\n");
        } else if (wrc != 0) {
            fprintf(stderr, "tl_rx: ring doorbell: %s (tl_gw falls back to a short sleep)\n", strerror(wrc));
        }
    }
    tl_wake_post(&g_ring);
    return 1;
}

/* Create the shared memory object and format an empty ring in it. */
static int ring_create(const char *name, uint32_t size)
{
    size_t len = tl_ring_mem_size(size);
    void *mem;
    int fd;

    /* shm_unlink: com.qnx.doc.neutrino.lib_ref/topic/s/shm_unlink.md. A ring left by an earlier tl_rx is not reused: its
     * consumer state belongs to a stream that is gone. */
    if (shm_unlink(name) != 0 && errno != ENOENT) {
        fprintf(stderr, "tl_rx: shm_unlink %s: %s\n", name, strerror(errno));
    }
    /* shm_open: com.qnx.doc.neutrino.lib_ref/topic/s/shm_open.md (O_CREAT | O_EXCL: this process creates it) */
    fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
        fprintf(stderr, "tl_rx: shm_open %s: %s\n", name, strerror(errno));
        return -1;
    }
    /* ftruncate: com.qnx.doc.neutrino.lib_ref/topic/f/ftruncate.md (sets the object's size; new bytes read as 0) */
    if (ftruncate(fd, (off_t)len) != 0) {
        fprintf(stderr, "tl_rx: ftruncate: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    /* mmap: com.qnx.doc.neutrino.lib_ref/topic/m/mmap.md */
    mem = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd); /* the mapping stays valid */
    if (mem == MAP_FAILED) {
        fprintf(stderr, "tl_rx: mmap: %s\n", strerror(errno));
        return -1;
    }
    /* magic is stored last (release), so a consumer that attaches early sees an unformatted ring and retries */
    if (tl_ring_format(&g_ring, mem, len, size) != TL_RING_OK) {
        fprintf(stderr, "tl_rx: bad ring size %u\n", (unsigned)size);
        return -1;
    }
    /* The doorbell is set up once, by the producer that formats the ring; a producer that takes the ring over keeps it. */
    {
        int rc = tl_wake_init(&g_ring);

        if (rc != 0) {
            fprintf(stderr, "tl_rx: ring doorbell: %s (tl_gw falls back to a short sleep)\n", strerror(rc));
        }
    }
    tl_ring_set_producer(&g_ring, (uint32_t)getpid());
    g_ring_mine = 1;
    return 0;
}

static int64_t now_ns(void)
{
    struct timespec ts;

    /* clock_gettime: com.qnx.doc.neutrino.lib_ref/topic/c/clock_gettime.md */
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static void sleep_until(int64_t t)
{
    struct timespec ts;
    int rc;

    ts.tv_sec = (time_t)(t / 1000000000);
    ts.tv_nsec = (long)(t % 1000000000);
    /* clock_nanosleep: com.qnx.doc.neutrino.lib_ref/topic/c/clock_nanosleep.md (absolute, returns the error number) */
    do {
        rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
    } while (rc == EINTR);
}

/* Replay a regular file or read a FIFO. rate 0: wait for room in the ring; otherwise feed rate bytes per second and never
 * wait. A FIFO (pipe) can stay quiet for any time, so it is read only after poll() says there is input, with a timeout of
 * HB_POLL_MS, and every wake beats: a quiet writer is not a hang (review 2026-12-08).
 * poll: com.qnx.doc.neutrino.lib_ref/topic/p/poll.md (timeout in ms; POLLHUP may come with POLLIN) */
#define HB_POLL_MS 100
static int replay_file(int fd, unsigned long rate, int is_reg)
{
    uint8_t buf[4096];
    uint64_t sent = 0;
    int64_t t0 = now_ns();
    int64_t tick = t0;

    for (;;) {
        size_t want = sizeof buf;
        ssize_t n;

        hb();
        if (rate > 0) {
            uint64_t due = (uint64_t)((double)(now_ns() - t0) * (double)rate / 1e9);
            if (due <= sent) {
                tick += TICK_NS;
                sleep_until(tick);
                continue;
            }
            if (due - sent < want) {
                want = (size_t)(due - sent);
            }
        } else {
            size_t room = tl_ring_free(&g_ring);
            if (room == 0) {
                usleep(10000); /* com.qnx.doc.neutrino.lib_ref/topic/u/usleep.md */
                continue;
            }
            if (room < want) {
                want = room;
            }
        }
        if (!is_reg) {
            struct pollfd pfd;
            int pr;

            pfd.fd = fd;
            pfd.events = POLLIN;
            pfd.revents = 0;
            pr = poll(&pfd, 1, HB_POLL_MS);
            if (pr < 0 && errno != EINTR) {
                return -1;
            }
            if (pr <= 0) {
                continue; /* quiet writer (or EINTR): beat and wait again */
            }
        }
        n = read(fd, buf, want);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return 0;
        }
        tl_ring_write(&g_ring, buf, (size_t)n); /* with -P a full ring drops and counts (overruns) */
        tl_wake_post(&g_ring);
        sent += (uint64_t)n;
    }
}

/* Log an input failure once per outage and publish it in the ring header. */
static void input_failed(const char *what, const char *path, int err)
{
    if (tl_ring_input_err(&g_ring) == 0) {
        fprintf(stderr, "tl_rx: %s %s: %s\n", what, path, strerror(err));
    }
    tl_ring_set_input_err(&g_ring, err);
    tl_wake_post(&g_ring);
}

static void serial_loop(const char *path)
{
    uint8_t buf[4096];
    int flushed = 0;
    int timed = 1; /* always (review 2026-12-08): a quiet line must not stop the beats the guard reads (lib/tl_ring.h
                    * producer_beat), with or without -h */

    for (;;) {
        int fd = open(path, O_RDONLY | O_NOCTTY);
        unsigned quick = 0;

        if (fd < 0) {
            input_failed("open", path, errno);
            hb_sleep_ms(RETRY_SECONDS * 1000u);
            continue;
        }
        if (serial_setup(fd, timed) != 0) {
            input_failed("serial setup", path, errno);
            close(fd);
            hb_sleep_ms(RETRY_SECONDS * 1000u);
            continue;
        }
        if (!flushed) {
            /* First open only: discard what the driver buffered before this program owned the port (received under
             * whatever settings the port had at boot, possibly cut short by a full buffer). The decoder then starts at
             * the next frame delimiter. A reopen after an input error keeps its bytes: they arrived in raw mode.
             * tcflush (TCIFLUSH): com.qnx.doc.neutrino.lib_ref/topic/t/tcflush.md */
            if (tcflush(fd, TCIFLUSH) != 0) {
                fprintf(stderr, "tl_rx: tcflush %s: %s\n", path, strerror(errno));
            }
            flushed = 1;
        }
        for (;;) {
            int64_t t0 = now_ns();
            ssize_t n;

            hb();
            n = read(fd, buf, sizeof buf);
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n == 0 && timed) {
                /* With MIN 0 TIME 5 a quiet line returns 0 after 0.5 s: not a failure. Three zero reads in a row that came
                 * back in under 400 ms are end of file from a hung-up device (as tl_gw -i). */
                if (now_ns() - t0 >= 400000000LL) {
                    quick = 0;
                    continue;
                }
                if (++quick < 3u) {
                    continue;
                }
            }
            if (n <= 0) {
                input_failed("read", path, n == 0 ? EIO : errno); /* a serial line has no end of file: EIO for a hangup */
                break;
            }
            quick = 0;
            if (tl_ring_input_err(&g_ring) != 0) {
                tl_ring_set_input_err(&g_ring, 0);
            }
            tl_ring_write(&g_ring, buf, (size_t)n);
            tl_wake_post(&g_ring);
        }
        close(fd);
        hb_sleep_ms(RETRY_SECONDS * 1000u);
    }
}

static int usage(const char *prog)
{
    fprintf(stderr, "usage: %s -i <path> [-o <shm name>] [-s <bytes>] [-P <bytes per second>] [-K] [-h]\n", prog);
    return 2;
}

int main(int argc, char **argv)
{
    const char *input = NULL;
    const char *shm = DEFAULT_SHM;
    unsigned long size = DEFAULT_SIZE;
    unsigned long rate = 0;
    char *end;
    int opt;
    int fd;
    int keep = 0, heartbeat = 0, taken = 0, is_reg = 1;

    while ((opt = getopt(argc, argv, "i:o:s:P:Kh")) != -1) {
        switch (opt) {
        case 'i':
            input = optarg;
            break;
        case 'o':
            shm = optarg;
            break;
        case 's':
            errno = 0;
            size = strtoul(optarg, &end, 10);
            if (errno != 0 || end == optarg || *end != '\0' || size > (1ul << 30) || tl_ring_mem_size((uint32_t)size) == 0) {
                return usage(argv[0]);
            }
            break;
        case 'P':
            errno = 0;
            rate = strtoul(optarg, &end, 10);
            if (errno != 0 || end == optarg || *end != '\0' || rate == 0 || rate > 100000000ul) {
                return usage(argv[0]);
            }
            break;
        case 'K':
            keep = 1;
            break;
        case 'h':
            heartbeat = 1;
            break;
        default:
            return usage(argv[0]);
        }
    }
    if (input == NULL) {
        return usage(argv[0]);
    }
    if (heartbeat) {
        g_plms = fsp_plms_Connect(NULL, FSP_PLMS_SETUP_PROCESS_HB);
        if (g_plms == NULL) {
            fprintf(stderr, "tl_rx: -h: fsp_plms_Connect: %s\n", strerror(errno));
            return 1;
        }
        hb();
    }
    if (keep) {
        taken = ring_take_over(shm, (uint32_t)size);
        if (taken == TAKE_BUSY) {
            fprintf(stderr, "tl_rx: -K: ring %s still has a live producer; not replacing it\n", shm);
            return 1; /* the supervisor may start us again; one producer at a time */
        }
        if (taken == TAKE_EOF) {
            /* The earlier producer finished the input: nothing to continue, and the consumer must keep its ring. Stay alive
             * and beat (into the ring: g_beat_only; to plms with -h), like a tl_rx that reached the end itself, so neither
             * the supervisor restarts us again nor a consumer that has not yet seen eof marks the producer dead. */
            fprintf(stderr, "tl_rx: -K: pid=%ld ring %s is at eof; nothing to continue\n", (long)getpid(), shm);
            for (;;) {
                hb_sleep_ms(1000u);
            }
        }
    }
    if (!taken && ring_create(shm, (uint32_t)size) != 0) {
        return 1;
    }
    /* One line per start, for the VM case: a restart under plms shows taken=1 and the producer restart count. */
    fprintf(stderr, "tl_rx: start pid=%ld ring=%s taken=%d producer_restarts=%u consumed=%llu heartbeat=%d\n", (long)getpid(),
            shm, taken, (unsigned)tl_ring_producer_restarts(&g_ring), (unsigned long long)tl_ring_consumed(&g_ring),
            heartbeat);

    fd = open(input, O_RDONLY | O_NOCTTY);
    if ((fd >= 0 && isatty(fd)) || (fd < 0 && strncmp(input, "/dev/", 5) == 0)) {
        if (fd >= 0) {
            close(fd);
        }
        if (rate > 0) {
            fprintf(stderr, "tl_rx: -P is for file replay only, ignored on %s\n", input);
        }
        serial_loop(input); /* never returns */
    }
    if (fd < 0) {
        fprintf(stderr, "tl_rx: open %s: %s\n", input, strerror(errno));
        return 1;
    }
    {
        struct stat st;

        is_reg = (fstat(fd, &st) == 0 && S_ISREG(st.st_mode)); /* stat_struct.md: S_ISREG */
    }
    /* A regular file continues at the consumed offset; a FIFO has no offset (its writer simply goes on). */
    if (taken && is_reg && lseek(fd, (off_t)tl_ring_consumed(&g_ring), SEEK_SET) < 0) {
        fprintf(stderr, "tl_rx: lseek %s: %s\n", input, strerror(errno));
        return 1;
    }
    if (replay_file(fd, rate, is_reg) != 0) {
        fprintf(stderr, "tl_rx: read %s: %s\n", input, strerror(errno));
    }
    close(fd);
    tl_ring_set_eof(&g_ring);
    tl_wake_post(&g_ring);
    fprintf(stderr, "tl_rx: eof write_pos=%llu overruns=%llu overrun_bytes=%llu\n",
            (unsigned long long)tl_ring_write_pos(&g_ring), (unsigned long long)tl_ring_overruns(&g_ring),
            (unsigned long long)tl_ring_overrun_bytes(&g_ring));
    for (;;) {
        hb_sleep_ms(1000u); /* a finished file is not a hang: stay alive (the ring stays owned) and keep beating */
    }
}
