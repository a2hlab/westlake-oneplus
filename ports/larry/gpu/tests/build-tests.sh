#!/bin/sh
# Build the phone test programs with an OpenHarmony NDK ($OHOS_NDK) and (with "push")
# send them to /data/local/tmp/gpu on the phone.
#   build-tests.sh [push]
set -e
cd "$(dirname "$0")"
SDK=${SDK:-${OHOS_NDK:?set OHOS_NDK to an OpenHarmony native SDK directory (the one with llvm/ and sysroot/)}}
HDC=${HDC:-hdc}
mkdir -p bin
for t in vk_probe egl_offscreen dmabuf_window window_surface partial_update shared_ctx kgsl_memflags as_user; do
    [ -f "$t.c" ] || continue
    extra=
    # the consumer surface and native window come from the NDK; EGL/GLES never do
    case "$t" in window_surface|partial_update) extra="-lnative_image -lnative_window" ;; esac
    "$SDK/llvm/bin/clang" --target=aarch64-linux-ohos --sysroot="$SDK/sysroot" \
        -O2 -Wall -Wno-unused-function -o "bin/$t" "$t.c" $extra
    echo "built bin/$t"
done
# heap tracer for LD_PRELOAD (see leaktrace.c); frame records are what it walks
"$SDK/llvm/bin/clang" --target=aarch64-linux-ohos --sysroot="$SDK/sysroot" \
    -O1 -fno-omit-frame-pointer -fPIC -shared -Wall -o bin/libleaktrace.so leaktrace.c
echo "built bin/libleaktrace.so"
if [ "${1:-}" = push ]; then
    : "${SERIAL:?set SERIAL to the serial number of the phone, as hdc list targets shows it}"
    for f in bin/* gpu-env.sh; do
        "$HDC" -t "$SERIAL" file send "$f" "/data/local/tmp/gpu/$(basename "$f")" | tail -1
    done
    "$HDC" -t "$SERIAL" shell "chmod 755 /data/local/tmp/gpu/*"
fi
