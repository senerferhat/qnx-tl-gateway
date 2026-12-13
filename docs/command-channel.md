# tl-proto v1 downlink: host-to-node commands and acks

Contract between the gateway (this repository) and the node firmware. Both sides implement it exactly. The node firmware documents
the same wire format and golden vectors in its own repository (`node:docs/protocol.md`, section "Downlink"; not part of this repository) (vectors D0..D4 for commands, K0..K4 for
acks); the gateway's host tests use those vectors. Nothing else in tl-proto v1 changes: same wire format (`COBS(record) 0x00`),
same record header (version `0x01`, type, seq, len, payload, CRC-16/CCITT-FALSE); see `docs/tl-proto-v1.md`.

## Why
The gateway acts as a supervisor: an isolated, low-priority policy process (with a small anomaly model) only PROPOSES actions; a
deterministic high-priority guard in the gateway checks each proposal against a fixed envelope and only then sends a command to the
node. The node obeys and acknowledges. Killing or starving the policy process must never cost a frame or send an unchecked command.

## Frames
| type | dir | name | payload (big-endian) |
|---|---|---|---|
| `0x10` | host -> node | command | `cmd_seq` u16, `opcode` u8, `arg` u16 (5 bytes) |
| `0x07` | node -> host | ack | `cmd_seq` u16, `opcode` u8, `status` u8, `mode` u8, `period_ms` u16, `rx_bad` u16 (9 bytes) |

The record `seq` field of a command frame is the host's own frame counter (independent of the node's). `cmd_seq` identifies the
command for the ack.

## Opcodes
| opcode | name | arg | node action |
|---|---|---|---|
| `0x01` | ping | ignored (send 0) | ack only |
| `0x02` | set_period | sensor frame period in ms, 10..1000 | apply from the next sensor frame |
| `0x03` | safe_mode | 1 = enter, 0 = leave | safe: sensor frames at 1000 ms, battery and CAN test frames off; leave: restore the period that was active before |
| `0x04` | reboot | must be `0xB007` | send the ack, flush the UART, then a cold reboot after about 50 ms (next boot frame shows reset cause bit 1, software) |

## Status codes in the ack
`0` applied; `1` unknown opcode; `2` bad arg (out of range or wrong magic); `3` duplicate (the same command as the last applied
one: re-ack, do not apply again; see the duplicate rule below).

`mode`: `0` normal, `1` safe. `period_ms`: the period now in force. `rx_bad`: downlink frames dropped since boot (bad COBS, bad CRC,
wrong version, wrong length; saturates at `0xFFFF`).

## Node rules (firmware)
- Interrupt-driven or async UART receive into a ring; decode on a work-queue/thread, never in the ISR. A garbage byte stream must
  not disturb the uplink or trip the watchdog.
- One ack per received valid command frame, within 100 ms (except reboot: ack first).
- Commands are idempotent by `cmd_seq`.
- The default build behaves exactly as before when no command arrives.
- Tested on `native_sim` first (host test feeding frames into the decoder), then on the board.

## Design decisions (node rules)
- **2026-12-08 09:40**, from the node implementation (firmware branch `downlink`, commit 48d74e7):
  - `set_period` while in safe mode: **accepted** (status `applied`); the period in force stays 1000 ms (the ack says 1000) and the
    new value is the one restored on leaving safe mode. Confirmed as the node implements it.
  - The gateway sends a lone `0x00` before every command frame (ends a half-received frame after line damage).
  - A sensor frame may arrive between a command and its ack; match acks by `cmd_seq`, not by position.
  - The node keeps an accepted reboot's `cmd_seq` across the reset, so a retry after a lost ack is answered `duplicate` and does
    not reboot twice.
  - After a reboot command the boot frame's reset cause may show the pin flag together with software; bit 1 (software) is what
    counts.
- **2026-12-08 19:55** (node review, finding 2): a command is a `duplicate` only when `cmd_seq`, opcode and argument all equal the
  last applied command (the retained reboot record keeps all three). A different command under a reused `cmd_seq` (for example
  after a gateway restart) is judged on its own and answered `applied` or with its own status. The gateway still uses a fresh
  `cmd_seq` per new command; this rule only removes the silent-drop case.
- **2026-12-08 22:30** (gateway review, finding 3): battery alarm bits (decoded from frame `0x03`) do not count as "another alarm
  latched" for the reboot rule. They describe the battery as last reported by the node, they go stale when the node is silent, and
  a reboot is the remedy for a silent node, so they must not block it forever (safe mode stops battery frames, so a bit set in the
  last frame would otherwise never clear). The reboot rule's "other alarm" means the gateway's own path alarms (reader hung, ring
  overrun, CRC/sequence incidents, input stall of the reader). `/dev/tl` shows battery bits as stale while the node is silent.
- **2026-12-09 00:55** (gateway review, open findings a and b):
  - (a) "Reader input stall" means an outage of `tl_rx`'s own input (the reader gets no bytes or read errors while the port is
    open), never the node-silent condition, which is the reboot's precondition; a hung reader keeps its own verdict
    `rej_reboot_blind`.
  - (b) Once the node has been silent for the reboot rule's window, past incidents (CRC and sequence incidents, a past ring
    overrun, the cut frame they left) no longer block a reboot; only gateway path faults that are still active at decision time
    do (reader hung or blind, reader input outage, a ring overrun still in progress). A damaged last frame followed by silence is
    the hung-node case the reboot exists for.

## Gateway rules (QNX)
- **Design decision 2026-12-08 08:45:** the guard is its own fixed high-priority thread inside `tl_gw`. A resource manager serves a
  message at the caller's priority, so the `devctl` handler only validates the message shape and queues the proposal (bounded
  queue; overflow is counted and rejected); the guard thread decides. A `tl_policy -X flood` case shows a proposal flood changes
  nothing on the critical path.
- **Reboot is the tightest rule:** allowed only while the node is already silent (input-stall alarm active) or hung, never while
  another alarm is latched (see the decisions of 2026-12-08 22:30 and 2026-12-09 00:55 for what counts), at most once per 60 s.
  Rebooting a talking node would blind the monitor. Health-score drops lead to `set_period`/`safe_mode`, never to reboot.
- Only the guard (inside `tl_gw`, high priority) writes command frames to the serial port. `tl_policy` submits proposals to the
  guard over message passing (a `devctl` on `/dev/tl` or a dedicated channel); it never opens the serial device. This is enforced
  with abilities/permissions, not only by convention.
- Envelope (constants in one header, unit-tested on the host): allowed opcodes 1..4; `set_period` within 10..1000; at most one
  command per 2 s; `reboot` as in the rule above; `safe_mode` enter/leave not more than once per 10 s.
- Every proposal gets a verdict (accepted / rejected + reason) counted on the `/dev/tl` stats line and logged.
- Ack timeout 500 ms, two retries with the same `cmd_seq`, then one `node_unresponsive` alarm.
- The check "0 bytes written to the board" is replaced by "only guard-approved command frames are written" (count of written
  frames = accepted proposals).

## Demo moments this enables
1. The model flags a degrading link (injected CRC noise / frame gaps) before the stall alarm; the policy proposes `safe_mode`; the
   guard accepts; the node acks; frames keep flowing at 1 Hz.
2. The policy (forced into a bad state for the demo) proposes `set_period 1` or repeated reboots; the guard rejects each with a
   reason; nothing reaches the node.
3. `slay tl_policy` or starve it: 0 frames lost, guard and alarms unaffected.
4. Remote node reboot through the guard replaces the physical RESET press (one alarm, cause software, lost 0).
