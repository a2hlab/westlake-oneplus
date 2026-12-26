#!/usr/bin/env bash
# Build OnePlus 15 (infiniti / SM8850) OpenHarmony 7.0 GNSS vendor library
# (vendorGnssAdapter.so) locally using the OpenHarmony native Clang SDK.
#
# Usage:
#   OHOS_NDK=/path/to/ohos-sdk/native bash ports/infiniti/gnss/build-gnss.sh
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
    -Wl,-soname,vendorGnssAdapter.so \
    -Wl,-z,now \
    "$HERE/dodge_gnss_adapter.c" \
    -lhilog_ndk.z \
    -o "$OUT/vendorGnssAdapter.so"

"$STRIP" --strip-unneeded "$OUT/vendorGnssAdapter.so"

echo "=== vendorGnssAdapter.so DT_NEEDED & Exports ==="
"$READELF" -d "$OUT/vendorGnssAdapter.so" | grep -E 'NEEDED|SONAME'
"$READELF" --dyn-syms "$OUT/vendorGnssAdapter.so" | grep GnssVendorInterface
ls -lh "$OUT/vendorGnssAdapter.so"
