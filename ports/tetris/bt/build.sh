#!/bin/sh
# Build libbt_vendor.z.so for CMF Phone 1 ("tetris", MT6878 /dev/stpbt).
# Usage: OH_ROOT=/path/to/oh/src ./build.sh
set -e
cd "$(dirname "$0")"
TREE=${OH_ROOT:?set OH_ROOT to the OpenHarmony 7.0 source tree}
CLANG="$TREE/prebuilts/clang/ohos/linux-x86_64/llvm/bin/clang"
STRIP="$TREE/prebuilts/clang/ohos/linux-x86_64/llvm/bin/llvm-strip"
SYSROOT="$TREE/out/fajita/obj/third_party/musl"

CFLAGS="--target=aarch64-linux-ohos --sysroot=$SYSROOT -O2 -g0 -Wall -Wextra -Werror -fno-strict-aliasing -D_GNU_SOURCE"
mkdir -p out

"$CLANG" $CFLAGS -shared -fPIC -o out/libhilog.so -Wl,-soname,libhilog.so hilog_stub.c
"$CLANG" $CFLAGS -shared -fPIC -fvisibility=hidden -pthread \
    -Wl,-soname,libbt_vendor.z.so -Wl,--no-undefined -Wl,-z,relro,-z,now \
    -o out/libbt_vendor.z.so bt_vendor_tetris.c -Lout -lhilog
"$STRIP" --strip-unneeded out/libbt_vendor.z.so
rm -f out/libhilog.so
echo "built out/libbt_vendor.z.so ($(wc -c < out/libbt_vendor.z.so) bytes)"
