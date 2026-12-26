#!/usr/bin/env bash
# Build OnePlus 15 (infiniti / SM8850) hardware H.264 encoder plugin
# (libavcenc_ohos.z.so) locally with OpenHarmony native Clang SDK.
#
# Usage:
#   OHOS_NDK=/path/to/ohos-sdk/native bash ports/infiniti/venc/build-venc.sh
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="$HERE/out"
OHOS_NDK="${OHOS_NDK:?set OHOS_NDK to OpenHarmony native SDK directory (contains llvm/ and sysroot/)}"

CLANG="$OHOS_NDK/llvm/bin/clang"
STRIP="$OHOS_NDK/llvm/bin/llvm-strip"
READELF="$OHOS_NDK/llvm/bin/llvm-readelf"
SYSROOT="$OHOS_NDK/sysroot"

mkdir -p "$OUT"

"$CLANG" \
    --target=aarch64-linux-ohos \
    --sysroot="$SYSROOT" \
    -O2 -Wall -Wextra -fPIC -shared -fvisibility=hidden \
    -Wl,-soname,libavcenc_ohos.z.so \
    -Wl,-z,now \
    "$HERE/dodge_venc.c" "$HERE/avcenc_ohos.c" \
    -o "$OUT/libavcenc_ohos.z.so"

"$STRIP" --strip-unneeded "$OUT/libavcenc_ohos.z.so"

echo "=== libavcenc_ohos.z.so DT_NEEDED & Exports ==="
"$READELF" -d "$OUT/libavcenc_ohos.z.so" | grep -E 'NEEDED|SONAME'
"$READELF" --dyn-syms "$OUT/libavcenc_ohos.z.so" | grep -E 'InitEncoder|EncodeProcess|ReleaseEncoder'
ls -lh "$OUT/libavcenc_ohos.z.so"
