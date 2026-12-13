# Build and boot the tl_copilot QNX 8.0 x86_64 QEMU image (the on-device LLM operator assistant, an earlier development branch).
# Same mechanism as scripts/qnx-vm.ps1 (mkqnximage under Git Bash, boot in WSL with scripts/copilot-vm-run.sh, which stops
# at the end marker -End that the post-start prints last), with:
#  - its OWN VM dir (TL_COPILOT_VM_DIR) and its own lock file, so it never rebuilds the shared gate image
#    (TL_VM_DIR) under someone else's run;
#  - a 900 MB data partition by default (-DataSize; the 0.5B model file is 469 MiB; the stock image's data partition is 60 MB;
#    the 1.5B evaluation model needs -DataSize 1600 and -Stage <parent of TL_COPILOT_STAGE>\stage-1.5b, where copilot-fetch.sh puts it);
#  - the staged llama.cpp runtime and model (scripts/copilot-fetch.sh) in /data/var/llm/;
#  - 2 GB guest RAM (set in scripts/copilot-vm-run.sh).
# mkqnximage options --data-size/--data-inodes: com.qnx.doc.neutrino.utilities/topic/m/mkqnximage.md ("For additional options
# not described here, use --help and --options"; the generated output/options lists OPT_DATA_SIZE='60', OPT_DATA_INODES='3000');
# data_files snippet ("Includes additional files in the data partition. Uses the mkqnx6fsimg buildfile format."): same page.
# The image has no /usr, so the package RUNPATH /usr/lib/llama.cpp does not resolve; programs run with
# LD_LIBRARY_PATH=/data/var/llm and from that directory, where ggml also finds its CPU backend (libggml-cpu.so).
# Machine settings as in scripts/qnx-vm.ps1 (scripts/tl-env.ps1: QNX_SDP, TL_GIT_BASH, TL_WSL_DISTRO, TL_QEMU_DIR), plus
# TL_COPILOT_VM_DIR and TL_COPILOT_STAGE (defaults in scripts/tl-env.ps1);
# -Vm / -Stage override them.
# mkqnximage keeps options in <vmdir>\local\options, so --secpol=no --policy=none are passed on EVERY build, as in
# scripts/qnx-vm.ps1: the options of an earlier secpol build in the same dir cannot leak in (merge of an earlier development branch).
# --secpol / --policy: com.qnx.doc.security.system/topic/manual/mkqnximage_secpol.md
param([switch]$Smoke, [int]$TimeoutSec = 600, [string]$Marker = 'COPILOT_RC=0', [string]$End = 'COPILOT_END', [string]$ExtraQemu = '',
      [string]$PostStart = '', [string]$Vm = '', [string]$Stage = '',
      [ValidateRange(100,4000)][int]$DataSize = 900)
$ErrorActionPreference = 'Continue'
$root = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'tl-env.ps1')
if($TlSettingsError){ "settings: $TlSettingsError"; exit 1 }
if(-not $Vm){ $Vm = $TlCopilotVmDir }
if(-not $Stage){ $Stage = $TlCopilotStage }
# Both paths go into bash strings and mkqnx6fsimg buildfile lines: absolute drive paths without ' $ backtick or space.
foreach($pair in @(@('copilot VM dir', $Vm), @('copilot stage', $Stage))){
  if($pair[1] -notmatch '^[A-Za-z]:[\\/]' -or $pair[1] -match "['`$``\s]"){ "$($pair[0]) '$($pair[1])' must be an absolute drive path without ' `$, a backtick or a space"; exit 1 }
}
$Vm = [IO.Path]::GetFullPath($Vm).TrimEnd('\')
$Stage = [IO.Path]::GetFullPath($Stage).TrimEnd('\')
$gb = $TlGitBash
if(-not (Test-Path $gb)){ "Git Bash not found at $gb"; exit 1 }
# Never the shared gate VM dir, nor one inside it or around it (each has its own lock file, code review of the merge).
$a = $Vm.ToLowerInvariant() + '\'; $b = $TlVmDir.ToLowerInvariant() + '\'
if($a.StartsWith($b) -or $b.StartsWith($a)){ "refusing a copilot VM dir equal to, inside or around the shared gate VM dir ($TlVmDir); use scripts/qnx-vm.ps1 for that one"; exit 1 }
if(-not (Test-Path "$Stage\model.gguf")){ "stage not found: $Stage (run: wsl -e bash scripts/copilot-fetch.sh)"; exit 1 }

$lockPath = "$Vm.lock"
New-Item -ItemType Directory -Force (Split-Path $Vm -Parent) | Out-Null
try {
  $lock = [IO.File]::Open($lockPath, [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite, [IO.FileShare]::Read)
} catch { "VM LOCKED: another run is using $Vm. Wait for it to finish, then run again."; exit 3 }   # 3 = locked, as scripts/qnx-vm.ps1
$lock.SetLength(0)
$w = New-Object IO.StreamWriter($lock); $w.AutoFlush = $true
$w.Write("pid=$PID started=$(Get-Date -Format s) post_start=$PostStart")
try {
$fresh = -not (Test-Path "$Vm\output")
New-Item -ItemType Directory -Force "$Vm\local\snippets" | Out-Null
if($fresh -and (Get-ChildItem $Vm -Exclude local).Count){ "VM dir $Vm is not empty and not an image dir"; exit 1 }

$lines = @(foreach($f in Get-ChildItem "$root\build\x86_64" -File -EA SilentlyContinue){ "[uid=0 gid=0 perms=755] var/app/$($f.Name)=$($f.FullName -replace '\\','/')" })
$lines += @(foreach($f in Get-ChildItem "$root\tests\data" -Filter *.bin -File -EA SilentlyContinue){ "[uid=0 gid=0 perms=644] var/app/$($f.Name)=$($f.FullName -replace '\\','/')" })
$lines += @(foreach($f in Get-ChildItem "$root\vm" -Filter 'slm-*.xml' -File -EA SilentlyContinue){ "[uid=0 gid=0 perms=644] var/app/$($f.Name)=$($f.FullName -replace '\\','/')" })
# Copilot files (vm/copilot/*: prompts, grammar, test answers) next to the programs.
$lines += @(foreach($f in Get-ChildItem "$root\vm\copilot" -File -EA SilentlyContinue){ "[uid=0 gid=0 perms=644] var/app/copilot/$($f.Name)=$($f.FullName -replace '\\','/')" })
# LLM runtime + model: read-only for everyone, root-owned (the copilot runs as a non-root uid and cannot replace them).
$lines += @(foreach($f in Get-ChildItem $Stage -File){
  $p = if($f.Name -like '*.gguf' -or $f.Name -like 'LICENSE*'){ 444 } else { 555 }
  "[uid=0 gid=0 perms=$p] var/llm/$($f.Name)=$($f.FullName -replace '\\','/')" })
[IO.File]::WriteAllText("$Vm\local\snippets\data_files.custom", (($lines -join "`n") + "`n"))
foreach($pair in @(@('vm\definitions.tl','definitions.zz_tl'), @('vm\system_files.custom','system_files.custom'))){
  $src = Join-Path $root $pair[0]
  if(-not (Test-Path $src)){ "snippet not found: $src"; exit 1 }
  [IO.File]::WriteAllText("$Vm\local\snippets\$($pair[1])", ((Get-Content $src -Raw) -replace "`r",""))
}
if(-not $PostStart){ $PostStart = "$root\vm\post_start.copilot" }
elseif(-not [IO.Path]::IsPathRooted($PostStart)){ $PostStart = Join-Path (Get-Location) $PostStart }
if(-not (Test-Path $PostStart)){ "post-start script not found: $PostStart"; exit 1 }
[IO.File]::WriteAllText("$Vm\local\snippets\post_start.custom", ((Get-Content $PostStart -Raw) -replace "`r",""))

$vmUnix = '/' + ($Vm.Substring(0,1).ToLower()) + ($Vm.Substring(2) -replace '\\','/')
$build = @"
cd '$vmUnix' || exit 1
export QNX_HOST='$(ConvertTo-GitBashPath $TlSdp)/host/win64/x86_64' QNX_TARGET='$(ConvertTo-SlashPath $TlSdp)/target/qnx'
export PATH="`$PATH:`$QNX_HOST/usr/bin:$(ConvertTo-GitBashPath $TlSdp)/host/common/bin"
mkqnximage --type=qemu --arch=x86_64 --hostname=qnx-tl-copilot --ssh-ident=none --secpol=no --policy=none --data-size=$DataSize --data-inodes=4000 --build > mkqnximage.log 2>&1
rc=`$?; [ `$rc = 0 ] || tail -20 mkqnximage.log; exit `$rc
"@
"== mkqnximage ($(Protect-Path $Vm))"
& $gb -lc ($build -replace "`r","")
if($LASTEXITCODE -ne 0){ "image build FAILED"; exit 1 }
"image built"
if(-not $Smoke){ exit 0 }
$runner = (& wsl @TlWsl -e wslpath -a (($PSScriptRoot -replace '\\','/') + '/copilot-vm-run.sh')).Trim()
$vmWsl = (& wsl @TlWsl -e wslpath -a ($Vm -replace '\\','/')).Trim()
# TL_QEMU_DIR reaches the runner through env (empty = the runner's default ~/qemu-x86).
wsl @TlWsl -e env "TL_QEMU_DIR=$TlQemuDir" bash $runner $vmWsl $TimeoutSec $Marker $End $ExtraQemu
exit $LASTEXITCODE
} finally { $w.Dispose(); $lock.Dispose() }
