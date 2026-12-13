# Upstream llama.cpp on QNX 8.0: build evidence

A side result of the copilot work: what it takes to cross-build **upstream** llama.cpp for QNX 8.0 with the SDP's own
compiler. Evidence only: no issue or pull request has been filed upstream. The minimal diffs are in `patches/llama.cpp/`
and the exact build recipe in `patches/llama.cpp/recipe/` (licence notes: `patches/llama.cpp/README.md`). The upstream
source was a shallow clone outside this repository (`<llama>/src` below). **The copilot in this repository does not use
this build:** it runs the official QNX llama.cpp packages (`docs/copilot.md`). These patches are not a dependency of the
project, and the patched build was compiled and linked only, never run on QNX.

## What was built

| Item | Value |
|---|---|
| Upstream | `https://github.com/ggml-org/llama.cpp` branch `master`, commit **`4e79b86168a054ee3ad936cb805eda25bd72cb5b`** (2026-12-08), `git clone --depth 1` |
| Toolchain | QNX SDP 8.0 (Windows host), `qcc`/`q++` **gcc 12.2.0**, targets `gcc_ntox86_64` / `gcc_ntox86_64_cxx` (LLVM libc++ from the SDP), linker `x86_64-pc-nto-qnx8.0.0-ld`; SDP metadata `com.qnx.qnx800/8.0.0.00141T202311271501L` with package updates up to 2026-10-30 |
| Host | Windows 11, CMake 4.2.1, Ninja; cross build (`CMAKE_SYSTEM_NAME=QNX`, `CMAKE_SYSTEM_PROCESSOR=x86_64`) |
| Recipe | the qnx-ports APKBUILD `extra/llama.cpp` (`github.com/qnx-ports/aports`, pkgver 0.0.9006) cmake options **without their patches 0002-0004** (see "Deviations") |

The recipe's cmake options were kept: `BUILD_SHARED_LIBS=ON`, `Release`, `CMAKE_SUPPRESS_REGENERATION=ON`,
`GGML_BACKEND_DL=ON`, `GGML_CPU_ALL_VARIANTS=OFF`, `GGML_NATIVE=OFF`, `GGML_LTO=OFF`, `GGML_RPC=ON`, warnings off, and the
`/usr/lib/llama.cpp` install dirs.

## Deviations from the qnx-ports recipe (not upstream issues)

- `GGML_BLAS=OFF` and `GGML_VULKAN=OFF`: OpenBLAS, the Vulkan loader, shaderc and the SPIR-V headers are not in the SDP. The
  recipe builds natively on QNX with those apks installed.
- The qnx-ports patch 0003 hunk for `ggml/cmake/common.cmake` (architecture from `uname -m`) is not needed for a cross
  build: `CMAKE_SYSTEM_PROCESSOR=x86_64` selects the x86 CPU backend ("x86 detected").
- Also dropped: the clang-only `-Qunused-arguments` CFLAGS (qcc is gcc), `GGML_BLAS_VENDOR`, `GGML_CUDA_FA_ALL_QUANTS`,
  `LLAMA_BUILD_COMMIT`/`LLAMA_BUILD_NUMBER`, and `-j1` (a glslc workaround; no Vulkan here). The recipe pins tag b9006;
  this build is master at the commit above.
- OpenMP was not found by CMake in the SDP sysroot (`OpenMP not found` warning); the build goes on without it.
- **Toolchain fix needed with this toolchain file:** every configure logs `Detecting C/CXX compiler ABI info - failed`
  with qcc, so CMake does not learn that the sysroot include dir is implicit. OpenSSL 3.0.22 is found in the SDP sysroot, so CMake adds
  `-isystem <sysroot>/usr/include` to `llama-common`, which puts the C headers before libc++'s and breaks every C++ file of
  `common/` (92 failed targets in the first run, e.g. `c++/v1/cstddef:46:5: error: #error <cstddef> tried including
  <stddef.h> but didn't find libc++'s <stddef.h> header`). Fix in the toolchain, not in llama.cpp: declare the sysroot
  include dir implicit (`patches/llama.cpp/recipe/implicit-sysroot.cmake` via `CMAKE_PROJECT_INCLUDE`). With that, 25 targets fail, all
  for the upstream reasons below.

## Findings

### 1. `common/download.cpp` fails on `PATH_MAX`: YES

```
<llama>/src/common/download.cpp:35:10: fatal error: sys/syslimits.h: No such file or directory
```

The `#ifdef` chain sends every platform that is not Linux, Windows or AIX to `<sys/syslimits.h>`, which QNX does not have
(the SDP has no `usr/include/sys/syslimits.h`; `PATH_MAX` is in `<limits.h>`). The qnx-ports patch 0003 also fixes
`common/arg.cpp`; upstream master no longer has that include there, so only `download.cpp` fails.
**Minimal fix** (`patches/llama.cpp/0001-download-PATH_MAX-on-QNX.patch`, 2 lines): add
`#elif defined(__QNX__)` / `#include <limits.h>` before the `#else` (the same two lines as the qnx-ports hunk; credit
their port in any upstream report).

### 2. `tools/server` fails to link without `-lsocket`: YES (hidden when OpenSSL is found)

QNX keeps `socket`, `bind`, `connect`, `inet_pton`, `getaddrinfo` and friends in `libsocket`, not in libc. Upstream links
nothing for them on QNX. On plain upstream the server never reaches the link step (its objects fail to compile on
finding 3's `posix_spawn_file_actions_addchdir_np`), so **every result below is with 0001-0004 applied**. Three observed
results:

- With OpenSSL found (the recipe): `llama-server` **does** link, only because the SDP's `libssl.so.3` and
  `libcrypto.so.3` have `NEEDED libsocket.so.4`. The server's own library has the symbols undefined and no `libsocket`
  entry (`objdump -T libllama-server-impl.so`: `*UND* __inet_pton`, `*UND* bind`, `*UND* socket`; no `NEEDED
  libsocket.so.4`; observed once on the 0001-0004 build, output not saved: that build directory was later rebuilt
  with 0006, where objdump shows `NEEDED libsocket.so.4`). The tests that link the static `server-context` fail:
  ```
  x86_64-pc-nto-qnx8.0.0-ld: tools/server/libserver-context.a(server-common.cpp.o): undefined reference to symbol '__inet_pton@@libsocket.so.4'
  x86_64-pc-nto-qnx8.0.0-ld: <SDP>/target/qnx/x86_64/lib/libsocket.so.4: error adding symbols: DSO missing from command line
  ```
  (`FAILED: bin/test-server-component`, `FAILED: bin/test-chat`).
- With `-DLLAMA_OPENSSL=OFF` and 0001-0004 (`patches/llama.cpp/recipe/build-nossl.ps1`, targets `llama-server` and `test-server-component`):
  `FAILED: bin/llama-server`:
  ```
  server-common.cpp:(.text+0x827a): undefined reference to `__inet_pton'
  x86_64-pc-nto-qnx8.0.0-ld: bin/libllama-common.so.1.1.1: undefined reference to `bind'
  x86_64-pc-nto-qnx8.0.0-ld: bin/libllama-common.so.1.1.1: undefined reference to `connect'
  ```
  (also `send`, `getsockname`, `__inet_ntop`, `getnameinfo`, `freeaddrinfo`, `freeifaddrs`: cpp-httplib inside
  `libllama-common`).
- **Minimal fix, two parts**, both needed:
  - `patches/llama.cpp/0005-cpp-httplib-link-libsocket-on-QNX.patch`: `target_link_libraries(cpp-httplib PUBLIC socket)`
    on QNX, next to the existing `ws2_32` line for MinGW. With it `llama-server` links, but `test-server-component`
    still fails on `server-common.cpp`'s own `inet_pton`.
  - `patches/llama.cpp/0006-server-context-link-libsocket-on-QNX.patch`: the same for `server-context`.
  
  With both, the no-OpenSSL build of `llama-server` and `test-server-component` ends `BUILD EXIT 0`.
  qnx-ports links `socket` (PRIVATE) to the `llama-server` target only.

### 3. Further upstream build failures on QNX (not in the question, found on the way)

| File | Error (first line) | Minimal fix |
|---|---|---|
| `ggml/src/ggml-cpu/ggml-cpu.cpp:373` | `error: '_SC_PHYS_PAGES' was not declared in this scope` | `0002`: on QNX, do not define `_XOPEN_SOURCE=600` in `ggml/src/CMakeLists.txt` (like AIX). QNX declares `_SC_PHYS_PAGES` only with its extensions (`confname.h`: `#if defined(__EXT_QNX)`), which `_XOPEN_SOURCE=600` turns off. |
| `vendor/sheredom/subprocess.h:1603`, `tools/server/server-tools.cpp:518` | `error: 'posix_spawn_file_actions_addchdir_np' was not declared in this scope` | `0003`: add `__QNX__` to the `SUBPROCESS_SPAWN_VIA_FORK` list (as for AIX and OpenBSD). Compile fix only: on the fork path `server-tools.cpp` `subprocess_addchdir` returns `ENOSYS`, so the server's tool runner cannot start a tool with a working directory on QNX (as on AIX and OpenBSD). QNX 8.0's `spawn.h` has neither `posix_spawn_file_actions_addchdir` nor the `_np` spelling (the C library reference has pages for addclose, adddup2 and addopen only: `com.qnx.doc.neutrino.lib_ref/topic/p/posix_spawn_file_actions_*.md`). |
| `tools/quantize/quantize.cpp:931` | `error: 'SA_RESTART' was not declared in this scope` | `0004`: `#ifdef SA_RESTART`. The SDP's `signal.h` has `/* #define SA_RESTART 0x0040 (not supported yet) */`; the qnx-ports libevent notes say the same. |

Runtime note, **not verified here**: qnx-ports' own patch replaces the `_SC_PHYS_PAGES` code with a `_MEM_INFO` message to
the memory manager because, per its comment, `sysconf(_SC_PHYS_PAGES)` returns -1 on QNX. If so, fix 0002 compiles but
`ggml_backend_cpu_device_get_memory` would report a wrong total (-1 times the page size). The SDP 8.0 `sysconf.md` page
does not list `_SC_PHYS_PAGES`. A runtime check on QNX is the next step before an upstream PR.

## Result with all six patches

Full recipe build (OpenSSL on) with 0001-0006, from an empty build dir: `[420/420] Linking CXX executable bin\llama`,
`BUILD EXIT 0`, 0 failed targets; `build/bin` has `llama-server`, `llama-completion`, `test-server-component`,
`test-chat` among 119 entries. Compile and link only: none of these binaries was run on QNX in this task.

The build logs are not kept in this repository; every error line quoted above is copied from them.

## How to reproduce

`<llama>` is any empty working directory, `<repo>` this repository. The recipe scripts read the SDP location from the
environment variable `QNX_SDP` (the same variable the rest of this repository uses, `docs/reproduce.md`).

```
git init <llama>\src; cd <llama>\src
git remote add origin https://github.com/ggml-org/llama.cpp
git fetch --depth 1 origin 4e79b86168a054ee3ad936cb805eda25bd72cb5b; git checkout FETCH_HEAD
copy <repo>\patches\llama.cpp\recipe\* <llama>\recipe\
pwsh <llama>\recipe\build.ps1          # unpatched: 25 failed targets (with the toolchain fix)
Get-ChildItem <repo>\patches\llama.cpp\*.patch | ForEach-Object { git -C <llama>\src apply $_.FullName }
pwsh <llama>\recipe\build.ps1          # after removing the build dir (CMAKE_SUPPRESS_REGENERATION)
pwsh <llama>\recipe\build-nossl.ps1    # the server link without OpenSSL
```

## Proposed upstream issue text (not filed)

The text below is what an upstream issue on `github.com/ggml-org/llama.cpp` would say. It has not been filed; the
maintainer of this repository decides whether and when to file it.

**Title:** Build fails on QNX 8.0 (cross build with qcc): `sys/syslimits.h` in common/download.cpp, missing `-lsocket` for the server

**Body:**

> Building `master` at `4e79b86168a054ee3ad936cb805eda25bd72cb5b` for QNX SDP 8.0 (x86_64, cross build with the SDP's
> `qcc`/`q++`, gcc 12.2.0, LLVM libc++, `CMAKE_SYSTEM_NAME=QNX`) fails in a few small, platform-specific places. The QNX
> community port already carries fixes for most of them: credit to **qnx-ports** (`github.com/qnx-ports/aports`,
> `extra/llama.cpp`, pkgver 0.0.9006), whose recipe we followed and whose hunks match ours where both exist.
>
> 1. `common/download.cpp:35`: `fatal error: sys/syslimits.h: No such file or directory`. QNX has `PATH_MAX` in
>    `<limits.h>`. Two lines fix it: `#elif defined(__QNX__)` / `#include <limits.h>` before the `#else` (same as the
>    qnx-ports hunk).
> 2. `tools/server` (and `cpp-httplib`): QNX keeps `socket`, `bind`, `connect`, `getaddrinfo` etc. in `libsocket`, not in
>    libc; the link fails unless `socket` is linked on QNX (qnx-ports links it to `llama-server`).
> 3. Found on the way: `posix_spawn_file_actions_addchdir_np` in the subprocess code (QNX has no `_np` variant; the fork
>    path works), `_SC_PHYS_PAGES` hidden by `_XOPEN_SOURCE` in ggml, and `SA_RESTART` not defined by QNX's `signal.h`
>    (`tools/quantize`).
>
> With six small patches (2 to 10 lines each) the full build links (`[420/420]`, 0 failed targets). We only compiled and
> linked; none of these binaries was run on QNX in this test, so runtime behaviour (for example the `_SC_PHYS_PAGES`
> path) is unverified. Exact errors, the recipe and the patches: `docs/upstream-llamacpp-qnx.md` and `patches/llama.cpp/`
> in the qnx-tl-gateway repository.
>
> Happy to open a PR if a `__QNX__` branch in these places is welcome.

Before anything is filed: re-run the reproduce steps on the then-current upstream commit and check the wording of
finding 3 against section 3 above.
