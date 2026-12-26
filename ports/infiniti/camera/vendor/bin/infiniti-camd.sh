#!/system/bin/sh
# infiniti-camd.sh: start OnePlus 15 (infiniti / SM8850) Android camera daemon inside
# a private mount + binderfs namespace so OpenHarmony's binderfs is untouched.
export PATH=/system/bin:/vendor/bin
R=/vendor/android/system
M=/vendor/android/vendor_dlkm/lib/modules
BIN=${CAMD_BIN:-/vendor/bin/infiniti-camd}
STUBS=${CAMD_STUBS:-/vendor/lib64/android-camera}

fail() {
    echo "infiniti-camd.sh: $*"
    sleep 10
    exit 1
}

if [ "$1" != inside ]; then
    dir=/data/log/infiniti
    log=$dir/infiniti-camd.log
    mkdir -p $dir
    if [ -f $log ] && [ "$(stat -c %s $log)" -gt 524288 ]; then mv -f $log $log.old; fi
    exec >> $log 2>&1 || exec > /dev/null 2>&1
    echo "--- infiniti-camd started at uptime $(cut -d' ' -f1 /proc/uptime) s"
    grep -q " $R/data " /proc/mounts || fail "no Android root at $R"
    [ -x "$BIN" ] || fail "no daemon at $BIN"
    for mod in leds-qcom-flash.ko smmu_proxy_dlkm.ko camera.ko camera_extension.ko frpc-adsprpc.ko msm-eva.ko; do
        [ -f "$M/$mod" ] && insmod "$M/$mod" 2> /dev/null || true
    done
    grep -q '^camera ' /proc/modules || fail "cannot load camera.ko"
    exec unshare -m /system/bin/sh "$0" inside
fi

mount -o rprivate none / || fail "cannot make mounts private"
mount -t binder binder $R/dev/binderfs || fail "cannot mount private binderfs"
if [ "$(stat -c %t:%T $R/dev/binderfs/binder)" = "$(stat -c %t:%T /dev/binderfs/binder)" ]; then
    fail "private binderfs matches host binderfs"
fi
: > $R/mnt/infiniti-camd
: > $R/mnt/libinfiniti_binder_env.so
mount -o bind "$BIN" $R/mnt/infiniti-camd || fail "cannot bind infiniti-camd"
mount -o bind "$STUBS/libinfiniti_binder_env.so" $R/mnt/libinfiniti_binder_env.so || fail "cannot bind libinfiniti_binder_env.so"
[ -f "$R/vendor/lib64/libthermalclient.so" ] && mount -o bind "$STUBS/libthermalclient.so" $R/vendor/lib64/libthermalclient.so || true
[ -f "$R/odm/lib64/libcvface_api.so" ] && mount -o bind "$STUBS/libcvface_api.so" $R/odm/lib64/libcvface_api.so || true

# 3028: OpenHarmony camera_host uid (the only non-root client allowed).
exec chroot $R /system/bin/toybox env \
    LD_PRELOAD=/mnt/libinfiniti_binder_env.so:/vendor/lib64/libxml2.so \
    LD_LIBRARY_PATH=/system/lib64:/vendor/lib64:/vendor/lib64/hw:/odm/lib64:/odm/lib64/hw \
    /mnt/infiniti-camd --service-manager --uid 3028
