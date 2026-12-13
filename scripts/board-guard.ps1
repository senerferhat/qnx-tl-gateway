# Opt-in LIVE BOARD guard case (run 5). NOT run by gate.ps1; run it only with the board attached.
# Needs the NUCLEO with the node firmware 0.4.0-dl (QNX demo image: battery frames about once a second) attached to WSL
# (usbipd attach --wsl --busid <id>) so the board's serial device exists (TL_BOARD_TTY, default /dev/ttyACM0; scripts/tl-env.ps1) and the WSL user is in dialout. Never flashes, detaches or rebinds
# the board: it only opens the port through QEMU. The first QNX-to-board command run: the guard in tl_gw writes approved
# commands to the board.
# Builds the QNX programs, boots the VM with ONE vCPU and the board as the second serial port (/dev/ser2) and runs
# vm/post_start.boardguard (ring mode under slm, vm/slm-boardguard.xml): a) battery frames and one alarm per edge (waits for
# the over-temperature edge), b) safe mode through the guard, ack matched by cmd_seq, battery frames stop, c) a reboot
# proposal while the board talks and an alarm is latched is rejected and never written, d) safe mode left, the period
# returns, e) tl_gw killed once with a command in flight (seq_lost=0, guard state kept), f) BOARDGUARD_RC=0 only if all hold.
# The whole console is saved as <TL_VM_DIR>\output\board-guard-<stamp>.out; the BG_/BOARDGUARD lines are printed (counts and
# verdicts only). Exit 0 only on BOARDGUARD_RC=0; 2 if the board is not there; 3 if the VM is in use (one VM at a time).
# -FakeNode: DRY RUN of the same script against src/tl_fakenode on FIFOs (no board needed, nothing opened on the board's device);
# its console is saved as board-guard-fake-<stamp>.out. A dry run is not board evidence.
# -FakeNode -ForceAbort: the dry run with a forced ksh arithmetic error right after the warm-up (ABORT=0 -> ABORT=1): passes
# (exit 0, "FORCED ABORT CHECK PASSED") only if the console shows BG_ABORTED, nothing left running and BOARDGUARD_RC=1, not the line after the
# error; console saved as board-guard-abort-<stamp>.out.
param([int]$TimeoutSec = 720, [switch]$FakeNode, [switch]$ForceAbort)
$ErrorActionPreference = 'Continue'
$root = Split-Path $PSScriptRoot -Parent
Set-Location $root
. (Join-Path $PSScriptRoot 'tl-env.ps1')
if($TlSettingsError){ "settings: $TlSettingsError"; exit 1 }

$post = 'vm\post_start.boardguard'
$qemu = "-smp 1 -serial $TlBoardTty"
$tag = 'board-guard'
if($FakeNode){
  # FAKE=0 -> FAKE=1 in a copy of the script (as board-killtest.ps1 does for KILLS=)
  $ps = (Get-Content (Join-Path $root 'vm/post_start.boardguard') -Raw) -replace "`r",""
  $ps = $ps -replace '(?m)^FAKE=0$', 'FAKE=1'
  if($ForceAbort){ $ps = $ps -replace '(?m)^ABORT=0$', 'ABORT=1' }
  $post = Join-Path ([IO.Path]::GetTempPath()) 'qnx-tl-gateway-post_start.boardguard-fake'
  [IO.File]::WriteAllText($post, $ps)
  $qemu = '-smp 1'
  $tag = if($ForceAbort){ 'board-guard-abort' } else { 'board-guard-fake' }
} elseif($ForceAbort){
  "-ForceAbort needs -FakeNode (never on the board)"; exit 1
} else {
  & wsl @TlWsl -e test -c $TlBoardTty
  if($LASTEXITCODE -ne 0){ "BOARD MISSING: $TlBoardTty is not in WSL (attaching it is a maintainer action; nothing was started; another device name: TL_BOARD_TTY)"; exit 2 }
}

& "$PSScriptRoot\build-qnx.ps1"
if($LASTEXITCODE -ne 0){ "build-qnx FAILED"; exit $LASTEXITCODE }

& "$PSScriptRoot\qnx-vm.ps1" -Smoke -PostStart $post -Marker 'BOARDGUARD_RC=' -TimeoutSec $TimeoutSec -ExtraQemu $qemu
$rc = $LASTEXITCODE
if($rc -eq 3){ "VM in use by another run (lock held): nothing started"; exit 3 }
$out = Join-Path $TlVmDir 'output\qemu.out'
if(-not (Test-Path $out)){ "no console log ($out)"; exit 1 }
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$keep = Join-Path $TlVmDir "output\$tag-$stamp.out"
Copy-Item $out $keep
"== console saved: $(Protect-Path $keep)"
$lines = Get-Content $out | % { $_ -replace "`r","" } | ? { $_ -match '^(BG_|BOARDGUARD_)' }
$lines
if($ForceAbort){
  if(($lines -match '^BG_ABORTED ') -and ($lines -match '^BG_ABORTED_LEFT slm=0 tl_gw=0 tl_rx=0$') -and ($lines -match '^BOARDGUARD_RC=1$') -and -not ($lines -match '^BG_FORCE_ABORT_NOT_TAKEN')){
    "FORCED ABORT CHECK PASSED (BG_ABORTED, BOARDGUARD_RC=1)"; exit 0
  }
  "FORCED ABORT CHECK FAILED"; exit 1
}
if(-not ($lines -match '^BOARDGUARD_RC=0$')){ "BOARD GUARD FAILED"; exit 1 }
"BOARD GUARD PASSED (BOARDGUARD_RC=0)"
exit 0
