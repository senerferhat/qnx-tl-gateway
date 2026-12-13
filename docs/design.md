# Design: why it matters, failure boundaries, isolation

Moved from the README (nothing removed). Back to the [README](../README.md).

## What "cannot harm" means, exactly as far as the gate proves it

What "cannot harm" means here, exactly as far as the gate proves it: the policy process cannot run above priority 12
(`procnto -P 11` plus `PROCMGR_AID_PRIORITY` kept only for the subrange 1..12 and locked: `fifo13=EPERM fifo63=EPERM`), which
is below the critical path (70) and below the drivers' service threads as observed with pidin on the gate's VM
(`devc-ser8250` 24; `devb-eide`, `io-sock` 21; printed as `ISO_INFO`, observed, not a gate check: a receive thread floats to
its last client's priority); a pulse at 63 to the gateway is refused (`pulse63=EPERM`: the policy holds no connection
ability for another user's channel, so this shows that denial, not a priority cap); it cannot signal the decoder, cannot open the downlink, and its proposals go through the guard; burning
100 % of the only CPU and then being killed mid-stream costs 0 frames. Not covered: files written into `/dev/shmem`, which
use system memory without being mapped (`tl_policy` and `tl_copilot` cap their mapped address space and heap, see
`docs/guard-and-policy.md` "Memory cap"); anything else at priorities 1..12; and a non-root server without the priority ability
serving the critical path, which priority inheritance could then raise only to 10 (`ISO_NOPRIO` lists them; the gate
fails if `devc-ser8250`, `devb-eide` or `io-sock` is among them). `-N` is capped at 20.

## Architecture

```mermaid
flowchart LR
  subgraph NODE["NUCLEO-H753ZI, Zephyr (synthetic battery values)"]
    FW[telemetry + command handler]
  end
  subgraph QNX["QNX 8.0 (QEMU x86_64)"]
    subgraph CRIT["Critical path: priority 70, supervised (slm, plms)"]
      SER["devc-ser8250 /dev/ser2"] --> RX["tl_rx: bytes only (plms heartbeat)"]
      RX --> RING[("shm ring + checkpoints")]
      RING --> GW["tl_gw resource manager /dev/tl (decoder, slm)"]
      GUARD["guard thread in tl_gw, SCHED_FIFO 71 (envelope)"]
      GW -. pulse .-> WATCH["tl_watch alarms"]
      GW --> DASH["tl_dash (read only)"]
    end
    subgraph SMART["Smart part: low priority, uid 1000, abilities denied + locked"]
      POL["tl_policy: health score + C model (SCHED_SPORADIC 12/1)"]
      COP["on-device LLM copilot (merged from an earlier development branch), priority 1"]
    end
    POL -- "devctl proposal (queued at the caller's priority)" --> GUARD
    GW -- "read-only /dev/tl line" --> POL
    GW -- "read-only /dev/tl line" --> COP
  end
  FW -- "UART: COBS + CRC-16 frames" --> SER
  GUARD -- "approved command frames only" --> FW
  FW -- "acks in the frame stream" --> SER
```

Failure boundaries: killing anything in the smart part costs 0 frames; killing `tl_gw` costs 0 frames (it resumes from its
checkpoint in the ring); a hung `tl_rx` is restarted by plms and takes its ring over (0 lost on a replayed file; on a live
port the bytes it had read but not stored are lost); the guard never reboots the node while the gateway's own input is down,
because then a silent link says nothing about the node.

## Why it matters, and why QNX

- The problem, one cited number: of the 81 grid-battery incidents in EPRI's failure incident database, analysed by EPRI,
  TWAICE and PNNL, only 26 had sufficient information to assign a root cause, and the balance of system and the
  controls, not the cells, were the leading causes of failure [1][2]. As of May 2024, no US federal, state or local
  jurisdiction required reporting such incidents [1]. Our reading (not a claim of the sources): the monitoring path is
  where data goes missing, and it is the path everyone now wants to put AI next to. Context only: the 2026 edition of
  NFPA 855 makes a hazard mitigation analysis a standard part of the safety evaluation and expands
  explosion control and prevention for the gases of a thermal runaway [3]; article 14 of the EU Battery Regulation
  requires the battery management system of a stationary storage battery to hold up-to-date state-of-health and
  expected-lifetime data from 18 August 2024 [4]. Sources: `docs/sources.md`.
- A second market: zonal automotive gateways (zone controller to central compute) have the same shape.
- QNX property against failure mode:

| Failure mode | QNX property used | Where |
|---|---|---|
| The driver crashes | a restartable process (slm) plus a checkpoint in shared memory; the reader under a plms heartbeat | `tl_gw -r`, `tl_rx -h -K` |
| The analytics misbehave | abilities denied and locked, a sporadic budget, message passing served at the client's priority, a guard thread at its own priority | `tl_policy`, guard thread in `tl_gw` |
| A fault goes unnoticed | a pulse to every armed client on every incident; an input-stall alarm; the guard's `node_unresponsive` alarm | `tl_watch`, `/dev/tl` |

- Battery values and the model's training data are synthetic; this is not a certified product.
