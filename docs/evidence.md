# Evidence: qnx-tl-gateway

Every result below names its source. Sources are of four kinds:

- **Gate VM smoke**: `vm/post_start.custom`, run by `./gate.ps1` inside the QNX 8.0 x86_64 VM (QEMU in WSL, TCG), replaying
  the recorded board stream `tests/data/board-2026-12-06-110s.bin`. Repeatable on every gate run.
- **Host test**: `tests/test_*.c`, run by `./gate.ps1` with WSL gcc, ASan + UBSan, plus `gcc -fanalyzer` on `lib/`.
- **Attended live-board run**: a run with the NUCLEO board attached, done by hand and recorded with its date. Not
  repeatable by the gate (needs the board).
- **Project log**: the project's working log (kept outside this repository). Where a number below comes from it, the log
  entry's date (and run or commit, where recorded) is given, and the number is copied here unchanged. The log itself is
  not published, so such a number cannot be checked from this repository alone; the results that can be are the gate
  runs, the host tests and the raw logs in `docs/runs/`.

Commit ids (for example `792e9c1`) name commits of the development history. The public repository is a single-commit
snapshot of that history, so these ids do not resolve in it; they are kept because the raw logs print them.

Where a gate number is an expected value written in `vm/post_start.custom`, it is marked as such.

## Results

| # | Result | Value | Source |
|---|--------|-------|--------|
| 1 | Host decode of the live 60 s capture | 6 247 frames, 0 CRC errors, 0 seq gaps (1 COBS error = the half frame at the join) | Host decode, project log M1 (attended run, 2026-12-06) |
| 2 | Host decode of the live 110 s capture | 11 430 frames, 0 CRC errors, 0 seq gaps | Host decode, project log M1 (attended run, 2026-12-06); capture in `tests/data/` |
| 3 | Decoder unit tests (CRC check value, COBS, oversize, resync, sequence rules) and monitor tests (sync, alarm incidents, outage) | pass/fail per gate run | Host test: `tests/test_tl_proto.c`, `tests/test_tl_monitor.c` |
| 4 | Raw bytes from the board inside the QNX guest (COM2 = `/dev/ser2`) | 2000 bytes = 117 frames, all 16 bytes between `00` delimiters, consecutive sequence numbers | Attended live-board run, 2026-12-06 |
| 5 | Board smoke, `scripts/board-smoke.ps1` | `BOARD_STATS frames_ok=10428 err_crc=0 err_cobs=0 err_short=0 err_oversize=0 err_version=0 err_length=0 seq_lost=0 seq_unexpected=0`, `BOARD_RC=0` | Attended live-board run, project log M2 complete (2026-12-06) |
| 6 | `/dev/tl` on the live board in the VM (110 s, `-i /dev/ser2`) | `frames_ok=11475 err_crc=0 err_cobs=0 err_short=0 err_oversize=1 err_version=0 err_length=0 seq_lost=0 seq_unexpected=0` | Attended live-board run, project log M3 (2026-12-06) |
| 7 | Replay through `/dev/tl` | expected `frames_ok=11429`, `sync_discarded=17`, every `err_*` and `seq_*` 0, `eof=1` (the capture's first frame has no leading delimiter, so start-up sync drops it) | Gate VM smoke, `TL_STATS` line; checks in `vm/post_start.custom`; seen on the gate, project log M4 (2026-12-06) |
| 8 | Alarm on an injected CRC fault (`-F 5000`) | `TL_ALARM n=1`, `FAULT_STATS ... err_crc=1 alarms=1`, expected `frames_ok=11428`, `eof=1`, `TL_WATCH_RC=0`; `seq_lost=1` (the gap the corrupted frame leaves; not checked by the script) | Gate VM smoke; checks in `vm/post_start.custom`; seen on the gate, project log M4 parts 1-3 (2026-12-06); `seq_lost=1` also in the gate14 line below |
| 9 | Alarm on an input failure (nonexistent path) | expected `alarms=1`, `input_err` non-zero, `eof=0`, `BAD_INPUT_WATCH_RC=0` | Gate VM smoke; checks in `vm/post_start.custom` |
| 10 | One restart under `slm` | `RESTART_OK old=409621 new=442389` (one gate run) | Gate VM smoke, project log M4 parts 1-3 (2026-12-06) |
| 11 | 10-cycle restart soak under one `slm` instance | `SOAK_CYCLE n=<k> old=<pid> new=<pid>` per cycle, then `SOAK_RESTARTS ok=<count> of=10`; `SMOKE_RC=0` requires `ok=10` | Gate VM smoke, `vm/post_start.custom` (M5). Gate run 2026-12-06 13:5x on `e892e33` (attended run): `SOAK_RESTARTS ok=10 of=10`, `SMOKE_RC=0` |
| 12 | Frames lost across one kill on the live board, `scripts/board-killtest.ps1` | `KILL_BEFORE last_seq=38467`, `KILL_AFTER first_seq=38474`, **`KILL_LOST=6`** (was 121 with tcflush + 1 s backoff) | Attended live-board run, project log (2026-12-06 04:2x) |
| 13 | VM ring soak: `tl_rx` feeds the replay file into the ring, `tl_gw -r` is killed 10 times mid-replay and restarted by `slm` | `RING_KILL n=1..10` with `frames_before=584,1184,...,5958 eof_before=0` (all kills mid-replay); `tl_rx: eof write_pos=194310 overruns=0 overrun_bytes=0`; `RING_STATS frames_ok=11429 err_*=0 seq_lost=0 seq_unexpected=0 first_seq=52152 last_seq=63580 sync_discarded=17 alarms=0 overruns=0 restarts_resumed=10 input_err=0 eof=1`; `RING_SOAK kills=10 frames=11429 expected=11429 lost=0`; `RING_RC=0`; `COM2_STTY ... baud=115200`. Since 2026-12-08 (doorbell instead of polling): 20 kills, `console: RING_SOAK kills=20 frames=11429 expected=11429 lost=0 wakes_bell=3859 wakes_deadline=0` (the case requires `wakes_bell > 0`) | Gate VM smoke, `vm/post_start.custom`; developer full gate PASSED on `a6b5a06` + item 6 files, 2026-12-06 18:2x (project log, M4b); 20-kill run: gate t5c, `docs/runs/2026-12-08-task5-gate.txt`. `expected` = `frames_ok` of the uninterrupted phase-1 file replay (11429) |
| 14 | Host test of ring kill/resume (`tests/test_tl_ring.c`, ASan + UBSan) | `kill/resume: kills=4662 resumes=4661 frames_ok=11429 seq_lost=0`; committed frame sequence and every counter identical to a direct decode | Host test, project log (M4b items 1-6, 2026-12-06 18:2x) |
| 15 | VM ring overrun: `tl_rx -s 256 -P 30000` replays the capture into a 256-byte ring (about 300 bytes per 10 ms tick, more than the ring holds), `tl_gw -n /dev/tl_ovr -r /tl_ring_ovr` attaches 1 s later | expected `OVERRUN_STATS <line>` with `overruns` > 0 and `alarms` >= 1, then `OVERRUN_RC=0`; `SMOKE_RC=0` requires it. Bounded: at most 30 s waiting for `eof=1`, then both processes are killed | Gate VM smoke, `vm/post_start.custom` (added 2026-12-06, existing options only). Seen as `OVERRUN_RC=0` on gate14 (see "Recorded gate runs") |
| 16 | Sender restart (board reset) is not a loss (M4c, `e5d2416`): a capture spliced with a synthetic board restart (lone `0x00`, hello, boot frame) through the ring | `restart: frames_ok=5001 errs=1 seq_lost=0 seq_unexpected=0 sender_restarts=1 alarms=2` (`errs=1` is the frame the reset cut in half; one alarm for it, one for the restart); VM gate `SENDER_RESTART_RC=0`. After the M4c review fixes: `alarms=1` (the cut frame folded into the restart) and the same with the hello lost, see result 17 | Host test `tests/test_tl_ring.c` (ASan + UBSan, 50 loops 0 failures, attended run 2026-12-06); full gate PASSED on `e5d2416`. Not shown on the real board at that time; shown since (2026-12-07, one alarm per RESET press: 3 presses, 3 alarms, 0 lost, see "Real-board RESET demo") |
| 17 | Lost hello (M4c review item 1): the same splice with the hello's CRC broken; the boot frame with no hello before it is the restart | Host `restart, hello lost: frames_ok=5000 errs=2 err_crc=1 seq_lost=0 seq_unexpected=0 sender_restarts=1 alarms=1`, with kill/resume `kills=2045 resumes=2044 ... seq_lost=0 sender_restarts=1 alarms=1`; VM `LOST_HELLO_STATS ... err_crc=1 err_cobs=1 seq_lost=0 ... alarms=1 sender_restarts=1 reset_cause=pin`, `LOST_HELLO_WATCH seen=1`, `LOST_HELLO_RC=0`; the normal splice now gives `alarms=1` (one alarm per reset) | Host tests (ASan + UBSan, 50 loops 0 failures, developer 2026-12-06 late); full gate PASSED (gate14) on `148930b`. Not yet shown on the real board |
| 18 | Sender restart after the M4c review fixes (one reset = one alarm): the normal splice `restart-splice.bin` | VM `SENDER_RESTART_STATS frames_ok=5001 ... err_cobs=1 ... seq_lost=0 seq_unexpected=0 ... alarms=1 sender_restarts=1 reset_cause=pin prev_fault=0 ... eof=1`, `SENDER_RESTART_WATCH seen=1`, `SENDER_RESTART_RC=0`; host `restart: frames_ok=5001 errs=1 seq_lost=0 seq_unexpected=0 sender_restarts=1 alarms=1` (was `alarms=2` in result 16) | Gate VM smoke, `vm/post_start.custom` (`restart_case SENDER_RESTART`), and host test `tests/test_tl_ring.c`; full gate PASSED (gate14, see "Recorded gate runs"). On the real board since: "Real-board RESET demo" (2026-12-07: 3 presses, 3 alarms, 0 lost) |
| 19 | First VM boot (M0 smoke program only) | booted, smoke program exit 0 (timing removed: counts only, licence decision) | Gate VM smoke, project log M0 (attended run, 2026-12-05) |
| 20 | First 10-cycle soak gate run, before the fix | `SOAK_CYCLE n=1` (`RESTART_OK old=438292 new=471061`) and n=2 restarted, n=3 got no new pid in 20 s, `SOAK_RESTARTS ok=2 of=10`, `SMOKE_RC=1`. Cause: `slm`'s default recovery limit (`-R`, default `2/min`, `com.qnx.doc.neutrino.utilities/topic/s/slm.md`). Fix: `slm -R 30/min` | Gate VM smoke, project log M5 gate round 1 (2026-12-06); the passing run is result 11 |
| 21 | Input stall alarm (2026-12-07): the synthetic board on COM2 stops for 6 s when the guest asks (`echo P >/dev/ser2`, `scripts/com2-pipe-feed.py` pause), `tl_gw -i /dev/ser2 -S 2` | Seen on an earlier gate run (`docs/runs/2026-12-08-task6-10-gateA.txt`): `STALL_DURING seen=1 frames_ok=1057 ... seq_lost=0 seq_unexpected=0 ... alarms=1 ... input_err=0 eof=0 input_stall=1 ...`, `STALL_AFTER seen=1`, `STALL_WATCH seen=1`, `STALL_ALARMS before=0 after=1`, `STALL_RC=0`. The case requires: `STALL_BEFORE ... input_stall=0`, `STALL_DURING seen=1 ... input_stall=1`, `STALL_AFTER seen=1`, `STALL_WATCH seen=1` (a `TL_ALARM n=1` line with `input_stall=1`), `STALL_STATS <line>` with every `err_*`/`seq_*` 0, `input_err=0`, `input_stall=0`, `STALL_ALARMS before=<a> after=<a+1>`, `STALL_RC=0`. Host: `tests/test_tl_monitor.c` stall tests (below/at/over the 2000 ms threshold, one alarm across a 60 s gap, end on the next byte, a second stall = a second alarm) | Gate VM case `vm/post_start.stall` (the gate's third VM boot, right after the COM2 pipe boot) and host test `tests/test_tl_monitor.c` |
| 22 | tl_policy isolation (priority cap added later), one vCPU: SCHED_SPORADIC 12/1, `procnto -P 11` (unprivileged 1..10), PROCMGR_AID_PRIORITY kept only for the subrange 1..12 and locked, uid 1000 | `ISO_PROCNTO procnto-smp-instr -mr -d 0777 -u 0777 -P 11`, `ISO_DRIVERS service_thread_prio: devc-ser8250.1=24 devb-eide.2=21 io-sock.1=21` (observed, information only), `ISO_NOPRIO random:uid=22` (no critical-path service lacks the priority ability), `TL_POLICY_SELFTEST ... root_raise_crit=EPERM root_raise_200=EPERM uid=1000 raise_crit=EPERM raise_200=EPERM fifo12=ok fifo13=EPERM fifo63=EPERM prio_after=12 policy_after=sporadic` (before the cap: `fifo63=ok`); CPU burn + decoder kill mid-stream: `frames_ok=11429 seq_lost=0 alarms=0 overruns=0` | Gate VM supervisor boot (`vm/post_start.supervisor`, QEMU `-smp 1`), `SUPERVISOR_RC=0`; an earlier development branch, gate step2-gate3 (2026-12-08); the cap: `docs/runs/2026-12-08-task2-supervisor.txt` |
| 23 | Anomaly model vs the rule-based health score, 140 held-out synthetic scenarios | model warned before 25 of 28 degrade-then-stall silences, rule 15; false-warning samples 264 vs 816; synthetic data, no claim about real faults | `docs/model-eval.md` (TP/FP/FN counts); VM `MODEL_RC=0` checks the QNX build reproduces the host replay on one stream |
| 24 | Command guard against a fake node: scripted commands, a remote reboot of a hung node | `accepted=5 cmd_written=5 frames_written=5 write_err=0 acked=5 ack_not_applied=0 node_unresponsive=0 seq_lost=0 sender_restarts=2 reset_cause=software`; the fake node counted `cmds=5 reboots=1` (its own count = `frames_written`); policy `open_downlink=EACCES propose_ro=EBADF`, other group `propose=EACCES` | Gate VM guard boot, `GUARD_RC=0`, step2-gate3 (2026-12-08). Replaces the old check "0 bytes written to the board" |
| 25 | Proposal flood plus envelope violations, one vCPU | `proposals=10050 accepted=13 cmd_written=13 acked=13 write_err=0 seq_lost=0 overruns=0`, every reject reason seen (`rej_opcode=2010 rej_arg=4080 rej_rate=3450 rej_reboot_talking=10 rej_busy=487`) | Gate VM guard boot, `FLOOD_RC=0`, step2-gate3 |
| 26 | Unresponsive node | `accepted=2 cmd_written=2 frames_written=6 retries=4 node_unresponsive=2 acked=0`; the fake node read `cmds=6` | Gate VM guard boot, `UNRESP_RC=0`, step2-gate3 |
| 27 | Heartbeat restarts a hung tl_rx (plms, HAM is not in the SDP) next to slm | tl_rx SIGSTOPped mid-replay; plms started a second tl_rx (`taken=1 producer_restarts=1 consumed=40732`); tl_gw pid unchanged under slm; `frames_ok=11429 seq_lost=0 overruns=0 rx_restarts=1 eof=1`; 2 starts in all (none while quiet at eof) | Gate VM guard boot, `HANG_RC=0`, step2-gate3. File replay: no loss across the restart; a live port loses what the hung process had read |
| 28 | Dashboard | one `tl_dash` frame matches the line: `LINK frames=4195 lost=0`, `GUARD on proposals=6 accepted=5 rejected=1 written=5` | Gate VM guard boot (DASH checks in `GUARD_RC`); host test `tests/test_tl_view.c` |
| 29 | Guard against the node contract, host (2026-12-08, after the reviews) | the guard writes exactly the node's golden vectors D0..D4, each behind one lone `0x00`; K0..K4 decode; acks matched by `cmd_seq` among sensor frames, stale acks and line damage; a reboot retry answered duplicate counts once (ack first or boot frame first); a reboot is refused while the gateway's own input is not running (`rej_reboot_blind`) and is not resent to a node that talks again (`reboots_cancelled`) | Host test `tests/test_tl_cmd.c`: `guard golden sequence: D0..D4 written, each after a lone 0x00`, `ack by cmd_seq: matched 1 of 4 acks among 5 sensor frames and line damage`, `reboot retry: resent cmd_seq 5, duplicate counted as done once; ...`; vectors from the node's `protocol.md` "Downlink" (branch `downlink`) |
| 30 | Remote reboot whose ack is lost (fake node `-L 700`), VM | the guard resent the same `cmd_seq` once, the rebooted node answered it duplicate and rebooted once: `GUARD_STATS ... proposals=6 accepted=5 cmd_written=5 frames_written=6 write_err=0 acked=4 ack_not_applied=0 acks_stale=1 retries=1 node_unresponsive=0 reboots_seen=1 reboots_cancelled=0 ...`; fake node `op=reboot arg=45063 status=3`, `cmds=6 reboots=1 ... interleaved=5 idle_zeros=6 ack_lost=1` (every written frame received, each after a lone `0x00`); FLOOD `idle_zeros=13` = `frames_written=13`, UNRESP `idle_zeros=6` = `frames_written=6` | Gate VM guard boot, `GUARD_RC=0`, review-gate1 (2026-12-08), `docs/runs/2026-12-08-gate-review1.txt` |
| 31 | Hung tl_rx after the take-over fix (one producer at a time, ring beat) | `HANG_RX tl_rx: start pid=3485719 ring=/tl_ring_hb taken=1 producer_restarts=1 consumed=41487 heartbeat=1`; `HANG_STATS starts=2 ... frames_ok=11429 ... seq_lost=0 ... overruns=0 ... eof=1 ... input_alive=1 ... rx_restarts=1`; `tl_gw: ring /tl_ring_hb: producer not beating`, then `... beating again` (`blind_seen=1` in this run; information only) | Gate VM guard boot, `HANG_RC=0`, review-gate1, same file |
| 32 | Guard state survives a `tl_gw` kill between two proposals, VM, one vCPU | before the kill `accepted=1 acked=1 guard_resumes=0`; restarted `tl_gw` (new pid) `guard_resumes=1 guard_restore=ok`, the second `safe_mode` refused `rej_safe_rate=1` with `proposals=2 accepted=1`, the node got 1 command until the gap passed, then `safe_mode 0` accepted with the next `cmd_seq` (44382 -> 44383); `seq_lost=0`, `node_unresponsive=0` | Guard boot `GUARDKILL_RC=0`, `GUARD_ALL_RC=0` (`docs/runs/2026-12-08-task6-guard-boot.txt`); host `tests/test_tl_cmd.c` (`guard restore`, `guard ckpt`) and `tests/test_tl_ring.c` (`side slot`). an earlier gate run failed this case once (`rej_rate`: second proposal under 2 s after the first; `docs/runs/2026-12-08-task6-10-gateA.txt`), fixed in the script |
| 33 | LLM copilot (merged from an earlier development branch): verifier, starved, killed, least privilege, VM | forced wrong answer `verified=3 corrected=3 rejected=5 unchecked=1`; starved by two burners at 15: `thread_samples=15 running=0 not_prio1=0`, copilot output unchanged, stream decoding on; killed mid-answer: copilot and llama child gone, `seq_lost=0 alarms=0`; end `frames_ok=11429 ... seq_lost=0 ... alarms=0 ... overruns=0`; every `/dev/ser*` root-only 0600 checked (`ser_devices=2 mode600_uid0=2`) | Copilot VM case `COPILOT_RC=0`, opt-in gate stage `-Copilot`; merged tree: run 8 on `505f2cc` (`/dev/tl_cmd` checked: `case=guard_same_gid rc=4 ... path=/dev/tl_cmd`), `docs/runs/2026-12-08-copilot-gate-run8.txt`, and the clean-clone gate on `fed24d6`, `docs/runs/2026-12-08-copilot-gate-clean-clone.txt` (same counts as branch run 7 `docs/runs/2026-12-08-copilot-gate-run7.txt`, except the frame counts at the kill and starve points); host `tests/test_tl_copilot.c` (incl. 20 000 fuzzed answers) |
| 34 | LLM copilot evaluation: 32 operator questions over recorded incident windows (normal, crc, reset, stall), not part of the gate | Qwen2.5-0.5B Q4_K_M: 32 of 32 answered, `verified=116 corrected=23 rejected=79 unchecked=5`, 0 rejected whole, health word right 20 of 32 (said `critical` in 28 of 32: a bias, not skill); repeat run `verified=115 corrected=21 rejected=76 unchecked=4`; Qwen2.5-1.5B: 129 / 36 / 34 / 1, health right 11 of 32. Default stays 0.5B | `docs/copilot.md` 'Evaluation'; `docs/runs/2026-12-08-copilot-eval-0.5b.txt`, `-0.5b-run2.txt`, `-1.5b.txt` |
| 35 | Node downlink checked ON THE BOARD from a Windows host tool (the node's own checklist, not QNX), attended, 2026-12-08 20:44, firmware 0.4.0-dl (QNX demo image r4) | every step passed: uplink soak before and after (`sensor frames : 10000 of 10000`, `CRC errors : 0`, `sequence : 0 lost, 0 unexpected`, `result : PASS`); `cmd_seq 1 ping: applied`; `cmd_seq 2 set_period: applied ... period 100 ms`; the same command again `cmd_seq 2 set_period: duplicate`; another command under the same `cmd_seq` `cmd_seq 2 ping: applied` (the 2026-12-08 19:55 duplicate design decision); `cmd_seq 3 safe_mode: applied, mode safe, period 1000 ms`; `cmd_seq 4 set_period: bad arg` (5 ms); `cmd_seq 5 safe_mode: applied, mode normal, period 100 ms`; `cmd_seq 6 reboot: applied` then `boot: reset cause reset pin + software (0x00000003)`; the retry after the real reset `cmd_seq 6 reboot: duplicate, mode normal, period 10 ms` (no second reboot); `rx_bad 0` in every ack | the node repository's `results/board-downlink-20261208-204427.txt` (host tool on COM4, outside this repository); the QNX gateway did not take part |
| 36 | QNX board guard case (`scripts/board-guard.ps1`, `vm/post_start.boardguard`), DRY RUN against the fake node, VM, one vCPU, 2026-12-08 21:48 (before the design decision of 2026-12-08 22:30: it then expected `alarm_latched=1` from the held battery bit; superseded by results 37-38) | a) 11 battery frames, 1 rising bit seen = `bat_alarm_edges` 1 = `alarms` 1 (over-temperature); b) `safe_mode:accept`, ack `last_ack_seq=37463` = `last_cmd_seq=37463`, status applied, `node_mode=1 node_period_ms=1000`, 0 battery frames in 8 polls, `alarm_latched=1`; c) reboot `rej_reboot_talking=1`, `accepted`, `cmd_written`, `frames_written` and `sender_restarts` unchanged; d) `node_mode=0 node_period_ms=10`, 461 sensor frames in 5 polls against 8 in 8 polls in safe mode; e) `tl_propose ... rc=ok kill=ok`, new pid, `guard_resumes=1 guard_restore=ok inflight_dropped=1`, counters kept, next `cmd_seq` 37466 = safe_off's + 2; end `seq_lost=0`, fake node received 4 frames = `frames_written=4`, `BOARDGUARD_RC=0`. **Not the board**: the board left WSL before the first board run | `docs/runs/2026-12-08-board-guard-fake-dryrun1.txt` |
| 37 | QNX board guard case ON THE REAL BOARD, runs 1-3 of five (run 4 is result 41, run 5 result 42), 2026-12-09 00:25, 00:28, 00:30 (node firmware 0.4.0-dl (image r4, ef7450b3 as stated in the project notes; the case does not read the firmware id) on the NUCLEO; QNX 8.0 in QEMU on x86_64 (KVM, one vCPU) in WSL2; the board over USB/IP (usbipd) as `/dev/ttyACM0` = QNX `/dev/ser2`), tree `aa29ffe` | each run: a) battery frames decoded, every rising alarm bit seen = `bat_alarm_edges` = `alarms` growth (run 1: 3, runs 2-3: 1), over-temperature rose, `bat_bad=0`; b) `safe_mode:accept`, ack `last_ack_seq` = `last_cmd_seq` (29713, 29782, 29601), status applied, `node_mode=1 node_period_ms=1000`, `battery_frames_in_safe=0` over 8 polls, over-temperature bit held with `alarm_latched=0 bat_stale=0`; c) reboot `rej_reboot_talking=1`, `accepted`, `cmd_written`, `frames_written`, `sender_restarts` unchanged (the board did not reboot); d) `node_mode=0`, 559 / 560 / 557 sensor frames in 5 polls against 9 in 8 polls in safe mode, battery frames again; e) `tl_propose ... kill=ok`, new `tl_gw` pid, `guard_resumes=1 guard_restore=ok inflight_dropped=1`, counters and every `rej_*` kept, next `cmd_seq` = safe_off's + 2 (29716, 29785, 29604); end `seq_lost=0 seq_unexpected=0 overruns=0 write_err=0 node_unresponsive=0`, no `err_*` growth after the warm-up; `BOARDGUARD_SUMMARY a=0 b=0 c=0 d=0 e=0 ... proposals=5 accepted=4 cmd_written=4 frames_written=4 acked=3 rej_reboot_talking=1 inflight_dropped=1`, `BOARDGUARD_RC=0` three times. Not shown on the board: a reboot of a silent board (it cannot be made silent without touching it) | `docs/runs/2026-12-09-board-guard-run1.txt`, `docs/runs/2026-12-09-board-guard-run2.txt`, `docs/runs/2026-12-09-board-guard-run3.txt`; dry run on the same code `docs/runs/2026-12-09-board-guard-fake-dryrun2.txt` |
| 38 | HISTORY, not the current rule: the reboot rule under the design decision of 2026-12-08 22:30 (an open error incident refused a reboot), fake node, gate guard boot case LATCH, full gate on `b120229` (run 6), 2026-12-09. **Superseded by the design decision of 2026-12-09 00:55 b: the L1 refusal below is no longer what the gateway does; results 39 and 40 show the current rule** | run 6 showed, for L1 (a silent node after one broken frame), `last_verdict=reboot:rej_reboot_alarm ... accepted=0 cmd_written=0`; for L2 (stale battery bit) `reboot:accept`; the current L1 outcome is `last_verdict=reboot:accept ... cmd_written=1 sender_restarts=2` (result 39, run 7, `docs/runs/2026-12-09-run7-gate.txt`, and result 40) | kept for history only: `docs/runs/2026-12-09-run6-gate.txt` (not a proof of the current rule) |
| 39 | Reboot rule after design decision 2026-12-09 00:55 b (past incidents no longer block a reboot of a silent node; only active path faults do), fake node, gate guard boot case LATCH, VM, one vCPU, full gate on `519592c`, 2026-12-09 | L1, silent node after one broken frame: before `input_stall=1 input_alive=1 alarm_latched=0 err_crc=1`, after the root proposal `last_verdict=reboot:accept rej_reboot_alarm=0 accepted=1 cmd_written=1 frames_written=1 sender_restarts=2 input_stall=0`, fake node `bad_frame=1 cmds=1 reboots=1`; L2 (stale battery bit 0x0005): `alarm_latched=0 bat_stale=1`, devctl `stale=1`, then `reboot:accept`, fake node `reboots=1`; `LATCH_RC=0`, `GUARD_ALL_RC=0`. The overrun-then-silence variant is host-tested only (a VM try with `kill -s STOP` on tl_gw did not stop its consumer) | `docs/runs/2026-12-09-run7-gate.txt` (`GATE PASSED`); host `tests/test_tl_monitor.c` `test_other_alarm_latched` |
| 40 | A hung `tl_rx` is not a silent node (review finding 1): the guard refuses a reboot while the reader is not alive, and it still refuses after a `tl_gw` restart while `tl_rx` stays stopped; once `tl_rx` runs again the reboot is accepted. Fake node, gate guard boot case BLIND, full gate on `51a78aa` (run 8), 2026-12-09 | `BLIND_BEFORE input_stall=1 input_alive=1 cmd_written=0`; `BLIND_HUNG input_alive=0 last_verdict=reboot:rej_reboot_blind rej_reboot_blind=1 accepted=0 cmd_written=0 frames_written=0`; `BLIND_RESTART ... guard_resumes=1 rej_reboot_blind=2 accepted=0 cmd_written=0`; `BLIND_RESUMED input_alive=1 last_verdict=reboot:accept accepted=1 cmd_written=1`; `BLIND_RC=0`; `LATCH_RC=0`; `GUARDKILL_AFTER ... guard_restore=ok inflight_dropped=0`; `HANG_EOF_RESTART ... eof_lines=1 starts=2`, `HANG_RC=0`, `GUARD_ALL_RC=0`; `GATE PASSED` | `docs/runs/2026-12-09-run8-gate.txt` |
| 41 | In-flight command survives a `tl_gw` kill on the real board (review findings 4, 5): the ping in flight at the kill is resumed and its ack matches. Board guard run 4 on `014386d`, QEMU with KVM, NUCLEO board as `/dev/ser2`, 2026-12-09. `node_rx_bad=1` (finding 9) is a cumulative node counter present from the first ack of every run and never growing, so the guard's frames are not its cause; its origin is not proven | `BOARDGUARD_SUMMARY a=0 b=0 c=0 d=0 e=0 frames_ok=3353 seq_lost=0 proposals=5 accepted=4 cmd_written=4 frames_written=4 acked=4 rej_reboot_talking=1 inflight_dropped=0`; `BG_E_AFTER inflight_dropped=0 acks_stale=0 acked=3 guard_resumes=1 node_mode=0`; `BOARDGUARD_RC=0` | `docs/runs/2026-12-09-board-guard-run4.txt` |
| 42 | Board guard case on the real board again, on the final code of the submission: run 5 on `2a44e85`, 2026-12-10, same set-up as result 41 (QNX 8.0 in QEMU on x86_64, one vCPU; the NUCLEO over USB/IP as `/dev/ser2`). Same outcome as run 4: reboot refused while the board talks, safe mode acked by the node, the ping in flight at the `tl_gw` kill resumed and acked | `BOARDGUARD_SUMMARY a=0 b=0 c=0 d=0 e=0 frames_ok=7796 seq_lost=0 proposals=5 accepted=4 cmd_written=4 frames_written=4 acked=4 rej_reboot_talking=1 inflight_dropped=0`; `BG_E_AFTER ... seq_lost=0 ... acks_stale=0 ... guard_resumes=1 inflight_dropped=0 guard_restore=ok`; `BOARDGUARD_RC=0` | `docs/runs/2026-12-11-board-guard-run5.txt` |
| 43 | Unattended soak in QEMU (opt-in gate stage `./gate.ps1 -Soak`, 2026-12-11): a synthetic board (`scripts/gate-com2-pipe.sh`, continuous sequence) feeds the VM's second serial port for the whole run; `tl_rx` fills the ring, `tl_gw -r` decodes it under `slm` and is killed 200 times mid-stream (`vm/post_start.killring`, `KILLS=200 INTERVAL=2`). Not the real board | `KILL_RING kills=200 of=200 frames_ok=41588 seq_lost=0 overruns=0 restarts_resumed=200`; `KILL_LOST=0`; `KILL_SILENT=0 input_stall_end=0`; `KILL_COUNT_CHECK frames_growth=40842 seq_growth_mod=40842`; `KILL_SEQ_CHECK first_seq=1464 last_seq=43051 span_mod=41588 frames_ok=41588 frames_ok_mod=41588 match=1`; `KILL_RC=0` | Gate run 15 on `0f4a58c` (`docs/runs/2026-12-11-run15-gate.txt`); console of the soak: `docs/runs/2026-12-11-soak-200-kills.txt` |

What results 13 and 14 do and do not show: the 0-loss claim covers killing the decoder (`tl_gw -r`) only; killing `tl_rx` still
loses in-flight bytes (project log, M4b, 2026-12-06 18:2x). Result 13 is a file replay in the VM, not the live board.

Results 16-18 (sender restart): the VM and host results use recorded splices with a synthetic reset. Result 17 already holds
the lost-hello lines (`LOST_HELLO_STATS`, `LOST_HELLO_RC=0`, host `restart, hello lost: ... alarms=1`); result 18 holds the
normal splice after the review fixes. The pipe rehearsals (`scripts/com2-pipe-feed.py synth`, section "Demo rehearsals on a
synthetic pipe" below) are VM runs on a synthetic stream, not a board.

## Recorded gate runs

**gate run 6** (2026-12-09, `./gate.ps1 -Copilot` on `b120229`, clean tree: the design decision of 2026-12-08 22:30, the LATCH case,
the three board guard runs recorded): `GATE PASSED`; every VM marker 0 (`SMOKE_RC`, `PIPE_RC`, `STALL_RC`, `SUPERVISOR_RC`,
`GUARD_ALL_RC` incl. `LATCH_RC`, `SECPOL_RC`, copilot `COPILOT_RC`). Filtered lines: `docs/runs/2026-12-09-run6-gate.txt`.

**gate 505f2cc** (2026-12-08, `./gate.ps1 -Copilot` on `505f2cc`, the merge review fixes): `GATE PASSED`, same
stages as the clean-clone gate below, plus the copilot's `/dev/tl_cmd` case (`case=guard_same_gid rc=4 ...
path=/dev/tl_cmd`). Filtered lines: `docs/runs/2026-12-08-gate-505f2cc.txt`; copilot console:
`docs/runs/2026-12-08-copilot-gate-run8.txt`.

**clean-clone gate** (2026-12-08, fresh `git clone` of an earlier development branch at `fed24d6`, the merge of an earlier development branch,
then `./gate.ps1 -Copilot`): `GATE PASSED`. Smoke `SMOKE_RC=0`, COM2 `PIPE_RC=0`, `STALL_RC=0`, `SUPERVISOR_RC=0`,
`GUARD_ALL_RC=0` (`GUARDKILL_RC=0`, `BATTERY_RC=0`), `SECPOL_RC=0`, `COPILOT VM PASSED (marker 'COPILOT_RC=0')`,
`scan clean`. Filtered gate lines: `docs/runs/2026-12-08-clean-clone-gate.txt`; copilot console:
`docs/runs/2026-12-08-copilot-gate-clean-clone.txt`.

**review-gate1** (2026-12-08, on `bb915e9`, an earlier development branch, after the reviews): `GATE PASSED`; raw
lines in `docs/runs/2026-12-08-gate-review1.txt` (the gate log keeps the whole guard boot but only the last console lines of
the smoke and supervisor boots: `SMOKE_RC=0`, `MODEL_RC=0`, `SUPERVISOR_RC=0`; their other lines were not saved this run).

The latest full gate recorded with its output is **gate14** (2026-12-06 late, full gate including the VM smoke,
KVM, on the M4c review-fix tree as committed, `148930b`; project log 'Last gate'):

- Host: `restart: frames_ok=5001 errs=1 seq_lost=0 seq_unexpected=0 sender_restarts=1 alarms=1`, `restart, hello lost:
  frames_ok=5000 errs=2 err_crc=1 seq_lost=0 seq_unexpected=0 sender_restarts=1 alarms=1`.
- VM: `TL_STATS frames_ok=11429 ... alarms=0 ...`, `FAULT_STATS frames_ok=11428 err_crc=1 ... seq_lost=1 ... alarms=1`,
  `SENDER_RESTART_STATS frames_ok=5001 ... err_cobs=1 ... seq_lost=0 seq_unexpected=0 ... alarms=1 sender_restarts=1
  reset_cause=pin prev_fault=0 ... eof=1`, `SENDER_RESTART_WATCH seen=1`, `LOST_HELLO_STATS frames_ok=5000 err_crc=1 err_cobs=1
  ... seq_lost=0 seq_unexpected=0 ... alarms=1 sender_restarts=1 reset_cause=pin prev_fault=0 ... eof=1`, `LOST_HELLO_WATCH
  seen=1`, `LOST_HELLO_RC=0`, `SENDER_RESTART_RC=0`, `SOAK_RESTARTS ok=10 of=10`, `RING_SOAK kills=10 frames=11429
  expected=11429 lost=0`, `RING_BAD_RC=0`, `COM2_RAW_RC=0`, `OVERRUN_RC=0`, `SMOKE_RC=0`, `VM SMOKE PASSED (marker
  'SMOKE_RC=0')`, `scan clean`, `GATE PASSED`.
- Earlier: gate13 PASSED on `e5d2416` (M4c). The gate does not run the demo.

Later commits (2026-12-07) added the VM COM2 pipe case (`vm/post_start.pipe`, `scripts/gate-com2-pipe.sh`, marker `PIPE_RC=0`)
and documentation. Expected pipe line: `PIPE_STATS frames_ok=<about 6000, floor 5000> err_*=0 ... seq_lost=0
seq_unexpected=0 ...`, `PIPE_RC=0` (floor derivation in `vm/post_start.pipe`). The pipe case was first wired into
`gate.ps1` on 2026-12-08 together with the input stall case (result 21), as two extra VM boots right after the
smoke. First gate output (an earlier gate run, `docs/runs/2026-12-08-task6-10-gateA.txt`; that gate failed on another
case): `PIPE_STATS frames_ok=6446 err_crc=0 err_cobs=0 err_short=0 err_oversize=0 err_version=0 err_length=0 seq_lost=0
seq_unexpected=0 ... alarms=0 ... input_err=0 eof=0 input_stall=0 ...`, `PIPE_RC=0`, helper `PIPE_FEED_RC=0`.

Note on gate runs: the 'GATE PASSED' recorded for `867d695` (gate8) was a lucky run of a flaky host test (a double read of
the free space in the test's producer thread, not in the lib; 6 of 40 direct runs failed with ASan before the fix in
`0e6cc73`, `runs=240 pass=240 fail=0` after). Project log, 2026-12-06 late.

## Real-board RESET demo

**Result: PASSED** (attended run 3 with the maintainer at the board, 2026-12-07, `./scripts/board-demo.ps1`;
`docs/runs/2026-12-07-rehearsal-run3.txt`). Commit: the run log header says HEAD `c7f23b3`; an earlier version of this
section said `5394909` (the tree of the 18:36 gate PASSED). Both commits exist in the repository; which one was checked out
for the run is not recorded beyond the log header, so the log header (`c7f23b3`) is the source until the maintainer confirms.
**RESET (B2) was pressed 3 times in the monitor window and 3 alarms were raised** (press count confirmed by the maintainer
on 2026-12-10, noted at the top of the run log):
`warm-up t=25 frames 2749 errors 0 lost 0`, `20 of 20 kills - frames 19687 - lost 0`, then `TL_ALARM 1`, `TL_ALARM 2`, `TL_ALARM 3`,
each `board restarted (cause: pin reset), lost 0`, `DEMO_MONITOR alarms=3 seq_lost_delta=0 seq_unexpected_delta=0 sender_restarts=3`,
`DEMO_RC=0`. One alarm per RESET press, shown on the real board: 3 presses, 3 alarms, 0 lost (`sender_restarts=3`,
`alarms=3`; three separate presses, no double reboot).

Other runs of the same evening: run 1 lost the USB/IP link to WSL during the kills (`vhci_hcd: connection closed` at 18:45:49; frames stopped at
7 932, all 20 kills `seq_lost 0` before that), not counted. Run 2 (`docs/runs/2026-12-07-rehearsal-run2.txt`): 20 of 20 kills, 23 814 frames,
0 lost, no RESET pressed in the window (the prompt reached the maintainer late), `alarms=0 sender_restarts=0`.

**Gap found in run 1:** when the input stops (the host device vanished), nothing alarmed: QEMU turns a missing host serial device into
silence on COM2, not an error. Closed since by the input stall alarm (`-S`, result 21) and, for a hung `tl_rx`, the plms
heartbeat (result 27).

Why it matters: a real-board RESET during an earlier demo run (`81b58d9`, before M4c) showed `KILL 14 ... seq_lost 6167`
(the restarted board's sequence counted as loss). Project log, 2026-12-06 night (M4c).

Pass criteria (project log 'Needs', 2026-12-06): `./scripts/board-demo.ps1` (default `-Com2 '-serial /dev/ttyACM0'`; builds,
boots, then warm-up, 20 kills and the monitor window). `tl_watch` runs from the end of the warm-up to the end, so
a RESET at any time prints `TL_ALARM <n>: board restarted (cause: pin reset), lost 0`. Required: `DEMO_WARMUP errors=0
seq_lost=0`, `KILL <n> ... seq_lost 0` for all 20, `20 of 20 kills - frames <n> - lost 0`, `DEMO_MONITOR ...
seq_lost_delta=0 ... sender_restarts=<number of RESET presses in the window>`, `DEMO PASSED (DEMO_RC=0)`. A RESET during the
kills prints `DEMO: board restarted N time(s) during the kills (not a loss; count check skipped)` and still passes; a real
loss still fails. The cause text is whatever the board's boot frame reports (`pin` for the RESET button, if the firmware maps
it so). After the review fixes a RESET shows one `TL_ALARM` line, and `DEMO_MONITOR alarms=` equals the number of RESET
presses (unless other errors happen in the window).

### Demo rehearsals on a synthetic pipe (no board)

Without the board, COM2 is fed through WSL FIFOs: `python3 scripts/com2-pipe-feed.py synth /tmp/<x> 1770 340 <echo file>
<reset_s>` and `-Com2 '-chardev pipe,id=c2,path=/tmp/<x> -serial chardev:c2'`. A reset time of 120 lands in the kills, 232 in
the monitor window. Recorded rehearsals on M4c `e5d2416`, before the review fixes (project log, 2026-12-06 night):

- A, reset at 120 s: `KILL 1..20 ... seq_lost 0`, `TL_ALARM 1: board restarted (cause: pin reset), lost 0` between KILL 8
  and 9, `DEMO: board restarted 1 time(s) during the kills (not a loss; count check skipped)`, `20 of 20 kills - frames 19813
  - lost 0`, `DEMO_RC=0`.
- B, reset at 232 s: `20 of 20 kills - frames 19708 - lost 0`, `TL_ALARM 1: board restarted (cause: pin reset), lost 0` at
  monitor t=20, `DEMO_MONITOR alarms=1 seq_lost_delta=0 seq_unexpected_delta=0 sender_restarts=1`, `DEMO_RC=0`.
- Both: longest line 86 characters, 0 bytes echoed to the board. A rehearsal on the review-fix tree (`148930b` or later) is
  not measured.

## Live ring kill test

**Result: 20 of 20 kills, 0 frames lost** (attended live-board run, the maintainer present, 2026-12-06 19:0x, HEAD `c30939f`;
filtered console log in `docs/runs/2026-12-06-killring-live.txt`). Command:

```
./scripts/board-killtest.ps1 -Ring -Kills 20
```

| Line | Value |
|---|---|
| `KILL_START` (first start, before any kill) | `frames_ok=1233 err_*=0` (incl. `err_oversize=0`: COM2 starts at 115200) `seq_lost=0 sync_discarded=17` |
| `KILL_END` | `frames_ok=35493 err_crc=0 err_cobs=0 err_short=0 err_oversize=0 err_version=0 err_length=0 seq_lost=0 seq_unexpected=0 first_seq=21765 last_seq=57257 sync_discarded=17 overruns=0 restarts_resumed=20 input_err=0` |
| `KILL_RING` | `kills=20 of=20 frames_ok=35493 seq_lost=0 overruns=0 restarts_resumed=20`; `KILL_LOST=0`; `KILL_RC=0` |
| Per kill (`RING_KILL n=1..20`) | `seq_lost_before=0 seq_lost_after=0` every time; `polls=1` every time (`/dev/tl_live` answered again at the first poll) |
| Cross-check independent of the counters | `last_seq - first_seq + 1 = 57257 - 21765 + 1 = 35493 = frames_ok` |

`frames_after - frames_before` stayed at the board's own frame count per poll: the restarted decoder resumes
from its checkpoint and catches up on the bytes `tl_rx` kept in the ring while it was down. The `sync_discarded=17` is the first
start's half frame only and did not grow across the 20 kills. Result 12 (`KILL_LOST=6`) belongs to the earlier single-process setup.

Runs 2 and 3 (attended runs, 2026-12-06 evening, HEAD `6e2567a`; `docs/runs/2026-12-06-killring-live-run2.txt`, `-run3.txt`) repeated
the zero loss across kills (`KILL_LOST=0`, `KILL_RC=0`, `polls=1`, `restarts_resumed=20` both times) but had decode errors at the
start, before the first kill: run 2 `KILL_START frames_ok=1188 err_crc=10 seq_lost=7 alarms=3`, run 3 `frames_ok=1190 err_crc=11
err_cobs=1 seq_lost=8 alarms=2`, no growth afterwards. The old script compared err_* only from `KILL_START`, so it passed.
Most likely cause (hypothesis; no board here, VM runs in `docs/runs/2026-12-06-com2-startup-pipe.txt`): tl_rx's first read
returns what `devc-ser8250` buffered on COM2 before tl_rx owned the port, received under the boot settings (edited mode with
software flow control, `-e`) and with a gap where that buffer had been full. The VM reproduces this class of error (case C, raw
boot mode with a larger buffer and no flush: `err_cobs=2 seq_lost=1355`, all in the first second, none later) but not the exact
live numbers: with the old boot settings the VM start was clean (cases A, B), so the live trigger (timing of the USB/IP stream
against the boot) is not proven. The guest also sent XON/XOFF bytes (`11 13 11 13`) to the board under the old settings. Fix on the next commit: COM2 raw with no flow control from boot (`-E -F -I 16384`),
tl_rx clears IXON/IXOFF and discards the pre-open input once (`tcflush`), and `post_start.killring` reports the warm-up on its
own (`KILL_WARMUP_T`, `KILL_WARMUP_ERRS`) and fails `KILL_RC` on start-up errors. VM result after the fix (case D):
`KILL_WARMUP_ERRS=0 seq_lost=0`, 0 bytes sent to the board, `KILL_RC=0`. The live run on the fix is run 4 below.

Experiment C in detail (project log, 2026-12-06 late; the reason `vm/post_start.pipe` drains COM2 before `tl_gw` opens it):
new image (`-E -F -I 16384`) with the OLD `tl_rx` (no flush), killring with 2 kills: `KILL_WARMUP_T t=1 frames_ok=1169 errs=2
seq_lost=1355` and no change t=2..10, `KILL_WARMUP_ERRS=2 seq_lost=1355`, `KILL_RC=1`: the first read delivered the full
pre-open buffer with a gap. Case D (new image + new `tl_rx`): `KILL_WARMUP_T t=1 frames_ok=205 errs=0 seq_lost=0` .. `t=10
1159`, `KILL_WARMUP_ERRS=0 seq_lost=0 seq_unexpected=0`, `KILL_LOST=0`, `KILL_COUNT_CHECK frames_growth=1793
seq_growth_mod=1793`, `KILL_RC=0`, echo file 0 bytes. Raw lines: `docs/runs/2026-12-06-com2-startup-pipe.txt`.

### Final-code rerun (run 4, `0e6cc73`)

Runs 2 and 3 on `6e2567a` also lost 0 frames across 20 kills, but both showed decode errors at start-up **before the first kill**
(`err_crc=10 seq_lost=7` and `err_crc=11 err_cobs=1 seq_lost=8`; logs `docs/runs/2026-12-06-killring-live-run2.txt`, `-run3.txt`).
`867d695` starts COM2 raw with no flow control at boot and flushes input buffered before `tl_rx` opens the port; `0e6cc73` fixes a
flaky host test (attended run: 6 of 40 ASan failures before, 0 of 100 after). Run 4 on `0e6cc73` (`docs/runs/2026-12-06-killring-live-run4.txt`):

| Line | Value |
|---|---|
| `KILL_WARMUP_T t=1..` | `errs=0 seq_lost=0` from the first second |
| `KILL_END` | `frames_ok=34354 err_*=0 seq_lost=0 seq_unexpected=0 first_seq=44174 last_seq=12991 sync_discarded=17 alarms=0 overruns=0 restarts_resumed=20 input_err=0` |
| `KILL_COUNT_CHECK` | `frames_growth=33138 seq_growth_mod=33138` |
| `KILL_RING` | `kills=20 of=20 frames_ok=34354 seq_lost=0 overruns=0 restarts_resumed=20`; `KILL_LOST=0`; `KILL_RC=0`; `polls=1` on all 20 kills |
| Cross-check | `(12991 - 44174 + 65536) + 1 = 34354 = frames_ok` (sequence wrapped once) |

### Rerun on the final code of the submission (2026-12-10, `2a44e85`)

The code changed after run 4 (guard, heartbeat, operator view), so the kill test was run again on the board on the final
tree, `./scripts/board-killtest.ps1 -Ring -Kills 20` (`docs/runs/2026-12-11-killring-live-final.txt`):

| Line | Value |
|---|---|
| `KILL_WARMUP_ERRS` | `0 seq_lost=0 seq_unexpected=0` |
| `KILL_END` | `frames_ok=35174 err_*=0 seq_lost=0 seq_unexpected=0 first_seq=43012 last_seq=12649 sync_discarded=17 alarms=8 sender_restarts=0 overruns=0 restarts_resumed=20 input_err=0 input_stall=0` |
| `KILL_COUNT_CHECK` | `frames_growth=33933 seq_growth_mod=33933` |
| `KILL_SILENT` | `0 input_stall_end=0`: `frames_before=` grew before every one of the 20 kills |
| `KILL_RING` | `kills=20 of=20 frames_ok=35174 seq_lost=0 overruns=0 restarts_resumed=20`; `KILL_LOST=0`; `KILL_RC=0`; `polls=1` on all 20 kills |
| Cross-check | `(12649 - 43012 + 65536) + 1 = 35174 = frames_ok` (sequence wrapped once) |

`alarms=8` are battery alarm-bit edges (`bat_alarm_edges=8`): the node firmware of this run replays a synthetic battery
pack whose alarm bits change. No frame was lost and the board did not restart.

**A run that did not count.** The first attempt on the same day (`docs/runs/2026-12-10-killring-live-linkdrop.txt`, tree
`ce54f18`) lost the USB/IP link between the host and the board after kill 14: `frames_before=24223` for kills 15 to 20,
`tl_gw` reported the input stall, `KILL_END` shows `input_stall=1`. The script of that time still printed `KILL_RC=0`,
because nothing it checked fails on a silent input. That log supports 14 kills with frames arriving and 0 lost, nothing
more. The script now fails such a run (`KILL_BAD stream silent`, `KILL_SILENT`, `input_stall` at the end,
`vm/post_start.killring`), and the board scripts take the device name from `TL_BOARD_TTY`, because the device came back
under another name.

## Limits (stated plainly)

- **Single-process setup (result 12, superseded by ring mode):** zero frame loss across a restart was not reached there. The
  live kill test measured `KILL_LOST=6` (attended run, 2026-12-06 04:2x). One of the 6 is the half frame dropped by the new
  instance's start-up sync (17 bytes); the rest are bytes the killed process had already read from `devc-ser8250` but not
  decoded. `KILL_LOST` is an upper bound: it is `(first_seq after - last_seq before - 1) mod 65536`, so frames the old instance
  decoded between the `KILL_BEFORE` read and the kill count as lost, and the new instance's start-up handling also drops what
  `devc-ser8250` buffered during the restart (project log, M4 part 2, 2026-12-06). The answer to this limit is ring mode (reader and decoder split), see
  "Live ring kill test".
- **The 10-cycle VM soak measures restart success only.** It replays a recording from a file inside the VM, so it says
  nothing about frame loss or restart timing; it only shows that `slm` brought `tl_gw` back with a new pid on `/dev/tl_live`
  ten times in a row under the same `slm` instance. The soak starts `slm -R 30/min`; with slm's default recovery limit
  (`2/min`, `com.qnx.doc.neutrino.utilities/topic/s/slm.md`) the third restart within a minute is refused, as the first
  soak gate run showed (`SOAK_RESTARTS ok=2 of=10`, result 20).
- Ring mode (project log, M4b, 2026-12-06 18:2x; updated 2026-12-08): killing `tl_rx` still loses the bytes it had read but
  not stored. Since the heartbeat work a restarted `tl_rx` takes the ring over (results 27, 31) instead of re-creating it, and
  `tl_gw -r` now sleeps on the ring's doorbell instead of polling (result 13); `alarms` may
  count 1 if `tl_gw` starts between `tl_rx`'s `shm_open` and the ring format (retry, not checked by the soak). The heartbeat
  for a hung (not dead) `tl_rx` is plms (QNX's process launch and monitor service; the SDP has no HAM), result 27. Not
  done: the stale-ring case after an slm restart in the same boot (project log, 2026-12-06 19:5x).
- Sender restart (project log, M4c review fixes, 2026-12-06 late): if the hello and the boot frame are both lost, the jump
  still counts as loss or unexpected. Direct serial mode (`-i /dev/serN`) has no idle flush (blocking read), so a frame error
  followed by silence alarms only at the next frame or an input failure; ring mode flushes a held alarm once the ring has
  been empty for the configured idle time (`IDLE_FLUSH_MS`, `src/tl_gw.c`). The demo and the kill tests use ring mode.
- The live kill tests are attended runs of 20 kills each (four runs), not a repeated long-term measurement. The
  200-kill soak (result 43) is unattended but runs against a synthetic board in QEMU, one run of one boot.
- The live `/dev/tl` run (result 6) showed `err_oversize=1`, and so did the first start in the single-process live kill test
  (bytes received before the port was set to 115200; attended run, 2026-12-06); the board smoke (result 5) showed
  `err_oversize=0`.
- Gate VM smoke values marked "expected" are the values `vm/post_start.custom` requires for `SMOKE_RC=0`; a passing gate run
  means they were seen. The latest recorded gate is in "Recorded gate runs" above.
