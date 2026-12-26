#!/usr/bin/env bash
# Build OnePlus 15 (infiniti / SM8850) Bluetooth bridge daemon (infiniti-btd) and
# OpenHarmony HCI vendor library (libbt_vendor.z.so) locally with the OHOS native LLVM SDK.
#
# Usage:
#   BIONIC_LIBS=/path/to/bionic_libs OHOS_SDK=/path/to/sdk/26.0.0/native ./build-bt.sh
#
# BIONIC_LIBS must contain Android slot-A libc.so and libdl.so extracted from
# the device's /vendor/android/system/system/lib64/bootstrap/.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="$HERE/out"
mkdir -p "$OUT"

if [ -z "${OHOS_SDK:-}" ]; then
    for cand in \
        "$HERE/../../../../.ohos-tools/sdk/26.0.0/native" \
        "$HOME/.ohos-tools/sdk/26.0.0/native" \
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

# 1. Build libbt_vendor.z.so (OpenHarmony musl shared library for blue_host)
"$CLANG" \
    --target=aarch64-linux-ohos \
    --sysroot="$SYSROOT" \
    -shared -fPIC -O2 -Wall -Wextra \
    -Wl,-soname,libbt_vendor.z.so \
    -I"$HERE" \
    "$HERE/dodge_bt_vendor.c" \
    -lhilog_ndk.z \
    -o "$OUT/libbt_vendor.z.so"
"$STRIP" --strip-unneeded "$OUT/libbt_vendor.z.so"

# 2. Build dodge-btd (Android bionic PIE daemon for /vendor/android/system chroot)
if [ -n "${BIONIC_LIBS:-}" ] && [ -f "$BIONIC_LIBS/libc.so" ] && [ -f "$BIONIC_LIBS/libdl.so" ]; then
    "$CLANG" \
        --target=aarch64-linux-android34 \
        -fuse-ld=lld \
        -fPIE -pie -nostdlib -O2 -Wall -Wextra \
        -Wl,--dynamic-linker=/system/bin/bootstrap/linker64 \
        -Wl,--export-dynamic \
        -Wl,--version-script="$HERE/dodge-btd.map" \
        -Wl,-rpath=/system/lib64:/vendor/lib64:/vendor/lib64/hw:/odm/lib64 \
        -I"$HERE" \
        -L"$BIONIC_LIBS" \
        "$HERE/dodge-btd.c" \
        -lc -ldl \
        -o "$OUT/infiniti-btd"
    "$STRIP" --strip-unneeded "$OUT/infiniti-btd"
else
    echo "NOTE: BIONIC_LIBS not set or missing libc.so/libdl.so; skipped infiniti-btd" >&2
fi

ls -lh "$OUT"/
