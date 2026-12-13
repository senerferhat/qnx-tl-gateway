# Limits (full list)

Moved from the README (nothing removed). Back to the [README](../README.md).

## Short list (as it stood in the README)

Synthetic battery values and synthetic model training data; the model's lead may rest on one generator assumption (a node
about to hang first thins its frame rate); the copilot's verifier checks counts and keywords, not reasoning (an unchecked sentence is shown as "not checked"; `docs/copilot.md`); killing `tl_rx`
on a live port loses its in-flight bytes; the policy process is capped at priority 12 by `procnto -P 11` and a locked
priority subrange, so it still competes with anything at 1..12, and the memory cap (`RLIMIT_AS`, `RLIMIT_DATA`: `docs/guard-and-policy.md` "Memory cap") bounds mapped memory only: file space
written into `/dev/shmem` is not tested;
QEMU x86_64 only (aarch64le is built, not run); the QNX guard ran against the real board five times (QNX in QEMU, the
board over USB/IP; a reboot of a silent board and the alarm latch were shown against the fake node only: the board cannot
be made silent without touching it);
the reader's heartbeat supervisor is plms, not HAM (HAM is not in this SDP; QNX's plms migration guide maps it);
the live board results are attended runs, not a long soak (the unattended 200-kill soak of `./gate.ps1 -Soak` runs against a synthetic board in QEMU); no timing figures by design; not certified.
(Since 2026-12-10 the security policy case runs on an enforcing image; its limits are in the full list.)

## Full list

- **Zero frame loss is claimed for killing the decoder in ring mode only** (`tl_gw -r`, fed by `tl_rx`). Measured: on the live
  board, on the final code (`2a44e85`, 2026-12-10), 20 kills of `tl_gw` under `slm` lost 0 frames with a clean start
  (`KILL_WARMUP_ERRS=0 seq_lost=0`, `KILL_RING kills=20 of=20 frames_ok=35174 seq_lost=0 overruns=0 restarts_resumed=20`,
  `KILL_LOST=0`, `KILL_SILENT=0`, `KILL_RC=0`; `docs/evidence.md` "Rerun on the final code of the submission", log
  `docs/runs/2026-12-11-killring-live-final.txt`). One attempt before it lost the USB link to the board after kill 14
  and does not count (`docs/runs/2026-12-10-killring-live-linkdrop.txt`; the script now fails a run whose stream is silent).
  Run 4 on `0e6cc73` (2026-12-06) gave the same result (`frames_ok=34354`, `docs/runs/2026-12-06-killring-live-run4.txt`).
  Earlier evidence: run 1 on `c30939f` also lost 0 frames over 20 kills
  (`frames_ok=35493`, `docs/runs/2026-12-06-killring-live.txt`). Runs 2 and 3 lost 0 across kills but had decode errors at
  start-up, fixed in `867d695` (COM2 raw without flow control from boot, input buffered before `tl_rx` opened the port
  discarded). In the VM, 20 kills mid-replay gave `RING_SOAK kills=20 frames=11429 expected=11429
  lost=0` (`docs/evidence.md` result 13, checked by every gate). Killing `tl_rx` still loses the bytes in flight (see the ring
  mode limits below).
- **Without ring mode (`tl_gw -i`), a restart loses frames.** One attended live-board run (`scripts/board-killtest.ps1`,
  attended run, 2026-12-06) measured `KILL_LOST=6` frames (`docs/evidence.md` result 12 and "Limits"). `KILL_LOST` is an upper bound from a single run. One of the 6 is the
  half frame dropped by the new instance's start-up sync; the rest are bytes the killed process had already read from
  `devc-ser8250` but not decoded, which one process that both reads and decodes cannot avoid. Earlier configuration
  (`tcflush` plus 1 s back-off): 121 frames lost.
- `slm` stops restarting a component that dies too often; the default is 2 recoveries per minute (`slm.md`, option `-R`). The
  gate's soak starts `slm -R 30/min`. A supervised `tl_gw` under the default would be restarted at most twice a minute.
- The 10-cycle restart soak in the VM replays a file, so it measures restart success only, not frame loss or timing
  (`docs/evidence.md`, result 11).
- **Ring mode (`-r`) limits** (`docs/evidence.md` "Limits"): the zero-loss claim covers killing the decoder (`tl_gw`) only. Killing
  `tl_rx` still loses the bytes in flight. Under slm a dead `tl_rx` is not restarted (with plms, `-h` and `-K` it is: the HANG case): the SLM configurations use `<SLM:repair>stop</SLM:repair>` for `tl_rx`, so its `tl_gw` is stopped too and
  the device name disappears instead of going silent; restarting the pair (a new ring) is a manual step.
  `alarms` may count 1 if `tl_gw` starts between `tl_rx`'s `shm_open` and the formatting of the ring (it retries; the soak does
  not check this). Only one `tl_gw -r` uses a ring: it claims the ring with its pid and a second live instance waits with
  `input_err=EBUSY`. Both programs must run as the same user (the ring is created with mode 0600). After a resume, alarms
  raised by the few re-decoded bytes can notify `tl_watch` clients a second time. Overruns (`tl_rx` dropped bytes because the
  ring was full) raise an alarm. A long stretch of line noise without `0x00` does not stop the ring: the decoder also commits
  at least every quarter ring while it holds no partial frame (`tests/test_tl_ring.c`, 70 KiB of noise through a 4 KiB ring).
  The live results are attended runs of 20 kills each (five runs; the final code is the run of 2026-12-10), not a long-term soak.
  The gate's opt-in soak (`./gate.ps1 -Soak`) kills the decoder 200 times in one unattended run, but against the
  synthetic board on QEMU's second serial port (a FIFO pair fed by a script at the feeder's own pace), in one run of one
  boot: it says nothing about a USB/IP link drop, the real UART or long-term behaviour
  (`docs/runs/2026-12-11-soak-200-kills.txt`: `KILL_RING kills=200 of=200 frames_ok=41588 seq_lost=0 overruns=0 restarts_resumed=200`, `KILL_SEQ_CHECK first_seq=1464 last_seq=43051 ... match=1`).
- In the live ring kill test the `polls=` value of each `RING_KILL` line counts the status polls until `/dev/tl_live`
  answered again; it is a count, not a restart time (counts only).
- With `-i`, the first start on the live board showed `err_oversize=1` (bytes received before the port was set to 115200).
  The image now starts COM2 at 115200, raw, without flow control (`devc-ser8250 -e 3f8,4 -b 115200 -E -F -I 16384 2f8,3`),
  and the final-code live run's warm-up showed all err_* at 0 (`docs/evidence.md` "Final-code rerun").
- An alarm raised between a pulse and the next re-arm is not delivered as its own pulse (one-shot arm in `tl_watch`); the
  `alarms=` counter still counts it.
- **Sender restart (board RESET) limits** (`docs/evidence.md` "Limits"; `docs/tl-proto-v1.md`): a hello, or a boot
  frame with no hello just before it, is recognised as a restart. If the hello and the boot frame are both lost, the restart
  is not recognised and the jump still counts as loss (`seq_lost`) or as `seq_unexpected`. A frame error's alarm is held
  until the next valid frame (so a reset's cut frame folds into its restart alarm). In direct serial mode (`-i /dev/serN`)
  there is no idle flush (blocking read): a frame error followed by silence alarms only at the next frame or an input
  failure. In ring mode (`-r`) a held alarm is flushed once the ring has been empty for the configured idle time (`IDLE_FLUSH_MS`). The real-board RESET
  demo passed: one alarm per RESET press, shown on the real board (3 presses, 3 alarms, 0 lost; attended run 3,
  `docs/evidence.md` "Real-board RESET demo").
- Fault injection (`-F`) works on file replay only.
- The VM has no network device. aarch64le binaries are built by the gate but not run anywhere (not measured).
  **An aarch64le boot was tried on 2026-12-11 and stopped at the first step, the image build.** `mkqnximage --type=qemu
  --arch=aarch64le` is a documented target (`com.qnx.doc.neutrino.utilities/topic/m/mkqnximage.md`: `--arch=x86_64|aarch64le`
  and the table of virtual machines, "QEMU ... x86-64, AArch64"), and the SDP's own QEMU definitions
  (`host/common/mkqnximage/qemu/snippets/definitions.type_qemu`) name the startup program of that target:
  `startup-qemu-virt`. The installed SDP does not have it: the build ended with `output/build/ifs.build:23 Host file
  'startup-qemu-virt' not available`, `Failed to create ifs boot image`, and `target/qnx/aarch64le/boot/sys` holds
  `procnto-smp-instr` and the boot headers but no startup program at all (`target/qnx/x86_64/boot/sys` has `startup-x86`
  and `startup-apic`). The drivers that target needs are present (`devc-serpl011`, `devs-vtnet_mmio.so`), and
  `qemu-system-aarch64` is on the host. Which QNX Software Center package holds `startup-qemu-virt` was not determined
  (no page of the local doc library names it); installing a package is a maintainer action. The scripts prepared for
  the boot (an architecture option for the VM scripts, the smoke script without its COM2 check on a machine with one
  UART) were not proven and are not in the tree.
- The frame decoder's own limits (16-bit CRC, no retransmission, `seq_lost` assumes an ordered link): `docs/tl-proto-v1.md`.
- **Guard limits.** The QNX guard ran against the board in five clean runs of `scripts/board-guard.ps1` (QNX 8.0 in
  QEMU on x86_64, the board over USB/IP; runs 1-3 before the in-flight command was resumed, runs 4 and 5 after, run 5
  on the final code: `docs/evidence.md` results 37, 41 and 42); the remote reboot of a silent node and the alarm latch ran against `tl_fakenode`
  only (gate cases GUARD and LATCH). In ring mode (`-r`) the envelope's
  time limits (one command per 2 s, `safe_mode` per 10 s, `reboot` per 60 s), the guard's counters, its
  `node_unresponsive` alarm count and the next `cmd_seq` are saved in the ring's side slot and continue after a restart of
  `tl_gw` (VM case GUARDKILL; line fields `guard_resumes= inflight_dropped= guard_restore=
  guard_save_err=`). A command in flight at the kill is resumed (review 2026-12-09 finding 4): its cmd_seq, opcode,
  argument and try count are in the saved state, so the node's ack still matches in the new instance (`acked`, no `acks_stale`);
  the ack timeout runs again from the restart, so a lost ack gives the usual resends (the node treats a repeat as a duplicate)
  and a resumed reboot obeys the reboot rule at its resend. The node's last mode, period and ack are saved too (`node_mode=`
  stays). `inflight_dropped` now counts only a command that cannot be resumed (an older copy of the state, an invalid saved
  command). A kill between a command's write and the save after it (a window of one write) leaves `cmd_written` /
  `frames_written` one lower than the frames the node received; a boot frame re-decoded after a restart can set
  `node_mode=-1` again until the next ack. The state lives in the ring: a `tl_rx` restarted without
  `-K` formats a new ring and the state is gone. With `-i` (no ring) a restarted `tl_gw` starts the envelope and counters
  from zero and picks a fresh `cmd_seq` from the clock and its pid; a collision with the node's last applied `cmd_seq`
  (about 1 in 65 535) costs nothing for a different command (the node judges it on its own: duplicate only when
  `cmd_seq`, opcode and argument all match, design decision 2026-12-08 19:55); for the very same command it shows as
  `ack_not_applied` (the command was already in force), not silently. Proposals refused because the queue was full are
  counted (`rej_queue_full`) but not logged one by one (a flood would flood the log). "Another alarm latched" for the reboot
  rule means a gateway path fault that is still active once the node is silent (design decisions 2026-12-08 22:30 and 2026-12-09
  00:55): an outage of the reader's input, or a ring overrun still in progress (`alarm_latched=` on the line); a hung
  reader is refused by its own verdict, `rej_reboot_blind`. Past incidents do not count: a node that sends a damaged
  frame, or loses the tail of its last burst to a ring overrun, and then hangs is rebooted (gate case LATCH, L1; the
  overrun variant is host-tested only).
  Battery bits are the node's last report: shown, and marked `bat_stale=1` while the node is silent, never latched (L2).
- **Security policy limits.** The gate's sixth boot runs an image built with `mkqnximage --secpol=secure`: the console
  shows a policy id marked `(immutable)`, no secpolgenerate, and a type on every process but procnto and the boot
  script's shells (`docs/runs/2026-12-11-secpol-secure.txt`, `docs/guard-and-policy.md`); that the policy is pushed
  before the first service is the SDP page's statement about such an image, not something the case measures. Enforced and shown: `tl_policy_t` is refused the serial port and a write open of the
  status name while both file modes are `crw-rw-rw-`, a type with no channel rule cannot read the status name, a type
  with the channel rule but without the permission and root without a type cannot open the command name for writing
  while `tl_policy_t` can and its proposal reaches the guard, `tl_gw` runs and decodes under `tl_gw_t`. Not enforced or not covered: (1) the other gate boots (smoke, COM2, supervisor,
  guard, copilot) run on images without a policy, where `tl_gw` checks file modes only; (2) `vm/secpol/system.pol` is
  secpolgenerate's output for the stock image's services from one boot of one case, not a reviewed production policy,
  and it allows only what those services did then (an ssh login or a qconn session is untested); (3) the boot script's
  own shell and procnto have no type, and the case excuses the process name `sh` as such, so another untyped shell
  would pass its check; (4) the image's USB service has no type in the policy and is refused at boot
  (`on: Undefined type io_usb_t`); (5) `tl.pol` names this case's device names (`/dev/tl_s`, `/dev/tl_s_cmd`) and gives
  rules to `tl_gw_t`, `tl_policy_t` and the two test types `tl_none_t` and `tl_reader_t` only: ring mode under slm (`tl_rx_t`), `tl_watch`, `tl_dash`,
  `tl_copilot` and the guard's downlink were not run on the enforcing image; (6) the custom permission covers WRITE
  opens of the gateway's two names and each proposal; who may read is decided by the channel connect rule, and the
  per-proposal check was shown with processes that open the name themselves, not with a descriptor handed from one
  process to another; (7) with a policy in use
  that lacks the class `tl_gw_name`, `tl_gw` refuses every write open (fail closed), which is host-untested and was
  not run in a VM; (8) the refusal is shown by errno and by `tl_gw`'s log line: the enforcing image has no
  secpolgenerate, so there is no kernel-side deny log as on the earlier development-mode image; (9) `tl_gw` reads the
  policy once, at start: on an image whose policy can still change, a policy pushed after `tl_gw` started is not seen
  (not reachable on the enforcing image, whose policy is immutable); (10) `tl_gw` is linked against `libsecpol` and
  needs `libsecpol.so.1` to load on every image, with or without a policy: it is in the images `mkqnximage` builds
  here (the five gate boots without a policy run the same binary), and an image put together another way must carry it;
  (11) `openfd_wr=EACCES` shows that `openfd()` cannot add write access to a read-only open, not which layer refused:
  `tl_gw` has a handler that refuses it, and the SDP page gives the same error for the call itself.
- **Message length checks in `tl_gw` are not attack-tested.** The devctl handler checks the header and the proposal
  record against the bytes of the current message and refuses a battery request that leaves no room for its reply in
  the receive buffer (a devctl at the end of a full combine message; found by a security read of the code on
  2026-12-11, fixed the same day). The gate exercises the normal requests only; no case sends a crafted combine message.
- **QNX licence terms are not settled here.** `libplms` (QNX SDP) is now linked dynamically, so its code is no longer
  copied into `tl_rx` (it needs `libplms.so.1` at run time, like `libc.so.6`). Every QNX binary still contains the SDP's
  C start-up objects that `qcc` links in, so the terms matter for any binary, not only for `libplms`. The only licence text in the installed SDP is the
  EULA wrapper `target/qnx/usr/help/eclipse/features/com.qnx.tools.ide.doc.qnx.software.development.platform_8.0.0.20241204/license.html`:
  it points to the Development License Agreement for the licence class on the user's certificate (commercial, partner or
  non-commercial) and holds no per-library terms. Per-file notices are only in the QNX Software Center behind a myQNX login
  (`com.qnx.doc.copyright/topic/ic_licensing_coverpage.md`), so redistribution terms for SDP runtime files (`libplms.so.1`,
  `plms`, `libc`) are unchecked. The repository holds no QNX binaries (`build/` is ignored); a VM image or a binary release
  is built locally from the user's own SDP. Check the terms in the QNX Software Center before publishing any image or binary.
