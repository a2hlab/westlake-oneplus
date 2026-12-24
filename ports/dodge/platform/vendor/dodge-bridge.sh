#!/system/bin/sh
# dodge-bridge: OnePlus 13 (CPH2653EEA / SM8750) OpenHarmony 7 bring-up helper.
# Runs asynchronously in pre-init after dodge-mounts.sh.
#
# Note: first-stage dodge-init already loads /lib/modules/modules.load.recovery
# (505 modules including UFS, eUSB2 repeater, dwc3-msm, msm_drm, and Synaptics touch)
# and switches a600000.ssusb to peripheral mode before OpenHarmony init_early starts.
# Keep this script lightweight: never rewrite ssusb/mode or reload vendor_dlkm over
# first-stage drivers during Milestone 1 bring-up.
export PATH=/system/bin:/vendor/bin

MARK=/data/dodge-bridge-trying
SKIP=/dev/.dodge-bridge-skipped

log() {
    echo "dodge-bridge: $*" > /dev/kmsg
    echo "$(cut -d' ' -f1 /proc/uptime) bridge: $*" >> /dev/.dodge.log
}

lock_suspend() {
    # Hold a kernel wake lock and keep /sys/power/state read-only for non-root
    # so power_host cannot suspend SM8750 and drop USB/HDC before resume is brought up.
    [ -w /sys/power/wake_lock ] && echo dodge_no_suspend > /sys/power/wake_lock 2> /dev/null || true
    if [ -e /sys/power/state ]; then
        chown root root /sys/power/state 2> /dev/null || true
        chmod 0444 /sys/power/state 2> /dev/null || true
    fi
}

no_sound() {
    # Prevent SceneBoard blocking on audio_server before SM8750 audio bring-up completes.
    n=0
    while ! pidof audio_server > /dev/null 2>&1 && [ "$n" -lt 600 ]; do
        n=$((n + 1))
        sleep 0.1
    done
    service_control stop audio_server > /dev/null 2>&1 || true
}

no_wifi() {
    # Fallback when /data/dodge-skip-wlan is set or wlan0 fails to come up.
    n=0
    while ! pidof wifi_manager_service > /dev/null 2>&1 && [ "$n" -lt 600 ]; do
        n=$((n + 1))
        sleep 0.1
    done
    service_control stop wifi_manager_service > /dev/null 2>&1 || true
}

bring_up_wifi() {
    # Bring up Qualcomm FastConnect 7900 (WCN7851 / peach_v2) PCIe Wi-Fi 7 driver.
    # cnss2 loads peach/amss20.bin, peach/regdb.bin, and peach/bdwlan.b0e in-kernel
    # when fs_ready=1 is written; rfkill.ko comes from our GKI build (/vendor/lib/modules).
    M=/vendor/android/vendor_dlkm/lib/modules
    RFKILL=/vendor/lib/modules/rfkill.ko
    # Wait for dodge-mounts.sh to finish mounting /vendor/android/vendor_dlkm.
    n=0
    while [ ! -f "$M/cnss2.ko" ] && [ "$n" -lt 100 ]; do
        n=$((n + 1))
        sleep 0.1
    done
    if [ ! -f "$M/cnss2.ko" ] || [ ! -f "$M/qca_cld3_peach_v2.ko" ] || [ ! -f "$RFKILL" ]; then
        log "missing Wi-Fi modules (cnss2/qca_cld3_peach_v2/rfkill)"
        return 1
    fi
    for mod in smem-mailbox.ko cnss_utils.ko cnss_prealloc.ko cnss_nl.ko \
               cnss_plat_ipc_qmi_svc.ko wlan_firmware_service.ko cnss2.ko; do
        insmod "$M/$mod" 2> /dev/null || true
    done
    n=0
    while [ ! -w /sys/kernel/cnss/fs_ready ] && [ "$n" -lt 50 ]; do
        n=$((n + 1))
        sleep 0.1
    done
    if [ -w /sys/kernel/cnss/fs_ready ]; then
        echo 1 > /sys/kernel/cnss/fs_ready 2> /dev/null || true
    fi
    insmod "$RFKILL" 2> /dev/null || true
    for mod in cfg80211.ko rmnet_mem.ko gsim.ko ipam.ko qca_cld3_peach_v2.ko; do
        insmod "$M/$mod" 2> /dev/null || true
    done
    n=0
    while [ ! -c /dev/wlan ] && [ "$n" -lt 50 ]; do
        n=$((n + 1))
        sleep 0.1
    done
    if [ ! -c /dev/wlan ]; then
        log "/dev/wlan did not appear after insmod qca_cld3_peach_v2"
        return 1
    fi
    # Cold-boot calibration in cnss2 takes ~8 s; retry ON until wlan0 registers.
    n=0
    while [ ! -d /sys/class/net/wlan0 ] && [ "$n" -lt 25 ]; do
        echo -n ON > /dev/wlan 2> /dev/null || true
        sleep 1
        n=$((n + 1))
    done
    if [ -d /sys/class/net/wlan0 ]; then
        log "wlan0 is up (FastConnect 7900 peach_v2)"
        return 0
    fi
    log "wlan0 did not appear within 25 s"
    return 1
}

post_boot_setup() {
    # Wait for power_manager SA so performance mode, OLED brightness, and screen
    # timeout stick (runs synchronously so init does not reap it on script exit).
    n=0
    while [ "$n" -lt 30 ]; do
        if power-shell setmode 602 2> /dev/null | grep -q "Success"; then
            break
        fi
        n=$((n + 1))
        sleep 2
    done
    power-shell display -s 180 > /dev/null 2>&1 || true
    power-shell timeout -o 600000 > /dev/null 2>&1 || true

    # Guard against post-fs storage_daemon racing ahead of samgr on fast boots:
    # if SA 5002 (StorageDaemon) failed to register, accountmgr leaves user 100
    # unverified (Verified: false) and AMS blocks third-party el2 apps.
    if acm dump -a 2> /dev/null | grep -q "Verified: false"; then
        if ! hidumper -ls 2> /dev/null | grep -q "StorageDaemon"; then
            service_control stop storage_daemon > /dev/null 2>&1 || true
            sleep 1
            service_control start storage_daemon > /dev/null 2>&1 || true
            sleep 1
        fi
        acm switch -i 100 > /dev/null 2>&1 || true
        log "recovered StorageDaemon SA and verified user 100"
    fi
}

settled() {
    # Re-assert wake-lock and GPU/DMA-heap permissions until boot settles past 40 s.
    while [ "$(cut -d. -f1 /proc/uptime)" -lt 40 ]; do
        lock_suspend
        [ -c /dev/kgsl-3d0 ] && chmod 0666 /dev/kgsl-3d0 2> /dev/null || true
        [ -c /dev/dma_heap/system ] && chmod 0666 /dev/dma_heap/system 2> /dev/null || true
        [ -c /dev/dma_heap/qcom,system ] && chmod 0666 /dev/dma_heap/qcom,system 2> /dev/null || true
        sleep 2
    done
    rm -f "$MARK"
    sync
    log "boot stable past 40 s; cleared crash-loop marker"
}

lock_suspend

# Ensure subsystem crashes restart only the affected DSP/modem, never the whole SoC.
for r in /sys/class/remoteproc/remoteproc*; do
    [ -w "$r/recovery" ] && echo enabled > "$r/recovery" 2> /dev/null || true
done
for s in /sys/bus/msm_subsys/devices/subsys*; do
    [ -w "$s/restart_level" ] && echo related > "$s/restart_level" 2> /dev/null || true
done

log "udc=$(ls /sys/class/udc 2> /dev/null | tr '\n' ' ') dri=$(ls /dev/dri 2> /dev/null | tr '\n' ' ')"

if [ -e "$SKIP" ]; then
    log "skipped extra bring-up by crash-loop breaker"
fi

if [ -e /data/dodge-skip-gpu ] && [ -c /dev/kgsl-3d0 ]; then
    chmod 600 /dev/kgsl-3d0
    log "/data/dodge-skip-gpu active: GPU closed"
fi

if [ ! -e /proc/asound/card0/id ]; then
    no_sound &
fi
WIFI_PID=""
if [ ! -e "$SKIP" ] && [ ! -e /data/dodge-skip-wlan ]; then
    bring_up_wifi &
    WIFI_PID=$!
else
    no_wifi &
fi

settled
[ -n "$WIFI_PID" ] && wait "$WIFI_PID" || true
if [ ! -d /sys/class/net/wlan0 ]; then
    no_wifi &
fi
post_boot_setup
