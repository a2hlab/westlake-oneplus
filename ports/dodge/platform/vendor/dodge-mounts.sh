#!/system/bin/sh
# dodge-mounts: mount OnePlus 13 (CPH2653EEA / SM8750, slot B) stock driver partitions
# read-only under /vendor/android before OpenHarmony builds service mount sandboxes.
#
# Logical partitions are multi-extent inside super (slot B) and pre-mapped by
# dodge-init via Linux Device-Mapper under /dev/block/mapper/:
#   /dev/block/mapper/android_system       -> /vendor/android/system       (erofs, ro)
#   /dev/block/mapper/android_vendor       -> /vendor/android/vendor       (erofs, ro)
#   /dev/block/mapper/android_odm          -> /vendor/android/odm          (erofs, ro)
#   /dev/block/mapper/android_system_dlkm  -> /vendor/android/system_dlkm  (erofs, ro)
#   /dev/block/mapper/android_vendor_dlkm  -> /vendor/android/vendor_dlkm  (ext4,  ro,noload)
#
# Physical slot-B firmware partitions:
#   /dev/block/by-name/modem_b      -> /vendor/android/vendor/firmware_mnt (vfat, ro)
#   /dev/block/by-name/bluetooth_b  -> /vendor/android/vendor/bt_firmware  (vfat, ro)
#   /dev/block/by-name/dsp_b        -> /vendor/android/vendor/dsp          (ext4, ro,noload)
export PATH=/system/bin:/vendor/bin
A=/vendor/android
F=$A/firmware
MAP=/dev/block/mapper

log() {
    echo "dodge-mounts: $*" > /dev/kmsg
    echo "$(cut -d' ' -f1 /proc/uptime) mounts: $*" >> /dev/.dodge.log
}

# 40-second crash-loop breaker (cleared by dodge-bridge.sh once boot stays up).
MARK=/data/dodge-bridge-trying
SKIP=/dev/.dodge-bridge-skipped
if [ -e "$MARK" ]; then
    rm -f "$MARK"
    sync
    : > "$SKIP"
    [ -c /dev/kgsl-3d0 ] && chmod 600 /dev/kgsl-3d0
    log "previous boot died within 40 s: skipping driver bridge and GPU on this boot"
    exit 0
fi
: > "$MARK" && sync

# Wait (bounded 5 s) for device-mapper nodes and slot-B firmware partitions.
n=0
while [ ! -b "$MAP/android_vendor_dlkm" ] || [ ! -b /dev/block/by-name/dsp_b ]; do
    n=$((n + 1))
    if [ "$n" -gt 50 ]; then
        log "required block devices missing after 5 s"
        exit 1
    fi
    sleep 0.1
done

mount_dm() {
    # $1=subdir $2=dm_name $3=fstype $4=options
    mkdir -p "$A/$1"
    grep -q " $A/$1 " /proc/mounts && return 0
    if [ ! -b "$MAP/$2" ]; then
        log "missing mapper node $MAP/$2"
        return 1
    fi
    mount -t "$3" -o "$4" "$MAP/$2" "$A/$1" || { log "mount $1 ($3) failed"; return 1; }
}

mount_dm system       android_system      erofs ro
mount_dm vendor       android_vendor      erofs ro
mount_dm odm          android_odm         erofs ro
mount_dm system_dlkm  android_system_dlkm erofs ro
mount_dm vendor_dlkm  android_vendor_dlkm ext4  ro,noload

mount_byname() {
    # $1=subdir under $A/vendor $2=part_name $3=fstype $4=options
    mkdir -p "$A/vendor/$1"
    grep -q " $A/vendor/$1 " /proc/mounts && return 0
    mount -t "$3" -o "$4" "/dev/block/by-name/$2" "$A/vendor/$1" || { log "mount $2 failed"; return 1; }
}

if grep -q " $A/vendor " /proc/mounts; then
    mount_byname firmware_mnt modem_b     vfat ro
    mount_byname bt_firmware  bluetooth_b vfat ro
    mount_byname dsp          dsp_b       ext4 ro,noload
fi

# Unified kernel firmware search directory (Android precedence order).
mkdir -p "$F"
if ! grep -q " $F " /proc/mounts; then
    mount -t tmpfs -o size=8m,mode=755 tmpfs "$F" || { log "tmpfs for firmware failed"; exit 1; }
fi
for d in "$A/odm/firmware" "$A/vendor/firmware" "$A/vendor/firmware_mnt/image" \
         "$A/odm/etc/wifi" "$A/vendor/bt_firmware/image"; do
    [ -d "$d" ] && ln -s "$d"/* "$F/" 2> /dev/null || true
done

# Merge Qualcomm FastConnect 7900 (peach_v2) Wi-Fi board data/regdb from odm/etc/wifi/peach
# with firmware blobs from firmware_mnt/image/peach, and expose WCNSS_qcom_cfg.ini where
# qca_cld3_peach_v2.ko requests it via request_firmware().
rm -rf "$F/peach" "$F/peach_v2" "$F/wlan"
mkdir -p "$F/peach" "$F/wlan/qca_cld/peach_v2"
[ -d "$A/odm/etc/wifi/peach" ] && ln -s "$A/odm/etc/wifi/peach"/* "$F/peach/" 2> /dev/null || true
[ -d "$A/vendor/firmware_mnt/image/peach" ] && ln -s "$A/vendor/firmware_mnt/image/peach"/* "$F/peach/" 2> /dev/null || true
ln -s peach "$F/peach_v2"
WCNSS_INI="$A/odm/vendor/etc/wifi/WCNSS_qcom_cfg.ini"
[ -f "$WCNSS_INI" ] || WCNSS_INI="$A/vendor/etc/wifi/peach_v2/WCNSS_qcom_cfg.ini"
if [ -f "$WCNSS_INI" ]; then
    ln -s "$WCNSS_INI" "$F/wlan/WCNSS_qcom_cfg.ini"
    ln -s "$WCNSS_INI" "$F/wlan/qca_cld/WCNSS_qcom_cfg.ini"
    ln -s "$WCNSS_INI" "$F/wlan/qca_cld/peach_v2/WCNSS_qcom_cfg.ini"
fi

if [ -w /sys/module/firmware_class/parameters/path ]; then
    echo -n "$F" > /sys/module/firmware_class/parameters/path
fi

# Expose unified firmware directory at /lib/firmware so stock /system/bin/pd-mapper
# discovers adspr.jsn/adsps.jsn/adspua.jsn/battmgr.jsn for ADSP protection domains.
if [ -d /lib/firmware ] && ! grep -q " /lib/firmware " /proc/mounts; then
    mount -o bind "$F" /lib/firmware 2> /dev/null || log "bind /lib/firmware failed"
fi

# Prepare read-only Android chroot for FastRPC (adsprpcd/audioadsprpcd) and dodge-audiod.
if [ -x /vendor/bin/dodge-android-root.sh ] && [ -d "$A/system/system/bin" ]; then
    /vendor/bin/dodge-android-root.sh up || log "dodge-android-root up failed"
fi

# OpenHarmony 7 nwebspawn requests CLONE_NEWPID ("pid") in appdata-sandbox.json,
# but Android 15 GKI 6.6 disables CONFIG_PID_NS, so clone() fails with EINVAL (22).
# Bind-mount a copy without "pid" (preserving "net", mount sandbox, and render UIDs).
SANDBOX_CFG=/system/etc/sandbox/appdata-sandbox.json
if [ -f "$SANDBOX_CFG" ] && grep -q '"pid",' "$SANDBOX_CFG" && ! grep -q " $SANDBOX_CFG " /proc/mounts; then
    sed '/^[[:space:]]*"pid",[[:space:]]*$/d' "$SANDBOX_CFG" > /dev/appdata-sandbox.json \
        && chmod 644 /dev/appdata-sandbox.json \
        && mount -o bind /dev/appdata-sandbox.json "$SANDBOX_CFG" 2> /dev/null \
        || log "bind $SANDBOX_CFG failed"
fi

# Switch CPU governor from bootloader 'performance' default to schedutil to avoid overheating.
for g in /sys/devices/system/cpu/cpufreq/policy*/scaling_governor; do
    [ -w "$g" ] && echo schedutil > "$g" 2> /dev/null || true
done

# Load Adreno 830 GPU driver (msm_kgsl.ko) unless /data/dodge-skip-gpu is present.
if [ ! -e /data/dodge-skip-gpu ] && [ ! -c /dev/kgsl-3d0 ] && [ -f "$A/vendor_dlkm/lib/modules/msm_kgsl.ko" ]; then
    insmod "$A/vendor_dlkm/lib/modules/msm_kgsl.ko" 2> /dev/null || log "msm_kgsl insmod failed"
    n=0
    while [ ! -c /dev/kgsl-3d0 ] && [ "$n" -lt 30 ]; do
        n=$((n + 1))
        sleep 0.1
    done
fi

[ -c /dev/kgsl-3d0 ] && chmod 666 /dev/kgsl-3d0
[ -c /dev/dma_heap/system ] && chmod 666 /dev/dma_heap/system
[ -c /dev/dma_heap/qcom,system ] && chmod 666 /dev/dma_heap/qcom,system
[ -c /dev/dri/card0 ] && chmod 666 /dev/dri/card0
[ -c /dev/dri/renderD128 ] && chmod 666 /dev/dri/renderD128

log "$(grep -c " $A/" /proc/mounts) mounts under $A, $(ls "$F" | wc -l) firmware links, kgsl=$(ls /dev/kgsl-3d0 2> /dev/null || echo none)"
