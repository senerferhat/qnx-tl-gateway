# Cross-build every program in src/ (one .c with main per program) for QNX 8.0, linking all of lib/*.c.
# Output: build/x86_64/<name> and build/aarch64le/<name>. Exit 0 = all built.
$ErrorActionPreference = 'Continue'
$root = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'tl-env.ps1')   # QNX_SDP
if($TlSettingsError){ "settings: $TlSettingsError"; exit 1 }
$env_bat = Join-Path $TlSdp 'qnxsdp-env.bat'
if(-not (Test-Path $env_bat)){ "QNX SDP not found at $env_bat"; exit 1 }
$libs = (Get-ChildItem "$root\lib" -Filter *.c -EA SilentlyContinue | % { "`"$($_.FullName)`"" }) -join ' '
$progs = Get-ChildItem "$root\src" -Filter *.c -EA SilentlyContinue
if(-not $progs){ "no programs in src/"; exit 1 }
# Extra link flags per program. tl_rx -h talks to plms: libplms is linked DYNAMICALLY, so no
# QNX library code is copied into a tl_rx binary; the image adds the SDP's lib/libplms.so.1 (vm/system_files.custom).
# com.qnx.doc.plms/topic/fsp_plms_connect.md: "Use the -l plms option to qcc"; the SDP ships libplms.so next to libplms.a.
# tl_gw asks the security policy about write opens (secpol_check_permission): libsecpol, also dynamic, so tl_gw needs
# libsecpol.so.1 to load on every image, with or without a policy. It is in the images this project builds with
# mkqnximage (observed: the gate's boots without a policy run this binary; docs/limits.md, security policy limits).
# com.qnx.doc.security.system/topic/secpol_check_permission.md ("Library: libsecpol").
$extra = @{ 'tl_rx' = '-lplms'; 'tl_gw' = '-lsecpol' }
$rc = 0
foreach($arch in @{v='gcc_ntox86_64';d='x86_64'}, @{v='gcc_ntoaarch64le';d='aarch64le'}){
  $out = Join-Path $root "build\$($arch.d)"
  New-Item -ItemType Directory -Force $out | Out-Null
  foreach($p in $progs){
    $exe = Join-Path $out $p.BaseName
    cmd /c "call `"$env_bat`" >nul && qcc -V $($arch.v) -std=gnu11 -Wall -Wextra -Werror -O2 -I`"$root\lib`" -o `"$exe`" `"$($p.FullName)`" $libs $($extra[$p.BaseName])"
    if($LASTEXITCODE -ne 0){ "FAILED $($arch.d)/$($p.BaseName)"; $rc = 1 } else { "built $($arch.d)/$($p.BaseName)" }
  }
}
exit $rc
