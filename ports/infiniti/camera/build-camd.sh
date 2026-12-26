#!/usr/bin/env bash
# Build OnePlus 15 (infiniti / SM8850) Android-side camera binaries and stand-in
# stubs using only the OpenHarmony native Clang SDK + stock phone bionic/vendor
# shared libraries (zero Android NDK required).
#
# Usage:
#   OHOS_NDK=/path/to/ohos-sdk/native \
#   BIONIC_LIB_DIR=/path/to/bionic-and-vendor-cam-libs \
#   ./build-camd.sh [camprobe] [infiniti-camd]
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="$HERE/out"
mkdir -p "$OUT/stub"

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
if [[ -z "${BIONIC_LIB_DIR:-}" ]]; then
    echo "error: set BIONIC_LIB_DIR to directory containing libc.so libdl.so libgralloccore.so libgrallocutils.so libcamera_metadata.so" >&2
    exit 1
fi

CC="$SDK/llvm/bin/clang"
CXX="$SDK/llvm/bin/clang++"
STRIP="$SDK/llvm/bin/llvm-strip"
READELF="$SDK/llvm/bin/llvm-readelf"

for req in libc.so libdl.so libgralloccore.so libgrallocutils.so libcamera_metadata.so; do
    if [[ ! -e "$BIONIC_LIB_DIR/$req" ]]; then
        echo "error: missing $BIONIC_LIB_DIR/$req" >&2
        exit 1
    fi
done

CFLAGS=(--target=aarch64-linux-android35 -O2 -g0 -fPIE -Wall -Wextra -Wno-unused-parameter -I"$HERE/android" -I"$HERE/proto")
CXXFLAGS=("${CFLAGS[@]}" -std=c++17 -fno-exceptions -fno-rtti -nostdinc++)

"$CXX" "${CXXFLAGS[@]}" -c "$HERE/android/gralloc_shim.cpp" -o "$OUT/gralloc_shim.o"
"$CC" "${CFLAGS[@]}" -std=gnu11 -c "$HERE/android/hal_env.c" -o "$OUT/hal_env.o"

build_stub() {
    local soname="$1" src="$2"
    "$CC" --target=aarch64-linux-android35 -O2 -fPIC -Wall -Wextra \
        -nostdlib -fuse-ld=lld -shared \
        -Wl,-soname,"$soname" \
        "$HERE/android/$src" -L"$BIONIC_LIB_DIR" -lc -ldl \
        -o "$OUT/stub/$soname"
    "$STRIP" --strip-unneeded "$OUT/stub/$soname"
}

build_stub libthermalclient.so thermal_stub.c
build_stub libcvface_api.so cvface_stub.c
build_stub libinfiniti_binder_env.so binder_env_stub.c

targets=("$@")
if [[ ${#targets[@]} -eq 0 ]]; then
    targets=(camprobe infiniti-camd)
fi

for prog in "${targets[@]}"; do
    src_name="${prog//-/_}.c"
    if [[ "$prog" == "infiniti-camd" ]]; then
        src_name="dodge_camd.c"
    fi
    src="$HERE/android/$src_name"
    [[ -f "$src" ]] || { echo "error: missing $src" >&2; exit 1; }
    "$CC" "${CFLAGS[@]}" -std=gnu11 -c "$src" -o "$OUT/$prog.o"
    "$CC" --target=aarch64-linux-android35 -nostdlib -fuse-ld=lld -pie \
        -Wl,--dynamic-linker=/system/bin/linker64 \
        -Wl,--export-dynamic-symbol=AServiceManager_getService \
        -Wl,--export-dynamic-symbol=AServiceManager_waitForService \
        -Wl,--allow-shlib-undefined \
        "$OUT/$prog.o" "$OUT/gralloc_shim.o" "$OUT/hal_env.o" \
        -L"$BIONIC_LIB_DIR" -lgralloccore -lgrallocutils -lcamera_metadata -lc -ldl \
        -o "$OUT/$prog"
    "$STRIP" --strip-unneeded "$OUT/$prog"
    echo "=== $prog DT_NEEDED ==="
    "$READELF" -d "$OUT/$prog" | grep -E "NEEDED|INTERP" || true
done

# Also build OHOS-side camd-test (runs natively under OpenHarmony musl libc)
"$CC" --target=aarch64-linux-ohos --sysroot="$SDK/sysroot" -O2 -Wall -Wextra \
    -I"$HERE/proto" -I"$HERE/client" \
    "$HERE/tools/camd_test.c" "$HERE/client/camd_client.c" \
    -lpthread -o "$OUT/camd-test"
"$STRIP" --strip-unneeded "$OUT/camd-test"

ls -lh "$OUT" "$OUT/stub"
