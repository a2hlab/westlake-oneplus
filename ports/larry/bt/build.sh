#!/bin/sh
# Builds the Bluetooth pieces for the OnePlus Nord N30 5G ("larry") with the OpenHarmony NDK:
#   out/larry-bttool        test tool (static, runs from /data/local/tmp/bt on the phone)
#   out/runas               test helper: start a program with a service's uid, gid and capabilities
#   out/libbt_vendor.z.so   OpenHarmony Bluetooth vendor library, for the image (/vendor/lib64/)
# Usage: OHOS_NDK=/path/to/native ./build.sh
# (ohtest/larry-btohtest, the client of OpenHarmony's Bluetooth framework, needs the OpenHarmony
#  tree: it is built on the host that has it, see ohtest/build_ohtest.py)
set -e
cd "$(dirname "$0")"
SDK=${OHOS_NDK:?set OHOS_NDK to an OpenHarmony native SDK directory (the one with llvm/ and sysroot/)}
CC="$SDK/llvm/bin/clang"
CFLAGS="--target=aarch64-linux-ohos --sysroot=$SDK/sysroot -O2 -g0 -Wall -Wextra -Werror -fno-strict-aliasing -D_GNU_SOURCE"
COMMON="src/uart.c src/hci.c src/wcn3988.c src/qmi_dms.c src/bdaddr.c"
mkdir -p out

"$CC" $CFLAGS -DWCN_DEBUG_NVM -static -o out/larry-bttool src/larry-bttool.c $COMMON
echo "built out/larry-bttool"
"$CC" $CFLAGS -static -o out/runas src/runas.c

if [ -f src/bt_vendor_larry.c ]; then
    # libhilog.so is the phone's own (/system/lib64/libhilog.so): link against a stub with the one
    # symbol we use, so that the build needs no OpenHarmony tree.
    "$CC" $CFLAGS -shared -fPIC -o out/libhilog.so -Wl,-soname,libhilog.so src/hilog_stub.c
    "$CC" $CFLAGS -shared -fPIC -fvisibility=hidden -pthread -Wl,-soname,libbt_vendor.z.so -Wl,--no-undefined \
        -Wl,-z,relro,-z,now -o out/libbt_vendor.z.so src/bt_vendor_larry.c $COMMON -Lout -lhilog
    "$SDK/llvm/bin/llvm-strip" --strip-unneeded out/libbt_vendor.z.so
    echo "built out/libbt_vendor.z.so"
fi
