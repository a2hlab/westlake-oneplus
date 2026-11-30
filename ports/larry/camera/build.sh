#!/bin/sh
# Builds the Android-side camera programs for the N30 (they run on the phone's bionic,
# inside the Android root directory).  Needs: a clang with the aarch64 Android target (the
# one in DevEco Studio's OpenHarmony SDK will do), the sysroot of an Android NDK (API 29
# libraries), the Android HAL headers (hardware/, system/, cutils/), and three libraries
# copied from the phone to link against.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
LLVM=${LLVM:-/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/native/llvm/bin}
SYS=${ANDROID_SYSROOT:-$here/deps/ndk-sysroot}
INC=${ANDROID_HAL_INCLUDE:-$here/deps/android-include}
LIB=${PHONE_LIB:-$here/deps/phone-lib}
crt=$SYS/usr/lib/aarch64-linux-android/29
flags="--target=aarch64-linux-android29 --sysroot=$SYS -O2 -g0 -fPIE -Wall -Wextra -Wno-unused-parameter -I$INC -I$here/proto"
mkdir -p "$here/out"
"$LLVM/clang++" $flags -std=c++17 -fno-exceptions -fno-rtti -nostdinc++ -c "$here/android/gralloc_shim.cpp" -o "$here/out/gralloc_shim.o"
"$LLVM/clang" $flags -std=gnu11 -c "$here/android/hal_env.c" -o "$here/out/hal_env.o"
# Stand-in libraries.  Each goes over the phone's library of the same name, for the camera
# programs only (larry-camd.sh, and camrun.sh for a test by hand, bind them in a mount
# namespace of their own).
mkdir -p "$here/out/stub"
stub() {
    "$LLVM/clang" --target=aarch64-linux-android29 --sysroot="$SYS" -O2 -fPIC -Wall -Wextra -nostdlib -fuse-ld=lld -shared \
        -Wl,-soname,"$1" "$crt/crtbegin_so.o" "$here/android/$2" -L"$crt" -lc "$crt/crtend_so.o" -o "$here/out/stub/$1"
}
stub libthermalclient.so thermal_stub.c
stub libcvface_api.so cvface_stub.c
stub libcvface_fd_api.so cvface_stub.c
for prog in "$@"; do
    "$LLVM/clang" $flags -std=gnu11 -c "$here/android/$prog.c" -o "$here/out/$prog.o"
    "$LLVM/clang" --target=aarch64-linux-android29 --sysroot="$SYS" -nostdlib -fuse-ld=lld -pie \
        "$crt/crtbegin_dynamic.o" "$here/out/$prog.o" "$here/out/gralloc_shim.o" "$here/out/hal_env.o" \
        -Wl,--export-dynamic-symbol=AServiceManager_getService \
        -L"$LIB" -lgralloccore -lgrallocutils -lcamera_metadata -Wl,--allow-shlib-undefined \
        -L"$crt" -lc -ldl -lm "$crt/crtend_android.o" -o "$here/out/$prog"
    "$LLVM/llvm-readelf" -d "$here/out/$prog" | grep NEEDED | sed 's/.*\[\(.*\)\]/\1/' | xargs echo "$prog needs:"
done

# The OpenHarmony side's test programs: the daemon's client, and the helper that runs a
# program as another user (tools/camhost-test.sh start user).
OHSDK=${OHOS_NDK:-/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/native}
"$OHSDK/llvm/bin/clang" --target=aarch64-linux-ohos --sysroot="$OHSDK/sysroot" -O2 -Wall -Wextra -I"$here/proto" -I"$here/client" \
    -o "$here/out/camd-test" "$here/tools/camd_test.c" "$here/client/camd_client.c"
"$OHSDK/llvm/bin/clang" --target=aarch64-linux-ohos --sysroot="$OHSDK/sysroot" -O2 -Wall -Wextra \
    -o "$here/out/asuser" "$here/tools/asuser.c"
