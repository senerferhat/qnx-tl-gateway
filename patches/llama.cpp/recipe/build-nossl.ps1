# Reduced variant of build.ps1 (core options only, LLAMA_OPENSSL=OFF), building only the server and its tests (shows the libsocket link need without
# OpenSSL pulling libsocket in indirectly).
param([string]$Out = 'build-nossl')
if(-not $env:QNX_SDP){ 'set QNX_SDP to the QNX SDP 8.0 directory (the one that holds host and target)'; exit 1 }
$sdp = ($env:QNX_SDP -replace '\\', '/').TrimEnd('/')
$env:QNX_HOST = "$sdp/host/win64/x86_64"; $env:QNX_TARGET = "$sdp/target/qnx"
Set-Location $PSScriptRoot\..
$ninja = Get-ChildItem "$env:LOCALAPPDATA\Microsoft\WinGet" -Recurse -Filter ninja.exe -EA SilentlyContinue | Select-Object -First 1 -Expand FullName
& cmake -S src -B $Out -G Ninja "-DCMAKE_MAKE_PROGRAM=$ninja" -Wno-dev "--toolchain=$PSScriptRoot/qnx800-x86_64.cmake" `
  "-DCMAKE_PROJECT_INCLUDE=$PSScriptRoot/implicit-sysroot.cmake" -DBUILD_SHARED_LIBS=ON -DCMAKE_BUILD_TYPE=Release `
  -DGGML_NATIVE=OFF -DGGML_BACKEND_DL=ON -DGGML_CPU_ALL_VARIANTS=OFF -DLLAMA_OPENSSL=OFF -DCMAKE_SUPPRESS_REGENERATION=ON
if($LASTEXITCODE -ne 0){ "CONFIGURE FAILED"; exit 1 }
& cmake --build $Out --target llama-server test-server-component -- -k 0 -j 4
"BUILD EXIT $LASTEXITCODE"
