# Filmed demo (M7): ring mode on the live board, for viewers. NOT part of the gate. Builds the programs, boots the VM with
# vm/post_start.demo (same setup and checks as vm/post_start.killring: tl_rx owns /dev/ser2, tl_gw -r under slm) and shows
# the demo's own short lines live while the VM runs (the console is a file, <vmdir>\output\qemu.out; boot messages, slm
# and other console noise are filtered out). Phases: 25 s warm-up with one status line per second, 20 kills of tl_gw 7 s
# apart (one 'KILL <n>: ...' line each, then '<k> of 20 kills - frames <n> - lost <v>'), then a 40 s window for the board's
# RESET button ('DEMO_MONITOR alarms=<n> seq_lost_delta=<n> seq_unexpected_delta=<n> sender_restarts=<n>', not a failure).
# tl_watch runs for the whole demo: every alarm is printed when it happens, a board restart as
# 'TL_ALARM <n>: board restarted (cause: pin reset), lost 0' (a restart is not a loss). Passes on DEMO_RC=0.
# Needs the NUCLEO attached to WSL (usbipd attach --wsl --busid 3-2). Run only with the board; never from the gate.
# The board's device is TL_BOARD_TTY (default /dev/ttyACM0; scripts/tl-env.ps1).
# -Com2 '<qemu args>' replaces the board for a rehearsal without it, for example
#   -Com2 '-chardev pipe,id=c2,path=/tmp/c2 -serial chardev:c2' with scripts/com2-pipe-feed.py writing into /tmp/c2.in.
param([string]$Com2 = '', [ValidateRange(300,1800)][int]$TimeoutSec = 600)
$ErrorActionPreference = 'Continue'
$root = Split-Path $PSScriptRoot -Parent
Set-Location $root
. (Join-Path $PSScriptRoot 'tl-env.ps1'); $console = Join-Path $TlVmDir 'output\qemu.out'
if($TlSettingsError){ "settings: $TlSettingsError"; exit 1 }
if(-not $Com2){ $Com2 = "-serial $TlBoardTty" }

& "$PSScriptRoot\build-qnx.ps1" | Out-Null
if($LASTEXITCODE -ne 0){ "build-qnx FAILED"; exit $LASTEXITCODE }
# A console file left by an earlier run must not be shown as this run's output.
if(Test-Path $console){ Remove-Item -LiteralPath $console -Force }

"Building the image and booting QNX (the demo lines start after the boot) ..."
$job = Start-Job -ScriptBlock {
  param($script, $com2, $timeout)
  & $script -Smoke -PostStart 'vm\post_start.demo' -Marker 'DEMO_RC=' -TimeoutSec $timeout -ExtraQemu $com2
} -ArgumentList "$PSScriptRoot\qnx-vm.ps1", $Com2, $TimeoutSec -InitializationScript ([scriptblock]::Create("Set-Location '$root'"))

# Lines of the demo itself; everything else on the console (boot, slm, drivers) is not shown.
$show = '^(DEMO|warm-up|monitor|KILL \d|TL_ALARM|\d+ of \d+ kills)'
$pos = 0
$started = $false
$pending = ''
while($true){
  $done = $job.State -ne 'Running'
  if(Test-Path $console){
    try {
      $fs = [IO.File]::Open($console, 'Open', 'Read', 'ReadWrite')
      if($fs.Length -lt $pos){ $pos = 0 }
      $fs.Seek($pos, 'Begin') | Out-Null
      $buf = New-Object byte[] ($fs.Length - $pos)
      $n = $fs.Read($buf, 0, $buf.Length)
      $fs.Close()
      $pos += $n
      $text = $pending + [Text.Encoding]::ASCII.GetString($buf, 0, $n)
      $parts = $text -split "`n"
      $pending = $parts[-1]
      # Only complete lines. With no newline in this read, 0..-1 would print the partial line (it stays in $pending).
      if($parts.Count -lt 2){ $parts = @() } else { $parts = $parts[0..($parts.Count - 2)] }
      foreach($l in $parts){
        $l = $l.TrimEnd("`r")
        if($l -like 'DEMO:*'){ $started = $true }
        if($started -and $l -match $show){ $l }
      }
    } catch { }
  }
  if($done){ break }
  Start-Sleep -Milliseconds 500
}
$out = Receive-Job $job
Remove-Job $job
$out | Select-Object -Last 2
if(Select-String -Path $console -Pattern '^DEMO_RC=0' -Quiet){ "DEMO PASSED (DEMO_RC=0)"; exit 0 }
"DEMO FAILED (no DEMO_RC=0 on the console; full console: $console)"
exit 1
