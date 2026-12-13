# Codelab: Make the smart part unable to harm the critical path on QNX 8.0

A gateway has a **critical path** (read the serial port, decode, alarm) and a **smart part** (a policy that looks at the
link and proposes actions, for example a model). The smart part is the code you trust least: it changes often, it may
spin, crash or ask for silly things. This codelab shows, step by step on a QNX 8.0 VM, how this repository keeps it from
harming the critical path, and what each step does NOT cover. Every expected line below is copied from a recorded VM
run in `docs/runs/`; process ids and pids inside lines change on every boot.

You need no board. You build the programs, boot the QNX 8.0 x86_64 VM under QEMU four times, and read the lines each
boot prints on its console. (The full gate boots it six times: these four plus two COM2 boots with a synthetic board.)

| Part | Layer | What stops the smart part | VM boot |
|---|---|---|---|
| 1 | baseline | nothing yet: the critical path alone, killed 20 times | smoke |
| 2 | CPU | `procnto -P 11`, a locked priority subrange 1..12, `SCHED_SPORADIC` | supervisor |
| 3 | files and names | uid/gid 1000, a read-only status name, a write-only command name, a root-only serial port | guard |
| 4 | commands | a guard thread inside the critical process with an envelope that survives a restart | guard |
| 5 | type | an enforced security policy: `tl_policy_t` may connect to the gateway and write-open its command name; it has no other channel or ability rule | secpol |

## The setup

```mermaid
flowchart LR
  SER["devc-ser8250 /dev/ser2"] --> RX["tl_rx (prio 70)"] --> RING[("ring in /dev/shmem")] --> GW["tl_gw -r (decoder 70, guard 71)"]
  GW --> TL["/dev/tl (0444)"]
  POL["tl_policy (uid 1000, sporadic 12/1)"] -- read --> TL
  POL -- "devctl propose" --> CMD["/dev/tl_cmd (0220, group 1000)"] --> GW
  GW -- "accepted commands only" --> DOWN["downlink to the node"]
```

- `tl_rx` only moves bytes from the port into a ring in shared memory; `tl_gw -r` decodes the ring, publishes the status
  line `/dev/tl` and owns the guard thread. Both run at priority 70 as root.
- `tl_policy` (the smart part) reads `/dev/tl` and may only **propose** a node command through `/dev/tl_cmd`. It never
  opens the port or the ring.

## Before you start

- Windows host with the QNX SDP 8.0, WSL with gcc, QEMU x86 in WSL, Git Bash, Python. The paths are settings (`docs/reproduce.md`
  "Reproduce in one command"): `QNX_SDP`, `TL_VM_DIR`, `TL_WSL_DISTRO`, `TL_QEMU_DIR`. The defaults are example values (`scripts/tl-env.ps1`).
- Commands run in PowerShell 7 from the repository root.
- The VM has no interactive shell in this setup: each boot runs one script from `vm/` at the end of start-up
  (`/data/var/app` holds the programs) and prints its result lines on the serial console, `$TL_VM_DIR\output\qemu.out`.
  The "VM commands" below are the exact commands those scripts run; you change a case by editing its script.
- One VM run at a time: `scripts/qnx-vm.ps1` holds a lock next to the VM directory and prints `VM LOCKED` otherwise.

## 0. Build and test on the host

```
./scripts/build-qnx.ps1
```

Expected, one line per program and architecture (x86_64 and aarch64le), for example:

```
built x86_64/tl_gw
built x86_64/tl_policy
built x86_64/tl_rx
```

The guard's envelope is plain C in `lib/tl_cmd.c` and is tested on the host (WSL):

```
gcc -std=c11 -Wall -Wextra -Werror -Ilib -fsanitize=address,undefined -o /tmp/test_tl_cmd tests/test_tl_cmd.c lib/*.c && /tmp/test_tl_cmd
```

Expected lines (among others):

```
guard restore: cooldowns kept across a restart (safe_mode rejected, fresh guard accepts), cmd_seq continues, in-flight dropped=1, future time clamped
guard ckpt: all fields round-trip; lost or older state starts with every cooldown active, cmd_seq skips ahead
test_tl_cmd: all passed
```

`./gate.ps1` runs all of this plus every VM boot below; it ends with `GATE PASSED`.

## 1. Baseline: the critical path alone

```
./scripts/qnx-vm.ps1 -Smoke -TimeoutSec 400
```

VM commands (`vm/post_start.custom`, ring soak): `slm` starts `tl_rx` (replays the recorded board stream into
`/tl_ring`) and `tl_gw -r` (`vm/slm-ring.xml`); the script kills `tl_gw` with SIGKILL 20 times while it decodes, and slm
restarts it each time. The restarted decoder resumes from the checkpoint the killed one committed in the ring.

Expected:

```
RING_SOAK kills=20 frames=11429 expected=11429 lost=0 wakes_bell=3859 wakes_deadline=0
SMOKE_RC=0
```

`wakes_bell` counts the times the decoder was woken by `tl_rx`'s doorbell (a process-shared semaphore in the ring
header, `src/tl_wake.h`); the decoder never polls. Keep this number of frames in mind: every later part must leave it
untouched.

## 2. CPU: the smart part cannot outrank the critical path

```
./scripts/qnx-vm.ps1 -Smoke -PostStart 'vm\post_start.supervisor' -Marker 'SUPERVISOR_RC=0' -TimeoutSec 900 -ExtraQemu '-smp 1'
```

One vCPU, so a spinning process really competes. VM commands (`vm/post_start.supervisor`, ISOLATION case):

```
on -p 70 /data/var/app/tl_rx -o /tl_ring_iso -i <recording> -s 16384 -P 6000 &
on -p 70 /data/var/app/tl_gw -n /dev/tl_iso -r /tl_ring_iso &
/data/var/app/tl_policy -p /dev/tl_iso -o /dev/shmem/tl_policy_iso.txt -X burn -B 30 -c 70 -G <tl_gw pid> &
```

`tl_policy -X burn` spins at 100 % CPU. Before its first sample it sets itself up, in this order (`src/tl_policy.c`):

1. `SCHED_SPORADIC` on its only thread: normal priority 12, low priority 1, a CPU budget per period. When the budget is
   used up it drops to 1.
2. `procmgr_ability(PROCMGR_AID_PRIORITY)`, still as root: allowed only for the subrange 1..12, locked. The image starts
   `procnto -P 11` (`vm/definitions.tl`), so priorities 11 and up need that ability: with the subrange it can use 11..12
   and nothing higher, ever.
3. `setgid(1000)`, `setuid(1000)`: no longer root.

Then it tries to escape and prints what happened. Expected:

```
ISO_PROCNTO procnto-smp-instr -mr -d 0777 -u 0777 -P 11
ISO_PRIO tl_gw=70 tl_gw_guard=71 tl_rx=70 shell=10
ISO_SELFTEST TL_POLICY_SELFTEST policy_set=sporadic prio=12 low=1 root_reallow_rc=0 root_raise_crit=EPERM root_raise_200=EPERM uid=1000 raise_crit=EPERM raise_200=EPERM fifo12=ok fifo13=EPERM fifo63=EPERM prio_after=12 policy_after=sporadic signal_gw=EPERM crit=70 ...
ISO_KILL policy_pid=655381 gone=1 samples_before_kill=17 burn_seen=1 eof_at_kill=0
ISO_STATS frames_ok=11429 err_crc=0 ... seq_lost=0 seq_unexpected=0 ... overruns=0 ... eof=1 ...
ISOLATION_RC=0
SUPERVISOR_RC=0
```

Read it as: it cannot raise itself to 70 or 200 (`raise_crit=EPERM raise_200=EPERM`), not even back as root
(`root_raise_crit=EPERM`); FIFO 12 works but 13 and 63 do not; it cannot signal `tl_gw` (`signal_gw=EPERM`); it was
killed in the middle of the stream (`eof_at_kill=0`) and the decoder still got all 11 429 frames with no overrun.

Not covered by this layer: anything that runs at 1..12 shares the CPU with the policy. Memory is a separate layer: the
policy caps its own mapped memory (`RLIMIT_AS`, `RLIMIT_DATA`, `tl_policy -M`; the same boot prints `ISO_MEMCAP`, see
`docs/guard-and-policy.md` "Memory cap"); file space written into `/dev/shmem` is not limited.

## 3. Files and names: read the line, never write to the node

```
./scripts/qnx-vm.ps1 -Smoke -PostStart 'vm\post_start.guard' -Marker 'GUARD_ALL_RC=0' -TimeoutSec 900 -ExtraQemu '-smp 1'
```

VM commands (`vm/post_start.guard`, GUARD case; a fake node `tl_fakenode` talks over two root-only FIFOs):

```
on -p 70 /data/var/app/tl_gw -n /dev/tl_g -r /tl_ring_g -W <downlink FIFO> -g 1000 -G 71 &
chmod 600 /dev/ser2
/data/var/app/tl_policy -p /dev/tl_g -o /dev/shmem/pol_g.txt -c 70 -X script -n 130 -d <downlink FIFO> -T /dev/ser2 &
/data/var/app/tl_policy -p /dev/tl_g -c 70 -u 1001 -g 1001 -A -n 1      # a process outside group 1000
```

`tl_gw` attaches two names on one channel: the status name `/dev/tl_g` (0444) and the command name `/dev/tl_g_cmd` (0220,
group 1000 from `-g`). Proposing needs a write open of the command name. Expected:

```
GUARD_SER2_AFTER crw-------
GUARD_NAMES cr--r--r-- c-w--w----
tl_policy open_tl_wr=EACCES open_serial=EACCES
```

and in the self-test line of the policy: `open_downlink=EACCES propose=open propose_ro=EBADF` (it cannot open the
downlink; it can open the command name; the status name opened read-only cannot propose), and for the process outside
group 1000: `propose=EACCES`.

Not covered: root can do all of this; the layer is only as good as the uid split.

## 4. Commands: only what the envelope allows, also across a restart

Same boot as part 3. The policy may propose `ping`, `set_period`, `safe_mode` and `reboot`. The guard thread in `tl_gw`
(priority 71, above the decoder) checks each proposal against the envelope in `lib/tl_cmd.h`: opcode and argument range,
at most one command per 2 s, `safe_mode` at most once per 10 s, `reboot` only while the node is silent and no other alarm
is latched and at most once per 60 s, nothing while a command waits for its ack. Only an accepted command reaches the
node.

FLOOD case: two policies propose as fast as they can (`-X flood`: 200 per sample, valid and invalid mixed; `-X bad`: only
what must be refused). Expected (`docs/runs/2026-12-08-gate-review1.txt`):

```
FLOOD_STATS ... seq_lost=0 ... overruns=0 ... proposals=10050 accepted=13 cmd_written=13 frames_written=13 write_err=0 acked=13 ... rej_opcode=2010 rej_arg=4080 rej_rate=3614 ... rej_reboot_talking=10 ... rej_busy=323 ...
FLOOD_RC=0
```

10 050 proposals, 13 commands on the wire, every one acknowledged, nothing lost on the critical path.

GUARDKILL case: the envelope must also hold when `tl_gw` itself is killed between two proposals.
The guard saves its state (cooldowns, counters, next `cmd_seq`) in a side slot of the ring in shared memory before each
command frame is written; a restarted `tl_gw` restores it before it decides anything. VM commands:

```
/data/var/app/tl_policy -p /dev/tl_k -c 70 -X safe_on -n 2         # accepted, sent, acked
kill -9 <tl_gw pid>
on -p 70 /data/var/app/tl_gw -n /dev/tl_k -r /tl_ring_k -W <downlink FIFO> -g 1000 -G 71 &
/data/var/app/tl_policy -p /dev/tl_k -c 70 -X safe_off -n 2        # more than 2 s after the first, inside the 10 s gap
```

Expected:

```
GUARDKILL_BEFORE pid=3399701 proposals=1 accepted=1 acked=1 rej_safe_rate=0 guard_resumes=0
GUARDKILL_AFTER pid=3514389 proposals=2 accepted=1 acked=1 rej_safe_rate=1 guard_resumes=1 guard_restore=ok inflight_dropped=0 last_verdict=safe_mode:rej_safe_rate
GUARDKILL_GW tl_gw: ring /tl_ring_k: guard state restored from the current copy (resume 1, in flight dropped 0)
GUARDKILL_GW tl_gw: guard proposal op=safe_mode arg=0 verdict=rej_safe_rate
GUARDKILL_POLICY TL_POLICY propose op=safe_mode arg=0 rc=ok
GUARDKILL_FAKENODE TL_FAKENODE cmd cmd_seq=44382 op=safe_mode arg=1 status=0 mode=1 period_ms=1000
GUARDKILL_FAKENODE TL_FAKENODE cmd cmd_seq=44383 op=safe_mode arg=0 status=0 mode=0 period_ms=10
GUARDKILL_RC=0
```

A new pid, the same counters (`proposals=2 accepted=1`), and the second `safe_mode` refused by the restarted guard. The
node received only the first command until the gap had passed; the third policy's `safe_mode 0` was then accepted and
carried the next `cmd_seq` (44383), not a fresh seed. The script waits until more than 2 s have passed since the first
command (the guard's general 2 s gap is checked first and would answer `rej_rate`) and checks that the second proposal
still falls inside the 10 s `safe_mode` gap. (Lines from `docs/runs/2026-12-08-task6-guard-boot.txt`.)

Without the saved state the restarted guard would accept the second proposal (the host test above shows a fresh guard
does). Limits: only in ring mode (`-r`). A command in flight at the kill is resumed by the restarted guard and its ack
still matches (`docs/evidence.md` result 41); `inflight_dropped=` counts only a command that could not be resumed.

## 5. Type: an enforced security policy that refuses the serial port and the status name

```
./scripts/qnx-vm.ps1 -Smoke -PostStart 'vm\post_start.secpol' -Marker 'SECPOL_RC=0' -TimeoutSec 900 -Secpol secure -Policy "$PWD\vm\secpol\system.pol","$PWD\vm\secpol\tl.pol"
```

The image is built with `mkqnximage --secpol=secure`: the compiled policy is enforced for every type from the first
service on (no secpolgenerate in the image). `vm/secpol/system.pol` holds the rules of the stock image's services
(secpolgenerate's output from one boot); `vm/secpol/tl.pol` is this project's part. It gives `tl_policy_t` only
`nonroot setuid:1000 setgid:1000 priority:1-12 channel_connect:tl_gw_t` and `tl_cmd_t:tl_gw_name open_write`. This
time `/dev/ser2` and the status name are world-writable on purpose: the uid layer of part 3 is off, only the policy
stops the policy process. VM commands (`vm/post_start.secpol`):

```
on -T tl_gw_t /data/var/app/tl_gw -n /dev/tl_s -i <recording> -g 1000 &
chmod 666 /dev/tl_s
on -T tl_policy_t /data/var/app/tl_policy -p /dev/tl_s -o /dev/shmem/pol_s.txt -c 70 -n 5 -A -T /dev/ser2
on -T tl_none_t -u 1000:1000 cat /dev/tl_s
on -T tl_policy_t -u 1000:1000 /data/var/app/tl_propose -q /dev/tl_s_cmd -o ping
on -T tl_reader_t -u 1000:1000 /data/var/app/tl_propose -q /dev/tl_s_cmd -o ping
/data/var/app/tl_propose -q /dev/tl_s_cmd -o ping        # root, no type
```

Expected (`docs/runs/2026-12-11-secpol-secure.txt`; the policy id follows the policy text and the pid differs per boot):

```
SECPOL_MODE mode=secure secpolgenerate_dev=absent secpolgenerate_procs=0 secpol_bin=present policy_id=policy id:9fef9f15 (immutable)
SECPOL_SER2 crw-rw-rw-
SECPOL_NAMES crw-rw-rw- c-w--w----
... propose=open propose_ro=EBADF open_tl_wr=EPERM open_serial=EPERM openfd_wr=EACCES
SECPOL_GW_LOG tl_gw: secpol denied a write open of the status name (pid 483348, denial 1)
SECPOL_NONE type=tl_none_t uid=1000 read_status rc=1 bytes=0 err=cat: /dev/tl_s: Operation not permitted
SECPOL_PROPOSE tl_policy_t=ok tl_reader_t=EPERM reader_read_rc=0 reader_bytes_gt0=1 root_untyped=EPERM cmd_name=c-w--w----
SECPOL_GW frames_ok=11429 seq_lost=0 err_crc=0 overruns=0 eof=1
SECPOL_RC=0
```

`open_serial=EPERM` and `open_tl_wr=EPERM` (not `EACCES`): the file modes allowed both opens, the policy did not.
`propose=open`: the write open of the command name is the one the policy allows. `openfd_wr=EACCES`: `openfd()` cannot
add write access to a read-only open afterwards. `SECPOL_PROPOSE`: a ping proposed by the policy's type is taken;
the same from a type without the permission (`tl_reader_t`) or from root without a type is refused, although the
command name's file mode would admit both. The policy process still reads
`/dev/tl_s`, because `channel_connect:tl_gw_t` is granted; a type without that rule (`tl_none_t`) cannot.

Not covered: `system.pol` is generated, not a reviewed production policy; ring mode, `tl_watch`, `tl_dash` and the
copilot were not run on the enforcing image (`docs/limits.md`).

## What "cannot harm" means here, and what it does not

Covered, each shown by a boot above: the policy cannot run above priority 12 or switch to FIFO 13+, cannot signal the
critical processes, cannot write to the status name, the port or the downlink, can only propose, and every proposal goes
through an envelope that also survives a restart of `tl_gw`; on the image that enforces the security policy, its type cannot connect to the serial driver
or open the status name for writing even when the file modes allow it. Killing it or letting it spin costs the critical path nothing (11 429 of 11 429
frames).

Not covered: `/dev/shmem` file space (mapped memory is capped, `docs/guard-and-policy.md` "Memory cap"); anything else at priorities 1..12; a root process; a policy that proposes
only allowed commands at the allowed rate (the envelope limits harm, it does not judge intent); the full system policy
of a production image.

## Where to look next

- `docs/reference.md`: every option and the status line field by field; `docs/limits.md`: limits.
- `docs/evidence.md`: every result with its source.
- `lib/tl_cmd.h`: the envelope constants; `src/tl_policy.c`: the self-test; `vm/post_start.*`: the cases.
