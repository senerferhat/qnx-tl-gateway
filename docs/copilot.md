# tl_copilot: an on-device LLM that has to prove every number

`tl_copilot` is an operator assistant that runs a small language model **on the QNX 8.0 target itself** and answers three
questions about the serial telemetry link behind `/dev/tl`: *is the node healthy?*, *what happened in the last N seconds?*,
*what should I check?* Nothing the model says reaches the operator unchecked: every number, the health verdict, every
suggested check and every sentence of its note is compared with the real counters first, and the report shows what was
verified, corrected or removed. The copilot never commands the node and never feeds any control path; it only explains.
It is the lowest-priority, least-privileged process on the box, and the gate kills and starves it mid-stream to show that
the data path does not notice.

## Model, runtime, licence, size

| Item | What | Licence | Size |
|---|---|---|---|
| Runtime | QNX's own llama.cpp port, binary packages `llama.cpp`, `llama.cpp-libs`, `llama.cpp-extras` 0.0.9006-r1 from the official QNX package repository `repo.oss.qnx.com/8.0.3/extra/x86_64` (llama.cpp build 9006, built with Clang 21.1.3 for QNX x86_64) | MIT | `llama-completion` 79 664 bytes; libraries about 10.5 MB |
| C++/OpenMP runtime | `libc++` and `openmp` 21.1.3-r5 from `repo.oss.qnx.com/8.0.3/core/x86_64` | Apache-2.0 (LLVM) | about 2.2 MB |
| Model | Qwen2.5-0.5B-Instruct, GGUF Q4_K_M, from the Qwen organisation on Hugging Face (`Qwen/Qwen2.5-0.5B-Instruct-GGUF`) | Apache-2.0 | 491 400 032 bytes |

`scripts/copilot-fetch.sh` downloads these on the host, checks each file against a pinned SHA-256, and stages only what is
needed (the CPU backend; no BLAS, RPC or Vulkan backend). `scripts/copilot-vm.ps1` puts them in the image under
`/data/var/llm/`, root-owned and read-only. No network and no package manager are used inside the target. The model and the
binaries are not stored in this repository.

The installed SDP is the 8.0 base release with package updates (the guest reports `QNX 8.0.0 2026/10/30`); the 8.0.3 apk
binaries run on it unchanged. The packages expect `/usr/lib/llama.cpp`, which the `mkqnximage` image does not have, so the
copilot starts `llama-completion` with `LD_LIBRARY_PATH=/data/var/llm` from that directory.

## How it runs

```
tl_copilot [-p /dev/tl] [-w seconds] [-q status|incident|check] [-Q text] [-A answer.json] [-X] [-T] ...
```

1. **Harden** (before reading anything): priority 1; `procmgr_ability()` denies and locks the priority ability (no priority
   above the unprivileged maximum), the scheduling ability, and set-uid/set-gid/spawn-set-uid/signal/cross-process debug and
   memory-read abilities, inherited by children; it switches to uid/gid 1100 (ids of its own: not
   in the image passwd file and not tl_policy's default group 1000); then it denies and locks every root-domain ability. The
   llama child inherits all of this. **Fail closed:** it then checks that it cannot write the counters path, any `/dev/ser*`
   or any `-D` path (`eaccess(W_OK)` and the mode bits against its own uid and groups; neither opens the device); if one is
   writable it prints `COPILOT_HARDEN_FAIL step=write_access path=...` and exits 4 before reading anything. A path it owns
   counts as writable (an owner can chmod it), and so does a `/dev` scan that ends in a readdir error. This is a start-up
   tripwire, not continuous enforcement: a later chmod/chgrp or a port registered after the check is not seen; what holds
   all the time is the kernel's permission check at `open()` and the copilot never opening a device for writing.
2. **Read** `/dev/tl` (read-only) at the start and the end of the window (`-w`).
3. **Ask** the model with a prompt that contains only the counter sheet and the question. A GBNF grammar
   (`vm/copilot/answer.gbnf`) forces the output into one JSON object:
   `{"health": ..., "claims": [{"name", "scope", "value"}], "checks": [...], "note": "..."}`, with counter names and check
   ids from fixed lists, integer values, and **no digits allowed in the note**, so every number sits in a field that can be
   checked. llama.cpp runs with `--temp 0 --no-perf`; its stderr is discarded.
4. **Verify** (`lib/tl_verify.c`, portable C, host-tested) and print the report and one line
   `COPILOT_VERIFY verified=<n> corrected=<n> rejected=<n> unchecked=<n>`, also appended to the log file.

## How claims are verified

| Item in the answer | Checked against | Verdict |
|---|---|---|
| `health` | the deterministic rule in `lib/tl_facts.h`: critical if `input_err` or `input_stall` is set or `seq_lost`/`overruns` grew in the window; degraded if any `err_*`, `seq_unexpected`, `alarms` or `sender_restarts` grew; else ok | verified, or **corrected** (the rule's word is shown, with what the model said) |
| each claim `{name, scope, value}` | the counter on the end line (`total`) or end minus start (`window`; unavailable when tl_gw restarted without a checkpoint in the window: a counter went down, or `pid` changed while `restarts_resumed` did not grow) | verified, **corrected** (true value shown), or **rejected** (unknown counter, or not checkable: e.g. a window value with only one line, or a counter that went down) |
| each check id | a precondition on the counters (e.g. `board_reset` needs a sender restart in the window; `none` needs health ok) | verified or **rejected** |
| each note sentence | whole-word keywords and their inflections (restart/reset/reboot = a sender restart, resume = a tl_gw resume from its checkpoint, lost, loss, drop, miss, CRC, corrupt, stall, overrun, error, fault, alarm, healthy, unhealthy, degraded, critical) mapped to conditions on the counters. A determiner negator (no, without, zero, none, nothing, neither, nor) before the keyword in its clause ("no frames were lost"), a verb negator (not, never, n't) anywhere in its clause ("CRC errors did not occur"), or an absence form ("lossless", "error-free") expects the condition to be false; clauses end at a comma or colon and at a linking word (but, and, although, while, yet, however, with, without, because, since, after, before, when, as, until, unless, despite, so, which, that, if, then, once, where) | verified, **rejected** (contradicts the counters, contains a number in digits or words such as "seven", or is longer than 64 words), or *unchecked* (no keyword; shown marked "not checked") |
| anything else | - | an unknown or repeated field is **rejected**; an answer that is not exactly one JSON object is **rejected whole** (`whole_rejected=1`) and the health from the counters is shown instead |

What `alarms` holds (decision, run 5): tl_gw's `alarms=` counts every alarm the gateway raised, not only link
alarms: decode-error incidents, the input stall, node restarts, each battery alarm bit that rose (`bat_alarm_edges`) and
the guard's `node_unresponsive`. The health word uses that one counter on purpose: an alarm of any kind in the window
makes it `degraded` ("something raised an alarm here, look"), never `critical`; `critical` stays reserved for loss and
for an input that is down or silent. So a guard timeout or a battery over-temperature edge on a clean link reads
`degraded`. The copilot does not split them; the line's own fields (`node_unresponsive=`, `bat_alarm_edges=`) do.

Nothing rejected is presented as a fact: the report lists each rejected item marked `REJECTED` with the reason (for a
sentence, its words, so the operator sees what the model got wrong), and a corrected number is replaced by the counter's
value with the model's number shown next to it. Model text is printed as printable ASCII only, so a model cannot send
terminal escape sequences to the operator's console.

Tests (`tests/test_tl_copilot.c`, ASan + UBSan, part of the host test step): correct answers, answers with a wrong health
word, wrong numbers, an invented counter, checks without grounds, lying note sentences, numbers in free text, malformed and
truncated JSON, hostile bytes, a tiny report buffer, and 20 000 fuzzed answers (random bytes and mutations of a valid
answer). In the VM gate a forced wrong answer (`vm/copilot/wrong-answer.json`) must give exactly
`verified=3 corrected=3 rejected=5 unchecked=1`, and the model is also told to lie (`-X`) to show the verifier at work.

## What the gate proves (`vm/copilot/gate.sh`, counts only)

**How to run it.** The copilot VM case is an **opt-in gate stage**; the default `./gate.ps1` needs no model.
1. Stage the runtime and the model once, outside the repo: `wsl -e bash scripts/copilot-fetch.sh` (about 520 MB download:
   the five apk packages and the 491 400 032-byte model, each checked against a pinned SHA-256; staged in
   `<TL_COPILOT_STAGE>`, `docs/reproduce.md`).
2. `./gate.ps1 -Copilot`: the normal gate plus this case (`== QNX VM copilot (opt-in)`, fails the gate as `vm copilot`).
   `./scripts/copilot-vm.ps1 -Smoke` runs the case alone. It builds its own image (900 MB data partition, 2 GB guest RAM)
   in its own VM dir `<TL_COPILOT_VM_DIR>` with its own lock, and never touches the shared gate image.

Marker `COPILOT_RC=0`; console logs of the runs are in `docs/runs/`. The stream is the recorded board capture replayed by
`tl_rx` into a ring and decoded by `tl_gw`, both at priority 70 (`on -p 70`); the case script itself runs at 60.

- **Root-only devices (checked):** every `/dev/ser*` is set to 0600 as the board image must keep it, and each is then checked
  to be a character device owned by uid 0 with permission bits exactly 600 (`COPILOT_ROOTONLY ser_devices=<n>
  mode600_uid0=<n>`). On the board the guard's downlink is such a port; the guard's `/dev/tl` write access is the next item.
  This proves the setting holds, not that an image ships it: the image's own mode is printed first
  (`COPILOT_ROOTONLY_BEFORE <dev> <mode> <uid>`; the stock mkqnximage QEMU image creates `/dev/ser1` and `/dev/ser2` as
  **666**, run 7), and **the board image must apply 0600 itself** (a step in its start-up
  script after `devc-ser*` starts; open item until the board image exists).
- **Fail closed (provoked):** `/dev/ser1` made 0606 and a `-D` file made 0666: the copilot refuses to start (exit 4).
  The command name `/dev/tl_cmd`, as `tl_gw -g 1000` creates it (0220, group 1000, tl_policy's group), is checked as it
  is: at its default gid 1100 the copilot starts because it cannot write it; run with `-g 1000` it refuses (run 8: `COPILOT_GUARD_CMD tl_cmd=220 0 1000`, `case=guard_other_gid rc=0`,
  `case=guard_same_gid rc=4 ... path=/dev/tl_cmd`, `docs/runs/2026-12-08-copilot-gate-run8.txt`). (Before the
  merge this case made `/dev/tl` itself group-writable, 0464, the branch's older one-name design.)
  A `-D` path that does not exist yet in a directory the copilot can write (`/tmp`) also makes it refuse: it could
  create it, e.g. a guard FIFO made after the copilot starts. A refusal counts only if its `step=write_access` line names the expected path (exit 4 alone could be another hardening
  failure), and a start only with `writable=0`. The serial port's mode is restored and checked afterwards, and `/dev/tl` must still be 0444.
- **Memory cap:** `RLIMIT_AS` = model file + 1024 MiB margin (`-M`), `RLIMIT_DATA` = the margin, set before anything is read and inherited by the
  llama child; `TL_MEMCAP tl_copilot ... alloc_over_as=ENOMEM alloc_over_data=ENOMEM raise_hard=EPERM` (`COPILOT_MEMCAP`), the model still
  loads and answers under it (`COPILOT_MEMCAP_LOADS`), and `-M 16` stops the child from loading it (`COPILOT_MEMCAP_CHILD rc=5`).
  Details: `docs/guard-and-policy.md` "Memory cap"; raw lines `docs/runs/2026-12-09-memcap.txt`.
- **Least privilege:** after hardening the copilot runs at priority 1 as uid 1100; asking for priority 70 or 200 fails with
  `EPERM` and the priority stays 1; opening `/dev/ser2` (0600 root) or `/dev/tl` (0444) for writing and creating a file in
  the model directory all fail with `EACCES`.
- **Killed mid-generation:** the copilot and its llama child are killed with SIGKILL while the model runs; both are gone
  within a bounded number of polls and the stream's frame count keeps growing.
- **Lock inversion, provoked:** every `/dev/tl` read and `tl_gw`'s decoding thread take the device's attribute lock. A
  copilot read is served by a `tl_gw` thread at the copilot's priority (server priority inheritance). Whether the attribute
  lock itself inherits priority is not documented, so a priority-1 stress reader hammers `/dev/tl` while CPU burners start
  and stop 10 times; in every burst the case reads `/dev/tl` twice and requires progress. A held lock would hang the case.
- **Starved:** two CPU burners at priority 15 occupy both CPUs. In 5 `pidin` samples no copilot or llama thread is RUNNING
  and all are at priority 1; the copilot's output does not grow; the stream keeps decoding. After the burners stop, the same
  copilot finishes its answer.
- **Wrong answers caught:** a forced wrong answer gives exactly `verified=3 corrected=3 rejected=5 unchecked=1`; the model
  is also told to lie (`-X`) and its claims are corrected or removed; a real answer must be one JSON object.
- **Nothing lost:** at the end of the recording `/dev/tl` shows `frames_ok=11429` and every `err_*`, `seq_lost`,
  `seq_unexpected`, `alarms` and `overruns` = 0.

**Why the burners run at 15, not higher.** The data path depends on QNX drivers with fixed internal priorities:
`devb-eide` processes at 21 by default (`devb-eide.md`, `priority=`; `pidin` in the run shows its threads at 21) and
`devc-ser8250` handles its internal events at 24 (`devc-ser8250.md`). The first run used burners at 50: the file replay
stalled and `tl_gw` raised one input stall alarm, although `tl_rx` and `tl_gw` ran at 70, because a load above 21 starves
the disk driver that serves the replay. That is a property of the platform, not of the copilot: the copilot runs at 1, far
below every driver, and the gate shows the ordering copilot (1) < other load (15) < drivers (21, 24) < data path (70). A
deployment that runs other work above 24 has to raise the drivers' priorities too: `devb-eide` has `priority=`; for
`devc-ser8250` the documentation disagrees with itself (`devc-ser8250.md` calls the event priority hard-coded,
`devc_options.md` lists a `priority=` option for the internal pulse), so that needs a test before it is relied on.

## Evaluation: 32 operator questions over recorded incident windows (counts only)

**How it was run.** `./scripts/copilot-vm.ps1 -Smoke -PostStart vm/post_start.copilot-eval -Marker EVAL_RC=0 -End EVAL_END
-TimeoutSec 7000` runs `vm/copilot/eval.sh`. Not part of the gate. Console log: `docs/runs/2026-12-08-copilot-eval-0.5b.txt`.

1. **Recording.** Four windows are recorded first, each as two `/dev/tl` lines (start and end) from the same data path
   as the gate: `tl_rx` replays the recording, paced with `-P 5000`, into a ring and `tl_gw -r` decodes it.
   - **normal:** the board recording.
   - **crc:** `vm/copilot/crc-noise.bin`, made by `scripts/make-noise-capture.py`. It is the first 4000 frames of the board
     recording with one record byte flipped in 13 frames. These frames fail only their CRC; the window holds 8 of them.
   - **reset:** `tests/data/restart-splice.bin`, a pin reset spliced in.
   - **stall:** the board recording with `tl_rx` stopped (SIGSTOP) inside the window. The end line shows `input_stall=1`
     and one alarm.
   - The script checks each recording before asking anything: the crc window must have CRC errors, the reset window a
     restart, the stall window must end stalled, and the normal window must be clean.
2. **Asking.** The fixed question set `vm/copilot/eval-questions.txt` has 8 questions per category, 32 in all. Each
   question goes through the real copilot on its category's window: `tl_copilot -R <start> -p <end> -w 8 -Q <question>`.
   It runs hardened, at priority 1, as uid 1100, with the same grammar and verifier as the gate. `-R` reads the recorded
   start line instead of waiting, so every question in a category sees the same two lines. `--temp 0`.

| Category | Questions | Answered | Verified | Corrected | Rejected | Unchecked | Rejected whole | Health word right |
|---|---|---|---|---|---|---|---|---|
| normal | 8 | 8 | 21 | 5 | 22 | 1 | 0 | 4 of 8 |
| crc | 8 | 8 | 37 | 9 | 8 | 2 | 0 | 8 of 8 |
| reset | 8 | 8 | 23 | 8 | 26 | 0 | 0 | 0 of 8 |
| stall | 8 | 8 | 35 | 1 | 23 | 2 | 0 | 8 of 8 |
| **total** | **32** | **32** | **116** | **23** | **79** | **5** | **0** | **20 of 32** |

**Repeat run** with the final `eval.sh` (`docs/runs/2026-12-08-copilot-eval-0.5b-run2.txt`). It adds a memory sampler and
checks that every window ends before its capture ran out (`eof=0`) and, apart from the stall window, without a stall. Run 1
also passes those checks (its log shows `eof=0`, `input_stall=0` on those lines). Results: normal 23/4/21/1 (health right
5 of 8), crc 37/9/7/2 (8), reset 24/8/25/0 (0), stall 31/0/23/1 (8); total
`verified=115 corrected=21 rejected=76 unchecked=4 whole_rejected=0 health_verified=21`. The two runs record their windows
separately, so frame counts and prompts differ a little. The counts move by a few items, and the picture stays the same.

Model: Qwen2.5-0.5B-Instruct Q4_K_M. Items are the health word, each counter claim, each suggested check and each note
sentence. "Health word right" counts answers whose health word the verifier marked `verified`; the rest were corrected.

**What the counts say.**
- Every answer was well-formed (grammar), and no answer was rejected whole.
- The 0.5B model gets the facts right where the incident is loud: CRC errors, and a stall. In those categories, verified
  items outnumber the rest (crc 37 against 19, stall 35 against 26), and the health word was always right.
- It is wrong most often when nothing happened, or when something subtle happened.
  - normal: it suggests checks the counters do not support, and calls a clean window critical in 4 of 8.
  - reset: it never gave the health word `degraded`, which a restart without loss needs (it said `critical` in all 8).
    In 4 of 8 answers it also wrote that the board did **not** restart. The verifier corrected or removed each of those.
- About a third of all items (79 of 223) were rejected. None of them reached the operator as a fact.

**Worked examples.** Both the model output and the report come from the console log above, **abridged**:
- the JSON is reflowed and `[end of text]` dropped;
- the report's section headings (`counters:`, `what to check:`, `note ...`) and the long check descriptions are left out;
- `...` marks cut text, and some report lines are joined.

No verdict, value or model word is changed.

1. crc window, "Are there CRC errors?". The model copied the **totals** (10) as **window** values. The window holds 8.
   ```
   raw:  {"health": "critical", "claims": [{"name":"err_crc","scope":"window","value":10},
          {"name":"seq_lost","scope":"window","value":10}], "checks": ["cable_noise","frame_loss"],
          "note": "Frames were lost after CRC errors. The board did not restart."}
   health: critical [verified]
     err_crc (window) = 8 [CORRECTED: the model said 10]
     seq_lost (window) = 8 [CORRECTED: the model said 10]
     cable_noise [verified: a frame error (err_*) in the window]; frame_loss [verified: seq_lost, ... in the window]
     "Frames were lost after CRC errors" [verified]  "The board did not restart" [verified]
   COPILOT_VERIFY verified=5 corrected=2 rejected=0 unchecked=0
   ```
2. reset window, "Did the board restart?". The model said the opposite of the truth.
   ```
   raw:  {"health": "critical", "claims": [{"name":"seq_lost","scope":"window","value":0}],
          "checks":["cable_noise","frame_loss","serial_port"], "note":"The board did not restart."}
   health: degraded [CORRECTED: the model said critical]
     seq_lost (window) = 0 [verified]
     cable_noise [verified: a frame error (err_*) in the window]
     frame_loss [REJECTED: needs seq_lost, seq_unexpected or overruns in the window, the counters show none; removed]
     serial_port [REJECTED: needs input_err or input_stall now, the counters show none; removed]
     "The board did not restart" [REJECTED: says no 'restart' but the counters show a sender restart; removed]
   COPILOT_VERIFY verified=2 corrected=1 rejected=3 unchecked=0
   ```
   `cable_noise` passes here because the reset cut one frame in half (`err_cobs=1`). The check's precondition, "a frame
   error in the window", is met by the counters even though the cause was the reset, not noise. This is a limit of
   counter-level checks (see Limits).
3. stall window, "Is the input stalled?". The facts are right; the extra checks and the note are not.
   ```
   raw:  {"health": "critical", "claims": [{"name":"input_stall","scope":"window","value":1}],
          "checks": ["cable_noise","frame_loss","serial_port"],
          "note": "Input stalled, but the input error counter is still  ouch."}
   health: critical [verified]
     input_stall (window) = 1 [verified]
     cable_noise [REJECTED: needs a frame error (err_*) in the window, the counters show none; removed]
     frame_loss [REJECTED: needs seq_lost, seq_unexpected or overruns in the window, the counters show none; removed]
     serial_port [verified: input_err or input_stall now]
     "Input stalled, but the input error counter is still  ouch" [REJECTED: says 'error' but the counters show no frame or input error; removed]
   COPILOT_VERIFY verified=3 corrected=0 rejected=3 unchecked=0
   ```

### Comparison: Qwen2.5-1.5B-Instruct Q4_K_M

Same windows, questions, prompt, grammar and verifier. Only the model changes, and the data partition, because the file
is larger.
- Model: `Qwen/Qwen2.5-1.5B-Instruct-GGUF`, file `qwen2.5-1.5b-instruct-q4_k_m.gguf`, 1 117 320 736 bytes, SHA-256
  `6a1a2eb6d15622bf3c96857206351ba97e1af16c30d7a74ee38970e434e9407e`. Licence **Apache-2.0** (model card; LICENSE staged
  next to it).
- Fetch: `wsl -e bash scripts/copilot-fetch.sh <stage root> 1.5b` (`<stage root>` = the parent of `<TL_COPILOT_STAGE>`, as a WSL path). Run in its own VM dir with
  `-Stage <TL_COPILOT_STAGE>-1.5b -DataSize 1600`.
- Log: `docs/runs/2026-12-08-copilot-eval-1.5b.txt`. The windows recorded there carry the same incidents (crc +8 CRC
  errors and +8 lost frames, reset with a pin restart, stall ends with `input_stall=1`).

| Category | 0.5B verified / corrected / rejected / unchecked | 1.5B verified / corrected / rejected / unchecked | Health word right 0.5B / 1.5B |
|---|---|---|---|
| normal | 21 / 5 / 22 / 1 | 47 / 5 / 9 / 1 | 4 / 3 of 8 |
| crc | 37 / 9 / 8 / 2 | 21 / 19 / 6 / 0 | 8 / 3 of 8 |
| reset | 23 / 8 / 26 / 0 | 43 / 5 / 7 / 0 | 0 / 4 of 8 |
| stall | 35 / 1 / 23 / 2 | 18 / 7 / 12 / 0 | 8 / 1 of 8 |
| **total** | **116 / 23 / 79 / 5** (223 items) | **129 / 36 / 34 / 1** (200 items) | **20 / 11 of 32** |

Neither model had an answer rejected whole, and all 32 were answered in both runs.

**Memory.** No memory figure of the guest is published (counts only). What the runs showed, stated without numbers: both
models loaded and answered all 32 questions inside the same guest, and the 1.5B model left a much smaller share of the
guest's memory free at its low point than the 0.5B model did.

**Reading the counts.**
- The 1.5B model makes far fewer false statements: 34 rejected items against 79, which is 17 % of its items against 35 %.
  It also invents fewer unsupported checks in the normal and reset windows.
- Its health words are worse, and wrong in a dangerous direction: it called 12 of the 16 critical windows (crc, stall)
  `degraded`.
- The 0.5B model's 20 of 32 is a bias, not skill. It said `critical` in 28 of 32 answers, which is right whenever the
  window is critical.
- In both runs the verifier replaced every wrong health word with the rule's word.

**Decision: the default stays Qwen2.5-0.5B.**
- The 1.5B counts are better on claims but not clearly better overall, because its health words are worse.
- It needs a 1600 MB data partition instead of 900 MB.
- It leaves a much smaller share of the guest's memory free at its low point than 0.5B does, which is not a comfortable
  margin on a board that must also run the data path.

The 1.5B model stays an option (`copilot-fetch.sh ... 1.5b`) for an operator who values fewer rejected sentences over
memory.

## Limits (read these before trusting it)

- The verifier checks **counts and conditions on counters**, not reasoning. A note sentence without a known keyword is shown
  as "not checked". The keyword and negation rules are a heuristic for short operator notes, not language understanding:
  unusual phrasing can be judged wrongly, in either direction.
- Check preconditions are conditions on counters, not causes: a frame cut by a board reset counts as a frame error, so
  `cable_noise` is accepted in a reset window (evaluation example 2).
- The copilot explains the last window only; it keeps no history of its own between runs.
- Whether `iofunc_attr_lock()` inherits priority is not documented; the inversion case tries to provoke a stuck lock and
  did not, which is evidence, not proof.
- Any process may use the unprivileged priorities without an ability (1..63 by default; 1..10 in this project's images,
  `procnto -P 11`). The copilot never raises itself, but "it cannot outrank the data path" holds only when the data path
  runs above that range, as in the gate (`on -p 70`).
- The model is small (0.5B parameters) and often wrong; that is the point of the verifier, not a feature of the model. A
  wrong answer is corrected or removed, but a missing insight is not added.
- The copilot runs on the x86_64 QEMU target; the packages exist for aarch64 too, but no aarch64 run was made.
- A separate side result, not used here: what it takes to cross-build upstream llama.cpp for QNX 8.0 with the SDP's
  compiler (six small patches, compiled and linked only, never run): `docs/upstream-llamacpp-qnx.md`,
  `patches/llama.cpp/`.
- No timing or throughput figures of QNX or of the model on QNX are published (licence decision): the reports and this page
  give counts only.
