#!/usr/bin/env bash
# Build OnePlus 15 (infiniti / SM8850) AudioReach daemon and OpenHarmony 7.0 audio
# adapters using only the OpenHarmony native Clang SDK + stock bionic/vendor
# shared libraries pulled from the phone (no Android NDK or full OH tree needed).
#
# Usage:
#   OHOS_NDK=/path/to/ohos-sdk/native \
#   BIONIC_LIB_DIR=/path/to/dir-with-libc-libdl-libagm-libagmmixer-libtinyalsa \
#   ./build-audio.sh
#
# Outputs under ports/infiniti/audio/out/:
#   infiniti-audiod              -> /vendor/bin/infiniti-audiod (runs in Android chroot)
#   libaudio_render_adapter.z.so -> /vendor/lib64/libaudio_render_adapter.z.so
#   libaudio_capture_adapter.z.so-> /vendor/lib64/libaudio_capture_adapter.z.so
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
READELF="$SDK/llvm/bin/llvm-readelf"

# 1. OpenHarmony 7.0 audio render & capture adapters (musl/OHOS aarch64)
OH_FLAGS=(
    --target=aarch64-linux-ohos
    --sysroot="$SDK/sysroot"
    -fuse-ld=lld
    -shared -fPIC -O2 -Wall -Wextra
)

"$CC" "${OH_FLAGS[@]}" \
    -Wl,-soname,libaudio_render_adapter.z.so \
    "$HERE/dodge_audio_render.c" \
    -o "$OUT/libaudio_render_adapter.z.so"
"$STRIP" --strip-unneeded "$OUT/libaudio_render_adapter.z.so"

"$CC" "${OH_FLAGS[@]}" \
    -Wl,-soname,libaudio_capture_adapter.z.so \
    "$HERE/dodge_audio_capture.c" \
    -o "$OUT/libaudio_capture_adapter.z.so"
"$STRIP" --strip-unneeded "$OUT/libaudio_capture_adapter.z.so"

# 2. Android bionic AudioReach daemon (libagm.so FIRST in DT_NEEDED!)
if [[ -n "${BIONIC_LIB_DIR:-}" ]]; then
    for req in libc.so libdl.so libagm.so libagmmixer.so libtinyalsa.so; do
        if [[ ! -e "$BIONIC_LIB_DIR/$req" ]]; then
            echo "error: missing $BIONIC_LIB_DIR/$req" >&2
            exit 1
        fi
    done
    "$CC" --target=aarch64-linux-android35 \
        -fuse-ld=lld -nostdlib -fPIE -pie -O2 -Wall -Wextra \
        -Wl,--dynamic-linker=/system/bin/linker64 \
        -Wl,--no-as-needed \
        -L"$BIONIC_LIB_DIR" \
        "$HERE/dodge-audiod.c" \
        -lagm -lagmmixer -ltinyalsa -lc -ldl \
        -o "$OUT/infiniti-audiod"
    "$STRIP" --strip-unneeded "$OUT/infiniti-audiod"

    echo "=== infiniti-audiod DT_NEEDED (libagm.so MUST be first) ==="
    "$READELF" -d "$OUT/infiniti-audiod" | grep -E "NEEDED|INTERP" || true
else
    echo "note: BIONIC_LIB_DIR not set; skipped infiniti-audiod build"
fi

ls -lh "$OUT"
