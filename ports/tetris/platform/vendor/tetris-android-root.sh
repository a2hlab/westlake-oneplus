#!/system/bin/sh
# tetris-android-root: assemble a read-only Android chroot at /vendor/android/system
# for stock MT6878 userspace daemons without modifying Android or factory calibration partitions.
export PATH=/system/bin:/vendor/bin
A=/vendor/android
R=$A/system

mounted() { grep -q " $1 " /proc/mounts; }

up() {
    [ -d "$R/system/bin" ] || { echo "tetris-android-root: no Android system at $R"; return 1; }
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
        mount -t tmpfs -o size=32m,mode=771 tmpfs "$R/data" || return 1
        mkdir -p \
            "$R/data/vendor/audiohal" \
            "$R/data/vendor/connsyslog/bt" \
            "$R/data/vendor/connsyslog/wifi" \
            "$R/data/vendor/connsyslog/gps" \
            "$R/data/vendor/wifi/wpa/sockets" \
            "$R/data/vendor/gps" \
            "$R/data/vendor/camera" \
            "$R/data/local/tmp"
    fi

    if ! mounted "$R/mnt"; then
        mount -t tmpfs -o size=32m,mode=755 tmpfs "$R/mnt" || return 1
        mkdir -p "$R/mnt/vendor/nvdata" "$R/mnt/vendor/nvcfg" "$R/mnt/vendor/persist"
    fi

    # Copy MediaTek calibration data read-only into tmpfs (never write to UFS calibration partitions).
    for pair in "nvdata:nvdata" "nvcfg:nvcfg" "persist:persist"; do
        part="${pair%%:*}"
        dst="$R/mnt/vendor/${pair##*:}"
        if [ -z "$(ls -A "$dst" 2> /dev/null)" ] && [ -b "/dev/block/by-name/$part" ]; then
            P="/dev/.tetris-$part-ro"
            mkdir -p "$P"
            if mount -t ext4 -o ro,noload "/dev/block/by-name/$part" "$P" 2> /dev/null; then
                cp -a "$P/." "$dst/" 2> /dev/null || true
                umount "$P" 2> /dev/null || true
            fi
            rmdir "$P" 2> /dev/null || true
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
