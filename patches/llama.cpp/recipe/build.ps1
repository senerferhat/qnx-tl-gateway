# Cross-build upstream llama.cpp for QNX 8.0 x86_64, qnx-ports APKBUILD options minus BLAS/Vulkan (not in the SDP), no patches.
param([string]$Src = 'src', [string]$Out = 'build', [switch]$ConfigureOnly)
if(-not $env:QNX_SDP){ 'set QNX_SDP to the QNX SDP 8.0 directory (the one that holds host and target)'; exit 1 }
$sdp = ($env:QNX_SDP -replace '\\', '/').TrimEnd('/')
$env:QNX_HOST = "$sdp/host/win64/x86_64"; $env:QNX_TARGET = "$sdp/target/qnx"
$env:PATH += ';' + ("$sdp/host/win64/x86_64/usr/bin" -replace '/', '\')
Set-Location $PSScriptRoot\..
$ninja = (Get-Command ninja -EA SilentlyContinue).Source
if(-not $ninja){ $ninja = Get-ChildItem "$env:LOCALAPPDATA\Microsoft\WinGet" -Recurse -Filter ninja.exe -EA SilentlyContinue | Select-Object -First 1 -Expand FullName }
$a = @('-S', $Src, '-B', $Out, '-G', 'Ninja', "-DCMAKE_MAKE_PROGRAM=$ninja", '-Wno-dev', "--toolchain=$PSScriptRoot/qnx800-x86_64.cmake",
  '-DBUILD_SHARED_LIBS=ON', '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_INSTALL_PREFIX=/usr', '-DCMAKE_SUPPRESS_REGENERATION=ON',
  '-DGGML_ALL_WARNINGS=OFF', '-DGGML_ALL_WARNINGS_3RD_PARTY=OFF', '-DGGML_BACKEND_DIR=/usr/lib/llama.cpp', '-DGGML_BACKEND_DL=ON',
  '-DGGML_BLAS=OFF', '-DGGML_BUILD_EXAMPLES=OFF', '-DGGML_CPU_ALL_VARIANTS=OFF', '-DGGML_LIB_INSTALL_DIR=/usr/lib/llama.cpp',
  '-DGGML_LTO=OFF', '-DGGML_NATIVE=OFF', '-DGGML_RPC=ON', '-DGGML_VULKAN=OFF', '-DLLAMA_LIB_INSTALL_DIR=/usr/lib/llama.cpp', "-DCMAKE_PROJECT_INCLUDE=$PSScriptRoot/implicit-sysroot.cmake")
& cmake @a
if($LASTEXITCODE -ne 0){ "CONFIGURE FAILED"; exit 1 }
if($ConfigureOnly){ exit 0 }
& cmake --build $Out -- -k 0 -j 8
"BUILD EXIT $LASTEXITCODE"
