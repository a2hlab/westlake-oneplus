#!/system/bin/sh
# infiniti-mounts: OnePlus 15 (CPH2747 / SM8850, slot A) read-only stock Android
# driver/firmware mounts + GPU driver (msm_kgsl.ko) + ArkWeb PID-NS workaround.
export PATH=/system/bin:/vendor/bin

A=/vendor/android
F=$A/firmware
MAP=/dev/block/mapper

log() {
    echo "infiniti-mounts: $*" > /dev/kmsg
    echo "$(cut -d' ' -f1 /proc/uptime) mounts: $*" >> /dev/.infiniti.log
}

# Wait (bounded 5 s) for device-mapper nodes and slot-A firmware partitions.
n=0
while [ ! -b "$MAP/android_vendor_dlkm" ] || [ ! -b /dev/block/by-name/dsp_a ]; do
    n=$((n + 1))
    if [ "$n" -gt 50 ]; then
        log "required block devices missing after 5 s"
        break
    fi
    sleep 0.1
done

mount_dm() {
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
    mkdir -p "$A/vendor/$1"
    grep -q " $A/vendor/$1 " /proc/mounts && return 0
    mount -t "$3" -o "$4" "/dev/block/by-name/$2" "$A/vendor/$1" || { log "mount $2 failed"; return 1; }
}

if grep -q " $A/vendor " /proc/mounts; then
    mount_byname firmware_mnt modem_a     vfat ro
    mount_byname bt_firmware  bluetooth_a vfat ro
    mount_byname dsp          dsp_a       ext4 ro,noload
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

# Merge Qualcomm FastConnect 7900 (peach_v2) Wi-Fi board data/regdb with firmware blobs.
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

if [ -d /lib/firmware ] && ! grep -q " /lib/firmware " /proc/mounts; then
    mount -o bind "$F" /lib/firmware 2> /dev/null || log "bind /lib/firmware failed"
fi

# Prepare read-only Android chroot for FastRPC/AudioReach/BT/Camera daemons.
if [ -x /vendor/bin/infiniti-android-root.sh ] && [ -d "$A/system/system/bin" ]; then
    /vendor/bin/infiniti-android-root.sh up || log "infiniti-android-root up failed"
fi

# Android 16 GKI 6.12 disables CONFIG_PID_NS; remove "pid" from appdata-sandbox.json
# so ArkWeb nwebspawn renderer forks succeed while keeping CLONE_NEWNET & mount sandbox.
SANDBOX_CFG=/system/etc/sandbox/appdata-sandbox.json
if [ -f "$SANDBOX_CFG" ] && grep -q '"pid",' "$SANDBOX_CFG" && ! grep -q " $SANDBOX_CFG " /proc/mounts; then
    sed '/^[[:space:]]*"pid",[[:space:]]*$/d' "$SANDBOX_CFG" > /dev/appdata-sandbox.json \
        && chmod 644 /dev/appdata-sandbox.json \
        && mount -o bind /dev/appdata-sandbox.json "$SANDBOX_CFG" 2> /dev/null \
        || log "bind $SANDBOX_CFG failed"
fi

# Switch CPU governor from bootloader 'performance' default to schedutil.
for g in /sys/devices/system/cpu/cpufreq/policy*/scaling_governor; do
    [ -w "$g" ] && echo schedutil > "$g" 2> /dev/null || true
done

# Load Adreno 840 GPU driver (msm_kgsl.ko) unless /data/infiniti-skip-gpu is present.
if [ ! -e /data/infiniti-skip-gpu ] && [ ! -c /dev/kgsl-3d0 ] && [ -f "$A/vendor_dlkm/lib/modules/msm_kgsl.ko" ]; then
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
