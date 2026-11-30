#!/bin/sh
# Build every part of the N30 port that needs only an OpenHarmony NDK: the per-area build
# scripts, then the single-file tools with the command lines they were built with during
# the port.  Everything lands in <area>/out/ (git-ignored); nothing is installed.
#
#   OHOS_NDK    an OpenHarmony native SDK directory (the one with llvm/ and sysroot/)
#   OH_ROOT     the OpenHarmony source tree: only two things are read from it,
#               device/soc/qualcomm/sm8150/systemability (Qualcomm daemons, or QCOM_SRC) and
#               drivers/peripheral/location/gnss/hdi_service (one header, or GNSS_HDI_INCLUDE)
#   KERNEL_SRC  the phone's kernel source (drivers/net/wireless/ath/ath10k, or ATH10K_SRC)
#
# Not built here, because they compile against the finished OpenHarmony build (out/fajita):
#   audio/build_adapter.py  sensors/build_oh.py  misc/build_oh.py  bt/ohtest/build_ohtest.py
#   platform/build_composer.py
# and gpu/build-gpu.sh (Mesa).  The cameras have builds of their own: camera/build.sh (it
# compiles for Android), camera/vdi/build_vdi.py, camera/tools/build_ohcam.py.  So has the
# video encoder, venc/build.sh: it needs the NDK and two header directories, one of the
# kernel source and one of the OpenHarmony tree.  system/c_utils/build_utils.py rebuilds one
# library of the system image where the OpenHarmony build is (its small probe of the kernel,
# faccprobe, is built here).
# docs/BINARIES.md lists what each build makes and where it goes.
#
# Optional: tools/out/jpgstat (numbers about a JPEG file) reads JPEG with the phone's own
# libturbojpeg and is built when both of these are set:
#   JPEG_INCLUDE  a directory with jpeglib.h, jmorecfg.h, jerror.h and jconfig.h (the tree's
#                 out/fajita/gen/third_party/libjpeg-turbo/libjpeg-turbo-*/src has all four)
#   JPEG_LIB      a copy of the phone's /system/lib64/chipset-sdk/libturbojpeg.z.so
#
# usage: OHOS_NDK=... OH_ROOT=... KERNEL_SRC=... ./build-ndk.sh
set -e
cd "$(dirname "$0")"
SDK=${OHOS_NDK:?set OHOS_NDK to an OpenHarmony native SDK directory (the one with llvm/ and sysroot/)}
Q=${QCOM_SRC:-${OH_ROOT:+$OH_ROOT/device/soc/qualcomm/sm8150/systemability}}
[ -f "$Q/qrtr/lib/qrtr.c" ] || { echo "no qrtr sources in '$Q': set OH_ROOT or QCOM_SRC" >&2; exit 1; }
export OHOS_NDK

sh bridge/qcom-daemons/build.sh > /dev/null
sh bt/build.sh
sh gnss/build.sh > /dev/null
sh misc/build_ndk.sh > /dev/null
sh gpu/tests/build-tests.sh > /dev/null

cc() { "$SDK/llvm/bin/clang" --target=aarch64-linux-ohos --sysroot="$SDK/sysroot" -O2 -Wall "$@"; }
QRTR="-include bridge/qcom-daemons/shim.h -I$Q/qrtr/lib -I$Q/qrtr/src -fmacro-prefix-map=$Q/="
QRTR_SRC="$Q/qrtr/lib/qrtr.c $Q/qrtr/lib/qmi.c $Q/qrtr/lib/logging.c"
mkdir -p vendor/out telephony/out sensors/out tools/out audio/out system/c_utils/out
cc -Wextra -o vendor/out/larry-touchd vendor/src/larry-touchd.c
cc -Wextra -Iplatform -o vendor/out/larry-lp vendor/src/larry-lp.c
cc -Wextra -o vendor/out/larry-reset vendor/src/larry-reset.c
cc -o telephony/out/at-probe telephony/at-probe.c
cc $QRTR -o telephony/out/qmi-probe telephony/qmi-probe.c $QRTR_SRC
cc $QRTR -o sensors/out/ssc-probe sensors/ssc-probe.c $QRTR_SRC -lm
cc -o sensors/out/sensor-client sensors/sensor-client.c -lohsensor
cc -o tools/out/fbdump tools/fbdump.c
cc -o tools/out/kgsl_probe tools/kgsl_probe.c
cc -o tools/out/fbpaint tools/fbpaint.c
cc -o tools/out/fbstat tools/fbstat.c
cc -Wextra -o tools/out/fbglyph tools/fbglyph.c
cc -Wextra -o system/c_utils/out/faccprobe system/c_utils/faccprobe.c
if [ -n "${JPEG_INCLUDE:-}" ] && [ -n "${JPEG_LIB:-}" ]; then
    cc -Wextra -I"$JPEG_INCLUDE" -o tools/out/jpgstat tools/jpgstat.c "$JPEG_LIB"
fi
cc -o audio/out/ohplay audio/test/ohplay.c -lohaudio -lm
"$SDK/llvm/bin/llvm-strip" telephony/out/at-probe telephony/out/qmi-probe sensors/out/ssc-probe
python3 misc/tests/mkkeys.py > /dev/null
ls -l bridge/qcom-daemons/out bt/out gnss/out misc/out vendor/out telephony/out sensors/out tools/out audio/out \
    system/c_utils/out \
    | grep -v -e '^total' -e '^d' -e '^$'
