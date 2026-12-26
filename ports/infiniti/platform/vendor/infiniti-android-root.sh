#!/system/bin/sh
# infiniti-android-root: assemble a read-only Android chroot at /vendor/android/system
# for stock SM8850 userspace daemons without modifying Android or factory persist.
export PATH=/system/bin:/vendor/bin
A=/vendor/android
R=$A/system

mounted() { grep -q " $1 " /proc/mounts; }

up() {
    [ -d "$R/system/bin" ] || { echo "infiniti-android-root: no Android system at $R"; return 1; }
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
        mount -t tmpfs -o size=24m,mode=771 tmpfs "$R/data" || return 1
        mkdir -p \
            "$R/data/vendor/audio/acdbdata/delta" \
            "$R/data/vendor/audio/memlog" \
            "$R/data/vendor/bluetooth/fw" \
            "$R/data/vendor/camera" \
            "$R/data/vendor/ssrdump" \
            "$R/data/vendor/tombstones/rfs/modem" \
            "$R/data/vendor/tombstones/rfs/lpass" \
            "$R/data/vendor/tombstones/rfs/cdsp" \
            "$R/data/vendor/olog" \
            "$R/data/vendor/omcf" \
            "$R/data/vendor/pddump" \
            "$R/data/vendor/touch/log" \
            "$R/data/vendor/touch/test" \
            "$R/data/vendor/touch/record" \
            "$R/data/vendor/touch/simulate" \
            "$R/data/vendor/touch/upload" \
            "$R/data/vendor/touchconfig" \
            "$R/data/local/tmp"
        chmod 0777 "$R/data/vendor/touch" "$R/data/vendor/touchconfig" 2> /dev/null || true
    fi

    if ! mounted "$R/mnt"; then
        mount -t tmpfs -o size=32m,mode=755 tmpfs "$R/mnt" || return 1
        mkdir -p "$R/mnt/vendor/persist/sensors"
    fi
    if [ ! -d "$R/mnt/vendor/persist/sensors/registry" ] && [ -b /dev/block/by-name/persist ]; then
        P=/dev/.infiniti-persist-ro
        mkdir -p "$P"
        if mount -t ext4 -o ro,noload /dev/block/by-name/persist "$P" 2> /dev/null; then
            for d in sensors rfs hlos_rfs camera fingerprint; do
                if [ -d "$P/$d" ]; then
                    mkdir -p "$R/mnt/vendor/persist/$d"
                    cp -a "$P/$d/." "$R/mnt/vendor/persist/$d/" 2> /dev/null || true
                fi
            done
            umount "$P" 2> /dev/null || true
        fi
        rmdir "$P" 2> /dev/null || true
    fi

    # RAM-backed modem EFS/NV loop devices for Qualcomm rmt_storage (zero UFS writes).
    if ! mounted /dev/rmt_ram && [ -b /dev/block/by-name/modemst1 ]; then
        mkdir -p /dev/rmt_ram /dev/block/bootdevice/by-name
        if mount -t tmpfs -o size=64m,mode=755 tmpfs /dev/rmt_ram 2> /dev/null; then
            i=0
            for p in modemst1 modemst2 fsg fsc mdm1oemnvbktmp; do
                if [ -b "/dev/block/by-name/$p" ] && [ -b "/dev/block/loop$i" ]; then
                    dd if="/dev/block/by-name/$p" of="/dev/rmt_ram/$p.img" bs=1048576 2> /dev/null || true
                    losetup "/dev/block/loop$i" "/dev/rmt_ram/$p.img" 2> /dev/null || true
                    ln -sf "/dev/block/loop$i" "/dev/block/bootdevice/by-name/$p"
                fi
                i=$((i + 1))
            done
        fi
    fi

    for bin in infiniti-audiod infiniti-btd; do
        if [ -x "/vendor/bin/$bin" ]; then
            cp "/vendor/bin/$bin" "$R/data/local/tmp/$bin"
            chmod 0755 "$R/data/local/tmp/$bin"
        fi
    done
    if [ -f /vendor/lib64/libinfiniti_hbp_shim.so ]; then
        cp /vendor/lib64/libinfiniti_hbp_shim.so "$R/data/local/tmp/libinfiniti_hbp_shim.so"
        chmod 0644 "$R/data/local/tmp/libinfiniti_hbp_shim.so"
    fi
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
