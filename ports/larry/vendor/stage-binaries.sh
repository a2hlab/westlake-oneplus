#!/bin/sh
# Copy the built binaries into stage/, where build_vendor.py picks up everything that goes
# into the vendor image.  The repository holds the scripts and configurations of stage/
# only; the binaries come from the builds listed in ../docs/BINARIES.md.
#
#   stage-binaries.sh           copy; stops if a binary has not been built
#   stage-binaries.sh --list    print source -> place in the image, copy nothing
#   stage-binaries.sh --clean   remove the copied binaries from stage/
set -e
cd "$(dirname "$0")"
mode=${1:-copy}
missing=0
put() {  # source (relative to ports/larry)   directory under stage/
    name=${1##*/}
    case "$mode" in
    --list)  printf '%-52s /vendor/%s/%s\n' "$1" "$2" "$name" ;;
    --clean) rm -f "stage/$2/$name" ;;
    copy)
        if [ -f "../$1" ]; then mkdir -p "stage/$2" && cp "../$1" "stage/$2/$name"
        else echo "not built: $1" >&2; missing=1; fi ;;
    *) echo "usage: $0 [--list|--clean]" >&2; exit 2 ;;
    esac
}
# NDK builds (../build-ndk.sh)
put bridge/qcom-daemons/out/pd-mapper    bin
put bridge/qcom-daemons/out/rmtfs        bin
put bridge/qcom-daemons/out/tqftpserv    bin
put bridge/qcom-daemons/out/larry-wlfw   bin
put bridge/qcom-daemons/out/qrtr-lookup  bin
put vendor/out/larry-touchd              bin
put vendor/out/larry-lp                  bin
put vendor/out/larry-reset               bin
put misc/out/larry-clock                 bin
put gnss/out/loc-probe                   bin
put sensors/out/ssc-probe                bin
put telephony/out/at-probe               bin
put telephony/out/qmi-probe              bin
put bt/out/libbt_vendor.z.so             lib64
put gnss/out/vendorGnssAdapter.so        lib64
# the video encoder (../venc/build.sh): the library OpenHarmony's codec service opens by name
put venc/out/libavcenc_ohos.z.so         lib64/passthrough/indirect
# builds against the finished OpenHarmony tree (audio/build_adapter.py, sensors/build_oh.py,
# misc/build_oh.py, and platform/build_composer.py with WORK_DIR = platform/out/composer)
put audio/out/libaudio_render_adapter.z.so   lib64
put audio/out/libaudio_capture_adapter.z.so  lib64
put sensors/out/libhdi_sensor_impl.z.so      lib64
put misc/out/libhdi_vibrator_impl.z.so       lib64
put platform/out/composer/libdisplay_composer_vendor.z.so  lib64
[ "$missing" = 0 ] || { echo "stage/ is incomplete: build the missing binaries first" >&2; exit 1; }
[ "$mode" = copy ] && echo "stage/ holds $(find stage -type f | wc -l | tr -d ' ') files"
exit 0
