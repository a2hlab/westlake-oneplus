#!/system/bin/sh
# android-root: make a root directory in which the phone's closed Android vendor programs
# (sensor daemon, camera library) can run under OpenHarmony.  Its base is the compat
# partition: Android's C library, linker and native libraries, with Android's empty root
# directories (larry-mounts.sh mounts it read-only on /vendor/android/system).  Nothing is
# copied or changed in any partition; the pieces an Android process expects are mounted
# over those empty directories:
#
#   /vendor /odm            the phone's vendor and odm partitions
#   /dev /proc /sys         the running system's
#   /apex/com.android.runtime   bionic: Android mounts it from an APEX; the same linker and
#                           C library are under /system as "bootstrap" copies
#   /mnt/vendor/persist     only sensors/: a writable COPY in /data (the real persist
#                           partition is the factory calibration and is never written)
#   /data                   a small tmpfs
#
# usage: android-root.sh up | down | status
export PATH=/system/bin:/vendor/bin
A=/vendor/android
R=$A/system
COPY=/data/vendor/larry/persist

mounted() { grep -q " $1 " /proc/mounts; }

up() {
    [ -d $R/system/bin ] || { echo "no compat partition at $R"; return 1; }
    mounted $R/vendor || mount -o rbind $A/vendor $R/vendor || return 1
    mounted $R/odm || mount -o bind $A/odm $R/odm || return 1
    mounted $R/dev || mount -o rbind /dev $R/dev || return 1
    mounted $R/proc || mount -t proc proc $R/proc || return 1
    mounted $R/sys || mount -o rbind /sys $R/sys || return 1
    if ! mounted $R/apex; then
        mount -t tmpfs -o size=1m,mode=755 tmpfs $R/apex || return 1
        mkdir -p $R/apex/com.android.runtime/bin $R/apex/com.android.runtime/lib64/bionic
        ln -s /system/bin/bootstrap/linker64 $R/apex/com.android.runtime/bin/linker64
        for l in libc libdl libdl_android libm; do
            ln -s /system/lib64/bootstrap/$l.so $R/apex/com.android.runtime/lib64/bionic/$l.so
        done
    fi
    if ! mounted $R/data; then
        mount -t tmpfs -o size=16m,mode=771 tmpfs $R/data || return 1
        mkdir -p $R/data/vendor/sensors $R/data/vendor/tombstones $R/data/local/tmp
    fi
    if ! mounted $R/mnt; then
        mount -t tmpfs -o size=1m,mode=755 tmpfs $R/mnt || return 1
        mkdir -p $R/mnt/vendor/persist/sensors
    fi
    if [ ! -d $COPY/sensors/registry ]; then      # first time: copy the sensor registry
        P=/dev/.larry-persist
        mkdir -p $P $COPY
        mount -t ext4 -o ro,noload /dev/block/by-name/persist $P || return 1
        cp -a $P/sensors $COPY/ && sync
        umount $P
        [ -d $COPY/sensors/registry ] || { echo "copying the sensor registry failed"; return 1; }
    fi
    mounted $R/mnt/vendor/persist/sensors || mount -o bind $COPY/sensors $R/mnt/vendor/persist/sensors || return 1
    echo "android root ready at $R"
}

down() {
    for d in mnt/vendor/persist/sensors mnt data apex; do mounted $R/$d && umount $R/$d; done
    for d in sys proc dev odm vendor; do mounted $R/$d && umount -l $R/$d; done
    echo "android root taken down"
}

case "$1" in
up) up ;;
down) down ;;
status) grep " $R/" /proc/mounts | cut -d' ' -f1-3 ;;
*) echo "usage: $0 up | down | status"; exit 1 ;;
esac
