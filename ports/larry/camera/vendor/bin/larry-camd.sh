#!/system/bin/sh
# larry-camd.sh: start the camera daemon.  An init service (etc/init/larry_camera.cfg),
# started by larry-bridge.sh once the Android root directory is up.
#
# The daemon, /vendor/bin/larry-camd, is an Android program: it runs the phone's own camera
# library inside the Android root directory (larry-android-root.sh) and hands the pictures
# to OpenHarmony's camera driver host over a socket.  This script gives it what it needs:
#
#  - the camera kernel module, from the phone's vendor_dlkm partition;
#  - a mount namespace of its own, so that nothing mounted below shows anywhere else;
#  - binder devices of its own.  The camera library asks Android's service manager for
#    helper services.  OpenHarmony uses the same kernel binder driver for its own services,
#    so the Android side gets a second binderfs instance that only this namespace sees; the
#    daemon runs the phone's vendor service manager on it (larry-camd --service-manager);
#  - stand-in libraries in place of three of the phone's, in this namespace only -- the
#    phone's files are not touched: libthermalclient.so (there is no thermal daemon to talk
#    to) and libcvface_api.so, libcvface_fd_api.so (SenseTime's face code is left out).
#
# The log is /data/log/larry/larry-camd.log.  CAMD_BIN and CAMD_STUBS point somewhere else
# for a test without a new image.
export PATH=/system/bin:/vendor/bin
R=/vendor/android/system
M=/vendor/android/vendor_dlkm/lib/modules
BIN=${CAMD_BIN:-/vendor/bin/larry-camd}
STUBS=${CAMD_STUBS:-/vendor/lib64/android-camera}

fail() {    # not at once: init starts a service that ends again straight away
    echo "larry-camd.sh: $*"
    sleep 10
    exit 1
}

if [ "$1" != inside ]; then
    dir=/data/log/larry
    log=$dir/larry-camd.log
    mkdir -p $dir
    if [ -f $log ] && [ "$(stat -c %s $log)" -gt 524288 ]; then mv -f $log $log.old; fi
    exec >> $log 2>&1 || exec > /dev/null 2>&1
    echo "--- larry-camd started at uptime $(cut -d' ' -f1 /proc/uptime) s"
    grep -q " $R/data " /proc/mounts || fail "no Android root directory at $R"
    [ -x "$BIN" ] || fail "no daemon at $BIN"
    grep -q '^camera ' /proc/modules || insmod $M/camera.ko || fail "the camera kernel module does not load"
    exec unshare -m /system/bin/sh "$0" inside
fi

mount -o rprivate none / || fail "cannot make the mounts private"
mount -t binder binder $R/dev/binderfs || fail "no binderfs instance"
if [ "$(stat -c %t:%T $R/dev/binderfs/vndbinder)" = "$(stat -c %t:%T /dev/binderfs/vndbinder)" ]; then
    fail "the binder devices are OpenHarmony's"
fi
: > $R/mnt/larry-camd
mount -o bind "$BIN" $R/mnt/larry-camd || fail "cannot put the daemon into the Android root"
for stub in "$STUBS"/*.so; do
    mount -o bind "$stub" "$R/vendor/lib64/${stub##*/}" || fail "cannot put ${stub##*/} in place"
done
# 3028: OpenHarmony's camera_host user, the only one besides root the daemon lets in.
exec chroot $R /system/bin/toybox env LD_LIBRARY_PATH=/odm/lib64:/vendor/lib64/hw:/vendor/lib64:/system/lib64 \
    /mnt/larry-camd --service-manager --uid 3028
