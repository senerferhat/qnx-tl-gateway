# Shared machine settings for gate.ps1 and scripts/*.ps1 (dot-source it: . "$PSScriptRoot\tl-env.ps1").
# Every value comes from an environment variable. The defaults below are EXAMPLE VALUES (the machine the project was developed
# on) and this file is the only place they are written: every script takes them from here, scripts/copilot-fetch.sh reads the
# TL_COPILOT_STAGE line below, and docs/reproduce.md lists them. A caller (gate.ps1)
# may set the variables from its own parameters first, so child scripts see the same values.
# Machine-local defaults: an optional, untracked scripts/tl-env.local.ps1 (in .gitignore) is dot-sourced when present and may
# set $TlLocal = @{ NAME = 'value'; ... } with the variable names below. Order: environment variable, then $TlLocal, then the
# default written here. Example:  $TlLocal = @{ TL_SECRET_SCAN = 'C:\tools\secret_scan.py'; TL_PYTHON = 'C:\venv\Scripts\python.exe' }
#   QNX_SDP          QNX SDP 8.0 install dir (holds qnxsdp-env.bat, host\, target\)   default D:\Tools\qnx\sdp800
#   TL_VM_DIR        mkqnximage image dir, outside the repo                            default D:\Tools\qnx\vm\qnx-tl-gateway
#   TL_WSL_DISTRO    WSL distro that runs gcc and QEMU (empty = WSL default distro)    default (empty)
#   TL_QEMU_DIR      QEMU x86 install inside WSL (WSL path)                            default ~/qemu-x86
#   TL_GIT_BASH      Git for Windows bash.exe (mkqnximage runs under it)              default C:\Program Files\Git\bin\bash.exe
#   TL_PYTHON        Python for the external secret scan                               default (empty) = python on PATH
#   TL_COPILOT_VM_DIR  image dir of the opt-in copilot VM, outside the repo          default D:\Tools\qnx\vm\qnx-tl-copilot
#   TL_COPILOT_STAGE   staged runtime and model of the copilot VM (copilot-fetch.sh) default D:\Tools\qnx\copilot\stage
#   TL_BOARD_TTY     board runs only: the board's serial device inside WSL (a /dev/ name)     default /dev/ttyACM0
#   TL_SECRET_SCAN   external secret / separation scanner (a .py taking --path --exclude)  default (empty) = the gate prints SKIP
$TlLocal = @{}
$TlLocalFile = Join-Path $PSScriptRoot 'tl-env.local.ps1'
if(Test-Path -LiteralPath $TlLocalFile -PathType Leaf){ . $TlLocalFile }
# A local file that sets something else than a table of the names above is a settings error, never a silent "not set".
$TlLocalError = ''
if($TlLocal -isnot [Collections.IDictionary]){ $TlLocalError = 'scripts/tl-env.local.ps1 must set $TlLocal to a hashtable; '; $TlLocal = @{} }
foreach($k in @($TlLocal.Keys)){
  if($k -notin 'QNX_SDP','TL_VM_DIR','TL_WSL_DISTRO','TL_QEMU_DIR','TL_GIT_BASH','TL_PYTHON','TL_SECRET_SCAN','TL_COPILOT_VM_DIR','TL_COPILOT_STAGE','TL_BOARD_TTY'){ $TlLocalError += "scripts/tl-env.local.ps1: unknown setting '$k'; " }
}
function Get-TlSetting([string]$name, [string]$default){
  $v = [Environment]::GetEnvironmentVariable($name); if($v){ return $v }
  if($TlLocal.Contains($name) -and $TlLocal[$name]){ return [string]$TlLocal[$name] }
  $default
}
$TlSdp        = Get-TlSetting 'QNX_SDP'        'D:\Tools\qnx\sdp800'
$TlVmDir      = Get-TlSetting 'TL_VM_DIR'      'D:\Tools\qnx\vm\qnx-tl-gateway'
$TlWslDistro  = Get-TlSetting 'TL_WSL_DISTRO'  ''
$TlQemuDir    = Get-TlSetting 'TL_QEMU_DIR'    ''
$TlGitBash    = Get-TlSetting 'TL_GIT_BASH'    'C:\Program Files\Git\bin\bash.exe'
$TlPython     = Get-TlSetting 'TL_PYTHON'      ''
$TlSecretScan = Get-TlSetting 'TL_SECRET_SCAN' ''
# The board's serial device in WSL. The kernel numbers it when the board is attached (ttyACM0 the first time, another
# number after the USB link dropped and came back), so the board scripts take it from here and never attach anything.
$TlBoardTty   = Get-TlSetting 'TL_BOARD_TTY'   '/dev/ttyACM0'
# Keep the next two on one line each, in this form: scripts/copilot-fetch.sh reads the TL_COPILOT_STAGE default from here.
$TlCopilotVmDir = Get-TlSetting 'TL_COPILOT_VM_DIR' 'D:\Tools\qnx\vm\qnx-tl-copilot'
$TlCopilotStage = Get-TlSetting 'TL_COPILOT_STAGE' 'D:\Tools\qnx\copilot\stage'
# Windows paths: absolute drive paths only (X:\...), normalised, no trailing backslash (the VM lock file is "<TL_VM_DIR>.lock",
# so two spellings of one directory must give one lock), no ' or $ or ` (they are pasted into bash and PowerShell strings).
$TlSettingsError = $TlLocalError
foreach($n in 'TlSdp','TlVmDir','TlGitBash','TlSecretScan'){
  $p = Get-Variable -Name $n -ValueOnly
  if($n -eq 'TlSecretScan' -and -not $p){ continue }   # not set: the gate skips the scan
  if($p -notmatch '^[A-Za-z]:[\\/]' -or $p -match "['`$``]"){ $TlSettingsError += "$n='$p' is not an absolute drive path without ' `$ or a backtick; " ; continue }
  Set-Variable -Name $n -Value ([IO.Path]::GetFullPath($p).TrimEnd('\'))
}
if($TlQemuDir -and ($TlQemuDir -match "['`$``\s]" -or $TlQemuDir -notmatch '^(/|~$|~/)')){ $TlSettingsError += "TlQemuDir='$TlQemuDir' must be an absolute WSL path or start with ~/, without a quote, `$, backtick or space; " }
if($TlBoardTty -notmatch '^/dev/[A-Za-z0-9_.-]+$'){ $TlSettingsError += "TlBoardTty='$TlBoardTty' must be a device name directly under /dev/ (letters, digits, _ . -); " }
# Arguments that select the distro on every wsl call: wsl @TlWsl -e ...
$TlWsl = @(); if($TlWslDistro){ $TlWsl = @('-d', $TlWslDistro) }
# Windows path -> Git Bash path (D:\a\b -> /d/a/b) and -> forward-slash Windows path (D:/a/b).
function ConvertTo-GitBashPath([string]$p){ '/' + $p.Substring(0,1).ToLower() + ($p.Substring(2) -replace '\\','/') }
function ConvertTo-SlashPath([string]$p){ $p -replace '\\','/' }
# Placeholders for machine paths in anything a run prints and a person may save under docs/runs (public-release check,
# the public-release check): <SDP>, <VM_DIR>, <VM_DIR_COPILOT>, <repo>, <python>, <git-bash>, <secret_scan.py>. Case-insensitive, both
# slash styles. Output of child tools (mkqnximage, qcc) is not rewritten here: run `python scripts/scan-paths.py --fix <file>` on a
# log before committing it.
function Protect-Path([string]$s){
  if(-not $s){ return $s }
  $pairs = @(
    @($TlCopilotVmDir, '<VM_DIR_COPILOT>'),
    @($TlVmDir, '<VM_DIR>'), @($TlSdp, '<SDP>'), @($TlSecretScan, '<secret_scan.py>'), @($TlPython, '<python>'),
    @($TlGitBash, '<git-bash>'), @((Split-Path $PSScriptRoot -Parent), '<repo>'))
  foreach($pair in $pairs){
    # only rooted paths: an empty value, or a bare command name such as "python", must not be replaced inside other words
    if($pair[0] -notmatch '^[A-Za-z]:[\\/]'){ continue }
    foreach($form in @($pair[0], $pair[0].Replace('\','/'))){
      $s = [regex]::Replace($s, [regex]::Escape($form), $pair[1].Replace('$','$$'), 'IgnoreCase')
    }
  }
  $s
}
