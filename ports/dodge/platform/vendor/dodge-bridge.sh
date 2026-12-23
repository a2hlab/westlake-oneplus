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
    # Prevent wifi_manager_service crash-looping before SM8750 WLAN bring-up completes.
    n=0
    while ! pidof wifi_manager_service > /dev/null 2>&1 && [ "$n" -lt 600 ]; do
        n=$((n + 1))
        sleep 0.1
    done
    service_control stop wifi_manager_service > /dev/null 2>&1 || true
}

keep_awake() {
    # Re-assert device node permissions and /sys/power/state lock after init jobs,
    # then wait for power_manager SA so performance mode, awake timeout, and OLED
    # brightness stick instead of firing before samgr brings up power_manager.
    for _ in 1 2 3 4 5; do
        sleep 5
        lock_suspend
        [ -c /dev/kgsl-3d0 ] && chmod 0666 /dev/kgsl-3d0 2> /dev/null || true
        [ -c /dev/dma_heap/system ] && chmod 0666 /dev/dma_heap/system 2> /dev/null || true
        [ -c /dev/dma_heap/qcom,system ] && chmod 0666 /dev/dma_heap/qcom,system 2> /dev/null || true
    done
    n=0
    while [ "$n" -lt 40 ]; do
        if power-shell setmode 602 2> /dev/null | grep -q "Success"; then
            break
        fi
        n=$((n + 1))
        sleep 3
    done
    power-shell display -s 180 > /dev/null 2>&1 || true
    power-shell timeout -o 600000 > /dev/null 2>&1 || true
}

settled() {
    while [ "$(cut -d. -f1 /proc/uptime)" -lt 40 ]; do
        sleep 1
    done
    rm -f "$MARK"
    sync
    log "boot stable past 40 s; cleared crash-loop marker"
}

lock_suspend

# Ensure subsystem crashes restart only the affected DSP/modem, never the whole SoC.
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
if [ ! -d /sys/class/net/wlan0 ]; then
    no_wifi &
fi
keep_awake &

settled
