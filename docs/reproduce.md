# Reproduce, machine settings, prerequisites, the gate

Moved from the README (nothing removed). Back to the [README](../README.md).

## Reproduce in one command (full text)

```
./gate.ps1        # qcc builds for x86_64 + aarch64le, host tests (ASan + UBSan), gcc -fanalyzer, six QNX 8.0 boots in QEMU (one more each with -Soak and -Copilot), scan
```

Prerequisites (details in "Prerequisites" below): QNX SDP 8.0 (free non-commercial licence), WSL2 with gcc and QEMU,
PowerShell 7, Git for Windows. The last line must be `GATE PASSED`.

Machine settings: every path comes from an environment variable or the matching `gate.ps1` parameter (the parameter wins);
the defaults are written in one place, `scripts/tl-env.ps1`, and are **example values**: the paths of the machine the project was developed on. Set your own, either as environment variables or once in an untracked `scripts/tl-env.local.ps1` (`$TlLocal = @{ QNX_SDP = 'C:\qnx800'; TL_SECRET_SCAN = 'C:\tools\secret_scan.py' }`; an environment variable wins over it); other documents write them as placeholders (`<QNX_SDP>`, `<TL_VM_DIR>`, `<TL_COPILOT_VM_DIR>`, `<TL_COPILOT_STAGE>`). The gate prints every value it uses on its first line (`== settings: ...`); paths must be absolute drive paths.

| Variable | `gate.ps1` parameter | Meaning | Default (example value) |
|---|---|---|---|
| `QNX_SDP` | `-Sdp` | QNX SDP 8.0 install directory (holds `qnxsdp-env.bat`) | `D:\Tools\qnx\sdp800` |
| `TL_VM_DIR` | `-VmDir` | `mkqnximage` image directory, outside the repo (created on first use; a lock file `<dir>.lock` allows one VM run at a time) | `D:\Tools\qnx\vm\qnx-tl-gateway` |
| `TL_WSL_DISTRO` | `-WslDistro` | WSL distro with `gcc` and QEMU | the WSL default distro |
| `TL_QEMU_DIR` | `-QemuDir` | QEMU x86 install inside WSL (`<dir>/root/usr/bin/qemu-system-x86_64`) | `~/qemu-x86` |
| `TL_GIT_BASH` | (none) | Git for Windows `bash.exe` (`mkqnximage` runs under it) | `C:\Program Files\Git\bin\bash.exe` |
| `TL_SECRET_SCAN` | `-SecretScan` | external secret / separation scanner (a Python script taking `--path --exclude`). Not set (a clean machine, a published copy of the tree): the gate prints `SKIP secret scan (not set)` and ends with `GATE PASSED (secret scan SKIPPED: not valid for acceptance)`. Set but missing, or no Python: `GATE FAILED` | not set |
| `TL_PYTHON` | `-Python` | Python that runs the scanner | not set: `python` on `PATH` |
| `TL_COPILOT_VM_DIR` | (none; `copilot-vm.ps1 -Vm`) | image directory of the opt-in copilot VM, outside the repo, with its own lock | `D:\Tools\qnx\vm\qnx-tl-copilot` |
| `TL_COPILOT_STAGE` | (none; `copilot-vm.ps1 -Stage`) | staged runtime and model for the copilot VM (`scripts/copilot-fetch.sh` fills it; its parent holds the downloads) | `D:\Tools\qnx\copilot\stage` |
| `TL_BOARD_TTY` | (none) | board runs only: the board's serial device inside WSL | `/dev/ttyACM0` |

Example on another machine: `./gate.ps1 -Sdp C:\qnx800 -VmDir C:\qnxvm\tl -WslDistro Ubuntu-24.04`. The soak is opt-in: `./gate.ps1 -Soak` adds one boot after the six, with the synthetic board on COM2 for the whole run; the
decoder is killed 200 times under `slm` and the stage needs `KILL_RC=0`, `KILL_RING kills=200 of=200 ... seq_lost=0` and
`KILL_SEQ_CHECK ... match=1` (recorded run: `docs/runs/2026-12-11-soak-200-kills.txt`). The copilot case is opt-in:
`./gate.ps1 -Copilot` (stage the model first: `wsl -e bash scripts/copilot-fetch.sh`; own VM dir `TL_COPILOT_VM_DIR`
and stage `TL_COPILOT_STAGE`, see the table), or alone
`./scripts/copilot-vm.ps1 -Smoke`, marker `COPILOT_RC=0`. Board runs (optional, need the NUCLEO): `./scripts/board-demo.ps1`.
A fresh-machine repro has not been recorded. A fresh clone on the development machine has: `git clone` of an earlier development branch at
`fed24d6` into a new directory, then `./gate.ps1 -Copilot`: every stage, `GATE PASSED`
(`docs/runs/2026-12-08-clean-clone-gate.txt`). It reused that machine's SDP, WSL, QEMU and staged model.

## Prerequisites

- Windows 11 host with PowerShell, WSL2 (Ubuntu) with `gcc`.
- QNX SDP 8.0 (provides `qcc` and `mkqnximage`; `QNX_SDP`, see "Reproduce in one command" above).
- Git for Windows (`mkqnximage` runs under Git Bash; `TL_GIT_BASH`).
- QEMU x86 installed in WSL (`TL_QEMU_DIR`, default `~/qemu-x86`; the runner uses `<dir>/root/usr/bin/qemu-system-x86_64`).
- A VM image directory outside the repo (`TL_VM_DIR`; created by `scripts/qnx-vm.ps1`).
- Optional: an external secret scanner (`TL_SECRET_SCAN`, `TL_PYTHON`); without it the gate prints `SKIP secret scan (not set)`.
- Board runs only (optional): a NUCLEO board attached to WSL with `usbipd attach --wsl --busid 3-2` so that `/dev/ttyACM0`
  exists, and the WSL user in the `dialout` group. If the kernel gave the board another name (after the USB link dropped
  and came back it can be `/dev/ttyACM1`), set `TL_BOARD_TTY` to it; the board scripts check that the device exists and
  never attach anything.

## Running the gate

```
./gate.ps1            # full gate, including the VM smoke (required for acceptance)
./gate.ps1 -SkipVm    # only while iterating; not valid for acceptance
```

Steps, as in `gate.ps1`: required files; qcc cross build of `src/` and `lib/` for x86_64 and aarch64le (`-Wall -Wextra -Werror`);
host tests of `tests/test_*.c` with WSL gcc, ASan + UBSan; `bash -n` of every `vm/post_start.*`; `gcc -fanalyzer` on
`lib/`; six VM boots: the VM smoke (the console must show `SMOKE_RC=0`; it includes the 20-kill ring soak, printed as `console: RING_SOAK`); two COM2 boots (below); the supervisor case on one vCPU (`vm/post_start.supervisor`, `SUPERVISOR_RC=0`: tl_policy isolation,
CPU burn and a decoder kill mid-stream, per-thread priorities, the model case); the guard cases (`vm/post_start.guard`,
`GUARD_ALL_RC=0`); the security policy case (`vm/post_start.secpol`, image built with `--secpol=secure` so the policy is enforced for every type, `SECPOL_RC=0`); secret and
employer-separation scan (skipped when no scanner is set, see the table above; in the development tree a scan that is not set fails the gate). Right after the first boot the
gate runs two COM2 boots with a synthetic board fed by `scripts/gate-com2-pipe.sh` in WSL: the live serial path
(`vm/post_start.pipe`, `PIPE_RC=0`) and the input stall alarm (`vm/post_start.stall`, `STALL_RC=0`). It ends with `GATE PASSED` (exit 0) or `GATE FAILED: <steps>` (exit 1).
