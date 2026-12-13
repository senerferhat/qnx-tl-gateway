# Recording helper for the demo video (shot list: docs/demo.md). NOT part of the gate. Boots the QNX VM with one of the gate's
# own boot scripts (same cases, same checks, same marker) and shows, live, only the console lines of one video shot, so a
# screen capture of this terminal is the shot. The console is a file (<vmdir>\output\qemu.out, see scripts/qnx-vm.ps1);
# boot messages and the lines of the other cases in the same boot are filtered out. Exit 0 only if the case's marker
# (for example ISOLATION_RC=0) is on the console.
#   ./scripts/vm-shot.ps1 -Shot isolation   # video shot 6: tl_policy burns, is refused, is killed (vm/post_start.supervisor, 1 vCPU)
#   ./scripts/vm-shot.ps1 -Shot guard       # video shot 7: proposals, guard verdicts, node acks, remote reboot (vm/post_start.guard)
#   ./scripts/vm-shot.ps1 -Shot flood       # video shot 8: proposal flood, lost 0 (vm/post_start.guard, FLOOD case)
#   ./scripts/vm-shot.ps1 -Shot hang        # extra: hung tl_rx restarted by plms (vm/post_start.guard, HANG case)
#   ./scripts/vm-shot.ps1 -Shot copilot     # video shots 9-10: the copilot's verified answers, starved, killed
#                                           # (scripts/copilot-vm.ps1 -Smoke: its own image and VM dir; the model must be staged)
#   ./scripts/vm-shot.ps1 -Shot boardguard  # the guard on the LIVE board: battery edge, safe mode acked, reboot refused, safe
#                                           # mode left, tl_gw killed with a command in flight (scripts/board-guard.ps1;
#                                           # needs the board in WSL). -FakeNode: the same against the fake node (rehearsal)
# The guard boot runs GUARD, FLOOD, UNRESP and HANG in that order; -Shot picks which lines are shown, the boot runs them all.
# One VM run at a time (the lock in scripts/qnx-vm.ps1): never while a gate runs.
param([ValidateSet('isolation','guard','flood','hang','copilot','boardguard')][string]$Shot = 'isolation',
      [ValidateRange(300,1800)][int]$TimeoutSec = 900, [switch]$FakeNode)
$ErrorActionPreference = 'Continue'
$root = Split-Path $PSScriptRoot -Parent
Set-Location $root
. (Join-Path $PSScriptRoot 'tl-env.ps1'); $console = Join-Path $TlVmDir 'output\qemu.out'
if($TlSettingsError){ "settings: $TlSettingsError"; exit 1 }

switch($Shot){
  'isolation' { $post = 'vm\post_start.supervisor'; $marker = 'SUPERVISOR_RC='; $pass = '^ISOLATION_RC=0'
                $show = '^(ISO_PRIO|ISO_TICK|ISO_KILL|ISO_SELFTEST|ISO_STATS|ISOLATION_RC)' }
  'guard'     { $post = 'vm\post_start.guard'; $marker = 'GUARD_ALL_RC='; $pass = '^GUARD_RC=0'
                $show = '^(GUARD_POLICY|GUARD_GW|GUARD_FAKENODE TL_FAKENODE (cmd|hung|ack_lost|live done)|GUARD_STATS|GUARD_RC|DASH)' }
  'flood'     { $post = 'vm\post_start.guard'; $marker = 'GUARD_ALL_RC='; $pass = '^FLOOD_RC=0'
                $show = '^(FLOOD_POLICY|FLOOD_BAD_POLICY|FLOOD_FAKENODE|FLOOD_STATS|FLOOD_RC)' }
  'hang'      { $post = 'vm\post_start.guard'; $marker = 'GUARD_ALL_RC='; $pass = '^HANG_RC=0'
                $show = '^(HANG_BEFORE|HANG_RESTART|HANG_RX|HANG_STATS|HANG_RC)' }
  'copilot'   { $pass = '^COPILOT_RC=0'
                # the answer blocks (COPILOT_ANSWER_BEGIN .. _END) are shown whole: they are the verified report
                $show = '^(COPILOT_ANSWER_BEGIN|COPILOT_ANSWER_END|COPILOT_VERIFY|COPILOT_LIE|COPILOT_STARVE|COPILOT_KILL|COPILOT_GUARD_CMD|COPILOT_FAILCLOSED|COPILOT_RC)'
                $console = Join-Path $TlCopilotVmDir 'output\qemu.out' }
  'boardguard'{ $pass = '^BOARDGUARD_RC=0'
                $show = '^(BG_A_START|BG_A_EDGE|BG_A_COUNTS|BG_B_POLICY TL_POLICY propose|BG_B_ACK|BG_B_COUNTS|BG_C_POLICY|BG_C_END|BG_D_POLICY|BG_D_ACK|BG_D_COUNTS|BG_E_PROPOSE|BG_E_KILL|BG_E_AFTER|BG_E_SEQ|BG_.*_BAD|BOARDGUARD_SUMMARY|BOARDGUARD_RC)' }
}
$block = '^COPILOT_ANSWER_BEGIN'; $blockEnd = '^COPILOT_ANSWER_END'; $inBlock = $false

# A console file left by an earlier run must not be shown as this run's output.
if(Test-Path $console){ Remove-Item -LiteralPath $console -Force }
"Building the image and booting QNX for shot '$Shot'; the shot's lines appear when its case runs ..."
# copilot: scripts/copilot-vm.ps1 (own image, own VM dir and lock, two vCPUs); boardguard: scripts/board-guard.ps1 (one vCPU,
# the board on COM2, or -FakeNode); the rest: scripts/qnx-vm.ps1 with one of the gate's boot scripts on one vCPU.
switch($Shot){
  'copilot'    { $run = "$PSScriptRoot\copilot-vm.ps1"; $runArgs = @{ Smoke = $true; TimeoutSec = $TimeoutSec } }
  'boardguard' { $run = "$PSScriptRoot\board-guard.ps1"; $runArgs = @{ TimeoutSec = $TimeoutSec; FakeNode = [bool]$FakeNode } }
  default      { $run = "$PSScriptRoot\qnx-vm.ps1"; $runArgs = @{ Smoke = $true; PostStart = $post; Marker = $marker; TimeoutSec = $TimeoutSec; ExtraQemu = '-smp 1' } }
}
$job = Start-Job -ScriptBlock {
  param($script, $a)
  & $script @a
} -ArgumentList $run, $runArgs -InitializationScript ([scriptblock]::Create("Set-Location '$root'"))

$pos = 0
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
      if($parts.Count -lt 2){ $parts = @() } else { $parts = $parts[0..($parts.Count - 2)] }
      foreach($l in $parts){
        $l = $l.TrimEnd("`r")
        if($l -match $block){ $inBlock = $true }
        if($inBlock -or $l -match $show){ $l }
        if($l -match $blockEnd){ $inBlock = $false }
      }
    } catch { }
  }
  if($done){ break }
  Start-Sleep -Milliseconds 500
}
$out = Receive-Job $job
Remove-Job $job
$out | Select-Object -Last 2
if(Select-String -Path $console -Pattern $pass -Quiet){ "SHOT $Shot PASSED ($($pass.TrimStart('^')))"; exit 0 }
"SHOT $Shot FAILED (no $($pass.TrimStart('^')) on the console; full console: $console)"
exit 1
