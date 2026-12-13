# Opt-in live-board smoke. NOT run by gate.ps1.
# Needs the NUCLEO attached to WSL (usbipd attach --wsl --busid 3-2) so the board's serial device exists (TL_BOARD_TTY, default /dev/ttyACM0; scripts/tl-env.ps1), and the WSL user in the dialout group.
# Builds the QNX programs, boots the VM with the board as the second serial port (/dev/ser2), runs tl_gw on it for 100 s and
# passes only if vm/post_start.board prints BOARD_RC=0 (frames_ok >= 9000, all err_* and seq_* counters 0).
$ErrorActionPreference = 'Continue'
$root = Split-Path $PSScriptRoot -Parent
Set-Location $root
. (Join-Path $PSScriptRoot 'tl-env.ps1')
if($TlSettingsError){ "settings: $TlSettingsError"; exit 1 }

& "$PSScriptRoot\build-qnx.ps1"
if($LASTEXITCODE -ne 0){ "build-qnx FAILED"; exit $LASTEXITCODE }

& "$PSScriptRoot\qnx-vm.ps1" -Smoke -PostStart vm\post_start.board -Marker 'BOARD_RC=0' -TimeoutSec 400 -ExtraQemu "-serial $TlBoardTty"
exit $LASTEXITCODE
