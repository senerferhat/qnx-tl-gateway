# Patches for building upstream llama.cpp on QNX 8.0

Six small diffs against upstream llama.cpp (`github.com/ggml-org/llama.cpp`, commit
`4e79b86168a054ee3ad936cb805eda25bd72cb5b`) and the build recipe that was used with them (`recipe/`). What each one fixes,
the exact errors and the results: [docs/upstream-llamacpp-qnx.md](../../docs/upstream-llamacpp-qnx.md).

These patches are **not** used by this repository's copilot, which runs the official QNX llama.cpp packages
(`docs/copilot.md`). The patched build was compiled and linked only; none of its binaries was run on QNX. Nothing has
been filed upstream.

| Patch | File it changes | Upstream project of that file |
|---|---|---|
| `0001-download-PATH_MAX-on-QNX.patch` | `common/download.cpp` | llama.cpp |
| `0002-ggml-no-XOPEN_SOURCE-on-QNX-for-SC_PHYS_PAGES.patch` | `ggml/src/CMakeLists.txt` | llama.cpp (ggml) |
| `0003-subprocess-use-fork-path-on-QNX.patch` | `vendor/sheredom/subprocess.h` | subprocess.h, vendored in llama.cpp |
| `0004-quantize-SA_RESTART-optional.patch` | `tools/quantize/quantize.cpp` | llama.cpp |
| `0005-cpp-httplib-link-libsocket-on-QNX.patch` | `vendor/cpp-httplib/CMakeLists.txt` | llama.cpp's build file for the vendored cpp-httplib |
| `0006-server-context-link-libsocket-on-QNX.patch` | `tools/server/CMakeLists.txt` | llama.cpp |

Where both exist, the hunks match those of the QNX community port (qnx-ports, `github.com/qnx-ports/aports`,
`extra/llama.cpp`), whose recipe the build followed. Credit to that port.

## Licences

A patch file carries a few unchanged upstream lines as context. Those lines stay under their upstream licence; the added
lines are offered under the same licence as the file they change, so the patches can go upstream as they are.

- **llama.cpp** (and ggml inside it): MIT License, `Copyright (c) 2023-2026 The ggml authors` (the notice in the `LICENSE`
  file of the commit named above).
- **cpp-httplib** (vendored in llama.cpp under `vendor/cpp-httplib/`): MIT License, `Copyright (c) 2017 yhirose` (its
  `LICENSE` file in that commit). Patch 0005 changes only llama.cpp's own CMake file in that directory.
- **subprocess.h** (vendored under `vendor/sheredom/`): released into the public domain by its author (the notice at the
  top of the file).

The MIT permission notice, which applies to the llama.cpp and cpp-httplib lines:

> Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
> documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
> rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
> persons to whom the Software is furnished to do so, subject to the following conditions:
>
> The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
> Software.
>
> THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
> WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
> COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
> OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

The recipe files in `recipe/` are this repository's own work (MIT, `LICENSE` at the top of the repository).
