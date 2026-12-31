#!/system/bin/sh
# tetris-mounts: CMF Phone 1 (A015 / MT6878, slot A) read-only stock Android
# driver/firmware mounts + Mali-G615 Venus staging + Touch/Audio/Wi-Fi/BT/Sensors/Camera.
export PATH=/system/bin:/vendor/bin

A=/vendor/android
F=$A/firmware
MAP=/dev/block/mapper

log() {
    echo "tetris-mounts: $*" > /dev/kmsg
    echo "$(cut -d' ' -f1 /proc/uptime) mounts: $*" >> /dev/.tetris.log
}

n=0
while [ ! -b "$MAP/android_vendor_dlkm" ] || [ ! -b "$MAP/android_vendor" ]; do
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
mount_dm vendor_dlkm  android_vendor_dlkm erofs ro
mount_dm odm_dlkm     android_odm_dlkm    erofs ro

# Unified kernel firmware search directory.
mkdir -p "$F"
if ! grep -q " $F " /proc/mounts; then
    mount -t tmpfs -o size=8m,mode=755 tmpfs "$F" || { log "tmpfs for firmware failed"; exit 1; }
fi
for d in "$A/odm/firmware" "$A/vendor/firmware"; do
    [ -d "$d" ] && ln -s "$d"/* "$F/" 2> /dev/null || true
done

if [ -w /sys/module/firmware_class/parameters/path ]; then
    echo -n "$F" > /sys/module/firmware_class/parameters/path
fi

if [ -d /lib/firmware ] && ! grep -q " /lib/firmware " /proc/mounts; then
    mount -o bind "$F" /lib/firmware 2> /dev/null || log "bind /lib/firmware failed"
fi

# Prepare read-only Android chroot for MediaTek bionic daemons (Mali Venus/Wi-Fi/FuelGauge/Camera).
if [ -x /vendor/bin/tetris-android-root.sh ] && [ -d "$A/system/system/bin" ]; then
    /vendor/bin/tetris-android-root.sh up || log "tetris-android-root up failed"
fi

# Stage Mali-G615 Venus server + Vulkan HMI shim inside Android chroot tmpfs.
mkdir -p /dev/socket
chmod 0755 /dev/socket
if [ -d "$A/system/data" ]; then
    mkdir -p "$A/system/data/vklib"
    [ -x /vendor/bin/virgl_test_server ] && cp -f /vendor/bin/virgl_test_server "$A/system/data/virgl_test_server" && chmod 0755 "$A/system/data/virgl_test_server"
    [ -f /vendor/lib64/mali_bridge/libvulkan.so.1 ] && cp -f /vendor/lib64/mali_bridge/libvulkan.so.1 "$A/system/data/vklib/libvulkan.so.1"
    [ -f /vendor/lib64/mali_bridge/libmali_stub.so ] && cp -f /vendor/lib64/mali_bridge/libmali_stub.so "$A/system/data/libmali_stub.so"
    ln -sf /system/lib64/android.hardware.graphics.common-V6-ndk.so "$A/system/data/vklib/android.hardware.graphics.common-V4-ndk.so"
fi

# Android 14 GKI 6.1 disables CONFIG_PID_NS; remove "pid" from appdata-sandbox.json
# so ArkWeb nwebspawn renderer forks succeed while keeping CLONE_NEWNET & mount sandbox.
SANDBOX_CFG=/system/etc/sandbox/appdata-sandbox.json
if [ -f "$SANDBOX_CFG" ] && grep -q '"pid",' "$SANDBOX_CFG" && ! grep -q " $SANDBOX_CFG " /proc/mounts; then
    sed '/^[[:space:]]*"pid",[[:space:]]*$/d' "$SANDBOX_CFG" > /dev/appdata-sandbox.json \
        && chmod 644 /dev/appdata-sandbox.json \
        && mount -o bind /dev/appdata-sandbox.json "$SANDBOX_CFG" 2> /dev/null \
        || log "bind $SANDBOX_CFG failed"
fi

# Bind-mount CameraProfiles.json onto /sys_prod so stock Camera app picks supported sizes.
if [ -d /vendor/sys_prod/etc/camera ] && [ -d /sys_prod ] && ! grep -q ' /sys_prod ' /proc/mounts; then
    mount -o bind /vendor/sys_prod /sys_prod 2> /dev/null || log "bind /sys_prod failed"
fi

# Switch CPU governor from bootloader default to schedutil.
for g in /sys/devices/system/cpu/cpufreq/policy*/scaling_governor; do
    [ -w "$g" ] && echo schedutil > "$g" 2> /dev/null || true
done

VDM="$A/vendor_dlkm/lib/modules"
load_vdm() {
    for mod in "$@"; do
        [ -f "$VDM/$mod" ] && insmod "$VDM/$mod" 2> /dev/null || true
    done
}

# 1. FocalTech touchscreen (native evdev /dev/input/event* "fts_ts") + Haptics.
load_vdm bootinfo.ko touchpanel_event_notify.ko focaltech_tp.ko haptic.ko haptic_sfdc.ko

# 2. Shared MediaTek IPC/power/CCCI/MMDVFS dependencies (needed by Mali, Audio, Wi-Fi, BT, Sensors, Camera).
load_vdm \
    mtk_rpmsg_mbox.ko mtk-mbox.ko mtk_tinysys_ipi.ko sspm_v3.ko \
    mtk_battery_oc_throttling.ko mtk_low_battery_throttling.ko \
    mtk_dynamic_loading_throttling.ko mtk_md_power_throttling.ko \
    mtk_cpu_power_throttling.ko mtk_gpu_power_throttling.ko \
    mtk_peak_power_budget.ko mtk_mdpm.ko mtk_pbm.ko mtk_qos.ko \
    rps_perf.ko ccmni.ko ccci_util_lib.ko ccci_auxadc.ko ccci_md_all.ko \
    scp.ko adsp.ko vcp.ko mtk-mmdvfs-v3-start.ko

# 3. Mali-G615 MC2 GPU driver (/dev/mali0) unless /data/tetris-skip-gpu is present.
if [ ! -e /data/tetris-skip-gpu ] && [ ! -c /dev/mali0 ] && [ -f "$VDM/mali_kbase_mt6878_r44.ko" ]; then
    load_vdm \
        gpueb.ko mtk_gpu_hal.ko mtk_gpufreq_wrapper.ko mtk_gpufreq_mt6878.ko \
        mtk_gpu_qos.ko ged.ko \
        gz_trusty_mod.ko gz_ipc_mod.ko gz_irq_mod.ko gz_virtio_mod.ko \
        gz_tz_system.ko gz_log_mod.ko tmem_ffa.ko mtk_sec_heap.ko gz_main_mod.ko \
        mali_prot_alloc_mt6878_r44.ko mali_mgm_mt6878_r44.ko mali_kbase_mt6878_r44.ko
fi
# Without Android SurfaceFlinger/FPSGO feeding GED KPI hints, MT6878 GED pins
# Mali-G615 at OPP 35 (265 MHz), pushing compositor+app bursts past the 16.6 ms
# VSync budget. Setting the GED floor to OPP 15 (709 MHz, 0.64 V) delivers
# locked 60 FPS scrolling while keeping full hardware idle power-gating
# (BUCK=0, MTCMOS=0, CG=0 between frames).
[ -w /sys/kernel/ged/hal/custom_boost_gpu_freq ] && echo 15 > /sys/kernel/ged/hal/custom_boost_gpu_freq 2> /dev/null || true

# 4. MT6878 ALSA Audio (card 0: mt6878-mt6369 + aw882xx smart PA + btcvsd).
load_vdm \
    mtk-scp-audiocommon.ko audio_ipi.ko snd-soc-audiodsp-common.ko \
    mtk-soc-offload-common.ko mtk-btcvsd.ko \
    mtk-scp-ultra.ko mtk-sp-spk-amp.ko snd-soc-mtk-common.ko \
    snd-soc-mtk-scp-ultra.ko snd-soc-mt6878-afe.ko nvmem-mt635x-efuse.ko \
    mt6369-accdet.ko snd-soc-mt6369.ko snd-soc-aw882xx.ko mt6878-mt6369.ko

# 5. Connectivity (signed GKI rfkill/bluetooth/nfc + MediaTek Connac2 Wi-Fi & BT).
for mod in /vendor/lib/modules/rfkill.ko /vendor/lib/modules/bluetooth.ko /vendor/lib/modules/nfc.ko; do
    [ -f "$mod" ] && insmod "$mod" 2> /dev/null || true
done
load_vdm cfg80211.ko mddp.ko connadp.ko connfem.ko conninfra.ko wmt_chrdev_wifi_connac2.ko bt_drv_6878.ko
if [ -x "$A/system/vendor/bin/conninfra_loader" ]; then
    chroot "$A/system" /vendor/bin/conninfra_loader > /dev/null 2>&1 || log "conninfra_loader failed"
fi
load_vdm wlan_drv_gen4m_6878.ko

# 6. Sensors (SCP sensorhub) + Camera ISP7SP / imgsys / JPEG / VCM / PDA.
load_vdm \
    hf_manager.ko sensorhub.ko \
    mtk-vmm-notifier.ko mtk_ccuv.ko mtk-vmm-isp71-regulator.ko \
    ccd_rpmsg.ko mtk_ccd_remoteproc.ko mtk_hcp.ko cmdq-sec-drv.ko mtk-ipesys-me.ko \
    mtk_imgsys_cmdq.ko mtk_imgsys_v4l2.ko mtk_imgsys_isp7sp.ko camera_dpe_isp7sp.ko \
    mtk_jpeg.ko mtk-cam-isp7sp.ko imgsensor-glue.ko imgsensor.ko \
    camera_eeprom_v4l2.ko flashlight.ko lm3644.ko camera_af_media.ko \
    main_vcm.ko dw9781c.ko pd9302a.ko pda_drv_mt6878.ko

# Mirror device nodes created by late module loads into the Android chroot /dev.
if [ -d "$A/system/dev" ]; then
    for d in /dev/media* /dev/video* /dev/v4l-subdev* /dev/mtk* /dev/camera* /dev/flashlight* /dev/hf_manager /dev/stpbt /dev/wmtWifi /dev/mali0; do
        [ -e "$d" ] || continue
        b="${d##*/}"
        [ -e "$A/system/dev/$b" ] || cp -a "$d" "$A/system/dev/$b" 2> /dev/null || true
    done
fi

# Device node permissions for OHOS services.
[ -c /dev/mali0 ] && chmod 666 /dev/mali0
[ -c /dev/dma_heap/system ] && chmod 666 /dev/dma_heap/system
[ -c /dev/dma_heap/system-uncached ] && chmod 666 /dev/dma_heap/system-uncached
[ -c /dev/dma_heap/mtk_mm ] && chmod 666 /dev/dma_heap/mtk_mm
[ -c /dev/dri/card0 ] && chmod 666 /dev/dri/card0
[ -c /dev/wmtWifi ] && chmod 666 /dev/wmtWifi
[ -c /dev/stpbt ] && chmod 666 /dev/stpbt
[ -f "$A/system/mnt/vendor/nvdata/APCFG/APRDEB/BT_Addr" ] && chmod 644 "$A/system/mnt/vendor/nvdata/APCFG/APRDEB/BT_Addr" 2> /dev/null || true
[ -c /dev/hf_manager ] && chmod 666 /dev/hf_manager
for v in activate duration gain state; do
    [ -e "/sys/class/leds/vibrator_nt/$v" ] && chmod 666 "/sys/class/leds/vibrator_nt/$v" 2> /dev/null || true
done
[ -w /sys/class/leds/lcd-backlight/brightness ] && chown root composer_host /sys/class/leds/lcd-backlight/brightness 2> /dev/null && chmod 664 /sys/class/leds/lcd-backlight/brightness

log "$(grep -c " $A/" /proc/mounts) mounts, mali=$(ls /dev/mali0 2> /dev/null || echo none), snd=$(cat /proc/asound/cards 2> /dev/null | head -n 1), bt=$(ls /dev/stpbt 2> /dev/null || echo none)"
