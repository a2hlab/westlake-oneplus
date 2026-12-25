#!/system/bin/sh
# dodge-camd.sh: start OnePlus 13 (dodge / SM8750) Android camera daemon inside
# a private mount + binderfs namespace so OpenHarmony's binderfs is untouched.
#
# Loaded kernel modules (from stock vendor_dlkm_b):
#   camera.ko, camera_extension.ko, msm-eva.ko (/dev/cvp)
#
# Stand-in libraries mounted ONLY inside this private mount namespace:
#   /mnt/libdodge_binder_env.so       (build.prop properties + binderfs/VINTF/OLooper guards)
#   /vendor/lib64/libthermalclient.so (no Android thermal daemon)
#   /odm/lib64/libcvface_api.so       (OPLUS/SenseTime face shim)
#
# Log: /data/log/dodge/dodge-camd.log
# Overrides for staging tests: CAMD_BIN, CAMD_STUBS
export PATH=/system/bin:/vendor/bin
R=/vendor/android/system
M=/vendor/android/vendor_dlkm/lib/modules
BIN=${CAMD_BIN:-/vendor/bin/dodge-camd}
STUBS=${CAMD_STUBS:-/vendor/lib64/android-camera}

fail() {
    echo "dodge-camd.sh: $*"
    sleep 10
    exit 1
}

if [ "$1" != inside ]; then
    dir=/data/log/dodge
    log=$dir/dodge-camd.log
    mkdir -p $dir
    if [ -f $log ] && [ "$(stat -c %s $log)" -gt 524288 ]; then mv -f $log $log.old; fi
    exec >> $log 2>&1 || exec > /dev/null 2>&1
    echo "--- dodge-camd started at uptime $(cut -d' ' -f1 /proc/uptime) s"
    grep -q " $R/data " /proc/mounts || fail "no Android root at $R"
    [ -x "$BIN" ] || fail "no daemon at $BIN"
    grep -q '^camera ' /proc/modules || insmod "$M/camera.ko" || fail "cannot load camera.ko"
    grep -q '^camera_extension ' /proc/modules || insmod "$M/camera_extension.ko" || fail "cannot load camera_extension.ko"
    grep -q '^msm_eva ' /proc/modules || insmod "$M/msm-eva.ko" || fail "cannot load msm-eva.ko"
    exec unshare -m /system/bin/sh "$0" inside
fi

mount -o rprivate none / || fail "cannot make mounts private"
mount -t binder binder $R/dev/binderfs || fail "cannot mount private binderfs"
if [ "$(stat -c %t:%T $R/dev/binderfs/binder)" = "$(stat -c %t:%T /dev/binderfs/binder)" ]; then
    fail "private binderfs matches host binderfs"
fi
: > $R/mnt/dodge-camd
: > $R/mnt/libdodge_binder_env.so
mount -o bind "$BIN" $R/mnt/dodge-camd || fail "cannot bind dodge-camd"
mount -o bind "$STUBS/libdodge_binder_env.so" $R/mnt/libdodge_binder_env.so || fail "cannot bind libdodge_binder_env.so"
mount -o bind "$STUBS/libthermalclient.so" $R/vendor/lib64/libthermalclient.so || fail "cannot bind libthermalclient.so"
mount -o bind "$STUBS/libcvface_api.so" $R/odm/lib64/libcvface_api.so || fail "cannot bind libcvface_api.so"

# 3028: OpenHarmony camera_host uid (the only non-root client allowed).
exec chroot $R /system/bin/toybox env \
    LD_PRELOAD=/mnt/libdodge_binder_env.so:/vendor/lib64/libxml2.so \
    LD_LIBRARY_PATH=/system/lib64:/vendor/lib64:/vendor/lib64/hw:/odm/lib64:/odm/lib64/hw \
    /mnt/dodge-camd --service-manager --uid 3028
