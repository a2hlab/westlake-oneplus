#!/bin/sh
# Builds the hardware video encoder client (larry_venc.c) and what stands on it:
#
#   out/libavcenc_ohos.z.so   the library OpenHarmony's codec service opens for H.264
#                             (vendor image: lib64/passthrough/indirect/)
#   out/venc-probe            encodes test patterns straight on the device node
#   out/avcenc-test           drives libavcenc_ohos.z.so the way the codec service does
#   out/oh-venc-test          encodes through OpenHarmony's public codec interface
#   out/mp4stat               tracks, sample counts and H.264 unit types of an MP4 file
#
# The camera driver compiles larry_venc.c in as well (../camera/vdi/build_vdi.py).
#
# Three things have to be named, none of them is copied here:
#   OHOS_SDK    the "native" directory of an OpenHarmony SDK (compiler and sysroot)
#   KERNEL_SRC  the phone's kernel source: two interface headers of its video driver,
#               techpack/video/include/uapi/vidc/media/msm_vidc_utils.h and msm_media_info.h
#   OH_SRC      the OpenHarmony source tree: the header that describes the interface of the
#               encoder library, foundation/multimedia/av_codec/services/engine/codec/video/
#               avcencoder/AvcEnc_Typedef.h
set -eu
here=$(cd "$(dirname "$0")" && pwd)
: "${OHOS_SDK:?name the native directory of an OpenHarmony SDK}"
: "${KERNEL_SRC:?name the kernel source tree}"
: "${OH_SRC:?name the OpenHarmony source tree}"
vidc=$KERNEL_SRC/techpack/video/include/uapi/vidc
avc=$OH_SRC/foundation/multimedia/av_codec/services/engine/codec/video/avcencoder
[ -f "$vidc/media/msm_vidc_utils.h" ] || { echo "no media/msm_vidc_utils.h under $vidc" >&2; exit 1; }
[ -f "$avc/AvcEnc_Typedef.h" ] || { echo "no AvcEnc_Typedef.h under $avc" >&2; exit 1; }
cd "$here"
mkdir -p out
cc() { "$OHOS_SDK/llvm/bin/clang" --target=aarch64-linux-ohos --sysroot="$OHOS_SDK/sysroot" -O2 -Wall -Wextra "$@"; }
# The kernel headers define a few names twice over the C library's; nothing here uses them.
cc -Wno-macro-redefined -I"$vidc" -I"$avc" -fPIC -fvisibility=hidden -shared -Wl,-soname,libavcenc_ohos.z.so \
   -Wl,--no-undefined -o out/libavcenc_ohos.z.so avcenc_ohos.c larry_venc.c
cc -Wno-macro-redefined -I"$vidc" -o out/venc-probe venc-probe.c larry_venc.c
cc -I"$avc" -o out/avcenc-test avcenc-test.c
cc -o out/oh-venc-test oh-venc-test.c -lnative_media_venc -lnative_media_codecbase -lnative_media_core \
   -lnative_window -lnative_buffer
cc -o out/mp4stat mp4stat.c
ls -l out | sed -E 's/^([^ ]+ +){4}//'
