#!/bin/sh
# Build the single-file tools of this directory that run on the phone, with an OpenHarmony
# NDK and the command lines they were built with during the N30 port.  They land in out/
# beside this script (git-ignored); nothing is installed.
#
#   OHOS_NDK      an OpenHarmony native SDK directory (the one with llvm/ and sysroot/)
#
# Optional: out/jpgstat (numbers about a JPEG file) reads JPEG with the phone's own
# libturbojpeg and is built when both of these are set:
#   JPEG_INCLUDE  a directory with jpeglib.h, jmorecfg.h, jerror.h and jconfig.h (an
#                 OpenHarmony tree's out/<product>/gen/third_party/libjpeg-turbo/libjpeg-turbo-*/src
#                 has all four)
#   JPEG_LIB      a copy of the phone's /system/lib64/chipset-sdk/libturbojpeg.z.so
#
# usage: OHOS_NDK=... common/tools/build.sh        (from any directory; relative paths in the
#        variables above are taken from where it is called)
set -e
here=$(dirname "$0")
SDK=${OHOS_NDK:?set OHOS_NDK to an OpenHarmony native SDK directory (the one with llvm/ and sysroot/)}
cc() { "$SDK/llvm/bin/clang" --target=aarch64-linux-ohos --sysroot="$SDK/sysroot" -O2 -Wall "$@"; }
mkdir -p "$here/out"
cc -o "$here/out/fbdump" "$here/fbdump.c"
cc -o "$here/out/fbpaint" "$here/fbpaint.c"
cc -o "$here/out/fbstat" "$here/fbstat.c"
cc -Wextra -o "$here/out/fbglyph" "$here/fbglyph.c"
if [ -n "${JPEG_INCLUDE:-}" ] && [ -n "${JPEG_LIB:-}" ]; then
    cc -Wextra -I"$JPEG_INCLUDE" -o "$here/out/jpgstat" "$here/jpgstat.c" "$JPEG_LIB"
fi
