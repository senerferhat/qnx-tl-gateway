# Quality gate (QNX 8.0 project). Exit 0 = pass.
#   1. required files
#   2. QNX cross build of src/ + lib/ with qcc (x86_64 and aarch64le, -Wall -Wextra -Werror)
#   3. host unit tests: lib/ (portable C, no QNX headers) + tests/ with WSL gcc, ASan + UBSan, then gcc -fanalyzer
#   4. VM smoke: build the QNX x86_64 QEMU image with build/x86_64 binaries, boot it headless, require the marker
#      line "SMOKE_RC=0" from vm/post_start.custom (skip with -SkipVm only while iterating; never for acceptance);
#      then, in this order: two boots with a synthetic board on COM2 (scripts/gate-com2-pipe.sh in WSL): the live serial
#      path (vm/post_start.pipe, "PIPE_RC=0") and the input stall alarm (vm/post_start.stall, "STALL_RC=0");
#      a boot with one vCPU that requires "SUPERVISOR_RC=0" from vm/post_start.supervisor; a boot, also one vCPU,
#      that requires "GUARD_ALL_RC=0" from vm/post_start.guard (guard against tl_fakenode, guard state across a
#      tl_gw kill, battery frames, the latched-alarm reboot rule (LATCH), the plms heartbeat restarting a hung tl_rx
#      next to slm); and a boot of an image that ENFORCES the security
#      policy (mkqnximage --secpol=secure) that requires "SECPOL_RC=0" from vm/post_start.secpol
#   5. secret / employer-separation scan (external, TL_SECRET_SCAN; when it is not set the gate prints
#      'SKIP secret scan (not set)' and the last line says the run is not valid for acceptance)
#   opt-in (-Soak): after the six boots, one more with the synthetic board on COM2 for the whole run: tl_gw is killed 200
#      times mid-stream under slm (vm/post_start.killring, KILLS=200) and must lose no frame (KILL_RC=0, KILL_SEQ_CHECK match=1).
#   opt-in (-Copilot): the tl_copilot VM case in its own image and VM dir (scripts/copilot-vm.ps1 -Smoke, marker
#      COPILOT_RC=0), after the VM boots; needs the model staged first (scripts/copilot-fetch.sh). It also runs with -SkipVm.
# Machine settings (docs/reproduce.md): a parameter overrides its environment variable, which overrides a machine-local
# value (scripts/tl-env.local.ps1, untracked), which overrides the default in scripts/tl-env.ps1 (example values).
# Child scripts read the same variables.
#   -Sdp QNX_SDP  -VmDir TL_VM_DIR  -WslDistro TL_WSL_DISTRO  -QemuDir TL_QEMU_DIR  -SecretScan TL_SECRET_SCAN  -Python TL_PYTHON
param([switch]$SkipVm, [switch]$Copilot, [switch]$Soak, [string]$Sdp, [string]$VmDir, [string]$WslDistro, [string]$QemuDir, [string]$SecretScan, [string]$Python)
$ErrorActionPreference = 'Continue'
Set-Location $PSScriptRoot
# Parameters reach the child scripts through process environment variables; the caller's values are put back at the end
# (finally), so a parameter never outlives this run in the caller's shell.
$saved = @{}
foreach($kv in @(@('QNX_SDP',$Sdp), @('TL_VM_DIR',$VmDir), @('TL_WSL_DISTRO',$WslDistro), @('TL_QEMU_DIR',$QemuDir),
                 @('TL_SECRET_SCAN',$SecretScan), @('TL_PYTHON',$Python))){
  $saved[$kv[0]] = [Environment]::GetEnvironmentVariable($kv[0])
  if($kv[1]){ [Environment]::SetEnvironmentVariable($kv[0], $kv[1]) }
}
$gateRc = 1
try {
. (Join-Path $PSScriptRoot 'scripts\tl-env.ps1')
if($TlSettingsError){ "GATE FAILED: settings: $TlSettingsError"; exit 1 }
Protect-Path "== settings: QNX_SDP=$TlSdp TL_VM_DIR=$TlVmDir TL_WSL_DISTRO=$(if($TlWslDistro){$TlWslDistro}else{'(wsl default)'}) TL_QEMU_DIR=$(if($TlQemuDir){$TlQemuDir}else{'~/qemu-x86'}) TL_GIT_BASH=$TlGitBash TL_SECRET_SCAN=$(if($TlSecretScan){$TlSecretScan}else{'(not set)'}) TL_PYTHON=$(if($TlPython){$TlPython}else{'(python on PATH)'})"
$fail = @()
$wslPath = (& wsl @TlWsl -e wslpath -a ($PSScriptRoot -replace '\\','/')).Trim()
function Invoke-Wsl($what, $cmd){ "== $what"; wsl @TlWsl -e bash -lc "$cmd"; if($LASTEXITCODE -ne 0){ $script:fail += $what } }

"== required files"
# Files required only in the development tree: one path per line in scripts/dev-tree-files.txt, which a published copy
# of the tree does not carry (then nothing extra is required).
$internal = @()
if(Test-Path 'scripts\dev-tree-files.txt'){ $internal = @(Get-Content 'scripts\dev-tree-files.txt' | ForEach-Object { $_.Trim() } | Where-Object { $_ -and -not $_.StartsWith('#') }) }
foreach($f in @('README.md','.gitignore') + $internal + @('vm\post_start.custom','vm\post_start.supervisor','vm\post_start.guard','vm\plms-tl.conf','vm\slm-hang.xml','vm\post_start.pipe','vm\post_start.stall','vm\post_start.secpol','vm\secpol\tl.pol','vm\secpol\system.pol','scripts\gate-com2-pipe.sh','scripts\com2-pipe-feed.py','scripts\copilot-vm.ps1','vm\copilot\gate.sh')){ if(-not (Test-Path $f)){ $fail += "missing $f" } }

"== qcc cross build"
& (Join-Path $PSScriptRoot 'scripts\build-qnx.ps1')
if($LASTEXITCODE -ne 0){ $fail += 'qcc build' }

$libs = (Get-ChildItem lib -Filter *.c -EA SilentlyContinue | % { "lib/$($_.Name)" }) -join ' '
$cflags = '-std=c11 -Wall -Wextra -Werror -Ilib -g'
foreach($t in Get-ChildItem tests -Filter 'test_*.c' -EA SilentlyContinue){
  $exe = "/tmp/qnx-tl-gateway-$($t.BaseName)"
  Invoke-Wsl "host test $($t.Name)" "cd '$wslPath' && gcc $cflags -fsanitize=address,undefined -fno-sanitize-recover=all -o $exe tests/$($t.Name) $libs && $exe"
}
# The VM's post-start scripts are ksh; a syntax error there would only show as a missing marker after a whole boot.
# bash -n parses them first (ksh and bash share the syntax these scripts use). Limit: bash is not ksh; a ksh-only construct
# (e.g. an extglob pattern without shopt) would be refused here although QNX's ksh runs it, so the scripts avoid them.
# No embedded double quotes: Windows PowerShell 5.1 splits them when it passes the command to wsl.exe ("-c: line 2:
# unexpected end of file", run 5 gates 1-2); pwsh 7 does not. The file names
# have no spaces, so $f needs no quoting.
Invoke-Wsl 'vm scripts syntax (bash -n)' "cd '$wslPath' && for f in vm/post_start.* vm/copilot/*.sh; do bash -n `$f || { echo syntax error: `$f; exit 1; }; done; echo vm scripts parse"
if($libs){ Invoke-Wsl 'gcc -fanalyzer (lib)' "mkdir -p /tmp/qnx-tl-gateway-fa && cd /tmp/qnx-tl-gateway-fa && gcc -std=c11 -Wall -Wextra -Werror -I'$wslPath/lib' -fanalyzer -c '$wslPath'/lib/*.c" }

if(-not $SkipVm){
  # Each boot's console evidence is read from qemu.out. scripts/qnx-vm.ps1 removes it only once it holds the VM lock (code
  # review of the merge: removing it here, before the lock, could delete the console of another run still booting), so a
  # boot that fails before QEMU starts cannot show the previous boot's lines as its own. If the VM was locked (exit 3) the
  # file belongs to the other run and is not printed (Test-Console).
  $con = Join-Path $TlVmDir 'output\qemu.out'
  function Test-Console([int]$rc){ ($rc -ne 3) -and (Test-Path $con) }
  "== QNX VM smoke"
  & (Join-Path $PSScriptRoot 'scripts\qnx-vm.ps1') -Smoke -TimeoutSec 400
  $rc = $LASTEXITCODE
  if($rc -ne 0){ $fail += 'vm smoke' }
  if(Test-Console $rc){
    Get-Content $con | ForEach-Object { $_ -replace "`r","" } |
      Select-String -Pattern '^(RING_SOAK|SOAK_RESTARTS) ' -CaseSensitive | ForEach-Object { "   console: $($_.Line)" }
  }
  # COM2 cases: a synthetic board on QEMU's second serial port, so tl_gw reads /dev/ser2 as from a
  # board. scripts/gate-com2-pipe.sh (WSL) makes a FIFO pair /tmp/tlgw-c2-<pid>.in/.out, prints PIPE_FIFO=<base> and feeds
  # tl-proto v1 sensor frames (scripts/com2-pipe-feed.py synth, the feeder's own fixed pace, continuous sequence); with PAUSE > 0 it stops
  # for PAUSE s when the guest writes 'P' to COM2. It runs as a background job and is always stopped after the boot: TERM
  # to its pid (in the FIFO name, checked against /proc/<pid>/cmdline), so its trap removes the FIFOs.
  function Invoke-PipeCase([string]$title, [int]$pause, [string]$post, [string]$marker, [string]$failName, [string]$pattern,
                           [int]$rate = 1770, [int]$secs = 420, [int]$timeout = 300, [string]$tag = ''){
    "== $title"
      # exit code of this case's VM boot for a caller that reads the console afterwards (Test-Console); 3 = no console
      # of this boot to read (the helper did not start, or the VM was locked)
      $script:pipeRc = 3
      if(-not $tag){ $tag = "p$pause" }
      $log = "/tmp/tlgw-gate-$PID-$tag.log"
    # a log of an earlier, killed gate with the same Windows pid must not be read as this run's (code review)
    wsl @TlWsl -e rm -f $log
    $job = Start-Job -ScriptBlock {
      param([string]$distro, [string]$dir, [int]$p, [string]$l, [int]$r, [int]$s)
      $w = @(); if($distro){ $w = @('-d', $distro) }
      wsl @w -e bash -c "cd '$dir' && exec bash scripts/gate-com2-pipe.sh $r $s $p > '$l' 2>&1"
    } -ArgumentList $TlWslDistro, $wslPath, $pause, $log, $rate, $secs
    $base = ''; $hp = ''
    for($i = 0; $i -lt 60 -and -not $base; $i++){
      Start-Sleep -Seconds 1
      $m = (wsl @TlWsl -e bash -c "grep -m1 -o 'PIPE_FIFO=/tmp/tlgw-c2-[0-9]*' '$log' 2>/dev/null") -join ''
      if($m -match '^PIPE_FIFO=(/tmp/tlgw-c2-(\d+))$'){ $base = $Matches[1]; $hp = $Matches[2] }
    }
    try {
      if(-not $base){ "COM2 helper did not start (no PIPE_FIFO in $log)"; $script:fail += $failName; return }
      "COM2 pipe: $base"
      & (Join-Path $PSScriptRoot 'scripts\qnx-vm.ps1') -Smoke -PostStart $post -Marker $marker -TimeoutSec $timeout -ExtraQemu "-chardev pipe,id=c2,path=$base -serial chardev:c2"
      $rc = $LASTEXITCODE
      $script:pipeRc = $rc
      if($rc -ne 0){ $script:fail += $failName }
      if(Test-Console $rc){
        Get-Content $con | ForEach-Object { $_ -replace "`r","" } |
          Select-String -Pattern $pattern -CaseSensitive | ForEach-Object { "   console: $($_.Line)" }
      }
    } finally {
      if($base){
        wsl @TlWsl -e bash -c "if tr '\0' ' ' < /proc/$hp/cmdline 2>/dev/null | grep -q gate-com2-pipe; then kill -TERM $hp; fi"
      } else {
        # no PIPE_FIFO seen in 60 s (slow WSL start, code review): the helper may still come up; wait up to 30 s more for
        # its pid line and stop it by that pid (never by name), so its trap removes the FIFOs and the feeder does not
        # outlive the case
        for($i = 0; $i -lt 30 -and -not $hp; $i++){
          Start-Sleep -Seconds 1
          $m = (wsl @TlWsl -e bash -c "grep -m1 -o 'PIPE_FIFO=/tmp/tlgw-c2-[0-9]*' '$log' 2>/dev/null") -join ''
          if($m -match '^PIPE_FIFO=/tmp/tlgw-c2-(\d+)$'){ $hp = $Matches[1] }
        }
        if($hp){ wsl @TlWsl -e bash -c "if tr '\0' ' ' < /proc/$hp/cmdline 2>/dev/null | grep -q gate-com2-pipe; then kill -TERM $hp; fi" }
        else { "COM2 helper never printed its pid: check WSL for a leftover scripts/gate-com2-pipe.sh" }
      }
      if(-not (Wait-Job $job -Timeout 30)){ Stop-Job $job }
      Remove-Job $job -Force -ErrorAction SilentlyContinue
      wsl @TlWsl -e bash -c "grep -E '^PIPE_(ECHO|FEED_RC)' '$log' 2>/dev/null | sed 's/^/   helper: /'; rm -f '$log'"
    }
  }
  Invoke-PipeCase 'QNX VM COM2 pipe (synthetic board on /dev/ser2)' 0 'vm\post_start.pipe' 'PIPE_RC=0' 'vm pipe' '^(PIPE_STATS|PIPE_RC)[ =]'
  Invoke-PipeCase 'QNX VM input stall (COM2 feed paused on request)' 6 'vm\post_start.stall' 'STALL_RC=0' 'vm stall' '^(STALL_DURING|STALL_AFTER|STALL_WATCH|STALL_ALARMS|STALL_RC)[ =]'
  # Fourth boot, with ONE virtual CPU (vm/post_start.supervisor, marker SUPERVISOR_RC=0): isolation of the policy process
  # (burn + kill) and the health score. One CPU, so a spinning process really competes with the critical path.
  "== QNX VM supervisor (1 vCPU)"
  & (Join-Path $PSScriptRoot 'scripts\qnx-vm.ps1') -Smoke -PostStart 'vm\post_start.supervisor' -Marker 'SUPERVISOR_RC=0' -TimeoutSec 900 -ExtraQemu '-smp 1'
  $rc = $LASTEXITCODE
  if($rc -ne 0){ $fail += 'vm supervisor' }
  # Raw evidence line of the memory cap (tl_policy -M): over-cap allocations fail with ENOMEM, the hard limit cannot be raised.
  if(Test-Console $rc){
    Get-Content $con | ForEach-Object { $_ -replace "`r","" } | Select-String -Pattern '^ISO_MEMCAP ' -CaseSensitive |
      ForEach-Object { "   console: $($_.Line)" }
  }
  # Fifth boot (vm/post_start.guard, marker GUARD_ALL_RC=0), ONE vCPU so the flood competes with the critical path: the
  # guard in tl_gw against tl_fakenode in live mode (commands, acks, remote reboot of a silent node), a proposal flood plus
  # envelope violations, an unresponsive node, the reboot rule with a path alarm latched and with only a stale battery bit
  # (LATCH); and the heartbeat case (plms restarts a hung tl_rx; slm keeps tl_gw).
  "== QNX VM guard"
  & (Join-Path $PSScriptRoot 'scripts\qnx-vm.ps1') -Smoke -PostStart 'vm\post_start.guard' -Marker 'GUARD_ALL_RC=0' -TimeoutSec 900 -ExtraQemu '-smp 1'
  $rc = $LASTEXITCODE
  if($rc -ne 0){ $fail += 'vm guard' }
  # Raw evidence lines from the guard boot's console: the decoded battery frame and the policy's denied opens.
  if(Test-Console $rc){
    Get-Content $con | ForEach-Object { $_ -replace "`r","" } |
      Select-String -Pattern '^(BATTERY_DECODED|BATTERY_DEVCTL|BATTERY_RC|GUARD_NAMES|GUARD_SER2_AFTER|GUARDKILL_BEFORE|GUARDKILL_AFTER|GUARDKILL_BAD|GUARDKILL_RC|LATCH_L1_BEFORE|LATCH_L1_AFTER|LATCH_L1_FAKENODE|LATCH_L2_BEFORE|LATCH_L2_AFTER|LATCH_L2_FAKENODE|LATCH_BAD|LATCH_RC|BLIND_BEFORE|BLIND_PROPOSE|BLIND_HUNG|BLIND_RESTART|BLIND_RESUMED|BLIND_BAD|BLIND_RC|DASH|DASH_FRAMES_LINE|GUARD_WATCH|GUARD_RC|GUARD_ALL_RC)[ =]' -CaseSensitive |
      ForEach-Object { "   console: $($_.Line)" }
    Get-Content $con | Select-String -Pattern 'open_tl_wr=\S+ open_serial=\S+' -CaseSensitive | Select-Object -First 1 |
      ForEach-Object { "   console: tl_policy $($_.Matches[0].Value)" }
  }
  # Sixth boot (vm/post_start.secpol, marker SECPOL_RC=0): the image built with --secpol=secure and the policy
  # vm/secpol/system.pol + vm/secpol/tl.pol, so the compiled policy is ENFORCED for every type (no secpolgenerate in the
  # image). tl_gw runs as tl_gw_t and decodes the whole capture; tl_policy runs as tl_policy_t and is refused the serial
  # port and a write open of the status name by the policy (EPERM while both file modes are crw-rw-rw-), while its
  # write open of the command name is allowed by the policy. The next gate's first boot builds with --secpol=no again
  # (scripts/qnx-vm.ps1 passes both options on every build).
  "== QNX VM secpol (enforcing image: --secpol=secure)"
  & (Join-Path $PSScriptRoot 'scripts\qnx-vm.ps1') -Smoke -PostStart 'vm\post_start.secpol' -Marker 'SECPOL_RC=0' -TimeoutSec 900 -Secpol secure -Policy (Join-Path $PSScriptRoot 'vm\secpol\system.pol'), (Join-Path $PSScriptRoot 'vm\secpol\tl.pol')
  $rc = $LASTEXITCODE
  if($rc -ne 0){ $fail += 'vm secpol' }
  if(Test-Console $rc){
    Get-Content $con | ForEach-Object { $_ -replace "`r","" } |
      Select-String -Pattern '^(SECPOL_MODE|SECPOL_UNTYPED|SECPOL_SER2|SECPOL_NAMES|SECPOL_GW_LOG|SECPOL_NONE|SECPOL_ALLOWED|SECPOL_PROPOSE|SECPOL_GW|SECPOL_BAD|SECPOL_RC)[ =]' -CaseSensitive |
      ForEach-Object { "   console: $($_.Line)" }
    Get-Content $con | Select-String -Pattern 'propose=\S+ propose_ro=\S+ open_tl_wr=\S+ open_serial=\S+ openfd_wr=\S+' -CaseSensitive | Select-Object -First 1 |
      ForEach-Object { "   console: tl_policy (type tl_policy_t) $($_.Matches[0].Value)" }
  }
  # Opt-in stage (-Soak): an unattended soak of the path the gate owns. The synthetic board feeds COM2 for the whole run
  # (scripts/gate-com2-pipe.sh, continuous sequence, pace option 1190: a lower frame rate than the other COM2 cases, so
  # the 16-bit sequence wraps at most once in the run; every check that uses it is mod 65536);
  # tl_rx fills the ring and tl_gw -r decodes it under slm (vm/slm-ring-board.xml); the decoder is killed 200 times
  # mid-stream (vm/post_start.killring with KILLS=200 INTERVAL=2, the script of the live board kill test). Pass: KILL_RC=0
  # (every kill restarted and resumed, KILL_LOST=0, no new decode error, overruns=0, frames arriving at every kill) and
  # KILL_SEQ_CHECK match=1 (last_seq - first_seq + 1 = frames_ok mod 65536: every frame the feeder sent was counted once).
  if($Soak){
    $soakPost = Join-Path ([IO.Path]::GetTempPath()) "qnx-tl-gateway-post_start.soak-$PID"
    $ps = (Get-Content (Join-Path $PSScriptRoot 'vm\post_start.killring') -Raw) -replace "`r",""
    $ps = $ps -replace '(?m)^KILLS=\d+$', 'KILLS=200' -replace '(?m)^INTERVAL=\d+$', 'INTERVAL=2'
    [IO.File]::WriteAllText($soakPost, $ps)
    try {
      Invoke-PipeCase 'QNX VM soak (opt-in: 200 decoder kills, synthetic board on /dev/ser2)' 0 $soakPost 'KILL_RC=0' 'vm soak' '^(KILL_WARMUP_ERRS|KILL_LOST|KILL_COUNT_CHECK|KILL_SEQ_CHECK|KILL_SILENT|KILL_RING|KILL_BAD|KILL_RC)[ =]' 1190 1500 1700 'soak'
      # only the console of THIS boot is judged (a boot that never started leaves 'vm soak' in the list above)
      if(Test-Console $script:pipeRc){
        $c = @(Get-Content $con | ForEach-Object { $_ -replace "`r","" })
        if(-not ($c | Select-String -Pattern '^KILL_SEQ_CHECK .* match=1$' -CaseSensitive)){ $fail += 'vm soak (sequence cross-check)' }
        if(-not ($c | Select-String -Pattern '^KILL_RING kills=200 of=200 .* seq_lost=0 ' -CaseSensitive)){ $fail += 'vm soak (200 kills, seq_lost=0)' }
      }
    } finally { Remove-Item -LiteralPath $soakPost -Force -ErrorAction SilentlyContinue }
  } else { "== QNX VM soak not run (opt-in: ./gate.ps1 -Soak)" }
} else { "== QNX VM smoke SKIPPED (-SkipVm): not valid for acceptance" }

# Opt-in stage (-Copilot, an earlier development branch): the tl_copilot VM case (vm/post_start.copilot, marker COPILOT_RC=0) in its
# own image and VM dir (scripts/copilot-vm.ps1). It needs the llama.cpp runtime and the model staged first, outside the repo:
# `wsl -e bash scripts/copilot-fetch.sh` (about 520 MB download, SHA-256 pinned; docs/copilot.md). Without -Copilot the gate
# needs no model; the copilot's host tests (tests/test_tl_copilot.c) and its qcc build run in every gate.
if($Copilot){
  "== QNX VM copilot (opt-in)"
  $cpScript = Join-Path $PSScriptRoot 'scripts\copilot-vm.ps1'
  if(Test-Path $cpScript){
    $global:LASTEXITCODE = 1   # a script that ends without setting it must not pass on an earlier stage's 0
    & $cpScript -Smoke
    if($LASTEXITCODE -eq 3){ $fail += 'vm copilot (VM locked by another run)' }
    elseif($LASTEXITCODE -ne 0){ $fail += 'vm copilot' }
  } else { $fail += 'vm copilot (scripts\copilot-vm.ps1 missing)' }
} else { "== QNX VM copilot not run (opt-in: ./gate.ps1 -Copilot)" }

"== secrets + employer-separation scan"
# External scanner (TL_SECRET_SCAN: parameter, environment variable or scripts/tl-env.local.ps1). Not set: SKIP (not a
# failure; a failure in the development tree), and the last line then says the run is not valid for acceptance. Set but missing, or with no Python to run
# it: FAILS. TL_PYTHON set: that Python or a failure; not set: python on PATH.
$scanSkipped = $false
if(-not $TlSecretScan){
  # In the development tree (it carries scripts/dev-tree-files.txt) the scan is part of "done": not set is a failure
  # there, so a checkout without scripts/tl-env.local.ps1 cannot pass on a skipped scan.
  if(Test-Path 'scripts\dev-tree-files.txt'){ "secret scan not set in the development tree: set TL_SECRET_SCAN or scripts/tl-env.local.ps1"; $fail += 'scan (not set)' }
  else { "SKIP secret scan (not set)"; $scanSkipped = $true }
}
elseif(-not (Test-Path -LiteralPath $TlSecretScan -PathType Leaf)){ Protect-Path "secret scanner not found: $TlSecretScan"; $fail += 'scan (scanner missing)' }
else {
  $py = ''
  $c = Get-Command $(if($TlPython){ $TlPython } else { 'python' }) -CommandType Application -EA SilentlyContinue | Select-Object -First 1
  if($c){ $py = $c.Source }
  # A Python that does not run (e.g. the Windows Store alias stub on a clean machine) counts as no Python (code review).
  if($py){ & $py -c "pass" *> $null; if($LASTEXITCODE -ne 0){ $py = '' } }
  if(-not $py){ Protect-Path "secret scanner $TlSecretScan set but no Python ($(if($TlPython){ $TlPython } else { 'python on PATH' }))"; $fail += 'scan (python missing)' }
  else {
    # the resolved path is machine-specific either way: print the placeholder, not the path
    "python: $(if($TlPython){ '<python>' } else { '<python> (python on PATH)' })"
    & $py $TlSecretScan --path . --exclude '\build\'
    if($LASTEXITCODE -ne 0){ $fail += 'scan' }
  }
}

if($fail.Count){ "GATE FAILED: " + ($fail -join ', ') }
elseif($scanSkipped){ "GATE PASSED (secret scan SKIPPED: not valid for acceptance)"; $gateRc = 0 }
else { "GATE PASSED"; $gateRc = 0 }
} finally {
  foreach($k in $saved.Keys){ [Environment]::SetEnvironmentVariable($k, $saved[$k]) }
}
exit $gateRc
