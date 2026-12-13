# Demo: what the video shows, shot by shot

The demo video is recorded and published: <https://youtu.be/sqMep4kNE7Y> (2:53, "qnx-tl-gateway: the smart part cannot
harm the critical path (QNX 8.0, live board)"). This page lists every shot, the command that produces it and the console
lines to look for, so each picture in the video can be checked against this repository. Every command below runs today,
and the logs named here are from real runs.

In the video every shot carries a caption that names its data source: "live board", "QEMU replay" (the recorded board
stream below) or "fake node". Counts it shows: the decoder killed 20 of 20 times on the live board with 0 frames lost;
RESET pressed 2 times, 2 alarms; the isolation, board guard, flood and copilot shots each end with their pass marker
(`RC=0`).

Rules for every shot:

- Counts only on screen: frames, kills, alarms, verdicts. No time, rate or memory figure of a QNX run is shown.
- Each shot says where its data comes from: **live board** (the NUCLEO-H753ZI over USB/IP into the QNX VM), **recorded
  board stream** (a capture of that board replayed in the VM) or **fake node** (`src/tl_fakenode.c` in the VM). Battery
  values are a synthetic replay on the node in every case.
- A take is used only if it ends with its own pass line (`SHOT <name> PASSED (...)` or `DEMO PASSED (DEMO_RC=0)`).
- One VM run at a time: the scripts share one VM directory and take a lock.

Setup is the same as for the gate: `docs/reproduce.md`. The shots that need the board also need it attached to WSL as
`/dev/ttyACM0` (another device name: `TL_BOARD_TTY`, `docs/reproduce.md`); every other shot runs without hardware.

## The one screen: the operator view

`tl_dash` (`src/tl_dash.c`) is the screen the demo keeps coming back to. It only reads: the gateway's status line, the
policy's status file, `tl_watch`'s alarm output, the guard's verdicts from `tl_gw`'s log, and the last summary the
copilot's verifier wrote. On a terminal the state words are green, yellow or red; `-n` (or a pipe) gives the plain text
below. This frame is from the guard boot of the gate (fake node, one vCPU), where the node has just been rebooted by an
accepted command:

```
qnx-tl-gateway operator view (counts only, read only)
STATE   link=ended lost=0 alarms=3 health=OK guard=on in_flight=none
------------------------------------------------------------------------------
LINK    frames=4068 lost=0 unexpected=0 errors=0 alarms=3
        input_err=0 input_stall=0 eof=1 sender_restarts=2 reset_cause=software
        gw_pid=356373 gw_restarts_resumed=0 rx_restarts=0 ring_overruns=0
BATTERY synthetic replay from node: no battery frame yet (bad=0)
ALARMS  seen_by_tl_watch=2 shown=2 gateway_alarms=3
        n=1 node silent | frames=799 lost=0 alarms=2
        n=2 board restarted (cause: software reset) | frames=801 lost=0 alarms=3
HEALTH  level=OK score=100 level_changes=5 samples=103
MODEL   p_permille=289 warnings=2 onsets=1 onsets_warned=0 false_warnings=1
        policy proposals_sent=6 queue_full=0
GUARD   on proposals=6 accepted=5 rejected=1 written=5 frames=6 write_err=0
        acked=4 not_applied=0 retries=1 node_unresponsive=0 reboots_seen=1
        last_verdict=reboot:accept node_mode=-1 node_period_ms=-1
        in_flight=none
        verdicts (last 4, oldest first): set_period/50:accept safe_mode/0:accept safe_mode/1:rej_safe_rate reboot/45063:accept
        rejected: rej_safe_rate=1
COPILOT no copilot log given
```

How to read it:

| Row | What it tells the operator |
|---|---|
| `STATE` | The whole screen in one line: is the link up, was anything lost, how many alarms, the health level, is the guard on, is a command waiting for its ack. |
| `LINK` | Frames decoded, frames lost, decode errors, alarms; whether the input is in error, silent or ended; how often the board, the decoder (`gw_restarts_resumed`) and the reader (`rx_restarts`) restarted. |
| `BATTERY` | The last battery frame of the node, labelled as a synthetic replay. |
| `ALARMS` | The last three alarms `tl_watch` received as pulses, each with what changed since the alarm before it. The gateway's own alarm count stands next to `tl_watch`'s, so an alarm `tl_watch` did not see is visible (here 3 against 2: the first alarm, the node's start, was raised before `tl_watch` was started). A second alarm in the same silence reads `node silent (still)`. |
| `HEALTH`, `MODEL` | The policy's health score and what its small model predicted. Advice only. |
| `GUARD` | Proposals in, commands accepted, rejected and written; acks; the command in flight; the last four verdicts; the reasons for rejection. |
| `COPILOT` | The verifier's last summary of the copilot's answer, when a copilot log is given (`-C`): the health word from the counters, whether the model's own word was verified or corrected, and the verifier's counts. Shown only; nothing reads it back. |

Live, next to any run (paths as the gate's guard boot uses them):

```
tl_dash -p /dev/tl_g -s /dev/shmem/pol_g.txt -a /dev/shmem/watch_g.log -g /dev/shmem/gw_g.err
```

The gate prints one frame in its guard boot (`DASH` lines, checked against the status line, `tl_watch`'s output and
`tl_gw`'s log) and, with `-Copilot`, one in the copilot boot (`COPILOT_DASH` lines, with the `COPILOT` row).
Details: `docs/guard-and-policy.md`, "Operator view".

## Shot list

| # | Shot | Data | Command |
|---|---|---|---|
| 1 | Opening: the board streaming, the frame count climbing | live board | `./scripts/board-demo.ps1` (the same run as shots 4 and 5) |
| 2 | The problem, one card | slide | none (sources: `docs/sources.md`) |
| 3 | Architecture: critical path above, smart part below, one arrow "proposal to guard" | slide | none (`docs/design.md`) |
| 4 | Kill the decoder 20 times | live board | `./scripts/board-demo.ps1` |
| 5 | One RESET press, one alarm | live board | same run as shot 4 |
| 6 | The policy process spins, is refused a higher priority, is killed | recorded board stream, 1 vCPU | `./scripts/vm-shot.ps1 -Shot isolation` |
| 7 | The policy proposes, the guard decides, the node acks; the operator view | fake node, 1 vCPU (or live board) | `./scripts/vm-shot.ps1 -Shot guard` (board: `-Shot boardguard`) |
| 8 | A flood of proposals | fake node, 1 vCPU | `./scripts/vm-shot.ps1 -Shot flood` |
| 9 | The on-device LLM is told to lie; the verifier corrects it | recorded board stream | `./scripts/vm-shot.ps1 -Shot copilot` |
| 10 | The copilot starved, then killed mid-answer | recorded board stream | same run as shot 9 |
| 11 | Evidence and limits, one card | slide | none (`docs/evidence-table.md`, `docs/limits.md`) |
| 12 | End card | slide | none |

`scripts/vm-shot.ps1` boots the QNX VM with one of the gate's own boot scripts (same cases, same checks, same marker) and
shows only the console lines of one shot. It is a recording helper, not a gate step.

### Shots 1, 4 and 5: the live board

```
./scripts/board-demo.ps1
```

The script builds, boots the VM with the board on COM2 (`/dev/ser2` in the guest) and shows only the demo lines:

- `warm-up ...` lines while the stream settles (shot 1);
- `KILL <n>: ... seq_lost 0` for each of 20 kills of the decoder `tl_gw -r` under `slm`, then
  `20 of 20 kills - frames <n> - lost 0` (shot 4);
- a monitor window in which RESET (button B2) is pressed on the board: `TL_ALARM <n>: board restarted (cause: pin
  reset), lost 0`, then `DEMO_MONITOR alarms=<presses> seq_lost_delta=0 ... sender_restarts=<presses>` (shot 5).

Pass line: `DEMO PASSED (DEMO_RC=0)`. Logs of earlier runs: `docs/runs/2026-12-06-killring-live-run4.txt` and
`docs/runs/2026-12-11-killring-live-final.txt` (20 kills, 0 lost), `docs/runs/2026-12-07-rehearsal-run3.txt` (3 presses,
3 alarms, 0 lost). What is claimed and what is not: zero loss is for killing the decoder; killing the reader `tl_rx`
loses the bytes it had read but not yet stored (`docs/limits.md`).

Without the board the same script runs against a synthetic stream on a pipe (`docs/evidence.md`, "Demo rehearsals on a
synthetic pipe"); such a take is captioned "synthetic board on a pipe", never "live board".

### Shot 6: the policy process spins, is refused and is killed

```
./scripts/vm-shot.ps1 -Shot isolation
```

Boots `vm/post_start.supervisor` on one vCPU and shows the ISOLATION case:

- `ISO_PRIO tl_gw=70 tl_gw_guard=71 tl_rx=70 ...`: the critical path's priorities, read back;
- `ISO_TICK n=<k> frames=<n> overruns=0 alarms=0 policy: ... burn=1`: frames keep climbing while `tl_policy` burns the CPU;
- `ISO_SELFTEST TL_POLICY_SELFTEST ... root_raise_crit=EPERM root_raise_200=EPERM ... fifo12=ok fifo13=EPERM
  fifo63=EPERM ...`: every attempt to rise above its cap is refused, as root and as uid 1000;
- `ISO_KILL policy_pid=<pid> gone=1 ...`: the policy process killed mid-stream;
- `ISO_STATS frames_ok=11429 ... seq_lost=0 ... alarms=0 ... overruns=0`, `ISOLATION_RC=0`.

Pass line: `SHOT isolation PASSED (ISOLATION_RC=0)`. Why `fifo63` is refused only with `procnto -P 11`:
`docs/guard-and-policy.md`.

### Shot 7: the policy proposes, the guard decides, the node acks

```
./scripts/vm-shot.ps1 -Shot guard
```

The GUARD case of `vm/post_start.guard`: `tl_policy` proposes ping, safe mode on, a new period, safe mode off; then the
node's sensor task hangs, the policy sees the silence and proposes a reboot. The guard accepts it (node silent, gateway
input alive, no path alarm), the node's ack is lost on purpose, the guard resends the same `cmd_seq`, and the node reboots
once and answers the resend as a duplicate. Lines:

- `GUARD_POLICY TL_POLICY propose op=<op> arg=<n> rc=ok`: what the policy asked for;
- `GUARD_GW tl_gw: guard proposal op=<op> arg=<n> verdict=<accept|rej_...>`: what the guard decided;
- `GUARD_FAKENODE TL_FAKENODE cmd cmd_seq=<n> op=<op> arg=<n> status=<0|3> ...`: what the node received and answered
  (status 3 = duplicate, on the reboot resend);
- `GUARD_STATS <the status line>`: `accepted= cmd_written= frames_written= acked= retries= reboots_seen=1`;
- `DASH ...`: one frame of the operator view of that same gateway (the frame at the top of this page); `GUARD_RC=0`.

Pass line: `SHOT guard PASSED (GUARD_RC=0)`.

On the live board: `./scripts/vm-shot.ps1 -Shot boardguard` (runs `scripts/board-guard.ps1`). The board talks, so a
reboot proposal is refused (`rej_reboot_talking`); safe mode goes through the guard and is acked by the real node; then
`tl_gw` is killed with a command in flight, loses no frame and the restarted guard still matches the node's ack. Last
lines: `BOARDGUARD_SUMMARY ... seq_lost=0 proposals=5 accepted=4 ... acked=4 rej_reboot_talking=1 inflight_dropped=0`,
`BOARDGUARD_RC=0`. Logs: `docs/runs/2026-12-09-board-guard-run4.txt`, `docs/runs/2026-12-11-board-guard-run5.txt`.
A reboot of a silent board is shown against the fake node only (`docs/limits.md`).

### Shot 8: a flood of proposals

```
./scripts/vm-shot.ps1 -Shot flood
```

The FLOOD case of the same boot: two policy processes send thousands of proposals, valid and invalid mixed. Line:
`FLOOD_STATS ... seq_lost=0 ... overruns=0 ... proposals=<thousands> accepted=<at most 16> ... rej_opcode= rej_arg=
rej_rate= ... rej_busy= rej_queue_full=`, then `FLOOD_RC=0`. The close-up is `proposals=` next to `accepted=` and
`seq_lost=0`: the decision is made by a guard thread at a fixed priority, so the flood is served at the flooder's own
low priority and the decoder never waits. Pass line: `SHOT flood PASSED (FLOOD_RC=0)`.

### Shots 9 and 10: the on-device LLM copilot

```
wsl -e bash scripts/copilot-fetch.sh        # once: stage the QNX llama.cpp packages and the model, outside the repository
./scripts/vm-shot.ps1 -Shot copilot         # runs scripts/copilot-vm.ps1 -Smoke in its own image
```

Shot 9, the verifier: an answer block (`COPILOT_ANSWER_BEGIN` to `COPILOT_ANSWER_END`) in which a number the model stated
is marked `CORRECTED` with the counter's value next to it and a sentence is marked `REJECTED` with the reason; then
`COPILOT_VERIFY verified=3 corrected=3 rejected=5 unchecked=1 source=file whole_rejected=0` (the forced wrong answer,
`vm/copilot/wrong-answer.json`) and the `COPILOT_LIE` line of the run in which the model is told to lie.

Shot 10, starve and kill: `COPILOT_STARVE ... running=0 not_prio1=0 ... seq_lost=0 alarms=0` (two CPU burners; the
copilot and its model threads sit at priority 1 and do not run), `COPILOT_KILL ... seq_lost=0 alarms=0` (killed
mid-answer), `COPILOT_STREAM_END frames_ok=11429 ... seq_lost=0`. The boot ends with `COPILOT_DASH` lines: one frame of
the operator view with the `COPILOT` row filled from the verifier's last summary.

Pass line: `SHOT copilot PASSED (COPILOT_RC=0)`. What each line proves and what the model is not trusted with:
`docs/copilot.md`.

### Extra: a hung reader restarted by its heartbeat supervisor

Not in the cut; usable as a second picture for shot 4.

```
./scripts/vm-shot.ps1 -Shot hang
```

`HANG_RESTART old=<pid> new=<pid> stall_seen=1 ...`, `HANG_RX tl_rx: start pid=<pid> ... taken=1 producer_restarts=1 ...`,
`HANG_STATS starts=2 ... frames_ok=11429 ... seq_lost=0 ... rx_restarts=1 ...`, `HANG_RC=0`: a reader stopped mid-replay
is restarted by plms, takes the ring over, and the whole capture still decodes.

## Checking a shot against the repository

Every line quoted above is printed by a script in `vm/` or `scripts/` and checked by it; the gate (`./gate.ps1 -Copilot`)
runs the same cases and its last full log is linked from the README. The numbered results behind the evidence card
(shot 11) are in `docs/evidence.md`, the limits in `docs/limits.md`.
