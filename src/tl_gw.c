/*
 * tl_gw - /dev/tl resource manager (QNX 8.0). QNX program, may use QNX headers.
 *
 *   tl_gw (-i <path> | -r <shm name>) [-n <name>] [-D <seconds>] [-F <n>] [-S <seconds>] [-W <downlink>] [-G <prio>]
 *         [-g <gid>]
 *     -i <path>     input: a serial device (/dev/serN, set raw, 115200 8N1) or a regular file (replayed as fast as it reads)
 *     -r <shm>      input: the shared memory ring written by tl_rx (for example /tl_ring); see "Ring mode" below
 *     -n <name>     name to attach in the path space (default /dev/tl)
 *     -D <seconds>  wait this long after attaching the name before the input is opened (lets a client arm a notification)
 *     -F <n>        fault injection, file replay only (ignored with a warning on a serial device): XOR the third byte after
 *                   the n-th 0x00 byte of the input with 0x5A. That byte is the record's type byte, so exactly one frame
 *                   fails its CRC (and the next good frame reports the sequence gap it leaves).
 *     -S <seconds>  input stall threshold (default 2, 0 = off): see "Input stall" below
 *     -W <path>     the guard's downlink: the serial port (or, in the VM, a FIFO to tl_fakenode) the guard writes approved
 *                   command frames to, opened O_WRONLY by the guard thread only (retried every second). Without -W the
 *                   guard still judges proposals, and every one the envelope allows is rejected as rej_no_downlink.
 *     -G <prio>     the guard thread's fixed SCHED_FIFO priority (default 71; above the unprivileged maximum,
 *                   63 by default and 10 in this project's VM image (procnto -P 11), needs PROCMGR_AID_PRIORITY: root)
 *     -g <gid>      the group allowed to propose on the command name <name>_cmd (mode 0220 with this group: root and that
 *                   group may open it for writing, which the propose devctl requires; nobody may open it for reading);
 *                   without -g it is 0200 (only root can propose). The status name <name> is always 0444: nobody but root
 *                   can open it for writing (least privilege: tl_policy reads <name> and proposes on
 *                   <name>_cmd, and its self-test shows open_tl_wr=EACCES).
 *
 * Guard (contract docs/command-channel.md, envelope in lib/tl_cmd.h):
 * tl_policy PROPOSES a node command with devctl(TL_DCMD_PROPOSE) on the command name <name>_cmd (src/tl_dcmd.h). A resource manager serves a
 * message at the client's priority, so the devctl handler only checks the message shape and the write open, and queues
 * the proposal (16 slots; a full queue rejects it with EAGAIN and counts rej_queue_full). The guard thread, at its own
 * fixed priority -G, takes each proposal, checks it against the envelope (opcode, argument range, one command per 2 s,
 * safe_mode once per 10 s, reboot only while the node is silent (input_stall=1) and no gateway path fault is still
 * active (input_err, a ring overrun in progress; a past error incident or overrun no longer counts once the node is
 * silent, and never a battery alarm bit: lib/tl_monitor.h tl_other_alarm_latched, design decisions 2026-12-08 22:30 and
 * 2026-12-09 00:55), once per 60 s),
 * and writes only an accepted command, behind a lone 0x00, to the downlink. Acks
 * (type 0x07) come in with the uplink frames: the decoder thread hands them to the guard by cmd_seq. No ack in 500 ms:
 * resent with the same cmd_seq, twice; then one node_unresponsive alarm (counted in alarms= and notified). A boot frame
 * with reset cause software completes a reboot whose ack was lost. Every verdict is counted on the line and logged on
 * stderr (queue-full rejections, decided in the devctl handler, are counted only). cmd_written / frames_written count frames
 * the downlink took (after the write), so "only approved frames are written" is checked against the node: the fake node
 * counts the command frames it received and must report exactly frames_written, with accepted = cmd_written + write_err.
 * write_err= counts commands ended by a refused write (no node_unresponsive alarm: the node was not asked).
 * The line gains, after input_stall: guard=<on|off> proposals= accepted= cmd_written= frames_written= write_err= acked=
 * ack_not_applied= acks_stale= retries= node_unresponsive= reboots_seen= rej_<reason>= (one per lib/tl_cmd.h verdict)
 * devctl_bad= node_mode= node_period_ms= node_rx_bad= (from the last ack, -1 before one) last_verdict=<op>:<verdict>
 * rx_restarts= (ring mode: producers that took the ring over after a tl_rx restart; 0 with -i).
 *
 * Guard state across a restart (ring mode only): the guard thread saves its state (lib/tl_cmd.h
 * tl_guard_ckpt_t: cooldowns, counters incl. the per-verdict rejections and node_unresponsive, next cmd_seq) into the ring's
 * side slot (lib/tl_ring.h tl_ring_side_save) whenever it changed, under g_gmx and BEFORE a command frame is written, so
 * a kill at any point never loses an accepted command's cooldown. A restarted tl_gw restores it when it takes the ring,
 * before its guard decides any proposal (the guard thread waits for that), and alarms= continues with the saved
 * node_unresponsive count. A command in flight at the kill IS resumed (lib/tl_cmd.h tl_guard_restore): the same cmd_seq
 * stays awaited, so the node's ack still matches; a lost ack gives the usual resends, which the node answers as a
 * duplicate, and a reboot is resent only if the reboot rule still holds. inflight_dropped= counts only the commands that
 * could not be resumed: one with an impossible opcode, or one found in the older copy of the saved state. Proposals that
 * arrive before the restore (the ring not mapped or still held) wait in the queue and are decided after it. Known window
 * (code review): a kill after a command's frame was written but before the save that follows it leaves that frame
 * uncounted in cmd_written/frames_written; the restarted guard still awaits the same cmd_seq, so the node's ack completes
 * the command (its cooldown holds: it was saved before the write). If the current copy
 * of the saved state is corrupt the previous copy is used with every cooldown in full and cmd_seq moved ahead
 * (lib/tl_cmd.h tl_guard_distrust); if both are, every cooldown starts in full from the restart (tl_guard_assume_recent).
 * The state lives in the ring, which tl_rx owns: a tl_rx restarted WITHOUT -K formats a new ring and the saved state is
 * gone (guard_restore=none, no cooldowns); only a tl_gw restart, or a tl_rx take-over (-K), keeps it. The restarted decoder re-reads the ring from its last commit, so an ack of the
 * killed instance's command may be decoded again: it matches nothing in flight and counts in acks_stale, and node_mode /
 * node_period_ms / node_rx_bad stay -1 until the next ack. The line ends with guard_resumes= inflight_dropped=
 * guard_restore=<none|ok|previous|lost> (none: nothing saved in this ring yet) guard_save_err= (saves refused; 0 with
 * the fixed size). With -i (no ring) a restart starts the guard from zero.
 *
 * Battery: a valid battery frame (type 0x03, docs/tl-proto-v1.md) is decoded by lib/tl_monitor.h. Each
 * alarm bit that goes from 0 to 1 counts one alarm (alarms=, the same input notification as every other alarm); the
 * state is in the checkpoint, so a restarted consumer does not raise the same edge again. The line ends with
 * bat_frames= bat_mv= bat_ma= bat_soc= bat_temp_cdeg= bat_alarm_bits=0x.... bat_alarm_edges= bat_bad= (bat_bad: battery
 * frames with a wrong payload length; the value fields are 0 until the first valid one). Then (board guard, run 5)
 * last_cmd_seq= (cmd_seq of the last command this instance accepted, -1 before one) last_ack_seq= last_ack_status= (the
 * last ack matched to a command in flight: its cmd_seq and status 0 applied / 1 unknown opcode / 2 bad arg / 3 duplicate,
 * -1 before one) alarm_latched=<0|1> (the guard's "another alarm latched" for the reboot rule, as it would judge now: an
 * active path fault only, input_err or a ring overrun in progress) bat_stale=<0|1> (design decision 2026-12-08 22:30: the bat_* values are the node's last report and the node is
 * silent now, input_stall=1 or input_err != 0; lib/tl_monitor.h tl_battery_stale). The overrun latch is not checkpointed
 * (it only covers an overrun still draining; lib/tl_monitor.h tl_overrun_latch_t says why a restart needs no copy).
 * Last field: cmd_inflight=<none | <op>:<cmd_seq>:<sends so far>> (the command the guard is waiting on, for the operator
 * view src/tl_dash.c; sends 0 = accepted, its first frame not yet written).
 * devctl(TL_DCMD_BATTERY) on the
 * status name returns the same state as a struct (src/tl_dcmd.h). The node's battery values are a synthetic replay.
 *
 * Input stall (both modes): while the input is fine (input_err=0) but no byte arrives for more than -S seconds, the line
 * shows input_stall=1, one alarm is counted and armed clients are notified (lib/tl_monitor.h tl_stall_*, tl_monitor_stall);
 * the next byte sets input_stall=0 again (no alarm). A stall that lasts goes on being one alarm. With -i on a serial device
 * the read returns after 0.5 s without a byte (termios MIN 0, TIME 5, below), so the check runs at least every 0.5 s of
 * quiet; a regular file never pauses. With -r the consumer sleeps on the ring's doorbell (src/tl_wake.h) and wakes at the
 * stall deadline (lib/tl_monitor.h tl_stall_due) if no byte came first. The stall alarm is counted
 * in the checkpoint's alarms; input_stall itself is not, so a restarted ring consumer starts with input_stall=0 and counts
 * the gap from its own start. Time: clock_gettime(CLOCK_MONOTONIC).
 *
 * An input thread feeds every byte to lib/tl_monitor.h (decoder, start-up sync, alarm incidents) and publishes the counters,
 * an eof flag and input_err under the attribute lock. Reading the attached name returns one text line (see format_stats()), so
 * `cat /dev/tl` prints the counters and ends. Each open file keeps its own copy of the line, taken when it reads at offset 0.
 *
 * Input failures are not end of input: eof=1 means only that a regular file was replayed to its end. A failed open, serial
 * setup or read set input_err=<errno>, count one alarm per outage and notify armed clients. A serial read that returns 0
 * after about 0.5 s is the read timeout (input stall check); one that returns 0 in under 400 ms, three times in a row, is end
 * of file from a hung-up device: input_err=EIO (lib/tl_monitor.h tl_quiet_*). Failed opens and serial inputs are retried every second; input_err returns to 0 when data
 * arrives again. A read error on a regular file is not retried (a replay would count the frames twice).
 *
 * The line also carries first_seq / last_seq (sequence numbers of the first and the latest frame this
 * instance decoded, -1 before the first frame) and pid (this process, getpid(), POSIX), so a supervisor restart can be seen
 * (pid changes) and the frames lost across it computed (first_seq of the new instance - last_seq of the old one - 1, mod 2^16).
 *
 * Start-up sync: after the input is opened (serial device or file), bytes are discarded up to and including the first 0x00
 * delimiter without being fed to the decoder, so a partial frame at the start (bytes buffered by the serial driver while no
 * reader ran, or line garbage from before tcsetattr) never counts as an error. Nothing is flushed on open, so the frames the
 * driver buffered during a supervisor restart are kept. The discarded bytes are counted in sync_discarded= on the line.
 * Fault injection (-F) counts 0x00 bytes on the raw input, before the sync step.
 *
 * Alarms: an alarm is a new input outage (above) or a new error incident (lib/tl_monitor.c). When a feed increases any err_* counter or seq_lost / seq_unexpected and the
 * decoder is not already inside an error incident, alarms is incremented; the incident ends with the next frame that decodes
 * without any counter increase. So one corrupted frame (err_crc + the seq_lost of the gap it leaves) is one alarm. An
 * incident that starts with a frame error raises its alarm at the next valid frame, not at once: if that frame is a sender
 * restart (below), the error was the frame the reset cut and it is folded into the restart's one alarm. A held alarm is
 * also raised at the end of a file, at an input failure and, in ring mode, after 500 ms without new bytes. After each
 * input chunk that raised alarms, iofunc_notify_trigger() delivers the event of every client armed with ionotify() for input.
 *
 * Ring mode (-r): tl_rx owns the port and copies bytes into a ring (lib/tl_ring.h); this process only decodes. After every
 * 0x00 (and, without a 0x00, at least every quarter ring while no partial frame is held, so line noise cannot stop the commit
 * position) it commits a checkpoint into the ring: the stream position after that byte and every counter (lib/tl_monitor.h
 * tl_monitor_ckpt_t). Only one consumer may use a ring: an instance claims it (owner pid in the header) and waits, with
 * input_err=EBUSY, while another live tl_gw holds it. New overruns (tl_rx dropped bytes) raise an alarm, and so does a
 * checkpoint that cannot be used (the totals then restart from 0). A restarted instance resumes from the checkpoint, so it
 * continues the same totals, needs no start-up sync, and keeps the sequence reference (a gap across the restart would show
 * as seq_lost). Bytes decoded after the last checkpoint are decoded again by the next instance and counted once. Until the
 * ring exists and is formatted, input_err is set (one alarm) and the attach is retried every second. After that, input_err
 * follows tl_rx's input state from the ring header (a port outage raises one alarm and notifies, as with -i). The line then also
 * reports overruns= (tl_rx writes that dropped bytes because the ring was full) and restarts_resumed= (instances that
 * resumed from a checkpoint); both are 0 with -i. eof=1 means tl_rx finished a file and every byte has been decoded.
 *
 * Sender restarts (both modes): a hello frame (docs/tl-proto-v1.md), or a boot frame with no hello just before it (the hello
 * was lost), is the board's restart. The decoder takes it as the new sequence reference (no seq_lost), the line counts it in
 * sender_restarts=, and each restart raises exactly one alarm (pulse): a hello's at the next frame attempt, normally the
 * boot frame, a boot frame's at once. The boot frame's reset cause and previous-boot fault flag are shown as reset_cause= (pin,
 * software, brownout, poweron, watchdog joined by '+', none, or - before a boot frame) and prev_fault= (0, 1, or -).
 *
 * QNX API evidence (local doc library <qnx-doc-library>/, BlackBerry copyright, read only; pages are cited, not copied):
 *   dispatch_create        com.qnx.doc.neutrino.lib_ref/topic/d/dispatch_create.md
 *   iofunc_func_init       com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_func_init.md
 *   iofunc_attr_init       com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_attr_init.md
 *   resmgr_attach          com.qnx.doc.neutrino.getting_started/topic/s1_resmgr_resmgr_attach.md
 *   resmgr_context_alloc   com.qnx.doc.neutrino.lib_ref/topic/r/resmgr_context_alloc.md
 *   resmgr_block           com.qnx.doc.neutrino.lib_ref/topic/r/resmgr_block.md
 *   resmgr_handler         com.qnx.doc.neutrino.lib_ref/topic/r/resmgr_handler.md
 *   iofunc_read_verify     com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_read_verify.md
 *   _IO_READ handling and _IO_SET_READ_NBYTES   com.qnx.doc.neutrino.resmgr/topic/read_write_Sample_IO_READ.md
 *   resmgr_msgreply        com.qnx.doc.neutrino.lib_ref/topic/r/resmgr_msgreply.md
 *   MsgReply               com.qnx.doc.neutrino.lib_ref/topic/m/msgreply.md
 *   tcsetattr              com.qnx.doc.neutrino.lib_ref/topic/t/tcsetattr.md
 *   c_cc[VMIN] / c_cc[VTIME]  com.qnx.doc.neutrino.lib_ref/topic/t/termios.md (MIN and TIME members); their meaning in raw
 *                          mode (MIN 0, TIME T: return when at least one byte is available or T * 0.1 s has expired) is
 *                          described in the table of com.qnx.doc.neutrino.lib_ref/topic/r/readcond.md (a zero timeout there
 *                          means the termios MIN and TIME rules apply); readcond() itself is not called
 *   clock_gettime          com.qnx.doc.neutrino.lib_ref/topic/c/clock_gettime.md (CLOCK_MONOTONIC; as in src/tl_rx.c)
 *   cfmakeraw              com.qnx.doc.neutrino.lib_ref/topic/c/cfmakeraw.md
 *   pthread_create         com.qnx.doc.neutrino.lib_ref/topic/p/pthread_create.md
 *   poll                   com.qnx.doc.neutrino.lib_ref/topic/p/poll.md (bounded downlink write: POLLOUT, timeout)
 *   isatty                 com.qnx.doc.neutrino.lib_ref/topic/i/isatty.md (a serial downlink is set raw by the guard)
 *   _IO_NOTIFY handling    com.qnx.doc.neutrino.resmgr/topic/messages_Sample_IO_NOTIFY.md
 *   iofunc_notify          com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_notify.md
 *   iofunc_notify_trigger  com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_notify_trigger.md
 *   iofunc_notify_remove   com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_notify_remove.md
 *   iofunc_attr_lock       com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_attr_lock.md
 *   iofunc_attr_unlock     com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_attr_unlock.md
 *   iofunc_close_ocb_default  com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_close_ocb_default.md
 *   iofunc_mount_init      com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_mount_init.md
 *   iofunc_mount_t, iofunc_funcs_t (ocb_calloc / ocb_free)  com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_mount_t.md
 *   Extended OCB           com.qnx.doc.neutrino.resmgr/topic/extend_ExtendingOCBstructures.md
 *   shm_open               com.qnx.doc.neutrino.lib_ref/topic/s/shm_open.md
 *   fstat                  com.qnx.doc.neutrino.lib_ref/topic/f/fstat.md
 *   mmap / munmap          com.qnx.doc.neutrino.lib_ref/topic/m/mmap.md, com.qnx.doc.neutrino.lib_ref/topic/m/munmap.md
 *   usleep                 com.qnx.doc.neutrino.lib_ref/topic/u/usleep.md
 *   kill (sig 0)           com.qnx.doc.neutrino.lib_ref/topic/k/kill.md
 *   C11 atomics (ring)     see lib/tl_ring.h
 * Guard:
 *   _IO_DEVCTL handling    com.qnx.doc.neutrino.resmgr/topic/messages_Sample_IO_DEVCTL.md (iofunc_devctl_default first,
 *                          _IO_INPUT_PAYLOAD, reply with _RESMGR_PTR); com.qnx.doc.neutrino.resmgr/topic/messages_HANDLING_devctl.md
 *   iofunc_devctl_default  com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_devctl_default.md (_RESMGR_DEFAULT for our command)
 *   ocb ioflag             com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_ocb_t.md (_IO_FLAG_WR = opened for writing)
 *   _msg_info msglen       com.qnx.doc.neutrino.lib_ref/topic/m/_msg_info.md (bytes received)
 *   iofunc_attr_init mode  com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_attr_init.md (mode; uid/gid fields of iofunc_attr_t)
 *   pthread_attr_setinheritsched / setschedpolicy / setschedparam
 *                          com.qnx.doc.neutrino.lib_ref/topic/p/pthread_attr_setinheritsched.md,
 *                          com.qnx.doc.neutrino.lib_ref/topic/p/pthread_attr_setschedpolicy.md,
 *                          com.qnx.doc.neutrino.lib_ref/topic/p/pthread_attr_setschedparam.md (explicit SCHED_FIFO priority)
 * Security policy (write opens of the two names, see secpol_setup and io_open below):
 *   connect function table com.qnx.doc.neutrino.lib_ref/topic/r/resmgr_connect_funcs_t.md (open: handles _IO_CONNECT,
 *                          default iofunc_open_default), com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_open_default.md
 *   connect message ioflag com.qnx.doc.neutrino.lib_ref/topic/i/_io_connect.md;  ctp->info:
 *                          com.qnx.doc.neutrino.lib_ref/topic/r/resmgr_context_t.md
 *   ctp->size, ctp->offset, ctp->msg_max_size (length checks of a devctl and room for its reply, combine messages)
 *                          com.qnx.doc.neutrino.lib_ref/topic/r/resmgr_context_t.md,
 *                          com.qnx.doc.security.system/topic/manual/write_resource_manager.md
 *   _IO_OPENFD handler     com.qnx.doc.neutrino.lib_ref/topic/r/resmgr_io_funcs_t.md (openfd position, default
 *                          iofunc_openfd_default), com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_openfd.md (io_openfd_t,
 *                          i.ioflag), com.qnx.doc.neutrino.lib_ref/topic/o/openfd.md (the mode asked for must be equal
 *                          to or more restrictive than that of the source fd, else EACCES)
 *   secpol_get_policy_id   com.qnx.doc.security.system/topic/secpol_get_policy_id.md (0 = no policy pushed)
 *   secpol_get_permission  com.qnx.doc.security.system/topic/secpol_get_permission.md (SECPOL_PERM_STRICT:
 *                          com.qnx.doc.security.system/topic/secpol_get_permission_flags_e.md)
 *   secpol_get_type_id     com.qnx.doc.security.system/topic/secpol_get_type_id.md
 *   secpol_check_permission com.qnx.doc.security.system/topic/secpol_check_permission.md; checking by operation and
 *                          object type: com.qnx.doc.security.system/topic/manual/restrict_permissions_by_object.md;
 *                          custom classes: com.qnx.doc.security.system/topic/manual/secpol_language.md
 *   Priority range         com.qnx.doc.neutrino.prog/topic/overview_Priority_range.md (above the unprivileged
 *                          maximum, procnto -P: PROCMGR_AID_PRIORITY)
 *   pthread_mutex_lock     com.qnx.doc.neutrino.lib_ref/topic/p/pthread_mutex_lock.md
 *   pthread_condattr_init / setclock  com.qnx.doc.neutrino.lib_ref/topic/p/pthread_condattr_init.md,
 *                          com.qnx.doc.neutrino.lib_ref/topic/p/pthread_condattr_setclock.md (CLOCK_MONOTONIC)
 *   pthread_cond_timedwait com.qnx.doc.neutrino.lib_ref/topic/p/pthread_cond_timedwait.md (absolute time, ETIMEDOUT)
 *   pthread_cond_wait      com.qnx.doc.neutrino.lib_ref/topic/p/pthread_cond_wait.md (guard idle: no timeout)
 *   sem_clockwait / sem_post / sem_init (ring doorbell)  cited in src/tl_wake.h
 *   pthread_cond_signal    com.qnx.doc.neutrino.lib_ref/topic/p/pthread_cond_signal.md
 *   _exit / sleep          com.qnx.doc.neutrino.lib_ref/topic/e/_exit.md, .../s/sleep.md (a displaced consumer stops without atexit work;
 *                          the idle wait after eof)
 *   fcntl (O_NONBLOCK off) com.qnx.doc.neutrino.lib_ref/topic/f/fcntl.md;  open O_WRONLY|O_NONBLOCK on a FIFO: .../o/open.md
 *   write                  com.qnx.doc.neutrino.lib_ref/topic/w/write.md (EPIPE when the FIFO reader is gone)
 *   signal (SIGPIPE)       com.qnx.doc.neutrino.lib_ref/topic/s/signal.md
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* Extended OCB: the override must be defined before <sys/iofunc.h>, and iofunc.h must come before dispatch.h.
 * com.qnx.doc.neutrino.resmgr/topic/extend_ExtendingOCBstructures.md */
struct tl_ocb;
#define IOFUNC_OCB_T struct tl_ocb
#include <sys/iofunc.h>
#include <sys/dispatch.h>

#include <secpol/secpol.h>

#include "tl_cmd.h"
#include "tl_dcmd.h"
#include "tl_monitor.h"
#include "tl_ring.h"
#include "tl_wake.h"

#define DEFAULT_NAME "/dev/tl"
#define RETRY_SECONDS 1
#define RING_FALLBACK_US 10000 /* ring mode: sleep this long only while the ring's doorbell is not set up (src/tl_wake.h) */
#define PRODUCER_FRESH_MS TL_PRODUCER_FRESH_MS /* ring mode: see lib/tl_ring.h (read timeout SERIAL_TIME_DS + slack) */
#define IDLE_FLUSH_MS 500u /* ring mode: this long after the last byte a held alarm is raised */
#define SERIAL_TIME_DS 5    /* -i serial: a read returns after this many tenths of a second without a byte (stall check) */
/* -i serial: a read of 0 bytes that took less than this is "early" (end of file from a hangup, not the TIME expiry); 100 ms
 * below TIME for timer granularity. TL_QUIET_EARLY_MAX early reads in a row are an input failure (lib/tl_monitor.h). */
#define SERIAL_QUIET_MIN_MS (SERIAL_TIME_DS * 100u - 100u)

struct tl_ocb {
    iofunc_ocb_t hdr; /* must be first */
    tl_snapshot_t snap;
};

/*
 * Shared between the input thread (writer) and the resource manager thread (reader). Everything below is protected by the
 * attribute lock of g_attr: iofunc_attr_lock / iofunc_attr_unlock (com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_attr_lock.md,
 * com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_attr_unlock.md). The resmgr layer may already hold this lock while it runs an
 * I/O handler; the handlers take it again. iofunc_attr_lock.md: it is a counting lock, one thread may lock it several times
 * and must unlock it as many times. Both calls return EOK on success (see lock_attr / unlock_attr).
 */
static iofunc_attr_t g_attr;
/* The command name <name>_cmd: write-only, proposals only. Its own attribute (mode 0220 / 0200, see -g), same mount (extended
 * OCB). Nothing but the propose devctl is served on it, so no shared state hangs off this attribute. */
static iofunc_attr_t g_cmd_attr;
static iofunc_notify_t g_notify[3]; /* indexed by IOFUNC_NOTIFY_INPUT / _OUTPUT / _OBAND; static, so zero-initialised */
static tl_stats_t g_stats;
static uint32_t g_alarms;
static int g_eof;
static long g_first_seq = -1; /* -1 = no frame decoded yet */
static long g_last_seq = -1;
static unsigned long g_sync_discarded; /* bytes dropped by the start-up sync, delimiter included */
static int g_input_err;
static _Atomic unsigned long g_wakes_bell;     /* ring mode: sleeps ended by tl_rx's doorbell (src/tl_wake.h) */
static _Atomic unsigned long g_wakes_deadline; /* ring mode: sleeps ended by a deadline (or a signal) */
static tl_battery_t g_bat; /* last battery frame and counts (lib/tl_monitor.h), under the attribute lock */
static uint32_t g_reset_cause; /* last boot frame's reset cause flags (lib/tl_monitor.h TL_RESET_*) */
static int g_cause_known;
static int g_prev_fault;
static int g_input_stall; /* 1 while no byte came for more than the -S threshold */
static int g_input_alive = 1; /* ring mode: tl_rx's latest beat is younger than PRODUCER_FRESH_MS (starts at 0 until the first
                               * beat is seen, see ring_thread; direct mode: always 1); the guard takes a stall as "the node is
                               * silent" only while this is 1 (lib/tl_cmd.h input_alive) */

static iofunc_mount_t g_mount;
static iofunc_funcs_t g_ocb_funcs;

static tl_ring_t g_ring;
static int g_ring_ok; /* g_ring is attached (set once, under the attribute lock) */

static const char *g_input_path;
static const char *g_ring_name;
static unsigned g_delay_s;
static unsigned long g_fault_n; /* 0 = no fault injection */
static uint32_t g_stall_ms = TL_STALL_DEFAULT_MS; /* -S in ms; 0 = no stall detection */
static int g_overrun_open;    /* ring mode: an overrun still in progress (published, for the guard) */
/* Ring mode: the overrun latch (lib/tl_monitor.h tl_overrun_latch_t): open while the consumer drains the bytes stored
 * before the overrun was seen. Written by the ring thread only; publish() copies it to g_overrun_open under the
 * attribute lock. Never opened in direct mode (-i). */
static tl_overrun_latch_t g_ovl;
static uint32_t g_guard_alarms; /* node_unresponsive alarms: under the attribute lock, added to alarms= */

/* Guard state. Lock order: the attribute lock may be held when g_gmx is taken (io_read -> format_stats, io_devctl), never
 * the other way round: the guard thread takes the attribute lock only while it does not hold g_gmx. */
#define GUARD_QUEUE 16u
#define GUARD_ACKQ 8u
static const char *g_down_path; /* -W */
static long g_guard_prio = 71;  /* -G */
static long g_policy_gid = -1;  /* -g */
static pthread_mutex_t g_gmx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_gcv; /* CLOCK_MONOTONIC, set up in main */
static tl_proposal_t g_q[GUARD_QUEUE];
static unsigned g_q_head, g_q_n;
static tl_ack_t g_ackq[GUARD_ACKQ];
static unsigned g_ack_n;
static uint32_t g_acks_dropped;
static int g_boot_sw;   /* a boot frame with reset cause software came in */
static tl_guard_t g_guard;
static uint32_t g_dev_bad;   /* devctl messages with a bad shape */
static int g_node_mode = -1, g_node_period = -1, g_node_rx_bad = -1; /* from the last ack */
static int g_last_cmd_seq = -1, g_last_ack_seq = -1, g_last_ack_status = -1; /* under g_gmx (line: last_cmd_seq= ...) */
static char g_last_verdict[48] = "-";
static int g_guard_ready;          /* the guard may decide: direct mode at once, ring mode after the restore (under g_gmx) */
static int g_guard_persist;        /* ring mode: save the guard state into the ring's side slot (under g_gmx) */
static tl_guard_ckpt_t g_guard_saved; /* what was saved last (under g_gmx) */
static uint32_t g_guard_save_err;  /* side slot saves refused (under g_gmx; cannot happen with a fixed size) */
static const char *g_guard_restore_state = "none"; /* none | ok | previous | lost (under g_gmx) */

/* Monotonic time in ms for the stall check. clock_gettime: com.qnx.doc.neutrino.lib_ref/topic/c/clock_gettime.md */
static uint64_t now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* Put a serial device into raw mode, 115200, hardware and software flow control off (cfmakeraw does not clear IXOFF; with it
 * the driver would send STOP/START characters to the board; IXON / IXOFF: com.qnx.doc.neutrino.lib_ref/topic/t/termios.md).
 * cfmakeraw: com.qnx.doc.neutrino.lib_ref/topic/c/cfmakeraw.md
 * tcsetattr: com.qnx.doc.neutrino.lib_ref/topic/t/tcsetattr.md (tcgetattr is read back with the same page family) */
static int serial_setup(int fd)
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
    /* MIN 0, TIME 5: read() returns as soon as at least one byte is there, or with 0 after 0.5 s without a byte, so the
     * input thread can check for an input stall (termios.md MIN/TIME; table in readcond.md, see the header). */
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = SERIAL_TIME_DS;
    if (tcsetattr(fd, TCSANOW, &t) != 0) {
        return -1;
    }
    /* No flush here: the input thread's start-up sync drops everything up to the first 0x00 instead, which removes the
     * old-settings garbage (live run before M4: err_oversize=1) but keeps whole frames the driver buffered. */
    return 0;
}

/* A failed lock or unlock would leave the shared state unprotected or stuck: give up and let the supervisor restart us. */
static void lock_attr(void)
{
    int rc = iofunc_attr_lock(&g_attr);

    if (rc != EOK) {
        fprintf(stderr, "tl_gw: iofunc_attr_lock: %s\n", strerror(rc));
        abort();
    }
}

static void unlock_attr(void)
{
    int rc = iofunc_attr_unlock(&g_attr);

    if (rc != EOK) {
        fprintf(stderr, "tl_gw: iofunc_attr_unlock: %s\n", strerror(rc));
        abort();
    }
}

/* Copy the monitor state to the shared variables; notify armed clients if an alarm was raised. */
static void publish(const tl_monitor_t *m, int eof, unsigned new_alarms)
{
    lock_attr();
    g_stats = m->dec.stats;
    g_alarms = m->alarms;
    g_first_seq = m->first_seq;
    g_last_seq = m->last_seq;
    g_sync_discarded = m->sync_discarded;
    g_input_err = m->input_err;
    g_reset_cause = m->reset_cause;
    g_cause_known = m->cause_known;
    g_prev_fault = m->prev_fault;
    g_input_stall = m->input_stall;
    g_overrun_open = g_ovl.open;
    g_bat = m->bat;
    g_eof = eof;
    if (new_alarms > 0) {
        /* Deliver the event of every client armed for input (one-shot: each client re-arms with ionotify).
         * iofunc_notify_trigger: com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_notify_trigger.md
         * (it delivers each armed event with MsgDeliverEvent: com.qnx.doc.neutrino.lib_ref/topic/m/msgdeliverevent.md) */
        iofunc_notify_trigger(g_notify, 1, IOFUNC_NOTIFY_INPUT);
    }
    unlock_attr();
}

/* Record an input failure; it is logged once per outage, not on every retry. */
static void input_failed(tl_monitor_t *m, const char *what, int err)
{
    unsigned held = tl_monitor_flush(m); /* an alarm waiting for the next frame will not get one soon */
    unsigned alarm = tl_monitor_input_failed(m, err);

    if (alarm) {
        fprintf(stderr, "tl_gw: %s %s: %s\n", what, g_input_path, strerror(err));
    }
    publish(m, 0, alarm + held);
}

/* Input thread: read, decode, publish after every chunk. eof is set only at the clean end of a regular file. */
/* Called by the decoder thread after each byte: hand acks and software-reset boot frames to the guard. */
static void guard_uplink(const tl_monitor_t *m)
{
    tl_frame_t f;
    tl_ack_t a;
    tl_uplink_t up;

    if (!m->dec.frame_ready || tl_decoder_frame(&m->dec, &f) != 0) {
        return;
    }
    up = tl_uplink_classify(&f, &a);
    if (up == TL_UP_ACK) {
        pthread_mutex_lock(&g_gmx);
        if (g_ack_n < GUARD_ACKQ) {
            g_ackq[g_ack_n++] = a;
        } else {
            g_acks_dropped++;
        }
        pthread_cond_signal(&g_gcv);
        pthread_mutex_unlock(&g_gmx);
    } else if (up == TL_UP_BOOT || up == TL_UP_BOOT_SW) {
        pthread_mutex_lock(&g_gmx);
        g_node_mode = -1; /* the node restarted: mode and period are back at its build defaults, not known here */
        g_node_period = -1;
        g_node_rx_bad = -1;
        if (up == TL_UP_BOOT_SW) {
            g_boot_sw = 1;
        }
        pthread_cond_signal(&g_gcv); /* the guard thread's next pass saves the reset view (a restart must not restore the old mode) */
        pthread_mutex_unlock(&g_gmx);
    }
}

/* The guard's write: the downlink stays O_NONBLOCK, and a downlink that takes nothing for DOWN_WRITE_MS (a FIFO reader that
 * stopped draining, output flow control held) is a refused write (write_err), so the guard thread never blocks in write()
 * and its ack timeouts keep running (review 2026-12-08).
 * poll: com.qnx.doc.neutrino.lib_ref/topic/p/poll.md (POLLOUT, timeout in ms) */
#define DOWN_WRITE_MS 200
static int write_all(int fd, const uint8_t *p, size_t n)
{
    while (n > 0) {
        ssize_t w = write(fd, p, n);

        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN) {
                struct pollfd pfd;
                int pr;

                pfd.fd = fd;
                pfd.events = POLLOUT;
                pfd.revents = 0;
                pr = poll(&pfd, 1, DOWN_WRITE_MS);
                if (pr > 0 && (pfd.revents & POLLOUT) != 0) {
                    continue;
                }
                if (pr < 0 && errno == EINTR) {
                    continue;
                }
                errno = (pr == 0) ? ETIMEDOUT : EIO;
            }
            return -1;
        }
        p += (size_t)w;
        n -= (size_t)w;
    }
    return 0;
}

/* Open the downlink for writing only, O_NONBLOCK: a FIFO without a reader fails (ENXIO) instead of blocking, and the writes
 * are bounded (write_all). A serial port is set up here as well (raw, 115200, no flow control: serial_setup), so no other
 * program has to have configured it first: with output processing on, a 0x0A in a frame (set_period 10, a seq byte) would
 * go out as 0D 0A and break the frame's CRC at the node (review 2026-12-08).
 * isatty: com.qnx.doc.neutrino.lib_ref/topic/i/isatty.md; cfmakeraw / tcsetattr: see serial_setup */
static int guard_open_down(void)
{
    int fd = open(g_down_path, O_WRONLY | O_NOCTTY | O_NONBLOCK);

    if (fd < 0) {
        return -1;
    }
    if (isatty(fd) && serial_setup(fd) != 0) {
        int err = errno;

        close(fd);
        errno = err;
        return -1;
    }
    return fd;
}

/* The guard thread: the only writer of the downlink. */

_Static_assert(sizeof(tl_guard_ckpt_t) <= TL_RING_SIDE_MAX, "the guard state must fit the ring's side slot");

/* Under g_gmx: save the guard state into the ring's side slot if it changed since the last save (ring mode, after the
 * restore). The ring is mapped before g_guard_persist is set (both under g_gmx), so g_ring is valid here. */
static int16_t view16(int v)
{
    return (int16_t)((v > 32767) ? 32767 : (v < -1) ? -1 : v);
}

/* Under g_gmx: the guard's state plus what this gateway knows of the node, as saved in the side slot. */
static void guard_snapshot(tl_guard_ckpt_t *c)
{
    tl_guard_save(&g_guard, c);
    c->view.last_cmd_seq = g_last_cmd_seq;
    c->view.last_ack_seq = g_last_ack_seq;
    c->view.node_mode = view16(g_node_mode);
    c->view.node_period_ms = view16(g_node_period);
    c->view.node_rx_bad = view16(g_node_rx_bad);
    c->view.last_ack_status = view16(g_last_ack_status);
}

static void owner_check(void);

static void guard_persist(void)
{
    tl_guard_ckpt_t c;

    if (!g_guard_persist) {
        return;
    }
    owner_check(); /* a displaced tl_gw must not overwrite the new owner's saved state (code review, run 8) */
    guard_snapshot(&c);
    if (memcmp(&c, &g_guard_saved, sizeof c) == 0) {
        return;
    }
    if (tl_ring_side_save(&g_ring, &c, sizeof c) != 0) {
        g_guard_save_err++;
        return;
    }
    g_guard_saved = c;
}

/* Ring thread, after the claim: continue the guard from the state an earlier tl_gw saved in this ring, then let the guard
 * thread decide. Lock order as documented above: the attribute lock, then g_gmx. Both are held so that
 * alarms= takes over the saved node_unresponsive count before the guard thread can raise a new one. */
static void guard_restore(void)
{
    tl_guard_ckpt_t c;
    size_t len = 0;
    int rc;
    int restored;
    unsigned long resumes, dropped;

    lock_attr();
    pthread_mutex_lock(&g_gmx);
    rc = tl_ring_side_load(&g_ring, &c, sizeof c, &len);
    restored = ((rc == 1 || rc == 2) && len == sizeof c);
    if (restored) {
        /* The devctl handler may already have counted queue-full rejections of this instance: keep them. */
        uint32_t early_proposed = g_guard.proposed;
        uint32_t early_full = g_guard.rejected[TL_V_REJ_QUEUE_FULL];

        tl_guard_restore(&g_guard, &c, now_ms());
        g_guard.proposed += early_proposed;
        g_guard.rejected[TL_V_REJ_QUEUE_FULL] += early_full;
        if (rc == 2) {
            tl_guard_distrust(&g_guard, now_ms()); /* an older copy: a later command may already be on the wire */
        }
        g_guard_restore_state = (rc == 1) ? "ok" : "previous";
        if (rc == 1) {
            /* what the node last told us (finding 4): a restart does not make the policy forget a safe mode the node is in.
             * Not from an older copy (rc 2): its view may be stale. */
            /* range-checked: a saved blob is not trusted more than an ack (security review, run 8) */
            g_last_cmd_seq = (c.view.last_cmd_seq >= -1 && c.view.last_cmd_seq <= 0xFFFF) ? c.view.last_cmd_seq : -1;
            g_last_ack_seq = (c.view.last_ack_seq >= -1 && c.view.last_ack_seq <= 0xFFFF) ? c.view.last_ack_seq : -1;
            g_node_mode = (c.view.node_mode == 0 || c.view.node_mode == 1) ? c.view.node_mode : -1;
            g_node_period = (c.view.node_period_ms >= 0) ? c.view.node_period_ms : -1;
            g_node_rx_bad = (c.view.node_rx_bad >= 0) ? c.view.node_rx_bad : -1;
            g_last_ack_status = (c.view.last_ack_status >= 0 && c.view.last_ack_status <= 255) ? c.view.last_ack_status : -1;
        }
    } else if (rc != 0) {
        tl_guard_assume_recent(&g_guard, now_ms()); /* a state existed but is lost: every cooldown in full */
        g_guard_restore_state = "lost";
    }
    guard_snapshot(&g_guard_saved);
    if (rc != 0) {
        (void)tl_ring_side_save(&g_ring, &g_guard_saved, sizeof g_guard_saved); /* the resume is counted at once */
    } else {
        memset(&g_guard_saved, 0xFF, sizeof g_guard_saved); /* nothing saved for this instance yet: the first pass saves */
    }
    g_guard_alarms = g_guard.unresponsive; /* alarms= continues with the node_unresponsive alarms of earlier instances */
    resumes = (unsigned long)g_guard.resumes;
    dropped = (unsigned long)g_guard.inflight_dropped;
    g_guard_persist = 1;
    g_guard_ready = 1;
    pthread_cond_signal(&g_gcv);
    pthread_mutex_unlock(&g_gmx);
    unlock_attr();
    if (restored) {
        fprintf(stderr, "tl_gw: ring %s: guard state restored from the %s copy (resume %lu, in flight dropped %lu; a command in flight is resumed, not dropped)\n",
                g_ring_name, (rc == 1) ? "current" : "previous", resumes, dropped);
    } else if (rc != 0) {
        fprintf(stderr, "tl_gw: ring %s: saved guard state unusable, every cooldown starts in full\n", g_ring_name);
    }
}

static void *guard_thread(void *arg)
{
    int fd = -1;
    uint64_t next_open = 0;
    uint8_t out[TL_FRAME_WIRE_MAX + 1u];

    (void)arg;
    for (;;) {
        tl_link_t link;
        tl_proposal_t p;
        tl_verdict_t v = TL_V_ACCEPT;
        int have_prop = 0;
        int alarm = 0;
        int cancelled = 0;
        size_t n = 0;
        uint64_t t;
        uint16_t cur_seq;

        /* Sleep until there is work (no fixed tick): the devctl handler signals a proposal, the decoder
         * an ack or a software-reset boot frame. Without such a signal the guard wakes only at a deadline it knows: the ack
         * timeout of the command in flight (lib/tl_cmd.h tl_guard_due) and the downlink reopen; with neither it waits
         * without a timeout. Spurious wakes and ETIMEDOUT just run one pass of the loop below. */
        pthread_mutex_lock(&g_gmx);
        while (!g_guard_ready) {
            (void)pthread_cond_wait(&g_gcv, &g_gmx); /* ring mode: until ring_thread restored the saved state */
        }
        while (g_q_n == 0 && g_ack_n == 0 && !g_boot_sw) {
            uint64_t due = 0;
            int have_due = tl_guard_due(&g_guard, &due);

            if (fd < 0 && g_down_path != NULL && (!have_due || next_open < due)) {
                due = next_open;
                have_due = 1;
            }
            if (!have_due) {
                (void)pthread_cond_wait(&g_gcv, &g_gmx);
                continue;
            }
            if (now_ms() >= due) {
                break;
            }
            {
                struct timespec ts;

                ts.tv_sec = (time_t)(due / 1000u);
                ts.tv_nsec = (long)(due % 1000u) * 1000000L;
                if (pthread_cond_timedwait(&g_gcv, &g_gmx, &ts) == ETIMEDOUT) {
                    break;
                }
            }
        }
        pthread_mutex_unlock(&g_gmx);

        t = now_ms();
        if (fd < 0 && g_down_path != NULL && t >= next_open) {
            fd = guard_open_down();
            if (fd < 0) {
                next_open = t + 1000u;
            } else {
                fprintf(stderr, "tl_gw: guard: downlink %s open\n", g_down_path);
            }
        }
        /* what the guard knows about the link (attribute lock, not under g_gmx) */
        lock_attr();
        link.stalled = g_input_stall;
        link.other_latched = tl_other_alarm_latched(g_input_err, g_overrun_open);
        link.input_alive = g_input_alive;
        unlock_attr();
        link.downlink_ok = (fd >= 0);

        pthread_mutex_lock(&g_gmx);
        t = now_ms();
        for (unsigned i = 0; i < g_ack_n; i++) {
            if (tl_guard_ack(&g_guard, &g_ackq[i])) {
                g_node_mode = g_ackq[i].mode;
                g_node_period = g_ackq[i].period_ms;
                g_node_rx_bad = g_ackq[i].rx_bad;
                g_last_ack_seq = (int)g_ackq[i].cmd_seq;
                g_last_ack_status = (int)g_ackq[i].status;
            }
        }
        g_ack_n = 0;
        if (g_boot_sw) {
            (void)tl_guard_reboot_seen(&g_guard);
            g_boot_sw = 0;
        }
        switch (tl_guard_tick(&g_guard, t, &link)) {
        case TL_GA_RESEND:
            n = tl_guard_frame(&g_guard, t, out, sizeof out);
            break;
        case TL_GA_UNRESPONSIVE:
            alarm = 1;
            break;
        case TL_GA_CANCELLED:
            cancelled = 1;
            break;
        default:
            break;
        }
        if (n == 0 && !alarm && g_q_n > 0) {
            p = g_q[g_q_head];
            g_q_head = (g_q_head + 1u) % GUARD_QUEUE;
            g_q_n--;
            have_prop = 1;
            v = tl_guard_propose(&g_guard, p.op, p.arg, &link, t);
            if (v == TL_V_ACCEPT) {
                g_last_cmd_seq = (int)g_guard.cur.cmd_seq;
                n = tl_guard_frame(&g_guard, t, out, sizeof out);
            }
            (void)snprintf(g_last_verdict, sizeof g_last_verdict, "%s:%s", tl_op_name(p.op), tl_verdict_name(v));
        }
        cur_seq = g_guard.cur.cmd_seq;
        guard_persist(); /* before the frame is written: an accepted command's cooldown survives a kill */
        pthread_mutex_unlock(&g_gmx);

        if (n > 0) {
            /* Only now is the frame counted as written (tl_guard_sent): cmd_written / frames_written count what the
             * downlink took. A refused write ends the command (write_err): the node was not asked, so no ack is awaited
             * and no node_unresponsive alarm follows; the downlink is reopened within a second. */
            int ok;

            if (g_guard_persist) {
                owner_check(); /* ring mode: not a frame after the ring was taken over */
            }
            ok = (fd >= 0 && write_all(fd, out, n) == 0);
            int err = errno;

            pthread_mutex_lock(&g_gmx);
            tl_guard_sent(&g_guard, ok);
            guard_persist();
            pthread_mutex_unlock(&g_gmx);
            if (!ok) {
                fprintf(stderr, "tl_gw: guard: downlink write (cmd_seq %u): %s\n", (unsigned)cur_seq,
                        fd >= 0 ? strerror(err) : "downlink not open");
                if (fd >= 0) {
                    close(fd);
                    fd = -1;
                }
                next_open = now_ms() + 1000u;
            }
        }
        if (cancelled) {
            fprintf(stderr, "tl_gw: guard: reboot cmd_seq %u not resent: the node is no longer silent\n",
                    (unsigned)cur_seq);
        }
        if (have_prop) {
            fprintf(stderr, "tl_gw: guard proposal op=%s arg=%u verdict=%s%s\n", tl_op_name(p.op), (unsigned)p.arg,
                    tl_verdict_name(v), (v == TL_V_ACCEPT) ? " (sent)" : "");
        }
        if (alarm) {
            fprintf(stderr, "tl_gw: guard: node_unresponsive (cmd_seq %u: no ack after %u sends)\n", (unsigned)cur_seq,
                    1u + TL_ACK_RETRIES);
            lock_attr();
            g_guard_alarms++;
            iofunc_notify_trigger(g_notify, 1, IOFUNC_NOTIFY_INPUT);
            unlock_attr();
        }
    }
    return NULL;
}

static void *input_thread(void *arg)
{
    static tl_monitor_t mon;
    uint8_t buf[4096];
    int fault = (g_fault_n > 0);
    unsigned long zeros = 0;
    unsigned fault_left = 0;
    tl_stall_t stall;
    tl_quiet_t quiet;

    (void)arg;
    tl_monitor_init(&mon);
    tl_stall_init(&stall, g_stall_ms, now_ms());
    tl_quiet_init(&quiet, SERIAL_QUIET_MIN_MS);
    if (g_delay_s > 0) {
        sleep(g_delay_s); /* POSIX */
    }
    for (;;) {
        int serial;
        int err = 0;
        int fd;

        fd = open(g_input_path, O_RDONLY | O_NOCTTY);
        if (fd < 0) {
            input_failed(&mon, "open", errno);
            sleep(RETRY_SECONDS);
            continue;
        }
        serial = isatty(fd);
        if (serial) {
            if (serial_setup(fd) != 0) {
                err = errno;
                close(fd);
                input_failed(&mon, "serial setup", err);
                sleep(RETRY_SECONDS);
                continue;
            }
            if (fault) {
                fprintf(stderr, "tl_gw: -F is for file replay only, ignored on %s\n", g_input_path);
                fault = 0;
            }
        }

        tl_monitor_open(&mon);
        tl_stall_restart(&stall, now_ms()); /* the gap counts from this open (a stall that is on stays one incident) */
        tl_quiet_init(&quiet, SERIAL_QUIET_MIN_MS);
        for (;;) {
            unsigned new_alarms = 0;
            uint64_t t0 = now_ms();
            ssize_t n = read(fd, buf, sizeof buf);

            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                err = errno;
                break;
            }
            if (n == 0) {
                if (serial) {
                    uint64_t t1 = now_ms();

                    /* A 0 that came at once, TL_QUIET_EARLY_MAX times in a row, is end of file from a hung-up or vanished
                     * device, not the TIME expiry: an input failure (EIO), reopened every second like any other. */
                    if (tl_quiet_zero(&quiet, t1 - t0)) {
                        err = EIO;
                        break;
                    }
                    /* TIME expired without a byte (serial_setup: MIN 0, TIME 5): the input is quiet, not ended. */
                    if (tl_monitor_stall(&mon, tl_stall_check(&stall, t1)) > 0) {
                        fprintf(stderr, "tl_gw: input stall on %s (no byte for more than %lu ms)\n", g_input_path,
                                (unsigned long)g_stall_ms);
                        publish(&mon, 0, 1);
                    }
                    continue;
                }
                break; /* end of the file */
            }
            tl_monitor_input_ok(&mon);
            tl_quiet_data(&quiet);
            if (tl_stall_byte(&stall, now_ms()) == TL_STALL_END) {
                (void)tl_monitor_stall(&mon, TL_STALL_END); /* published with this chunk below */
            }
            for (ssize_t i = 0; i < n; i++) {
                if (fault) {
                    if (fault_left > 0) {
                        fault_left--;
                        if (fault_left == 0) {
                            buf[i] ^= 0x5Au; /* third byte after the n-th 0x00 */
                            fault = 0;
                        }
                    } else if (buf[i] == 0x00u) {
                        zeros++;
                        if (zeros == g_fault_n) {
                            fault_left = 3;
                        }
                    }
                }
                new_alarms += tl_monitor_feed(&mon, buf[i]);
                guard_uplink(&mon);
            }
            /* No idle flush here: a held alarm (a frame error with nothing valid after it) is raised by the next frame,
             * the end of the file or an input failure. The demo and the ring tests use ring mode (-r), which flushes after
             * 500 ms of quiet. */
            publish(&mon, 0, new_alarms);
        }
        close(fd);

        if (err == 0) {
            publish(&mon, 1, tl_monitor_flush(&mon)); /* end of the recording: raise what still waits */
            return NULL;
        }
        input_failed(&mon, "read", err);
        if (!serial) {
            return NULL;
        }
        sleep(RETRY_SECONDS);
    }
}

/* Map the ring. Returns 0, EAGAIN while tl_rx has not created or formatted it yet, or an errno. */
static int ring_map(void)
{
    struct stat st;
    void *mem;
    int fd;
    int rc;

    /* shm_open: com.qnx.doc.neutrino.lib_ref/topic/s/shm_open.md (no O_CREAT: tl_rx creates it) */
    fd = shm_open(g_ring_name, O_RDWR, 0);
    if (fd < 0) {
        return (errno == ENOENT) ? EAGAIN : errno;
    }
    /* fstat: com.qnx.doc.neutrino.lib_ref/topic/f/fstat.md (size 0 until tl_rx's ftruncate) */
    if (fstat(fd, &st) != 0) {
        rc = errno;
        close(fd);
        return rc;
    }
    if ((size_t)st.st_size < tl_ring_hdr_size()) {
        close(fd);
        return EAGAIN;
    }
    /* mmap: com.qnx.doc.neutrino.lib_ref/topic/m/mmap.md (read and write: the consumer commits into the header) */
    mem = mmap(NULL, (size_t)st.st_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    rc = errno;
    close(fd);
    if (mem == MAP_FAILED) {
        return rc;
    }
    rc = tl_ring_attach(&g_ring, mem, (size_t)st.st_size);
    if (rc != TL_RING_OK) {
        munmap(mem, (size_t)st.st_size); /* com.qnx.doc.neutrino.lib_ref/topic/m/munmap.md */
        return (rc == TL_RING_EMAGIC) ? EAGAIN : EINVAL;
    }
    return 0;
}

/*
 * Take the ring as its only consumer. A previous owner that no longer exists (a killed instance) is replaced; a live one
 * keeps it and this instance waits. kill(pid, 0) checks that a process exists without sending a signal
 * (com.qnx.doc.neutrino.lib_ref/topic/k/kill.md: "If sig is zero, no signal is sent"); EPERM also means it exists. But a
 * pid that exists may be an unrelated process that got the dead owner's number (review 2026-12-09 finding 6): the owner
 * counts the header's owner_gen up at least once a second (ring_thread), and a pid whose count stands still for
 * TL_CLAIM_STALE_POLLS retries is not that tl_gw (tl_claim_decide). Returns 0 or EBUSY; called once per retry.
 */
static int ring_claim(void)
{
    static tl_claim_watch_t watch;
    uint32_t me = (uint32_t)getpid();
    uint32_t owner = tl_ring_owner(&g_ring);
    int exists;

    if (owner == me) {
        return 0;
    }
    exists = (owner != 0u && (kill((pid_t)owner, 0) == 0 || errno == EPERM));
    if (tl_claim_decide(&watch, owner, tl_ring_owner_gen(&g_ring), exists)) {
        return EBUSY;
    }
    if (!tl_ring_claim(&g_ring, owner, me)) {
        return EBUSY;
    }
    tl_ring_owner_beat(&g_ring); /* alive from the first moment: the restore below may take a while */
    return 0;
}

/* Another tl_gw took the ring (it judged this one gone, e.g. after a long stop): this one must not write into it any more
 * (review 2026-12-09 findings 2 and 3). Checked at the top of the read loop, before every commit, and while idling at eof. */
static void owner_check(void)
{
    if (tl_ring_owner(&g_ring) != (uint32_t)getpid()) {
        fprintf(stderr, "tl_gw: ring %s: another tl_gw took the ring; this one stops\n", g_ring_name);
        _exit(3); /* com.qnx.doc.neutrino.lib_ref/topic/e/_exit.md; the supervisor starts a new instance, which waits for the live owner */
    }
}

/* Ring input thread: attach, claim, resume from the last checkpoint, decode, commit (see the header comment). */
static void *ring_thread(void *arg)
{
    static tl_monitor_t mon;
    uint8_t buf[4096];
    tl_monitor_ckpt_t ck;
    size_t len;
    uint64_t pos;
    uint64_t committed;
    uint64_t limit;
    uint64_t overruns;
    unsigned start_alarm = 0;
    uint64_t last_data_t;   /* time of the last chunk (or of the attach) */
    int idle_flushed = 0;   /* the idle flush ran since that chunk */
    tl_stall_t stall;
    uint32_t beat_seen = 0;
    uint64_t beat_t = 0;
    uint64_t beat_ms0;
    uint64_t owner_beat_t;
    int alive;
    int rc;

    (void)arg;
    tl_monitor_init(&mon);
    if (g_delay_s > 0) {
        sleep(g_delay_s); /* POSIX */
    }
    while ((rc = ring_map()) != 0) {
        input_failed(&mon, "ring", rc);
        sleep(RETRY_SECONDS);
    }
    while ((rc = ring_claim()) != 0) {
        input_failed(&mon, "ring (another tl_gw holds it)", rc);
        sleep(RETRY_SECONDS);
    }
    /* Seed the beat from the header before the guard may decide (finding 1), after the claim (the wait for it can be long):
     * the stamp is tl_rx's own time, so a producer that hung before this instance attached is not fresh, and one that never
     * beat is not alive. g_input_alive is 0 until here. */
    beat_seen = tl_ring_producer_beat(&g_ring);
    beat_ms0 = tl_ring_producer_beat_ms(&g_ring);
    beat_t = beat_ms0;
    alive = tl_producer_fresh(beat_ms0, now_ms());
    lock_attr();
    g_input_alive = alive;
    unlock_attr();
    guard_restore();
    rc = tl_ring_resume(&g_ring, &ck, sizeof ck, &len, &pos);
    if (rc == 1 && len == sizeof ck) {
        tl_monitor_restore(&mon, &ck); /* counters continue, no start-up sync */
    } else {
        tl_monitor_open(&mon);
        if (rc != 0) {
            /* The totals restart from 0 here: make it visible as an alarm, not only a log line. */
            fprintf(stderr, "tl_gw: ring %s: checkpoint unusable, counters restart at %llu with a start-up sync\n",
                    g_ring_name, (unsigned long long)pos);
            mon.alarms++;
            start_alarm = 1;
        }
    }
    tl_monitor_input_ok(&mon);
    committed = pos;
    /* Commit at least every quarter ring even without a 0x00 (line noise), so tl_rx never waits on a stuck commit. */
    limit = g_ring.size / 4u;
    overruns = tl_ring_overruns(&g_ring); /* overruns before this instance were alarmed by an earlier one */
    /* The overrun latch of an earlier instance is not checkpointed and not re-opened here (design decision 2026-12-09 00:55 b: a
     * past overrun no longer blocks a reboot). The restarted decoder re-reads from the last commit, so it is draining,
     * reading bytes and not silent, until it has caught up; an overrun while it drains is seen and latched again. */
    lock_attr();
    g_ring_ok = 1;
    unlock_attr();
    publish(&mon, 0, start_alarm);
    tl_stall_init(&stall, g_stall_ms, now_ms()); /* the gap counts from the attach */

    last_data_t = now_ms();
    owner_beat_t = last_data_t;
    for (;;) {
        unsigned new_alarms = 0;
        size_t n = tl_ring_read(&g_ring, pos, buf, sizeof buf);
        uint64_t t = now_ms();
        uint64_t ov;
        uint32_t beat = tl_ring_producer_beat(&g_ring);
        uint64_t beat_ms = tl_ring_producer_beat_ms(&g_ring);

        /* Liveness of this consumer for a claimant (finding 6), and the other direction: if another tl_gw took the ring (it
         * judged this one gone, e.g. after a long stop), this one must not commit into it any more. */
        owner_check();
        if (t - owner_beat_t >= TL_OWNER_BEAT_MS / 2u) {
            owner_beat_t = t;
            tl_ring_owner_beat(&g_ring);
        }
        /* Is tl_rx running its loop? (lib/tl_ring.h producer_beat; review 2026-12-08: a hung tl_rx also stalls the input,
         * and the guard must not take that for a silent node.) The beat carries tl_rx's monotonic time, so its age is
         * known without having watched it move (the consumer no longer wakes every 10 ms). */
        if (beat != beat_seen) {
            beat_seen = beat;
            beat_t = (beat_ms != 0u) ? beat_ms : t;
        }
        if (tl_producer_fresh(beat_t, t) != alive) {
            alive = !alive;
            fprintf(stderr, "tl_gw: ring %s: producer %s\n", g_ring_name, alive ? "beating again" : "not beating");
            lock_attr();
            g_input_alive = alive;
            unlock_attr();
        }

        rc = tl_ring_input_err(&g_ring);
        if (rc != 0) {
            if (mon.input_err != rc) {
                input_failed(&mon, "tl_rx input", rc); /* one alarm per outage, logged once */
            }
        } else if (mon.input_err != 0) {
            tl_monitor_input_ok(&mon);
            tl_stall_restart(&stall, t); /* the outage was its own alarm: the stall gap counts from its end */
            publish(&mon, 0, 0);
        }
        ov = tl_ring_overruns(&g_ring);
        if (ov != overruns) {
            overruns = ov;
            mon.alarms++; /* tl_rx dropped bytes: one alarm per consumer pass that saw new overruns (a pass follows each
                           * doorbell or deadline wake, so one burst may count more than once; overruns= is the exact count) */
            new_alarms++;
            /* in progress for the reboot rule until the consumer has read up to the write position read after the
             * overrun counter (acquire), which lies at or after the dropped bytes (design decision 2026-12-09 00:55 b) */
            (void)tl_overrun_latch_seen(&g_ovl, tl_ring_write_pos(&g_ring), pos); /* published below (new_alarms) */
        }
        if (n == 0) {
            if (tl_ring_at_end(&g_ring, pos)) {
                new_alarms += tl_monitor_flush(&mon);
                publish(&mon, 1, new_alarms);
                /* The input is finished, the process is not: keep the liveness count moving (a claimant must not take this
                 * ring from a live tl_gw) and keep watching for a replacement. */
                for (;;) {
                    owner_check();
                    tl_ring_owner_beat(&g_ring);
                    sleep(1); /* com.qnx.doc.neutrino.lib_ref/topic/s/sleep.md */
                }
            }
            /* Quiet input: a held error alarm (or a hello's restart alarm) is raised IDLE_FLUSH_MS after the last byte.
             * A board reset sends its lone 0x00, hello and boot frame back to back, so folding the cut frame into the one
             * restart alarm (tl_monitor_feed) does not depend on this timer. */
            if (!idle_flushed && t - last_data_t >= IDLE_FLUSH_MS) {
                idle_flushed = 1;
                new_alarms += tl_monitor_flush(&mon);
            }
            /* Input stall: only while tl_rx reports its input fine (an outage is its own alarm). */
            if (mon.input_err == 0 && tl_monitor_stall(&mon, tl_stall_check(&stall, t)) > 0) {
                fprintf(stderr, "tl_gw: input stall on ring %s (no byte for more than %lu ms)\n", g_ring_name,
                        (unsigned long)g_stall_ms);
                new_alarms++;
            }
            if (new_alarms > 0) {
                publish(&mon, 0, new_alarms);
            }
            /* Sleep until tl_rx rings the doorbell (a write, an input error change, eof: src/tl_wake.h) or the earliest
             * deadline: the idle flush, the stall threshold, the producer-liveness check. No fixed polling period. */
            {
                /* alive: look again when the beat would turn stale; not alive: tl_rx rings the doorbell after a gap (src/tl_rx.c
                 * BEAT_GAP_RING_MS), the recheck is only a safety net */
                uint64_t due = alive ? beat_t + PRODUCER_FRESH_MS : t + 1500u;
                uint64_t d;

                if (!idle_flushed && last_data_t + IDLE_FLUSH_MS < due) {
                    due = last_data_t + IDLE_FLUSH_MS;
                }
                if (mon.input_err == 0 && tl_stall_due(&stall, &d) && d < due) {
                    due = d;
                }
                if (owner_beat_t + TL_OWNER_BEAT_MS < due) {
                    due = owner_beat_t + TL_OWNER_BEAT_MS; /* the liveness count moves at least once a second */
                }
                if (due <= t) {
                    continue; /* already due (a deadline handled above moves on) */
                }
                switch (tl_wake_wait(&g_ring, due)) {
                case 1:
                    atomic_fetch_add_explicit(&g_wakes_bell, 1u, memory_order_relaxed);
                    break;
                case 0:
                    atomic_fetch_add_explicit(&g_wakes_deadline, 1u, memory_order_relaxed);
                    break;
                case 2: /* a signal: neither */
                    break;
                default:
                    usleep(RING_FALLBACK_US); /* no doorbell (yet): com.qnx.doc.neutrino.lib_ref/topic/u/usleep.md */
                    break;
                }
            }
            continue;
        }
        last_data_t = t;
        idle_flushed = 0;
        if (tl_stall_byte(&stall, t) == TL_STALL_END) {
            (void)tl_monitor_stall(&mon, TL_STALL_END); /* published with this chunk below */
        }
        for (size_t i = 0; i < n; i++) {
            new_alarms += tl_monitor_feed(&mon, buf[i]);
            guard_uplink(&mon);
            pos++;
            if (tl_monitor_ckpt_due(&mon, buf[i], pos - committed, limit)) {
                tl_monitor_save(&mon, &ck);
                owner_check(); /* the narrow window: stopped between the loop-top check and this commit */
                if (tl_ring_commit(&g_ring, pos, &ck, sizeof ck) != 0) {
                    fprintf(stderr, "tl_gw: ring commit at %llu refused\n", (unsigned long long)pos);
                    abort(); /* a consumer bug; the supervisor restarts us from the last good checkpoint */
                }
                committed = pos;
            }
        }
        (void)tl_overrun_latch_pos(&g_ovl, pos); /* drained up to the overrun's write position: past, not in progress */
        publish(&mon, 0, new_alarms);
    }
}

/* Build the status line. Returns its length (the buffer is always NUL terminated). */
static size_t format_stats(char *out, size_t cap)
{
    tl_stats_t s;
    uint32_t alarms;
    int eof;
    long first_seq;
    long last_seq;
    unsigned long sync_discarded;
    int input_err;
    char cause[64];
    int cause_known;
    int prev_fault;
    int input_stall;
    int input_alive;
    unsigned long long overruns = 0;
    unsigned long resumes = 0;
    unsigned long rx_restarts = 0;
    tl_battery_t bat;
    int latched;
    int bat_stale;
    int n;

    lock_attr();
    if (g_ring_ok) {
        overruns = (unsigned long long)tl_ring_overruns(&g_ring);
        resumes = (unsigned long)tl_ring_resumes(&g_ring);
        rx_restarts = (unsigned long)tl_ring_producer_restarts(&g_ring);
    }
    input_err = g_input_err;
    s = g_stats;
    alarms = g_alarms;
    eof = g_eof;
    first_seq = g_first_seq;
    last_seq = g_last_seq;
    sync_discarded = g_sync_discarded;
    (void)tl_reset_cause_str(g_reset_cause, g_cause_known, cause, sizeof cause);
    cause_known = g_cause_known;
    prev_fault = g_prev_fault;
    input_stall = g_input_stall;
    input_alive = g_input_alive;
    alarms += g_guard_alarms;
    bat = g_bat;
    latched = tl_other_alarm_latched(g_input_err, g_overrun_open);
    bat_stale = tl_battery_stale(&g_bat, g_input_stall, g_input_err);
    unlock_attr();

    /* input_stall is appended after eof, so every older field keeps its place. */
    n = snprintf(out, cap,
                 "frames_ok=%lu err_crc=%lu err_cobs=%lu err_short=%lu err_oversize=%lu err_version=%lu err_length=%lu "
                 "seq_lost=%lu seq_unexpected=%lu first_seq=%ld last_seq=%ld sync_discarded=%lu alarms=%lu "
                 "sender_restarts=%lu reset_cause=%s prev_fault=%s overruns=%llu "
                 "restarts_resumed=%lu pid=%ld input_err=%d eof=%d input_stall=%d\n",
                 (unsigned long)s.frames_ok, (unsigned long)s.err_crc, (unsigned long)s.err_cobs,
                 (unsigned long)s.err_short, (unsigned long)s.err_oversize, (unsigned long)s.err_version,
                 (unsigned long)s.err_length, (unsigned long)s.seq_lost, (unsigned long)s.seq_unexpected, first_seq,
                 last_seq, sync_discarded, (unsigned long)alarms, (unsigned long)s.sender_restarts, cause,
                 cause_known ? (prev_fault ? "1" : "0") : "-", overruns, resumes, (long)getpid(), input_err,
                 eof ? 1 : 0, input_stall ? 1 : 0);
    if (n < 0) {
        out[0] = '\0';
        return 0;
    }
    if ((size_t)n >= cap) {
        return cap - 1;
    }
    /* Guard fields, appended after input_stall (the attribute lock is released above; g_gmx may be taken under it). */
    {
        tl_guard_t g;
        const char *restore_state;
        uint32_t save_err;
        uint32_t dev_bad;
        uint32_t acks_dropped;
        int mode, period, rx_bad, last_cmd, last_ack, last_status;
        char last[sizeof g_last_verdict];
        char inflight[48]; /* "<op>:<cmd_seq>:<sends>" or "none" */
        size_t at = (size_t)n - 1u; /* overwrite the newline */
        int m;

        pthread_mutex_lock(&g_gmx);
        g = g_guard;
        restore_state = g_guard_restore_state;
        save_err = g_guard_save_err;
        acks_dropped = g_acks_dropped;
        dev_bad = g_dev_bad;
        mode = g_node_mode;
        period = g_node_period;
        rx_bad = g_node_rx_bad;
        last_cmd = g_last_cmd_seq;
        last_ack = g_last_ack_seq;
        last_status = g_last_ack_status;
        memcpy(last, g_last_verdict, sizeof last);
        pthread_mutex_unlock(&g_gmx);
        if (g.pending) {
            (void)snprintf(inflight, sizeof inflight, "%s:%u:%u", tl_op_name(g.cur.op), (unsigned)g.cur.cmd_seq, g.tries);
        } else {
            (void)snprintf(inflight, sizeof inflight, "none");
        }
        m = snprintf(out + at, cap - at,
                     " guard=%s proposals=%lu accepted=%lu cmd_written=%lu frames_written=%lu write_err=%lu acked=%lu "
                     "ack_not_applied=%lu acks_stale=%lu retries=%lu node_unresponsive=%lu reboots_seen=%lu "
                     "reboots_cancelled=%lu acks_dropped=%lu input_alive=%d",
                     g_down_path != NULL ? "on" : "off", (unsigned long)g.proposed, (unsigned long)g.accepted,
                     (unsigned long)g.cmd_written, (unsigned long)g.frames_written, (unsigned long)g.send_failed,
                     (unsigned long)g.acked, (unsigned long)g.ack_not_applied, (unsigned long)g.acks_stale,
                     (unsigned long)g.retries, (unsigned long)g.unresponsive, (unsigned long)g.reboots_seen,
                     (unsigned long)g.reboots_cancelled, (unsigned long)acks_dropped, input_alive);
        if (m < 0 || (size_t)m >= cap - at) {
            return at;
        }
        at += (size_t)m;
        for (unsigned v = 1; v < TL_V_COUNT; v++) {
            m = snprintf(out + at, cap - at, " %s=%lu", tl_verdict_name((tl_verdict_t)v), (unsigned long)g.rejected[v]);
            if (m < 0 || (size_t)m >= cap - at) {
                return at;
            }
            at += (size_t)m;
        }
        m = snprintf(out + at, cap - at,
                     " devctl_bad=%lu node_mode=%d node_period_ms=%d node_rx_bad=%d last_verdict=%s rx_restarts=%lu"
                     " bat_frames=%lu bat_mv=%lu bat_ma=%ld bat_soc=%u bat_temp_cdeg=%d bat_alarm_bits=0x%04x"
                     " bat_alarm_edges=%lu bat_bad=%lu ring_wakes_bell=%lu ring_wakes_deadline=%lu"
                     " guard_resumes=%lu inflight_dropped=%lu guard_restore=%s guard_save_err=%lu"
                     " last_cmd_seq=%d last_ack_seq=%d last_ack_status=%d alarm_latched=%d bat_stale=%d cmd_inflight=%s\n",
                     (unsigned long)dev_bad, mode, period, rx_bad, last, rx_restarts, (unsigned long)bat.frames,
                     (unsigned long)bat.last.pack_mv, (long)bat.last.current_ma, (unsigned)bat.last.soc_pct,
                     (int)bat.last.temp_cdeg, (unsigned)bat.last.alarm_bits, (unsigned long)bat.alarm_edges,
                     (unsigned long)bat.bad, atomic_load_explicit(&g_wakes_bell, memory_order_relaxed),
                     atomic_load_explicit(&g_wakes_deadline, memory_order_relaxed), (unsigned long)g.resumes,
                     (unsigned long)g.inflight_dropped, restore_state, (unsigned long)save_err, last_cmd, last_ack,
                     last_status, latched, bat_stale, inflight);
        if (m < 0 || (size_t)m >= cap - at) {
            return at;
        }
        return at + (size_t)m;
    }
}

/* TL_DCMD_BATTERY: copy the battery state into the reply after the devctl header (the GET case of
 * com.qnx.doc.neutrino.resmgr/topic/messages_Sample_IO_DEVCTL.md). */
static int devctl_battery(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb)
{
    tl_battery_info_t info;
    tl_battery_t b;
    int stale;

    if (ocb->hdr.attr != &g_attr || (ocb->hdr.ioflag & _IO_FLAG_RD) == 0) {
        return EBADF; /* the command name carries no status; the state is for an open that may read */
    }
    /* Room for the reply. It is built in place, at msg, and in a combine message msg sits ctp->offset bytes into the
     * receive buffer of ctp->msg_max_size bytes: a devctl placed at the very end of a full buffer would leave no room
     * for the reply header plus the battery record, and writing it would run past the buffer. Such a message is
     * refused (a devctl sent on its own is at offset 0 and never comes near the limit).
     * com.qnx.doc.security.system/topic/manual/write_resource_manager.md (table of message length and offset
     * variables, row ctp->msg_max_size). */
    if (ctp->offset > ctp->msg_max_size || ctp->msg_max_size - ctp->offset < sizeof msg->o + sizeof info) {
        pthread_mutex_lock(&g_gmx);
        g_dev_bad++;
        pthread_mutex_unlock(&g_gmx);
        return EINVAL;
    }
    if (msg->i.nbytes < sizeof info) {
        pthread_mutex_lock(&g_gmx);
        g_dev_bad++;
        pthread_mutex_unlock(&g_gmx);
        return EINVAL;
    }
    lock_attr();
    b = g_bat;
    stale = tl_battery_stale(&g_bat, g_input_stall, g_input_err);
    unlock_attr();
    memset(&info, 0, sizeof info);
    info.stale = stale ? 1u : 0u;
    info.frames = b.frames;
    info.alarm_edges = b.alarm_edges;
    info.bad = b.bad;
    info.have = b.have ? 1u : 0u;
    if (b.have) {
        info.pack_mv = b.last.pack_mv;
        info.current_ma = b.last.current_ma;
        info.temp_cdeg = b.last.temp_cdeg;
        info.alarm_bits = b.last.alarm_bits;
        info.soc_pct = b.last.soc_pct;
    }
    memset(&msg->o, 0, sizeof msg->o);
    msg->o.nbytes = sizeof info;
    memcpy(_IO_OUTPUT_PAYLOAD(msg), &info, sizeof info);
    return _RESMGR_PTR(ctp, &msg->o, sizeof msg->o + sizeof info);
}

/*
 * Security policy check of WRITE opens. File modes (0444 status name, 0220 command name) stay as they are; on a system
 * that runs a security policy this adds a second, independent refusal that the policy owns: the policy's custom class
 * tl_gw_name has one permission, open_write, and each name is an object type (tl_status_t, tl_cmd_t; vm/secpol/tl.pol).
 * A client may open a name for writing only if the policy has "allow <its type> <the name's type>:tl_gw_name open_write".
 * Modes (printed once on stderr unless no policy is in use):
 *   off      no policy pushed (policy id 0): no check, file modes only (every image built without secpol).
 *   enforce  policy in use and it has the class and both object types: the check runs for every write open and, on the
 *            command name, again for every proposal (io_devctl): a descriptor that reached another process is not
 *            enough to propose.
 *   closed   policy in use but the class or a type is missing, or the policy id could not be read: every write open
 *            and every proposal is refused (fail closed; the gateway still decodes and serves reads).
 * Read opens are not checked here: the policy's channel connect rule already decides who reaches this channel at all.
 */
enum { SP_OFF = 0, SP_ENFORCE = 1, SP_CLOSED = 2 };
static int g_sp_mode = SP_OFF;
static const secpol_permission_t *g_sp_open_write;
static uint32_t g_sp_status_type = SECPOL_INVALID_TYPE, g_sp_cmd_type = SECPOL_INVALID_TYPE;
static atomic_uint g_sp_denied;

static void secpol_setup(void)
{
    uint32_t id = 0;

    if (secpol_get_policy_id(&id) != 0) {
        g_sp_mode = SP_CLOSED;
        fprintf(stderr, "tl_gw: secpol mode=closed (policy id not readable: %s)\n", strerror(errno));
        return;
    }
    if (id == 0) {
        return; /* no policy: file modes only */
    }
    g_sp_open_write = secpol_get_permission(NULL, "tl_gw_name", "open_write", SECPOL_PERM_STRICT);
    g_sp_status_type = secpol_get_type_id(NULL, "tl_status_t");
    g_sp_cmd_type = secpol_get_type_id(NULL, "tl_cmd_t");
    if (g_sp_open_write == NULL || g_sp_status_type == SECPOL_INVALID_TYPE || g_sp_cmd_type == SECPOL_INVALID_TYPE) {
        g_sp_mode = SP_CLOSED;
        fprintf(stderr, "tl_gw: secpol mode=closed (policy in use without class tl_gw_name or its object types)\n");
        return;
    }
    g_sp_mode = SP_ENFORCE;
    fprintf(stderr, "tl_gw: secpol mode=enforce (write opens need tl_gw_name:open_write)\n");
}

/* 1 if the policy lets this client write to the name of object type otype (or no policy is in use), else 0. */
static int sp_allows(const resmgr_context_t *ctp, uint32_t otype)
{
    if (g_sp_mode == SP_OFF) {
        return 1;
    }
    return g_sp_mode == SP_ENFORCE && secpol_check_permission(&ctp->info, otype, g_sp_open_write) == 0;
}

/* One log line per denial, limited: the first 8 and then every power of two are logged, with the running count. A
 * client that keeps trying cannot fill the log from its own priority, and it cannot use the limit up either, so a
 * later denial of another client still leaves a line with the count. */
static void sp_log_denied(const resmgr_context_t *ctp, const char *what)
{
    unsigned n = atomic_fetch_add(&g_sp_denied, 1) + 1u;

    if (n <= 8u || (n & (n - 1u)) == 0u) {
        fprintf(stderr, "tl_gw: secpol denied %s (pid %d, denial %u)\n", what, (int)ctp->info.pid, n);
    }
}

/* _IO_CONNECT handler: the policy check for a write open, then the library's default (file mode, OCB). */
static int io_open(resmgr_context_t *ctp, io_open_t *msg, RESMGR_HANDLE_T *handle, void *extra)
{
    if ((msg->connect.ioflag & _IO_FLAG_WR) != 0 &&
        !sp_allows(ctp, (handle == &g_cmd_attr) ? g_sp_cmd_type : g_sp_status_type)) {
        sp_log_denied(ctp, (handle == &g_cmd_attr) ? "a write open of the command name"
                                                   : "a write open of the status name");
        return EPERM;
    }
    return iofunc_open_default(ctp, msg, handle, extra);
}

/*
 * _IO_OPENFD handler (a client calls openfd() on an fd it already holds). The write-open checks above (file mode in
 * iofunc_open_default, the policy in io_open) run once, at open; openfd() must not be a way around them, so a request
 * for write access on an open that was not made for writing is refused here, with or without a policy, before the
 * library's default. EACCES is the error openfd.md gives for a mode wider than the source fd's. An open that already
 * has write access passed both checks when it was made.
 */
static int io_openfd(resmgr_context_t *ctp, io_openfd_t *msg, RESMGR_OCB_T *ocb)
{
    if ((msg->i.ioflag & _IO_FLAG_WR) != 0 && (ocb->hdr.ioflag & _IO_FLAG_WR) == 0) {
        return EACCES;
    }
    return iofunc_openfd_default(ctp, msg, &ocb->hdr);
}

/*
 * _IO_DEVCTL handler: TL_DCMD_PROPOSE and TL_DCMD_BATTERY (src/tl_dcmd.h). It runs at the caller's priority (tl_policy, low), so it
 * only checks the shape and the write open and queues; the guard thread decides. Pattern:
 * com.qnx.doc.neutrino.resmgr/topic/messages_Sample_IO_DEVCTL.md.
 */
static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb)
{
    tl_proposal_t p;
    int status;

    /* The whole devctl header must be inside the bytes of THIS message (ctp->size counts from msg and follows the
     * offset of a combine message; ctp->info.msglen is the length of the whole received message and must not be used
     * for this): com.qnx.doc.security.system/topic/manual/write_resource_manager.md, "Message length and offset
     * variables". */
    if (ctp->size < sizeof msg->i) {
        return EINVAL;
    }
    status = iofunc_devctl_default(ctp, msg, &ocb->hdr);
    if (status != _RESMGR_DEFAULT) {
        return status;
    }
    if (msg->i.dcmd == TL_DCMD_BATTERY) {
        return devctl_battery(ctp, msg, ocb);
    }
    if (msg->i.dcmd != TL_DCMD_PROPOSE) {
        return ENOSYS;
    }
    if (ocb->hdr.attr != &g_cmd_attr || (ocb->hdr.ioflag & _IO_FLAG_WR) == 0) {
        return EBADF; /* proposing needs a write open of <name>_cmd: mode 0220, the policy's group (-g) */
    }
    /* The policy is asked again for EVERY proposal, not only at the open: a descriptor can reach a process that never
     * opened the name itself (a dup of another process's descriptor by a holder of that ability, a descriptor kept
     * across a spawn), and the check at open says nothing about that process. Same permission and object type as the
     * write open of the command name; the reply is the same EPERM. */
    if (!sp_allows(ctp, g_sp_cmd_type)) {
        sp_log_denied(ctp, "a proposal");
        return EPERM;
    }
    /* the proposal record must be inside this message's received bytes (ctp->size, see above) */
    if (ctp->size < sizeof msg->i + sizeof p || msg->i.nbytes < sizeof p) {
        pthread_mutex_lock(&g_gmx);
        g_dev_bad++;
        pthread_mutex_unlock(&g_gmx);
        return EINVAL;
    }
    memcpy(&p, _IO_INPUT_PAYLOAD(msg), sizeof p);
    pthread_mutex_lock(&g_gmx);
    if (g_q_n >= GUARD_QUEUE) {
        g_guard.proposed++;
        g_guard.rejected[TL_V_REJ_QUEUE_FULL]++;
        guard_persist(); /* no guard pass follows a refused proposal */
        status = EAGAIN;
    } else {
        g_q[(g_q_head + g_q_n) % GUARD_QUEUE] = p;
        g_q_n++;
        pthread_cond_signal(&g_gcv);
        status = EOK;
    }
    pthread_mutex_unlock(&g_gmx);
    if (status != EOK) {
        return status;
    }
    memset(&msg->o, 0, sizeof msg->o);
    return _RESMGR_PTR(ctp, &msg->o, sizeof msg->o);
}

/*
 * _IO_READ handler. Pattern from com.qnx.doc.neutrino.resmgr/topic/read_write_Sample_IO_READ.md:
 * verify the open mode, honour ocb->offset, tell the framework how many bytes are returned with _IO_SET_READ_NBYTES.
 * The reply is sent from inside the handler with MsgReply. resmgr_msgreply: com.qnx.doc.neutrino.lib_ref/topic/r/resmgr_msgreply.md (it wraps
 * MsgReply: com.qnx.doc.neutrino.lib_ref/topic/m/msgreply.md).
 * iofunc_read_verify: com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_read_verify.md
 *
 * The line is built when a read starts at offset 0 and kept in the OCB; later reads are served from that copy, so a
 * counter that changes between two reads cannot splice or lengthen the line.
 */
static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    size_t off;
    size_t nbytes;
    int status;

    if (ocb->hdr.attr == &g_cmd_attr) {
        return EBADF; /* the command name carries no line (root could open it for reading) */
    }
    status = iofunc_read_verify(ctp, msg, &ocb->hdr, NULL);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }

    off = (ocb->hdr.offset > 0) ? (size_t)ocb->hdr.offset : 0;
    if (tl_snapshot_stale(&ocb->snap, off)) {
        ocb->snap.len = format_stats(ocb->snap.data, sizeof ocb->snap.data);
    }
    nbytes = tl_snapshot_chunk(&ocb->snap, off, (size_t)msg->i.nbytes);

    _IO_SET_READ_NBYTES(ctp, nbytes);
    if (nbytes == 0) {
        return _RESMGR_NPARTS(0);
    }

    ocb->hdr.offset += (off_t)nbytes;
    ((iofunc_attr_t *)ocb->hdr.attr)->flags |= IOFUNC_ATTR_ATIME;
    /* MsgReply(rcvid, status, msg, size): status = nbytes is the read() return value (the resmgr_msgreply prototype in this SDP
     * has no status argument, so the explicit MsgReply form is used; both pages are cited above). */
    if (MsgReply(ctp->rcvid, (int)nbytes, ocb->snap.data + off, nbytes) == -1) {
        return errno;
    }
    return _RESMGR_NOREPLY;
}

/*
 * _IO_NOTIFY handler (ionotify / select / poll from a client). Pattern from
 * com.qnx.doc.neutrino.resmgr/topic/messages_Sample_IO_NOTIFY.md: hand the message to iofunc_notify() with the device's
 * notify array and the conditions that are already true. Alarms are edges, never a standing condition, so trig is 0 and a
 * client's _NOTIFY_ACTION_POLLARM always arms; the input thread fires it with iofunc_notify_trigger().
 * iofunc_notify: com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_notify.md (it replies to the client itself).
 */
static int io_notify(resmgr_context_t *ctp, io_notify_t *msg, RESMGR_OCB_T *ocb)
{
    /* Explicit per-condition thresholds (input, output, out-of-band): one alarm is enough to fire an armed client,
     * matching the count passed to iofunc_notify_trigger(). */
    static int counts[3] = {1, 1, 1}; /* not const: the prototype's constness differs between SDP versions */
    int rc;

    if (ocb->hdr.attr == &g_cmd_attr) {
        return ENOSYS; /* alarms are notified on the status name only */
    }
    if ((ocb->hdr.ioflag & _IO_FLAG_RD) == 0) {
        return EBADF; /* alarm notification is part of reading the status: an open that may not read cannot arm it */
    }
    lock_attr();
    rc = iofunc_notify(ctp, msg, g_notify, 0, counts, NULL);
    unlock_attr();
    return rc;
}

/*
 * close_ocb: drop any notification the closing client left armed, then the default close.
 * iofunc_notify_remove: com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_notify_remove.md
 * iofunc_close_ocb_default: com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_close_ocb_default.md (reserved is passed on as
 * received; it calls the mount's ocb_free; the iofunc OCB must be the first member of an extended one)
 */
static int io_close_ocb(resmgr_context_t *ctp, void *reserved, RESMGR_OCB_T *ocb)
{
    lock_attr();
    iofunc_notify_remove(ctp, g_notify);
    unlock_attr();
    return iofunc_close_ocb_default(ctp, reserved, &ocb->hdr); /* hdr is first: same address as the allocation */
}

/* Mount callouts for the extended OCB (a matched pair). com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_mount_t.md */
static struct tl_ocb *tl_ocb_calloc(resmgr_context_t *ctp, iofunc_attr_t *attr)
{
    (void)ctp;
    (void)attr;
    return calloc(1, sizeof(struct tl_ocb));
}

static void tl_ocb_free(struct tl_ocb *ocb)
{
    free(ocb);
}

static int usage(const char *prog)
{
    fprintf(stderr, "usage: %s (-i <path> | -r <shm name>) [-n <name>] [-D <seconds>] [-F <n>] [-S <seconds>] "
                    "[-W <downlink>] [-G <prio>] [-g <gid>]\n", prog);
    return 2;
}

int main(int argc, char **argv)
{
    const char *name = DEFAULT_NAME;
    char cmd_name[256];
    int opt;
    pthread_t tid;
    pthread_attr_t pattr;
    dispatch_t *dpp;
    resmgr_attr_t rattr;
    resmgr_connect_funcs_t connect_funcs;
    resmgr_io_funcs_t io_funcs;
    resmgr_context_t *ctp;
    char *end;
    unsigned long v;
    int rc;

    while ((opt = getopt(argc, argv, "i:r:n:D:F:S:W:G:g:")) != -1) {
        switch (opt) {
        case 'i':
            g_input_path = optarg;
            break;
        case 'r':
            g_ring_name = optarg;
            break;
        case 'n':
            name = optarg;
            break;
        case 'D':
            errno = 0;
            v = strtoul(optarg, &end, 10);
            if (errno != 0 || end == optarg || *end != '\0' || v > 3600) {
                return usage(argv[0]);
            }
            g_delay_s = (unsigned)v;
            break;
        case 'F':
            errno = 0;
            v = strtoul(optarg, &end, 10);
            if (errno != 0 || end == optarg || *end != '\0' || v == 0) {
                return usage(argv[0]);
            }
            g_fault_n = v;
            break;
        case 'S':
            errno = 0;
            v = strtoul(optarg, &end, 10);
            if (errno != 0 || end == optarg || *end != '\0' || v > 3600) {
                return usage(argv[0]);
            }
            if (!tl_stall_threshold_ok((uint32_t)(v * 1000ul))) {
                /* a stall must outlast the reader's freshness limit, or a hung tl_rx could pass for a silent node */
                fprintf(stderr, "tl_gw: -S must exceed %u ms\n", (unsigned)PRODUCER_FRESH_MS);
                return usage(argv[0]);
            }
            g_stall_ms = (uint32_t)(v * 1000ul); /* 0 = off */
            break;
        case 'W':
            g_down_path = optarg;
            break;
        case 'G':
            errno = 0;
            v = strtoul(optarg, &end, 10);
            if (errno != 0 || end == optarg || *end != '\0' || v < 1 || v > 254) {
                return usage(argv[0]);
            }
            g_guard_prio = (long)v;
            break;
        case 'g':
            errno = 0;
            v = strtoul(optarg, &end, 10);
            if (errno != 0 || end == optarg || *end != '\0' || v > 65535) {
                return usage(argv[0]);
            }
            g_policy_gid = (long)v;
            break;
        default:
            return usage(argv[0]);
        }
    }
    if ((g_input_path == NULL) == (g_ring_name == NULL)) {
        return usage(argv[0]); /* exactly one input */
    }
    if (g_ring_name != NULL) {
        g_input_path = g_ring_name; /* for the input error messages */
        if (g_fault_n > 0) {
            fprintf(stderr, "tl_gw: -F is for file replay only, ignored with -r\n");
            g_fault_n = 0;
        }
    }

    /* dispatch_create: com.qnx.doc.neutrino.lib_ref/topic/d/dispatch_create.md */
    dpp = dispatch_create();
    if (dpp == NULL) {
        fprintf(stderr, "tl_gw: dispatch_create: %s\n", strerror(errno));
        return 1;
    }

    memset(&rattr, 0, sizeof rattr);
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;

    /* iofunc_func_init: com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_func_init.md */
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    secpol_setup();
    connect_funcs.open = io_open;
    io_funcs.openfd = io_openfd;
    io_funcs.read = io_read;
    io_funcs.notify = io_notify;
    io_funcs.close_ocb = io_close_ocb;
    io_funcs.devctl = io_devctl;

    /* iofunc_attr_init: com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_attr_init.md */
    iofunc_attr_init(&g_attr, S_IFCHR | 0444, NULL, NULL); /* status line: read only for everybody but root */
    iofunc_attr_init(&g_cmd_attr, S_IFCHR | ((g_policy_gid >= 0) ? 0220 : 0200), NULL, NULL);
    if (g_policy_gid >= 0) {
        g_cmd_attr.gid = (gid_t)g_policy_gid; /* the policy's group may open the command name for writing (propose) */
    }

    /* iofunc_mount_init: com.qnx.doc.neutrino.lib_ref/topic/i/iofunc_mount_init.md (per-open OCB with the line snapshot) */
    iofunc_mount_init(&g_mount, sizeof g_mount);
    g_ocb_funcs.nfuncs = _IOFUNC_NFUNCS;
    g_ocb_funcs.ocb_calloc = tl_ocb_calloc;
    g_ocb_funcs.ocb_free = tl_ocb_free;
    g_mount.funcs = &g_ocb_funcs;
    g_attr.mount = &g_mount;
    g_cmd_attr.mount = &g_mount;

    /* resmgr_attach: com.qnx.doc.neutrino.getting_started/topic/s1_resmgr_resmgr_attach.md */
    if (resmgr_attach(dpp, &rattr, name, _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &g_attr) == -1) {
        fprintf(stderr, "tl_gw: resmgr_attach %s: %s\n", name, strerror(errno));
        return 1;
    }
    /* Second name on the same channel: <name>_cmd for proposals (resmgr_attach once per name, each with its attribute). */
    if (snprintf(cmd_name, sizeof cmd_name, "%s" TL_CMD_SUFFIX, name) >= (int)sizeof cmd_name) {
        fprintf(stderr, "tl_gw: name too long for the command name %s" TL_CMD_SUFFIX "\n", name);
        return 1;
    }
    if (resmgr_attach(dpp, &rattr, cmd_name, _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &g_cmd_attr) == -1) {
        fprintf(stderr, "tl_gw: resmgr_attach %s: %s\n", cmd_name, strerror(errno));
        return 1;
    }

    /* Guard state and its condition variable on the monotonic clock, BEFORE the decoder thread starts: the decoder signals
     * the condition variable for every ack or software-reset boot frame, and a tl_gw restarted in ring mode re-decodes
     * such frames at once (review 2026-12-08, item 2).
     * pthread_condattr_setclock: com.qnx.doc.neutrino.lib_ref/topic/p/pthread_condattr_setclock.md */
    {
        pthread_condattr_t ca;

        signal(SIGPIPE, SIG_IGN); /* a FIFO downlink whose reader is gone: EPIPE from write, not death */
        tl_guard_init(&g_guard, (uint16_t)(now_ms() ^ (uint64_t)getpid())); /* a fresh cmd_seq after a restart */
        g_guard_ready = (g_ring_name == NULL); /* ring mode: ready after guard_restore() */
        if (g_ring_name != NULL) {
            g_input_alive = 0; /* ring mode: not alive until ring_thread has seen a fresh beat (finding 1) */
        }
        /* The guard computes its deadlines on CLOCK_MONOTONIC (now_ms). If the condition variable stayed on CLOCK_REALTIME,
         * pthread_cond_timedwait would see every deadline (ms since boot) as long past and the SCHED_FIFO 71 guard thread
         * would spin: refuse to start instead (review 2026-12-09 finding 7). */
        rc = pthread_condattr_init(&ca);
        if (rc == 0) {
            rc = pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
            if (rc != 0) {
                fprintf(stderr, "tl_gw: pthread_condattr_setclock(CLOCK_MONOTONIC): %s; not starting\n", strerror(rc));
                pthread_condattr_destroy(&ca);
                return 1;
            }
            rc = pthread_cond_init(&g_gcv, &ca);
            pthread_condattr_destroy(&ca);
        }
        if (rc != 0) {
            fprintf(stderr, "tl_gw: pthread_cond_init: %s\n", strerror(rc));
            return 1;
        }
    }

    /* pthread_create: com.qnx.doc.neutrino.lib_ref/topic/p/pthread_create.md (detached input thread) */
    pthread_attr_init(&pattr);
    pthread_attr_setdetachstate(&pattr, PTHREAD_CREATE_DETACHED);
    rc = pthread_create(&tid, &pattr, (g_ring_name != NULL) ? ring_thread : input_thread, NULL);
    pthread_attr_destroy(&pattr);
    if (rc != 0) {
        fprintf(stderr, "tl_gw: pthread_create: %s\n", strerror(rc));
        return 1;
    }

    /* Guard thread at its own fixed priority (its state and condition variable were set up before the decoder thread). */
    {
        struct sched_param sp;

        memset(&sp, 0, sizeof sp);
        sp.sched_priority = (int)g_guard_prio;
        pthread_attr_init(&pattr);
        pthread_attr_setdetachstate(&pattr, PTHREAD_CREATE_DETACHED);
        pthread_attr_setinheritsched(&pattr, PTHREAD_EXPLICIT_SCHED);
        pthread_attr_setschedpolicy(&pattr, SCHED_FIFO);
        pthread_attr_setschedparam(&pattr, &sp);
        rc = pthread_create(&tid, &pattr, guard_thread, NULL);
        pthread_attr_destroy(&pattr);
        if (rc != 0 && g_down_path == NULL) {
            /* No downlink (-W): the guard can only reject (rej_no_downlink), so it does not need its priority; a tl_gw
             * without the priority ability runs as before this branch (review 2026-12-08). With -W it must have it. */
            fprintf(stderr, "tl_gw: guard thread at priority %ld: %s; no downlink, so it runs at the inherited priority\n",
                    g_guard_prio, strerror(rc));
            pthread_attr_init(&pattr);
            pthread_attr_setdetachstate(&pattr, PTHREAD_CREATE_DETACHED);
            rc = pthread_create(&tid, &pattr, guard_thread, NULL);
            pthread_attr_destroy(&pattr);
        }
        if (rc != 0) {
            fprintf(stderr, "tl_gw: guard thread at priority %ld: %s\n", g_guard_prio, strerror(rc));
            return 1;
        }
    }

    /* resmgr_context_alloc: com.qnx.doc.neutrino.lib_ref/topic/r/resmgr_context_alloc.md */
    ctp = resmgr_context_alloc(dpp);
    if (ctp == NULL) {
        fprintf(stderr, "tl_gw: resmgr_context_alloc: %s\n", strerror(errno));
        return 1;
    }

    for (;;) {
        /* resmgr_block: com.qnx.doc.neutrino.lib_ref/topic/r/resmgr_block.md
         * resmgr_handler: com.qnx.doc.neutrino.lib_ref/topic/r/resmgr_handler.md */
        ctp = resmgr_block(ctp);
        if (ctp == NULL) {
            fprintf(stderr, "tl_gw: resmgr_block: %s\n", strerror(errno));
            return 1;
        }
        resmgr_handler(ctp);
    }
}
