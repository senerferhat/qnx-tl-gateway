# Policy, health, model, command guard, heartbeat, dashboard

Moved from the README (nothing removed). Back to the [README](../README.md).

## Policy, health, model and command guard (`main`)

These parts add a "smart" layer that can never take the CPU from the critical path, and a command channel to the node
that only the gateway's guard can write. Contract for the command channel: `docs/command-channel.md`.

### tl_policy (isolated process)

`src/tl_policy.c`. Usage and every option are in the header comment of that file. It reads the `/dev/tl` line every sample
(default 500 ms period) and never opens the serial port or the ring. Isolation, set up before the first sample:
`SCHED_SPORADIC` (normal priority 12, low priority 1), `PROCMGR_AID_PRIORITY` kept only for the subrange 1..12 and locked,
then a switch to a non-root user, then every other ability denied and locked. By default QNX 8.0 needs no ability for
priorities 1..63 (an earlier version of this entry printed `fifo63=ok`), so the VM image starts `procnto -P 11`
(`vm/definitions.tl`): only 1..10 is unprivileged, and every priority from 11 up needs the ability, which tl_policy holds
for 11..12 only. Before the change, `pidin abilities` in the VM showed that the drivers that drop root (`devb-eide` uid 20,
`io-sock` uid 33, `pipe`, `slogger2`) keep the priority ability in the non-root domain, so they still run their service
threads at 21; `random` (uid 22) runs at 10. A self-test line (`TL_POLICY_SELFTEST ...`) shows the raises to 70 and 200 fail
with `EPERM` (as root and as uid 1000), `SCHED_FIFO` 12 is allowed and 13 and 63 fail with `EPERM`, and reads the priority
back. The gate also prints procnto's arguments (`ISO_PROCNTO ... -P 11`) and, as information (not a check: a receive
thread floats to its last client's priority), each driver's service-thread priority (`ISO_DRIVERS service_thread_prio:
devc-ser8250.1=24 devb-eide.2=21 io-sock.1=21`); it fails if devc-ser8250, devb-eide or io-sock lacks the priority ability
(`ISO_NOPRIO`). The guarantee: tl_policy never runs above 12, below the critical path (`tl_rx`, `tl_gw` at 70, the guard thread at 71).
The gate checks this with a CPU burn and a kill of the decoder mid-stream on **one vCPU** (`vm/post_start.supervisor`).

Least privilege, two layers:
- **uid and file modes** (every gate, guard boot): tl_policy runs as uid 1000; `/dev/tl` is 0444 and proposals go only to
  the command name `/dev/tl_cmd` (0220, the policy's group); the board's port is made 0600. From inside tl_policy:
  `open_tl_wr=EACCES open_serial=EACCES`.
- **QNX security policy, enforced** (every gate, sixth and last boot, `vm/post_start.secpol`): the image is built with
  `mkqnximage --secpol=secure` and the policy `vm/secpol/system.pol` + `vm/secpol/tl.pol`
  (`scripts/qnx-vm.ps1 -Secpol secure -Policy ...`). In such an image the start script pushes the compiled policy
  before the first service starts (the SDP page on `mkqnximage` and security policies says so; the console shows the
  result: a policy id and `(immutable)`); secpolgenerate is not in the image, so every type is held to the policy, not
  one type on an open development image
  (`SECPOL_MODE mode=secure secpolgenerate_dev=absent ... policy_id=policy id:<id> (immutable)`).
  - The rules of `tl_policy_t`: `setuid`/`setgid` 1000, priorities 1..12, a channel connection to `tl_gw_t` only
    (`nonroot`, so the grants hold after it drops root), and a write open of the command name. It has no other
    ability or channel rule; plain file access (its own output file under `/dev/shmem`) is still decided by file modes.
  - **The serial port.** `/dev/ser2` is left `crw-rw-rw-`, so the file mode would allow the open; tl_policy (started
    `on -T tl_policy_t`) gets `open_serial=EPERM`: its type has no connection to the serial driver's type.
  - **Writing the status name.** `tl_gw` asks the policy about every write open of its two names: the policy's class
    `tl_gw_name` has one permission, `open_write`, and each name is an object type (`tl_status_t`, `tl_cmd_t`). The
    policy holds `allow tl_policy_t tl_cmd_t:tl_gw_name open_write;` and no rule for `tl_status_t`. The case makes the
    status name `crw-rw-rw-` first, and tl_policy still gets `open_tl_wr=EPERM` (`tl_gw: secpol denied a write open of
    the status name`), while `propose=open` shows the allowed write open of the command name. Without a policy
    (every other image) `tl_gw` checks file modes only; with a policy that lacks the class it refuses every write open.
    `tl_gw` also refuses write access asked for later through `openfd()` on a read-only open (`openfd_wr` in
    tl_policy's self-test line, in the guard boot and in this one), and it asks the policy again for every proposal,
    so a descriptor that reached another process is not enough to propose.
  - **Who may propose** (`SECPOL_PROPOSE`, one ping through `tl_propose` on the command name, whose file mode admits
    uid 0 and gid 1000): `tl_policy_t=ok` (the proposal reaches the guard: `guard proposal op=ping arg=0
    verdict=rej_no_downlink`, this case has no downlink); `tl_reader_t=EPERM`, a type that reaches the channel and
    reads the status name but has no `tl_gw_name` permission; `root_untyped=EPERM`, root without a type (the boot
    script's own shell). Being root is not enough under the policy.
  - A type with no channel rule (`tl_none_t`, uid 1000) cannot even read the world-readable status name
    (`cat: /dev/tl_s: Operation not permitted`); the same command as `tl_policy_t` can.
  - The gateway works under its own type: `tl_gw` runs as `tl_gw_t` (attach of its two names, the abilities its start
    needs, the disk driver) and decodes the whole capture (`SECPOL_GW frames_ok=11429 seq_lost=0`).
  Log: `docs/runs/2026-12-11-secpol-secure.txt`. **What is not enforced or not covered:** `system.pol` is
  secpolgenerate's output for the stock image's services from one boot, not a reviewed production policy; the boot
  script itself and procnto run without a type; the image's USB service has no type in the policy and is refused; the
  policy names this case's device names (`/dev/tl_s`); ring mode under slm (`tl_rx_t`), `tl_watch`, `tl_dash` and
  `tl_copilot` have no rules and were not run on the enforcing image; read opens are decided by the channel rule, not
  by the custom permission (`docs/limits.md`).

### Memory cap (`tl_policy`, `tl_copilot`)

`src/tl_memcap.h`. Both smart processes set `RLIMIT_AS` (mapped address space) and `RLIMIT_DATA` (heap: anonymous private
mappings) as hard limits (soft = hard) before they read any input, so a runaway allocation fails with `ENOMEM` in that process
instead of taking RAM from the critical path. QNX pages (local doc library): `com.qnx.doc.neutrino.lib_ref/topic/s/setrlimit.md`
(limits are inherited by the processes it creates; raising a hard limit needs `PROCMGR_AID_RLIMIT`),
`.../topic/p/prlimit.md` (both resources apply on QNX 8.0; the failure is `mmap()` with `ENOMEM`),
`com.qnx.doc.neutrino.user_guide/topic/limits_SharedMemory.md`; `<sys/resource.h>` of the SDP defines `RLIMIT_DATA` 2 and `RLIMIT_AS` 6.

- `tl_policy -M <MiB>` (default 64, 16..1024): address space = MiB, heap = MiB/2.
- `tl_copilot -M <margin MiB>` (default 1024, 16..8192): address space = size of `<model dir>/model.gguf` + margin, heap = margin (the
  model is a file mapping, which `RLIMIT_DATA` does not count). A real run without a readable model file exits 4. The llama child
  inherits both limits, and it maps the model, so the address-space cap must hold the model plus the child's libraries, thread
  stacks, 2048-token context and compute buffers. With the 0.5B model (468 MiB file) the address-space cap is 1492 MiB (heap 1024 MiB) and the model loads and
  answers; the lower bound was not measured. With `-M 16` the child cannot load the model (exit 5): the proof that the child is capped.
- Self-test line, printed after the abilities were locked: `TL_MEMCAP <who> as_mib=<n> data_mib=<n> alloc_under=ok
  alloc_over_as=ENOMEM alloc_over_data=ENOMEM raise_hard=EPERM`: 1 MiB mappings succeed (a cap below the process's own use cannot
  pass); a shared anonymous mapping of the address-space cap's size fails with `ENOMEM` (`RLIMIT_DATA` does not count shared
  mappings, so only `RLIMIT_AS` refuses it); a private anonymous mapping of the heap cap's size fails with `ENOMEM`; raising the hard
  limit back to unlimited fails with `EPERM`. Anything else exits 3 (`tl_policy`) or 4
  (`tl_copilot`). The supervisor boot (`ISO_MEMCAP`) and the copilot boot (`COPILOT_MEMCAP`, `COPILOT_MEMCAP_LOADS`,
  `COPILOT_MEMCAP_CHILD`) check it: `docs/runs/2026-12-09-memcap.txt`.
- Not covered: file space written into `/dev/shmem` (it uses memory without a mapping in the writer), and other processes.

### Health score

`lib/tl_health.{h,c}`, host-tested in `tests/test_tl_health.c`. A score 0..100 and a level OK / DEGRADED / CRITICAL over a
sliding window of per-sample counter deltas (bad frames, sequence loss, alarms, stalls, input errors). Going up a level needs
the threshold plus a hysteresis; going down is immediate; a missing line for several samples is CRITICAL (no stale OK).

### Anomaly model

`lib/tl_model.{h,c}` (a logistic model in plain C, weights in `lib/tl_model_weights.h`) and `lib/tl_track.{h,c}` (grades
each warning live). The model estimates whether the link goes **silent** (a silent sample or an input stall) within the next
`TL_MODEL_HORIZON` samples; it predicts, it does not restate the current state. Training and evaluation: `scripts/model/`
(`gen_dataset.py`, `train.py`, `make_demo.py`), dumped by `tools/tl_model_dump.c`; the evaluation with TP/FP/FN counts and
the comparison with the rule-based health score is `docs/model-eval.md`. Every model event is printed next to the
ground-truth counters (`TL_MODEL warn|onset|false_warning ...`). No battery or chemistry claims are made.

### Command guard in tl_gw

`lib/tl_cmd.{h,c}` (frame encoder, command and ack codec, envelope constants, guard state machine; host-tested in
`tests/test_tl_cmd.c`, including the contract's golden vectors) and the guard thread in `src/tl_gw.c`.

- New `tl_gw` options: `-W <downlink>` (the port, or in the VM a FIFO to `tl_fakenode`, that the guard writes),
  `-G <prio>` (guard thread, `SCHED_FIFO`, default 71), `-g <gid>` (the group allowed to propose). `tl_gw` attaches two
  names: the status name `/dev/tl` (mode 0444: everybody reads the line, only root can open it for writing) and the
  command name `/dev/tl_cmd` (mode 0220 with the `-g` group: only root and that group can open it, and only for writing).
  A proposal is accepted only on a write open of the command name (`EBADF` otherwise); on an image with a security
  policy the sender's type also needs the policy's permission, asked for each proposal (`EPERM` otherwise).
- `tl_policy -A` proposes a command with `devctl(TL_DCMD_PROPOSE)` (`src/tl_dcmd.h`). The devctl handler only queues
  (16 slots, `EAGAIN` when full); the guard thread decides, writes approved frames only, waits for the ack (500 ms,
  2 retries with the same `cmd_seq`, then one `node_unresponsive` alarm).
- Envelope: opcode and argument ranges, rate limits, `safe_mode` at most once per 10 s, `reboot` only while the node is
  silent, the gateway's own input is running (ring mode: `tl_rx` beats into the ring header from every wait, at least once per
  0.5 s read timeout; the guard needs a beat younger than 750 ms, one read timeout plus slack, seeded from the header before
  the guard may decide, so a start-up or a hung `tl_rx` is never a silent node: `rej_reboot_blind`; `-S` must exceed 750 ms,
  and `tl_policy` proposes no reboot while `input_alive=0`) and no other alarm is latched, at most once per 60 s.
  The reboot rule is checked again before each resend: if the node talks again by then, the reboot is dropped
  (`reboots_cancelled`), so a resend never reboots a talking node.
- Node contract (`docs/command-channel.md` design decisions; the node's `protocol.md` "Downlink"): a lone `0x00` before every
  command frame; acks matched by `cmd_seq` (sensor frames may come between a command and its ack); a resent reboot whose
  first ack was lost is answered `duplicate` by the rebooted node and counts once; a boot frame with the software reset bit
  completes a reboot in flight. Host tests encode and decode the node's golden vectors D0..D4 and K0..K4.
- The guard sets a serial downlink raw itself (a `0x0A` in a frame must not become `0D 0A`) and writes without blocking: a
  downlink that takes nothing for 200 ms is a refused write (`write_err`).
- Every verdict is counted on the `/dev/tl` line after `input_stall`: `guard= proposals= accepted= cmd_written=
  frames_written= write_err= acked= ack_not_applied= acks_stale= retries= node_unresponsive= reboots_seen= reboots_cancelled=
  acks_dropped= input_alive= rej_<reason>=... devctl_bad= node_mode= node_period_ms= node_rx_bad= last_verdict=<op>:<verdict>`
  (`rej_reboot_blind` is the last reason).
- `src/tl_fakenode.c` is a fake node for the VM: it replays a tick file (model case) or, in live mode, sends frames and
  obeys commands as the contract says (acks, a duplicate only when `cmd_seq`, opcode and argument all equal the last
  applied command, safe mode, reboot with a boot frame, the reboot command kept across it, a sensor frame between each command and its ack, `-H` hang, `-U` deaf, `-L` lose the
  reboot ack and boot slowly). It counts the lone `0x00` bytes it receives (`idle_zeros`) so the gate checks that the guard
  sent one before every command frame.

### Heartbeat for a hung tl_rx

The task asked for a HAM heartbeat. The QNX SDP 8.0 installed here ships no HAM (no `ha/ham.h`, no `libham`, no `ham`
binary, only its documentation). It ships `plms`, QNX's process launch and monitor service, whose guide "Migrate from HAF to
QPLMS" maps `ham_attach_self()` plus `ham_heartbeat()` to a plms component with a monitor task plus
`fsp_plms_WatchdogHeartbeat()`. So `tl_rx -h` beats to plms from its main loop (it also beats while it waits: a serial
read returns after 0.5 s on a quiet line, a FIFO is polled with a timeout, and the end-of-file wait sleeps in steps, so a
quiet line is not a hang). With or without `-h`, the same loop counts a beat in the ring header, which `tl_gw -r` shows as
`input_alive` and the guard uses (above).
plms can only monitor a process it launched, so plms launches `tl_rx` (`vm/plms-tl.conf`: monitor, recovery RESTART, a
SIGKILL after the stop signal for a stopped process) and slm launches only `tl_gw` (`vm/slm-hang.xml`): one supervisor
per process, so they cannot fight. With `-K` the restarted `tl_rx` takes the ring over, so `tl_gw -r` keeps running; it
takes it only from a producer that no longer exists (compare-and-swap on the producer's pid in the ring header), it exits if
the old one is still there, and it does not continue a ring whose producer had reached the end of its file (it never
re-creates the ring under a running `tl_gw`).
`libplms` is linked dynamically into `tl_rx` (`-lplms`, `scripts/build-qnx.ps1`); the image gains
`/bin/plms` and `/lib/libplms.so.1` from the SDP (`vm/system_files.custom`).

VM case HANG (in `vm/post_start.guard`): `tl_rx` is stopped with SIGSTOP mid-replay; plms restarts it; the case checks one
restart with the ring taken over, the hung pid gone, no restart while `tl_rx` sits quiet at the end of the file, `tl_gw`'s pid
unchanged (slm did not act), and the whole capture decoded (`frames_ok=11429`, `seq_lost=0`, `rx_restarts=1`).
Limit: on a live serial port the bytes the hung `tl_rx` had read but not stored are lost; with a replayed file none are.

### Operator view (`tl_dash`)

```
tl_dash [-p <path>] [-s <policy status file>] [-a <tl_watch output>] [-g <tl_gw log>] [-C <copilot log>] [-c <count>] [-i <ms>] [-n]
tl_dash -B [-p <path>]
```

`src/tl_dash.c`, rendering in `lib/tl_view.{h,c}` (host-tested in `tests/test_tl_view.c`). Read only. Each refresh reads the
`/dev/tl` line and, with `-s`, tl_policy's status file (`tl_policy -o`), and prints one screen. The first row, STATE, sums
it up (link word `up` / `silent` / `input_error` / `ended` / `unreadable`, frames lost, alarms, health, guard, the command
in flight). Then: LINK (frames, lost, errors,
alarms, input state, sender and `tl_rx` restarts), BATTERY (labelled "synthetic replay from node": the last battery frame's
values, its alarm bits by name, battery frames, alarm edges, bad battery frames), HEALTH (level, score), MODEL (probability in permille, warnings, onsets,
onsets warned, false warnings) and GUARD (proposals, accepted, rejected per reason, written, acked, retries,
`node_unresponsive`, last verdict, node mode, the command in flight from the line's `cmd_inflight=` field). Three optional
files add the rest, each opened read only: `-a` tl_watch's output kept in a file gives the ALARMS rows (its last three
alarms, each with what grew since the alarm before: node silent, board restarted and the cause, frames lost, decode error,
input error, node unresponsive, battery alarm bit, ring overrun); `-g` tl_gw's log gives the last four guard verdicts;
`-C` the copilot's log gives the COPILOT row, which shows the verifier's last summary (`COPILOT_SUMMARY`: the health word
from the counters, how the model's word was judged, the verifier's counts) and only when that is the last line of the log (text after it, an entry still being written, shows
no summary; the copilot indents every continuation line of the model's raw answer in its log, so no line of model text
can start like a summary line). The three files are opened without blocking and a path that cannot seek (a FIFO) is
read as empty, so a wrong path cannot hang the view. The copilot row is display only: nothing reads the screen back, so it is no path from the copilot to the guard or the
node. Every value read from a file is shown with bytes outside printable ASCII replaced by `?` (tl_policy and the copilot
are untrusted; neither can send an escape sequence to the operator's terminal). Counts only. On a terminal the view is
coloured (green / yellow / red state words) and clears the screen each refresh; `-n` gives plain text, which a pipe or a
log always gets; `-c 1` prints one frame. The gate prints one frame in the guard boot (`DASH` lines, checked against the
line, tl_watch's output and tl_gw's log) and, with `-Copilot`, one in the copilot boot (`COPILOT_DASH` lines, the COPILOT
row checked against the log). Example frame: [docs/demo.md](demo.md). `-B` prints the battery state read with `devctl(TL_DCMD_BATTERY)` as
one line `TL_DASH_BATTERY have= frames= pack_mv= ... alarm_edges= bad= stale=` and exits.

VM cases (`vm/post_start.guard`, gate step "QNX VM guard", marker `GUARD_ALL_RC=0`): GUARD (scripted proposals and a reboot
of a hung node; the written counters are counted after the write, and the fake node's own count of command frames must equal
`frames_written`; a tl_policy outside the group gets `EACCES` on the command name, a proposal on the read-only status
name gets `EBADF`; least privilege, printed from inside tl_policy (uid 1000): `open_tl_wr=EACCES` on `/dev/tl_g`,
`open_serial=EACCES` on `/dev/ser2` (made 0600 first), `open_downlink=EACCES`), FLOOD (a flood of valid and
invalid proposals on one vCPU: every reject reason seen, nothing on the critical path changed), UNRESP (a deaf node: two
resends per command, then one `node_unresponsive` each), BATTERY (`tl_fakenode -B 10`: a battery frame after every 10th
sensor frame, cycling four fixed synthetic packs, the first being the protocol example; `bat_frames` and `bat_alarm_edges`
must equal the fake node's own `batteries` and `battery_edges`, the last values must be the last pack sent, `tl_dash -B`
must report the same counts through the devctl, and the dashboard must show the BATTERY rows; the gate prints the
`BATTERY_DECODED` and `BATTERY_DEVCTL` console lines), HANG (above).
