# qnx-tl-gateway: the smart part cannot harm the critical path

A NUCLEO-H753ZI board running Zephyr streams battery-safety telemetry (**synthetic values**) over a UART into a QNX 8.0
resource manager. Kill the decoding driver mid-stream and lose 0 frames; a board reset is exactly one alarm. Next to that
path run the "smart" parts: a policy process with a small predictive model, which may only **propose** commands that a
deterministic guard thread checks against a fixed envelope, and an on-device LLM copilot whose every number is checked
against the real counters. Starve, flood or kill any smart part: 0 frames lost. Every claim links to a script and a raw
output line.

**Demo video (2:53):** <https://youtu.be/sqMep4kNE7Y>. Shot list with the command for each shot: [docs/demo.md](docs/demo.md).

An entry for the QNX Global Hackathon (submission by 2026-12-13). Licence: MIT (`LICENSE`). Not certified for any use.

## Architecture

```mermaid
flowchart LR
  NODE["NUCLEO-H753ZI, Zephyr<br/>(synthetic battery values)"]
  subgraph QNX["QNX 8.0 (QEMU x86_64)"]
    subgraph CRIT["Critical path: priority 70, supervised"]
      RX["tl_rx: bytes only"] --> RING[("shm ring + checkpoints")]
      RING --> GW["tl_gw: /dev/tl decoder"]
      GUARD["guard thread, priority 71<br/>(fixed envelope)"]
    end
    subgraph SMART["Smart part: priority at most 12, uid 1000, abilities locked"]
      POL["tl_policy: health score + model"]
      COP["LLM copilot + verifier"]
    end
    GW -- "read-only status line" --> POL
    GW -- "read-only status line" --> COP
    POL -- "proposals only" --> GUARD
  end
  NODE -- "UART frames" --> RX
  GUARD -- "approved commands" --> NODE
```

The smart part can only read the status line and propose. Only the guard writes to the node. More: [docs/design.md](docs/design.md).

## What you will see

Real board (NUCLEO over USB/IP into the QNX VM), the guard and the kill test. Counts only, raw logs linked:

```
BOARDGUARD_SUMMARY ... seq_lost=0 proposals=5 accepted=4 acked=3 rej_reboot_talking=1 inflight_dropped=1   (run 1)
BOARDGUARD_SUMMARY ... seq_lost=0 proposals=5 accepted=4 acked=3 rej_reboot_talking=1 inflight_dropped=1   (run 2)
BOARDGUARD_SUMMARY ... seq_lost=0 proposals=5 accepted=4 acked=3 rej_reboot_talking=1 inflight_dropped=1   (run 3)
BOARDGUARD_SUMMARY ... seq_lost=0 proposals=5 accepted=4 acked=4 rej_reboot_talking=1 inflight_dropped=0   (run 4)
BOARDGUARD_SUMMARY ... seq_lost=0 proposals=5 accepted=4 acked=4 rej_reboot_talking=1 inflight_dropped=0   (run 5, final code)
KILL_RING kills=20 of=20 frames_ok=35174 seq_lost=0 overruns=0 restarts_resumed=20                         (decoder killed 20 times, final code)
DEMO_MONITOR alarms=3 seq_lost_delta=0 seq_unexpected_delta=0 sender_restarts=3                            (RESET pressed 3 times)
```

Per run: a reboot proposal is refused while the board talks (`rej_reboot_talking=1`), safe mode goes through the guard and is
acked, and `tl_gw` killed with a command in flight loses no frame. Runs 4 and 5 resume that command (`acked=4`). Logs:
`docs/runs/2026-12-09-board-guard-run{1,2,3,4}.txt`, `docs/runs/2026-12-11-board-guard-run5.txt`, `docs/runs/2026-12-11-killring-live-final.txt` (the kill test on the
final code, 2026-12-10; the run before it on the same day lost its USB link to the board after kill 14 and is kept as
`docs/runs/2026-12-10-killring-live-linkdrop.txt`; the earlier clean run is `docs/runs/2026-12-06-killring-live-run4.txt`).
One alarm per RESET press, shown on the real board (3 presses, 3 alarms, 0 lost): `docs/runs/2026-12-07-rehearsal-run3.txt`.

## Criteria at a glance

| Criterion | What this entry does | Evidence |
|---|---|---|
| Technological Implementation | Serial resource manager; reader (`tl_rx`) and decoder (`tl_gw`) split with a per-frame checkpoint in shared memory under SLM; ability-locked sporadic policy process; a fixed-priority guard thread that alone writes to the node; plms-supervised reader | [`src/`](src), [`lib/`](lib), [evidence table](docs/evidence-table.md) |
| Design | One operator screen (`tl_dash`: link state, last alarms, guard verdicts, the command in flight and the copilot's verified summary, read only); one-command repro; a codelab; the demo shot by shot | [demo and the screen](docs/demo.md), [`src/tl_dash.c`](src/tl_dash.c), [codelab](docs/codelab.md), [reproduce](docs/reproduce.md) |
| Potential Impact | Battery-storage telemetry that never goes blind and is never commanded blindly; zonal automotive gateways second | [design and sources](docs/design.md), [sources](docs/sources.md) |
| Innovation & AI Creativity | AI that is isolated, starved, killed and overruled; an on-device copilot whose numbers are verified | [model evaluation](docs/model-eval.md), [copilot](docs/copilot.md) |
| QNX-specific technologies | Resource manager (`devctl`, `_IO_NOTIFY`), pulses, message passing at the client's priority, SLM, plms, `SCHED_SPORADIC`, `procmgr_ability()`, an enforced security policy (`--secpol=secure`, a custom permission class checked by the resource manager), shared memory | [failure-mode table](docs/design.md); every API is cited with its QNX doc page in the source |

## Reproduce in one command

```
./gate.ps1 -Copilot    # qcc builds (x86_64 + aarch64le), host tests (ASan + UBSan), gcc -fanalyzer, QNX VM boots, scan
```

The last line must be `GATE PASSED` (last full run: `docs/runs/2026-12-11-run15-gate.txt`, with `-Soak -Copilot`). Needs QNX SDP 8.0 (free non-commercial licence), WSL2 with gcc and QEMU, PowerShell 7 and
Git for Windows; the copilot case also needs the staged model (`wsl -e bash scripts/copilot-fetch.sh`). Without `-Copilot`
the copilot case is skipped. Paths come from environment variables or gate parameters
(`scripts/tl-env.ps1`). Full settings, prerequisites and the gate's steps: [docs/reproduce.md](docs/reproduce.md).

## Limits (short)

Everything below is stated in full in [docs/limits.md](docs/limits.md).

- Battery values and the model's training data are synthetic. Not certified.
- QEMU x86_64 only (aarch64le is built, not run). The board is real; QNX does not run on it.
- The policy process is capped at priority 12 by `procnto -P 11` and a locked subrange, so it still competes with anything at
  1..12. The smart processes cap their mapped memory (`RLIMIT_AS`, `RLIMIT_DATA`); file space written into `/dev/shmem` is not
  tested.
- The demo video (2:53) is published: <https://youtu.be/sqMep4kNE7Y>. What it shows, shot by shot, with the command for each shot: [docs/demo.md](docs/demo.md).
- Killing `tl_rx` on a live port loses the bytes it had read but not stored; zero loss is claimed for killing the decoder.
- The copilot verifier checks counts and keywords, not reasoning. The model is a phrasing aid.
- The live board results are attended runs of 20 kills, not a long soak. The unattended soak (`./gate.ps1 -Soak`: the decoder killed 200 times, `kills=200 of=200 frames_ok=41588 seq_lost=0`, `docs/runs/2026-12-11-soak-200-kills.txt`) runs in QEMU against a synthetic board on the serial port, not the real one. A reboot of a silent board was shown against the fake node only.
- The reader's supervisor is plms, not HAM (HAM is not in this SDP). The security policy is enforced in its own gate boot
  (an image built with `mkqnximage --secpol=secure`), but the stock services' rules are generated, not reviewed, the boot
  script's own shells have no type, and the other gate boots run without a policy ([limits](docs/limits.md)).
- No timing figures of QNX runs are published by design (counts only). QNX binaries and `libplms` terms are unchecked; the
  repository ships none.

## Links

- Demo, shot by shot, and the operator screen: [docs/demo.md](docs/demo.md)
- Walk-through: [docs/codelab.md](docs/codelab.md)
- Design, isolation, failure modes: [docs/design.md](docs/design.md)
- Evidence table: [docs/evidence-table.md](docs/evidence-table.md); numbered results: [docs/evidence.md](docs/evidence.md)
- Reproduce and gate: [docs/reproduce.md](docs/reproduce.md)
- Policy, health, model, guard, dashboard: [docs/guard-and-policy.md](docs/guard-and-policy.md)
- Programs, options, the `/dev/tl` line, repository layout: [docs/reference.md](docs/reference.md)
- Wire format: [docs/tl-proto-v1.md](docs/tl-proto-v1.md)
- Copilot: [docs/copilot.md](docs/copilot.md); model evaluation: [docs/model-eval.md](docs/model-eval.md)
- Side result, building upstream llama.cpp for QNX 8.0 (not used by the copilot, compiled and linked only):
  [docs/upstream-llamacpp-qnx.md](docs/upstream-llamacpp-qnx.md), [patches/llama.cpp/](patches/llama.cpp)
- Limits: [docs/limits.md](docs/limits.md); outside sources: [docs/sources.md](docs/sources.md)
- Raw run logs: [docs/runs/](docs/runs)
