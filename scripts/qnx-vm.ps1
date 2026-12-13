# Build the QNX 8.0 x86_64 QEMU image with this project's build/x86_64 programs, then (with -Smoke) boot it headless.
# Programs land in /data/var/app/ inside the guest; vm/post_start.custom runs at the end of boot.
# -Smoke passes when the console shows the marker line (default "SMOKE_RC=0") before the timeout.
# The image lives outside the repo and outside backups: TL_VM_DIR (default in scripts/tl-env.ps1).
# Console log: <vmdir>\output\qemu.out. SDP: QNX_SDP; WSL distro: TL_WSL_DISTRO; QEMU in WSL: TL_QEMU_DIR; Git Bash: TL_GIT_BASH.
# Windows-host notes (proven 2026-12-05): mkqnximage must run under Git Bash with the SDP's usr/bin LAST on PATH (it ships
# its own bash/cp/sed that do not see /d/ paths) and QNX_TARGET in D:/ form (the native tools read it).
# QEMU is not supported on Windows hosts, so the image boots in WSL with QEMU from TL_QEMU_DIR, default ~/qemu-x86 (TCG; KVM if /dev/kvm is writable).
# -PostStart <path> picks the script that runs at the end of guest boot (default vm\post_start.custom; vm\post_start.board is the opt-in board smoke).
# -Secpol no|open|secure with -Policy <file>[,<file>...]: mkqnximage --secpol / --policy
# (com.qnx.doc.security.system/topic/manual/mkqnximage_secpol.md). secure = the compiled policy is enforced for every type
# (the gate's secpol boot); open = secpolgenerate's development mode (used only to generate rules). Several policy files
# are joined in the order given into <vmdir>\local\policy.pol, so the stock services' rules (vm/secpol/system.pol) and
# this project's (vm/secpol/tl.pol) stay separate files.
# mkqnximage keeps options in <vmdir>\local\options, so both are passed on EVERY build (default no / none): a secpol run
# cannot leak into the next gate boot.
param([switch]$Smoke, [int]$TimeoutSec = 240, [string]$Marker = 'SMOKE_RC=0', [string]$ExtraQemu = '', [string]$PostStart = '',
      [ValidateSet('no','open','secure')][string]$Secpol = 'no', [string[]]$Policy = @())
$ErrorActionPreference = 'Continue'
$root = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'tl-env.ps1')
if($TlSettingsError){ "settings: $TlSettingsError"; exit 1 }
$vm = $TlVmDir
$gb = $TlGitBash
if(-not (Test-Path $gb)){ "Git Bash not found at $gb"; exit 1 }

# One run at a time: two runs on the shared VM dir rebuild the image under each other (2026-12-06: a reviewer gate rebuilt it
# under a running gate, 'qemu.out: No such file', GATE FAILED: vm smoke). The lock is an exclusively opened file next to the
# VM dir; Windows closes the handle when the holder ends, even if it is killed, so a stale lock cannot stay behind.
$lockPath = "$vm.lock"
New-Item -ItemType Directory -Force (Split-Path $vm -Parent) | Out-Null
try {
  $lock = [IO.File]::Open($lockPath, [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite, [IO.FileShare]::Read)
} catch {
  $holder = '(unknown)'
  try {
    $r = New-Object IO.StreamReader([IO.File]::Open($lockPath, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite))
    $holder = $r.ReadToEnd().Trim(); $r.Dispose()
  } catch {}
  "VM LOCKED: another run is using $vm (holder: $holder)."
  "Only one gate, smoke, board or demo run may use the VM dir at a time. Wait for it to finish, then run again."
  exit 3   # 3 = locked: gate.ps1 then does not read the console, which is the other run's
}
$lock.SetLength(0)
$w = New-Object IO.StreamWriter($lock); $w.AutoFlush = $true
$w.Write("pid=$PID started=$(Get-Date -Format s) post_start=$(if($PostStart){$PostStart}else{'vm\post_start.custom'})")
try { # released in the finally block at the end of the file (also on 'exit')
# The console of the previous boot goes only now, under the lock (gate.ps1 used to remove it before the lock).
Remove-Item -LiteralPath "$vm\output\qemu.out" -Force -ErrorAction SilentlyContinue
$fresh = -not (Test-Path "$vm\output")
New-Item -ItemType Directory -Force "$vm\local\snippets" | Out-Null
if($fresh -and (Get-ChildItem $vm -Exclude local).Count){ "VM dir $vm is not empty and not an image dir"; exit 1 }

$lines = @(foreach($f in Get-ChildItem "$root\build\x86_64" -File -EA SilentlyContinue){ "[uid=0 gid=0 perms=755] var/app/$($f.Name)=$($f.FullName -replace '\\','/')" })
# Recorded streams for the resource manager (tests/data/*.bin) go next to the programs.
$lines += @(foreach($f in Get-ChildItem "$root\tests\data" -Filter *.bin -File -EA SilentlyContinue){ "[uid=0 gid=0 perms=644] var/app/$($f.Name)=$($f.FullName -replace '\\','/')" })
# SLM configurations (vm/slm-*.xml) go next to the programs too: /data/var/app/slm-tl.xml (gate), slm-tl-board.xml (kill test).
# slm: com.qnx.doc.neutrino.utilities/topic/s/slm.md
$lines += @(foreach($f in Get-ChildItem "$root\vm" -Filter 'slm-*.xml' -File -EA SilentlyContinue){ "[uid=0 gid=0 perms=644] var/app/$($f.Name)=$($f.FullName -replace '\\','/')" })
# plms configurations (vm/plms-*.conf, heartbeat case): /data/var/app/plms-tl.conf.
# plms: com.qnx.doc.plms/topic/plms_binary.md (config file argument)
$lines += @(foreach($f in Get-ChildItem "$root\vm" -Filter 'plms-*.conf' -File -EA SilentlyContinue){ "[uid=0 gid=0 perms=644] var/app/$($f.Name)=$($f.FullName -replace '\\','/')" })
[IO.File]::WriteAllText("$vm\local\snippets\data_files.custom", (($lines -join "`n") + "`n"))
# System files the stock image lacks: slm and slmctl (their libraries libexpat.so.2, libsecpol.so.1, libqh.so.1 are already in
# the image). Line format 'target=path under the SDP target', like the image's own build file. CRs stripped, rewritten every build.
# slm: com.qnx.doc.neutrino.utilities/topic/s/slm.md   slmctl: com.qnx.doc.neutrino.utilities/topic/s/slmctl.md
# COM2 at 115200, raw, no flow control (M4b): the stock x86_64 qemu definitions leave __DEVC_OPTS__ empty, so startup.sh runs
# 'devc-ser8250 -e' (edited mode, software flow control on) with the default COM1 and COM2 at 57600. vm/definitions.tl
# redefines it as '3f8,4 -b 115200 -E -F -I 16384 2f8,3': COM1 (the console, /dev/ser1) unchanged, then for the ports after
# it, i.e. COM2 (/dev/ser2): 115200 baud, raw mode with software flow control off (-E), hardware flow control off (-F) and a
# 16 KiB raw input buffer (-I, default 2048 = ~1.2 s of the board stream) for the time before tl_rx opens it. Without -E the
# board's bytes arrived in edited mode (echo, line editing, XON/XOFF sent back to the board) until tl_rx set raw mode.
# Snippet prefix 'definitions' ("define preprocessor symbols"): com.qnx.doc.neutrino.utilities/topic/m/mkqnximage.md (snippet
# prefix table). OBSERVED, not documented: mkqnximage concatenates each group's files in name order, so 'definitions.zz_tl'
# comes after 'definitions.type_qemu' (generated output/build/startup.sh then has the line above), and -E/-F/-I placed after
# 3f8,4 leave COM1 in edited mode (the gate requires COM1_STTY +isflow +osflow and COM2_STTY -icanon -echo -isflow -osflow
# -ihflow).
# devc-ser8250: com.qnx.doc.neutrino.utilities/topic/d/devc-ser8250.md (default ports, -F/-f "position-dependent, and affect
# the next serial port", example 'devc-ser8250 3f8,4 -b 38400 280,3 ...'); -b, -E, -e, -F, -I:
# com.qnx.doc.neutrino.utilities/topic/d/devc_options.md
$df = "$root\vm\definitions.tl"
if(-not (Test-Path $df)){ "definitions snippet not found: $df"; exit 1 }
[IO.File]::WriteAllText("$vm\local\snippets\definitions.zz_tl", ((Get-Content $df -Raw) -replace "`r",""))
$sf = "$root\vm\system_files.custom"
if(-not (Test-Path $sf)){ "system files snippet not found: $sf"; exit 1 }
[IO.File]::WriteAllText("$vm\local\snippets\system_files.custom", ((Get-Content $sf -Raw) -replace "`r",""))
if(-not $PostStart){ $PostStart = "$root\vm\post_start.custom" }
elseif(-not [IO.Path]::IsPathRooted($PostStart)){ $PostStart = Join-Path (Get-Location) $PostStart }
if(-not (Test-Path $PostStart)){ "post-start script not found: $PostStart"; exit 1 }
$ps = (Get-Content $PostStart -Raw) -replace "`r",""
[IO.File]::WriteAllText("$vm\local\snippets\post_start.custom", $ps)

$policyArg = 'none'
# One argument may hold several files separated by commas (pwsh -File passes 'a.pol,b.pol' as ONE string), so a policy
# file path must not contain a comma.
$Policy = @($Policy | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
if($Secpol -eq 'secure' -and -not $Policy.Count){ "-Secpol secure needs -Policy (a secure image without a policy does not boot)"; exit 1 }
if($Policy.Count){
  if($Secpol -eq 'no'){ "-Policy needs -Secpol open or secure"; exit 1 }
  $joined = ''
  foreach($pf in $Policy){
    if(-not [IO.Path]::IsPathRooted($pf)){ $pf = Join-Path (Get-Location) $pf }
    if(-not (Test-Path $pf -PathType Leaf)){ "policy file not found: $pf"; exit 1 }
    $joined += ((Get-Content $pf -Raw) -replace "`r","") + "`n"
  }
  # rewritten on every build; mkqnximage recompiles the policy when this file is newer than its compiled copy
  [IO.File]::WriteAllText("$vm\local\policy.pol", $joined)
  $policyArg = ConvertTo-GitBashPath "$vm\local\policy.pol"
}
$vmUnix = '/' + ($vm.Substring(0,1).ToLower()) + ($vm.Substring(2) -replace '\\','/')
$build = @"
cd '$vmUnix' || exit 1
export QNX_HOST='$(ConvertTo-GitBashPath $TlSdp)/host/win64/x86_64' QNX_TARGET='$(ConvertTo-SlashPath $TlSdp)/target/qnx'
export PATH="`$PATH:`$QNX_HOST/usr/bin:$(ConvertTo-GitBashPath $TlSdp)/host/common/bin"
mkqnximage --type=qemu --arch=x86_64 --hostname=qnx-tl-gateway --ssh-ident=none --secpol=$Secpol --policy='$policyArg' --build > mkqnximage.log 2>&1
rc=`$?; [ `$rc = 0 ] || tail -20 mkqnximage.log; exit `$rc
"@
"== mkqnximage ($(Protect-Path $vm))"
& $gb -lc ($build -replace "`r","")
if($LASTEXITCODE -ne 0){ "image build FAILED"; exit 1 }
"image built"
if(-not $Smoke){ exit 0 }

$runner = (& wsl @TlWsl -e wslpath -a (($PSScriptRoot -replace '\\','/') + '/qnx-vm-run.sh')).Trim()
$vmWsl = (& wsl @TlWsl -e wslpath -a ($vm -replace '\\','/')).Trim()
# TL_QEMU_DIR reaches the runner through env (empty = the runner's default ~/qemu-x86).
wsl @TlWsl -e env "TL_QEMU_DIR=$TlQemuDir" bash $runner $vmWsl $TimeoutSec $Marker $ExtraQemu
exit $LASTEXITCODE
} finally { $w.Dispose(); $lock.Dispose() }
