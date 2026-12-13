# Opt-in live-board kill test (M4). NOT run by gate.ps1.
# Needs the NUCLEO attached to WSL (usbipd attach --wsl --busid 3-2) so the board's serial device exists (TL_BOARD_TTY, default /dev/ttyACM0; scripts/tl-env.ps1), and the WSL user in the dialout group.
# Builds the QNX programs, boots the VM with the board as the second serial port (/dev/ser2) and runs vm/post_start.killtest:
# tl_gw on /dev/ser2 under SLM for 30 s, KILL_BEFORE line, 'slay -s KILL tl_gw', SLM restarts it, 30 s more, KILL_AFTER line.
# The frames lost across the restart are KILL_LOST (first_seq after - last_seq before - 1, mod 2^16). Passes on KILL_RC=0.
# slm: com.qnx.doc.neutrino.utilities/topic/s/slm.md   slmctl: com.qnx.doc.neutrino.utilities/topic/s/slmctl.md
# slay: com.qnx.doc.neutrino.utilities/topic/s/slay.md
#
# -Ring (M4b): instead, vm/post_start.killring runs tl_rx (owns /dev/ser2, fills the shared-memory ring) and tl_gw -r under SLM
# (vm/slm-ring-board.xml) and kills the decoder -Kills times (default 20), -IntervalSec apart (default 14;
# 20 kills). Passes on KILL_RC=0: a clean warm-up (KILL_WARMUP_ERRS=0 seq_lost=0 before the first kill), every kill restarted, KILL_LOST=0 (growth of seq_lost over the kills), no new err_*, overruns=0,
# restarts_resumed=Kills, frames arriving at every kill and no input stall at the end (a kill of a decoder whose input is
# silent proves nothing: KILL_BAD stream silent). Per-kill lines: RING_KILL n= old= new= polls= (1 s polls until /dev/tl_live answered again).
# Run only with the board attached; the gate never runs this script.
param([switch]$Ring, [ValidateRange(1,100)][int]$Kills = 20, [ValidateRange(2,120)][int]$IntervalSec = 14)
$ErrorActionPreference = 'Continue'
$root = Split-Path $PSScriptRoot -Parent
Set-Location $root
. (Join-Path $PSScriptRoot 'tl-env.ps1')
if($TlSettingsError){ "settings: $TlSettingsError"; exit 1 }
& wsl @TlWsl -e test -c $TlBoardTty
if($LASTEXITCODE -ne 0){ "BOARD MISSING: $TlBoardTty is not in WSL (attaching it is a maintainer action; nothing was started; another device name: TL_BOARD_TTY)"; exit 2 }

& "$PSScriptRoot\build-qnx.ps1"
if($LASTEXITCODE -ne 0){ "build-qnx FAILED"; exit $LASTEXITCODE }

if($Ring){
  # Put -Kills and -IntervalSec into a copy of vm/post_start.killring (its KILLS= and INTERVAL= lines).
  $ps = (Get-Content "$root\vm\post_start.killring" -Raw) -replace "`r",""
  $ps = $ps -replace '(?m)^KILLS=\d+$', "KILLS=$Kills" -replace '(?m)^INTERVAL=\d+$', "INTERVAL=$IntervalSec"
  $tmp = Join-Path ([IO.Path]::GetTempPath()) 'qnx-tl-gateway-post_start.killring'
  [IO.File]::WriteAllText($tmp, $ps)
  $timeout = 180 + $Kills * ($IntervalSec + 3)
  & "$PSScriptRoot\qnx-vm.ps1" -Smoke -PostStart $tmp -Marker 'KILL_RC=0' -TimeoutSec $timeout -ExtraQemu "-serial $TlBoardTty"
  exit $LASTEXITCODE
}
& "$PSScriptRoot\qnx-vm.ps1" -Smoke -PostStart vm\post_start.killtest -Marker 'KILL_RC=0' -TimeoutSec 400 -ExtraQemu "-serial $TlBoardTty"
exit $LASTEXITCODE
