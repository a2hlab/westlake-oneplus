#!/usr/bin/env bash
# Build tetris-camd and its 4 minimal bionic shims with Android NDK r23+.
#
# Usage:
#   NDK_BIN=/path/to/ndk/toolchains/llvm/prebuilt/linux-x86_64/bin ./build.sh
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="${OUT_DIR:-$HERE/out}"
NDK_BIN="${NDK_BIN:?set NDK_BIN to the Android NDK llvm/prebuilt/linux-x86_64/bin directory}"
CC="$NDK_BIN/aarch64-linux-android31-clang"
CXX="$NDK_BIN/aarch64-linux-android31-clang++"
STRIP="$NDK_BIN/llvm-strip"

mkdir -p "$OUT"

"$CC" -shared -fPIC -O2 -Wl,-soname,libmediandk.so \
    -o "$OUT/libmediandk.so" "$HERE/mediandk_stub.c"
"$CC" -shared -fPIC -O2 -Wl,-soname,libmtkperf_client_vendor.so \
    -o "$OUT/libmtkperf_client_vendor.so" "$HERE/mtkperf_stub.c"
"$CC" -shared -fPIC -O2 -Wl,-soname,libvega_face.so \
    -o "$OUT/libvega_face.so" "$HERE/vega_face_stub.c"
"$CXX" -shared -fPIC -O2 -Wl,-soname,libcam_heap_shim.so \
    -o "$OUT/libcam_heap_shim.so" "$HERE/cam_heap_shim.cpp"
"$CXX" -O2 -fPIE -pie -Wall -Wextra -Wno-unused-parameter \
    -I"$HERE/../proto" -ldl -pthread \
    -o "$OUT/tetris-camd" "$HERE/tetris_camd.cpp"

for f in libmediandk.so libmtkperf_client_vendor.so libvega_face.so libcam_heap_shim.so tetris-camd; do
    "$STRIP" --strip-unneeded "$OUT/$f"
done

ls -la "$OUT"
