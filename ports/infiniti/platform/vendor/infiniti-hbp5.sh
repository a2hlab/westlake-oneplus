#!/system/bin/sh
# infiniti-hbp5.sh: start OnePlus 15 (infiniti / SM8850) OPLUS HBP5 host-based
# touch daemon in an isolated mount/binderfs namespace with libinfiniti_hbp_shim.so
# (0% idle CPU, zero interaction with OpenHarmony's binderfs).
export PATH=/system/bin:/vendor/bin
R=/vendor/android/system

if [ "$1" != inside ]; then
    n=0
    while ! grep -q " $R/data " /proc/mounts && [ "$n" -lt 100 ]; do
        n=$((n + 1))
        sleep 0.1
    done
    [ -x "$R/odm/bin/hw/vendor-oplus-hardware-touch-V2-hbp5-service" ] || exit 1
    exec unshare -m /system/bin/sh "$0" inside
fi

mount -o rprivate none / || exit 1
mount -t binder binder "$R/dev/binderfs" || exit 1
exec chroot "$R" /system/bin/toybox env \
    LD_PRELOAD=/data/local/tmp/libinfiniti_hbp_shim.so \
    LD_LIBRARY_PATH=/system/lib64:/vendor/lib64:/odm/lib64 \
    /odm/bin/hw/vendor-oplus-hardware-touch-V2-hbp5-service
