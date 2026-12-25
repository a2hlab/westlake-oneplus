#!/usr/bin/env bash
# Build OnePlus 13 (dodge) sensor HAL (libhdi_sensor.z.so) locally with the
# OpenHarmony native LLVM SDK.
#
# Usage:
#   OHOS_SDK=/path/to/sdk/26.0.0/native ./build-sensors.sh
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="$HERE/out"
mkdir -p "$OUT"

if [ -z "${OHOS_SDK:-}" ]; then
    for cand in \
        "$HOME/git/octosense/.ohos-tools/sdk/26.0.0/native" \
        "$HOME/git/octosense/.ohos-tools/sdk/20/native" \
        "$HOME/ohos-sdk/native"; do
        if [ -x "$cand/llvm/bin/clang" ]; then
            OHOS_SDK="$cand"
            break
        fi
    done
fi

CLANG="${OHOS_SDK:?Set OHOS_SDK to the OpenHarmony native SDK directory}/llvm/bin/clang"
STRIP="$OHOS_SDK/llvm/bin/llvm-strip"
SYSROOT="$OHOS_SDK/sysroot"

"$CLANG" \
    --target=aarch64-linux-ohos \
    --sysroot="$SYSROOT" \
    -shared -fPIC -O2 -Wall -Wextra \
    -Wl,-soname,libhdi_sensor.z.so \
    "$HERE/dodge_sensor.c" \
    -lm -lhilog_ndk.z \
    -o "$OUT/libhdi_sensor.z.so"

"$STRIP" --strip-unneeded "$OUT/libhdi_sensor.z.so"
ls -lh "$OUT/libhdi_sensor.z.so"
