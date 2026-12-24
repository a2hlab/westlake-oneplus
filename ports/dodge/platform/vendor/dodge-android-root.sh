#!/system/bin/sh
# dodge-android-root: assemble a read-only Android chroot at /vendor/android/system
# so stock SM8750 userspace daemons (adsprpcd, audioadsprpcd) and dodge-audiod
# (Qualcomm AudioReach libagm.so) can run under OpenHarmony without modifying any
# Android partition or factory persist partition.
#
# Base root is Android slot-B system_b mounted read-only (EROFS) at
# /vendor/android/system by dodge-mounts.sh. Bind mounts overlay only its empty
# top-level mountpoints:
#   /vendor /odm    stock read-only vendor_b (with dsp_b/modem_b) and odm_b
#   /dev /proc /sys running system device nodes and procfs/sysfs
#   /apex           2 MiB tmpfs symlinking Android's bootstrap linker64 & bionic
#   /data           16 MiB tmpfs for transient AudioReach delta/memlog & audiod
#
# usage: dodge-android-root.sh up | down | status
export PATH=/system/bin:/vendor/bin
A=/vendor/android
R=$A/system

mounted() { grep -q " $1 " /proc/mounts; }

up() {
    [ -d "$R/system/bin" ] || { echo "dodge-android-root: no Android system at $R"; return 1; }
    mounted "$R/vendor" || mount -o rbind "$A/vendor" "$R/vendor" || return 1
    mounted "$R/odm" || mount -o bind "$A/odm" "$R/odm" || return 1
    mounted "$R/dev" || mount -o rbind /dev "$R/dev" || return 1
    mounted "$R/proc" || mount -t proc proc "$R/proc" || return 1
    mounted "$R/sys" || mount -o rbind /sys "$R/sys" || return 1

    if ! mounted "$R/apex"; then
        mount -t tmpfs -o size=2m,mode=755 tmpfs "$R/apex" || return 1
        mkdir -p "$R/apex/com.android.runtime/bin" "$R/apex/com.android.runtime/lib64/bionic"
        ln -s /system/bin/bootstrap/linker64 "$R/apex/com.android.runtime/bin/linker64"
        for l in libc libdl libdl_android libm; do
            ln -s "/system/lib64/bootstrap/$l.so" "$R/apex/com.android.runtime/lib64/bionic/$l.so"
        done
    fi

    if ! mounted "$R/data"; then
        mount -t tmpfs -o size=16m,mode=771 tmpfs "$R/data" || return 1
        mkdir -p \
            "$R/data/vendor/audio/acdbdata/delta" \
            "$R/data/vendor/audio/memlog" \
            "$R/data/vendor/bluetooth/fw" \
            "$R/data/vendor/ssrdump" \
            "$R/data/local/tmp"
    fi

    if ! mounted "$R/mnt"; then
        mount -t tmpfs -o size=4m,mode=755 tmpfs "$R/mnt" || return 1
        mkdir -p "$R/mnt/vendor/persist/sensors"
    fi
    if [ ! -d "$R/mnt/vendor/persist/sensors/registry" ] && [ -b /dev/block/by-name/persist ]; then
        P=/dev/.dodge-persist-ro
        mkdir -p "$P"
        if mount -t ext4 -o ro,noload /dev/block/by-name/persist "$P" 2> /dev/null; then
            [ -d "$P/sensors" ] && cp -a "$P/sensors/." "$R/mnt/vendor/persist/sensors/" 2> /dev/null || true
            umount "$P" 2> /dev/null || true
        fi
        rmdir "$P" 2> /dev/null || true
    fi

    for bin in dodge-audiod dodge-btd; do
        if [ -x "/vendor/bin/$bin" ]; then
            cp "/vendor/bin/$bin" "$R/data/local/tmp/$bin"
            chmod 0755 "$R/data/local/tmp/$bin"
        fi
    done
    return 0
}

down() {
    for d in mnt data apex; do mounted "$R/$d" && umount "$R/$d"; done
    for d in sys proc dev odm vendor; do mounted "$R/$d" && umount -l "$R/$d"; done
    return 0
}

case "$1" in
up) up ;;
down) down ;;
status) grep " $R/" /proc/mounts | cut -d' ' -f1-3 ;;
*) echo "usage: $0 up | down | status"; exit 1 ;;
esac
