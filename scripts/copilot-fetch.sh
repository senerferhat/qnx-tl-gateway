#!/bin/bash
# Fetch the on-device LLM runtime and model for tl_copilot and stage them for the copilot VM image (run in WSL).
# Usage: copilot-fetch.sh [stage root] [0.5b|1.5b]   (root default: the parent of TL_COPILOT_STAGE, whose default is in scripts/tl-env.ps1; 0.5b; outside the repo and outside
#        backups). 1.5b (evaluation only) stages into <stage dir>/stage-1.5b with the 1.5B model instead.
#
# Runtime: QNX's own llama.cpp port, binary apk packages from the official QNX package repository (no build here):
#   https://repo.oss.qnx.com/8.0.3/extra/x86_64/  llama.cpp, llama.cpp-libs, llama.cpp-extras 0.0.9006-r1 (MIT)
#   https://repo.oss.qnx.com/8.0.3/core/x86_64/   libc++ 21.1.3-r5, openmp 21.1.3-r5 (Apache-2.0, LLVM)
#   (dependencies from the repository's APKINDEX: llama.cpp-libs needs libc++, openmp; libcrypto3/libssl3/openblas are only
#   needed by backends we do not stage: the BLAS and RPC backends are left out, the CPU backend is enough.)
# Model: Qwen2.5-0.5B-Instruct, GGUF Q4_K_M, from the Qwen organisation on Hugging Face, licence Apache-2.0
#   https://huggingface.co/Qwen/Qwen2.5-0.5B-Instruct-GGUF (file qwen2.5-0.5b-instruct-q4_k_m.gguf, LICENSE)
#   1.5b: Qwen2.5-1.5B-Instruct, GGUF Q4_K_M, https://huggingface.co/Qwen/Qwen2.5-1.5B-Instruct-GGUF
#   (file qwen2.5-1.5b-instruct-q4_k_m.gguf, 1 117 320 736 bytes, licence Apache-2.0 per the model card, LICENSE)
# Every download is pinned by SHA-256; a mismatch stops the script. The apks are tar.gz streams; GNU tar reads them.
# Downloads are untrusted data: they land in <stage>/dl, are unpacked into <stage>/x, and only the listed files are copied
# into <stage>/stage. Nothing from them is executed on the host.
set -euo pipefail
# Stage dir: the first argument wins; else TL_COPILOT_STAGE (the setting scripts/copilot-vm.ps1 reads, a Windows path;
# pass it into WSL: wsl -e env "TL_COPILOT_STAGE=<Windows path>" bash scripts/copilot-fetch.sh), whose
# parent becomes the root; else the same setting's machine-local value (scripts/tl-env.local.ps1, if present) or its
# default, read from scripts/tl-env.ps1 (the one place defaults are written). dl/ and x/ are always under the root.
ROOT=${1:-}
ST_SET=
if [ -z "$ROOT" ] && [ -n "${TL_COPILOT_STAGE:-}" ]; then
  ST_SET=$(wslpath -a "$TL_COPILOT_STAGE") || { echo "TL_COPILOT_STAGE is not a path WSL can map: $TL_COPILOT_STAGE"; exit 2; }
  ROOT=$(dirname "$ST_SET")
fi
if [ -z "$ROOT" ]; then
  ENVF=$(dirname "$0")/tl-env.ps1
  LOCF=$(dirname "$0")/tl-env.local.ps1
  DEF=
  # A machine-local value wins over the default, as in tl-env.ps1: one line  TL_COPILOT_STAGE = '<Windows path>'  in the
  # optional scripts/tl-env.local.ps1.
  if [ -f "$LOCF" ]; then
    DEF=$(sed -n "s/^[[:space:]]*TL_COPILOT_STAGE[[:space:]]*=[[:space:]]*'\([A-Za-z]:[^']*\)'.*$/\1/p" "$LOCF" | head -n 1)
  fi
  [ -n "$DEF" ] || DEF=$(sed -n 's/^\$TlCopilotStage *= *Get-TlSetting .TL_COPILOT_STAGE. *.\([A-Za-z]:[^'"'"']*\).[[:space:]]*$/\1/p' "$ENVF")
  [ -n "$DEF" ] || { echo "no TL_COPILOT_STAGE default in $ENVF: pass the stage root as the first argument"; exit 2; }
  ST_SET=$(wslpath -a "$DEF") || { echo "the TL_COPILOT_STAGE default is not a path WSL can map: $DEF"; exit 2; }
  ROOT=$(dirname "$ST_SET")
fi
SIZE=${2:-0.5b}
DL=$ROOT/dl; X=$ROOT/x; ST=${ST_SET:-$ROOT/stage}
case "$SIZE" in
0.5b) MREPO=Qwen2.5-0.5B-Instruct-GGUF; MFILE=qwen2.5-0.5b-instruct-q4_k_m.gguf
      MSUM=74a4da8c9fdbcd15bd1f6d01d621410d31c6fc00986f5eb687824e7b93d7a9db ;;
1.5b) MREPO=Qwen2.5-1.5B-Instruct-GGUF; MFILE=qwen2.5-1.5b-instruct-q4_k_m.gguf; ST=$ROOT/stage-1.5b
      MSUM=6a1a2eb6d15622bf3c96857206351ba97e1af16c30d7a74ee38970e434e9407e ;;
*) echo "model must be 0.5b or 1.5b"; exit 2 ;;
esac
mkdir -p "$DL" "$X" "$ST"
EXTRA=https://repo.oss.qnx.com/8.0.3/extra/x86_64
CORE=https://repo.oss.qnx.com/8.0.3/core/x86_64
HF=https://huggingface.co/Qwen/$MREPO/resolve/main
fetch() { # url file sha256
  local url=$1 f=$2 sum=$3
  if [ ! -f "$DL/$f" ] || ! echo "$sum  $DL/$f" | sha256sum -c --quiet - 2>/dev/null; then
    # -C -: resume a partial download (.part) instead of starting a 1.1 GB file again from zero.
    curl -fsSL -C - -m 7200 -o "$DL/$f.part" "$url" && mv "$DL/$f.part" "$DL/$f"
  fi
  echo "$sum  $DL/$f" | sha256sum -c --quiet - || { echo "SHA-256 mismatch: $f"; exit 1; }
}
fetch $EXTRA/llama.cpp-0.0.9006-r1.apk        llama.cpp-0.0.9006-r1.apk        77dc4586479eef7f21d9455e278e9b819dde6893234425cfb61a9aca53dbe311
fetch $EXTRA/llama.cpp-libs-0.0.9006-r1.apk   llama.cpp-libs-0.0.9006-r1.apk   d7c531ecc7c963d460db07329fc6dd80a0712f5f4d0f977bea6e128cf4da9c86
fetch $EXTRA/llama.cpp-extras-0.0.9006-r1.apk llama.cpp-extras-0.0.9006-r1.apk 2da80c0a379c45e26c481bd5f5ce8428420e4e752fdfd02dbdd57d033e52cc93
fetch $CORE/libc++-21.1.3-r5.apk              libc++-21.1.3-r5.apk             d16033b756101a8badc69f9c300f9511014dbccb3b95dcb758522d89cbb5e714
fetch $CORE/openmp-21.1.3-r5.apk              openmp-21.1.3-r5.apk             79ae027a4f8aea1bee52fb8fb25fd6546fb9de27e6b61348644ce1cded97c498
fetch $HF/$MFILE $MFILE $MSUM
# Both Qwen2.5 model repositories ship the same Apache-2.0 LICENSE file (same SHA-256).
fetch $HF/LICENSE LICENSE.qwen2.5-$SIZE 832dd9e00a68dd83b3c3fb9f5588dad7dcf337a0db50f7d9483f310cd292e92e

for p in llama.cpp-0.0.9006-r1 llama.cpp-libs-0.0.9006-r1 llama.cpp-extras-0.0.9006-r1 libc++-21.1.3-r5 openmp-21.1.3-r5; do
  rm -rf "${X:?}/$p"; mkdir -p "$X/$p"; tar -xzf "$DL/$p.apk" -C "$X/$p" --warning=no-unknown-keyword 2>/dev/null || tar -xzf "$DL/$p.apk" -C "$X/$p"
done
# Copy the real files under their sonames (the image has no symlinks for them); cp -L follows the package symlinks.
rm -f "$ST"/*
cp -L "$X/llama.cpp-extras-0.0.9006-r1/usr/bin/llama-completion"           "$ST/"
cp -L "$X/llama.cpp-0.0.9006-r1/usr/lib/libllama-common.so.0"              "$ST/"
cp -L "$X/llama.cpp-libs-0.0.9006-r1/usr/lib/llama.cpp/libllama.so.0"      "$ST/"
cp -L "$X/llama.cpp-libs-0.0.9006-r1/usr/lib/llama.cpp/libggml.so.0"       "$ST/"
cp -L "$X/llama.cpp-libs-0.0.9006-r1/usr/lib/llama.cpp/libggml-base.so.0"  "$ST/"
cp -L "$X/llama.cpp-libs-0.0.9006-r1/usr/lib/llama.cpp/libggml-cpu.so"     "$ST/"
cp -L "$X/libc++-21.1.3-r5/usr/lib/libc++.so.1"                            "$ST/"
cp -L "$X/libc++-21.1.3-r5/usr/lib/libc++abi.so.1"                         "$ST/"
cp -L "$X/openmp-21.1.3-r5/usr/lib/libomp.so"                              "$ST/"
cp -L "$X/llama.cpp-0.0.9006-r1/usr/share/licenses/llama.cpp/LICENSE"      "$ST/LICENSE.llama.cpp"
cp "$DL/LICENSE.qwen2.5-$SIZE" "$ST/"
ln -f "$DL/$MFILE" "$ST/model.gguf" 2>/dev/null || cp "$DL/$MFILE" "$ST/model.gguf"
ls -l "$ST"
echo "COPILOT_FETCH_OK"
