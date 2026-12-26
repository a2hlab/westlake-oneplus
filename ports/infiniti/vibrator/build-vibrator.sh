#!/usr/bin/env bash
# Build libhdi_vibrator.z.so for OnePlus 15 (infiniti / SM8850) using OHOS native Clang SDK.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="$HERE/out"
mkdir -p "$OUT"

SDK="${OHOS_NDK:-}"
if [[ -z "$SDK" ]]; then
    for cand in \
        "$HERE/../../../../.ohos-tools/sdk/26.0.0/native" \
        "$HOME/.ohos-tools/sdk/26.0.0/native"; do
        if [[ -x "$cand/llvm/bin/clang" ]]; then
            SDK="$cand"
            break
        fi
    done
fi
if [[ -z "$SDK" || ! -x "$SDK/llvm/bin/clang" ]]; then
    echo "error: set OHOS_NDK to an OpenHarmony native SDK directory" >&2
    exit 1
fi

CC="$SDK/llvm/bin/clang"
STRIP="$SDK/llvm/bin/llvm-strip"

"$CC" --target=aarch64-linux-ohos --sysroot="$SDK/sysroot" \
    -fuse-ld=lld -shared -fPIC -O2 -Wall -Wextra \
    -Wl,-soname,libhdi_vibrator.z.so \
    "$HERE/dodge_vibrator.c" \
    -o "$OUT/libhdi_vibrator.z.so"
"$STRIP" --strip-unneeded "$OUT/libhdi_vibrator.z.so"
ls -lh "$OUT/libhdi_vibrator.z.so"
