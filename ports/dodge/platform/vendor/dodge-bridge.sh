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
    # by default so power_host cannot enter off-cable deep sleep while screen-off
    # display blanking continues to work normally. Touch /data/dodge-allow-suspend
    # to opt into kernel mem suspend without reflashing.
    if [ -e /data/dodge-allow-suspend ]; then
        [ -w /sys/power/wake_unlock ] && echo dodge_no_suspend > /sys/power/wake_unlock 2> /dev/null || true
        [ -e /sys/power/state ] && chmod 0644 /sys/power/state 2> /dev/null || true
        return 0
    fi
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

bring_up_audio() {
    # Bring up SM8750 ADSP (remoteproc0 / adsp.mdt), FastRPC audio_pd loaders,
    # sun-mtp-snd-card (44 DAI links, dual Awinic aw882xx smart PAs, WCD939x mics),
    # and the AudioReach bridge daemon dodge-audiod.
    #
    # CRITICAL: audio DLKMs MUST be loaded BEFORE pd-mapper + remoteproc0 start
    # so q6_notifier_dlkm / gpr_dlkm receive the initial Q6 UP indication.
    M=/vendor/android/vendor_dlkm/lib/modules
    n=0
    while [ ! -f "$M/machine_dlkm.ko" ] && [ "$n" -lt 100 ]; do
        n=$((n + 1))
        sleep 0.1
    done
    if [ ! -f "$M/machine_dlkm.ko" ] || [ ! -x /vendor/android/system/data/local/tmp/dodge-audiod ]; then
        log "missing SM8750 audio modules or dodge-audiod"
        return 1
    fi

    for mod in \
        frpc-adsprpc.ko \
        oplus_mm_kevent.ko oplus_mm_kevent_fb.ko \
        q6_pdr_dlkm.ko q6_notifier_dlkm.ko snd_event_dlkm.ko gpr_dlkm.ko \
        spf_core_dlkm.ko adsp_loader_dlkm.ko oplus_audio_daemon.ko audio_prm_dlkm.ko \
        audpkt_ion_dlkm.ko audio_pkt_dlkm.ko q6_dlkm.ko stub_dlkm.ko pinctrl_lpi_dlkm.ko \
        wcd_core_dlkm.ko swr_dlkm.ko swr_ctrl_dlkm.ko swr_haptics_dlkm.ko \
        lpass_cdc_dlkm.ko lpass_cdc_rx_macro_dlkm.ko lpass_cdc_tx_macro_dlkm.ko \
        lpass_cdc_va_macro_dlkm.ko lpass_cdc_wsa_macro_dlkm.ko lpass_cdc_wsa2_macro_dlkm.ko \
        wcd9xxx_dlkm.ko mbhc_dlkm.ko \
        sdca_registers_dlkm.ko wcd9378_slave_dlkm.ko wcd9378_dlkm.ko \
        wcd938x_slave_dlkm.ko wcd938x_dlkm.ko \
        wcd939x_slave_dlkm.ko wcd939x_dlkm.ko swr_dmic_dlkm.ko \
        wsa883x_dlkm.ko wsa884x_dlkm.ko \
        oplus_audio_pa_manager.ko oplus_audio_sipa.ko oplus_audio_extend.ko \
        oplus_audio_aw882xx.ko \
        btpower.ko btfmcodec.ko bt_fm_swr.ko btfm_slim_codec.ko lpass_bt_swr_dlkm.ko \
        hdmi_dlkm.ko \
        machine_dlkm.ko; do
        [ -f "$M/$mod" ] && insmod "$M/$mod" 2> /dev/null || true
    done

    start_svc() {
        svc="$1"; proc="$2"; k=0
        while [ "$k" -lt 50 ]; do
            pidof "$proc" > /dev/null 2>&1 && return 0
            service_control start "$svc" > /dev/null 2>&1 || true
            sleep 0.2
            k=$((k + 1))
        done
        pidof "$proc" > /dev/null 2>&1
    }

    start_svc dodge_pd_mapper pd-mapper || log "dodge_pd_mapper failed to start"
    start_svc dodge_adsprpcd adsprpcd || log "dodge_adsprpcd failed to start"
    start_svc dodge_audioadsprpcd audioadsprpcd || log "dodge_audioadsprpcd failed to start"
    # Ensure read-only persist/sensors copy is in chroot tmpfs and sscrpcd is
    # running BEFORE remoteproc0 boots so ADSP sensorspd probes all 15 sensors.
    if [ ! -d /vendor/android/system/mnt/vendor/persist/sensors/registry ] && [ -x /vendor/bin/dodge-android-root.sh ]; then
        /vendor/bin/dodge-android-root.sh up > /dev/null 2>&1 || true
    fi
    start_svc dodge_sscrpcd sscrpcd || log "dodge_sscrpcd failed to start"
    sleep 0.5

    if [ -w /sys/class/remoteproc/remoteproc0/state ]; then
        state=$(cat /sys/class/remoteproc/remoteproc0/state 2> /dev/null)
        if [ "$state" != "running" ]; then
            echo start > /sys/class/remoteproc/remoteproc0/state 2> /dev/null || true
        fi
    fi

    if [ -x /vendor/android/system/data/local/tmp/dodge-btd ]; then
        start_svc dodge_btd dodge-btd || log "dodge_btd failed to start"
    fi

    if [ ! -e /data/dodge-skip-modem ] && [ -e /dev/block/bootdevice/by-name/modemst1 ]; then
        bring_up_modem &
    fi

    n=0
    while [ ! -e /proc/asound/card0/id ] && [ "$n" -lt 100 ]; do
        n=$((n + 1))
        sleep 0.1
    done
    if [ ! -e /proc/asound/card0/id ]; then
        log "sun-mtp-snd-card did not register within 10 s"
        return 1
    fi

    start_svc dodge_audiod dodge-audiod || log "dodge_audiod failed to start"
    n=0
    while [ ! -S /dev/dodge_audio.sock ] && [ "$n" -lt 100 ]; do
        n=$((n + 1))
        sleep 0.1
    done
    if [ -S /dev/dodge_audio.sock ]; then
        log "SM8750 audio ready: $(cat /proc/asound/card0/id 2> /dev/null) + dodge-audiod (sscrpcd=$(pidof sscrpcd 2> /dev/null || echo none), btd=$(pidof dodge-btd 2> /dev/null || echo none))"
        refresh_battery_host || true
        return 0
    fi
    log "dodge-audiod socket did not appear within 10 s"
    return 1
}

refresh_battery_host() {
    # On SM8750, oplus_chg_v2 registers /sys/class/power_supply/battery over
    # qti_pmic_glink only after ADSP (remoteproc0) boots, ~2 s after power_host
    # starts. PowerSupplyProvider::InitBatteryPath() otherwise latches onto
    # mock /data/service/el0/battery (11% / 4123456 uV) permanently. Wait for
    # the real sysfs node and restart power_host once if it is not reading it.
    n=0
    while [ ! -r /sys/class/power_supply/battery/capacity ] && [ "$n" -lt 150 ]; do
        n=$((n + 1))
        sleep 0.1
    done
    if [ ! -r /sys/class/power_supply/battery/capacity ]; then
        log "battery sysfs (/sys/class/power_supply/battery/capacity) did not appear within 15 s"
        return 1
    fi
    pid=$(pidof power_host 2> /dev/null | awk '{print $1}')
    if [ -z "$pid" ] || ! ls -l "/proc/$pid/fd" 2> /dev/null | grep -q '/sys/devices/.*/battery/capacity$'; then
        rm -rf /data/service/el0/battery/battery \
               /data/service/el0/battery/ohos-fgu \
               /data/service/el0/battery/ohos_charger 2> /dev/null || true
        service_control stop power_host > /dev/null 2>&1 || true
        sleep 0.5
        service_control start power_host > /dev/null 2>&1 || true
        sleep 1
        lock_suspend
    fi
    cap=$(cat /sys/class/power_supply/battery/capacity 2> /dev/null)
    volt=$(cat /sys/class/power_supply/battery/voltage_now 2> /dev/null)
    stat=$(cat /sys/class/power_supply/battery/status 2> /dev/null)
    log "SM8750 battery ready: capacity=${cap}% status=${stat} voltage=${volt}uV"
    return 0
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

bring_up_modem() {
    # Boot SM8750 MSS modem (remoteproc1) backed by RAM-only rmt_storage loop
    # devices and read-only persist/rfs snapshot (zero UFS writes).
    service_control start dodge_rmt_storage > /dev/null 2>&1 || true
    service_control start dodge_tftp_server > /dev/null 2>&1 || true
    sleep 1
    if [ -w /sys/class/remoteproc/remoteproc1/state ]; then
        state=$(cat /sys/class/remoteproc/remoteproc1/state 2> /dev/null)
        if [ "$state" != "running" ]; then
            echo start > /sys/class/remoteproc/remoteproc1/state 2> /dev/null || true
        fi
    fi
    n=0
    while [ ! -c /dev/at_mdm0 ] && [ "$n" -lt 100 ]; do
        n=$((n + 1))
        sleep 0.1
    done
    if [ -c /dev/at_mdm0 ]; then
        chown root:riladapter_host /dev/at_mdm0 2> /dev/null || true
        chmod 0660 /dev/at_mdm0 2> /dev/null || true
    fi
    log "SM8750 modem ready: mss=$(cat /sys/class/remoteproc/remoteproc1/state 2> /dev/null || echo none) rmt=$(pidof rmt_storage 2> /dev/null || echo none) tftp=$(pidof tftp_server 2> /dev/null || echo none)"
}

bring_up_peripherals() {
    # Load SM8750 NFC (nxp-nci), Iris35 H.264 VPU (msm_video), and CamX camera
    # modules, bind-mount CameraProfiles.json at /sys_prod, and start dodge_camd.
    M=/vendor/android/vendor_dlkm/lib/modules
    n=0
    while [ ! -f "$M/msm_video.ko" ] && [ "$n" -lt 100 ]; do
        n=$((n + 1))
        sleep 0.1
    done

    for mod in nxp-nci.ko msm_video.ko camera.ko camera_extension.ko msm-eva.ko; do
        [ -f "$M/$mod" ] && insmod "$M/$mod" 2> /dev/null || true
    done

    if [ -c /dev/video33 ]; then
        chown camera_host:vcodec /dev/video33 2> /dev/null || true
        chmod 0666 /dev/video33 2> /dev/null || true
    fi
    if [ -c /dev/fingerprint_dev ]; then
        chown fingerprint_auth_host:fingerprint_auth_host /dev/fingerprint_dev 2> /dev/null || true
        chmod 0660 /dev/fingerprint_dev 2> /dev/null || true
    fi

    if [ -d /vendor/sys_prod ] && [ -d /sys_prod ] && ! grep -q ' /sys_prod ' /proc/mounts; then
        mount -o bind /vendor/sys_prod /sys_prod 2> /dev/null || true
    fi

    if [ ! -e /data/dodge-skip-camera ] && [ -x /vendor/bin/dodge-camd.sh ]; then
        n=0
        while ! grep -q ' /vendor/android/system/data ' /proc/mounts && [ "$n" -lt 100 ]; do
            n=$((n + 1))
            sleep 0.1
        done
        service_control start dodge_camd > /dev/null 2>&1 || true
    fi
    log "peripherals ready: nfc=$([ -c /dev/nq-nci ] && echo yes || echo no) venc=$([ -c /dev/video33 ] && echo yes || echo no) fp=$([ -c /dev/fingerprint_dev ] && echo yes || echo no) cvp=$([ -c /dev/cvp ] && echo yes || echo no)"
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
    refresh_battery_host || true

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

AUDIO_PID=""
if [ ! -e "$SKIP" ] && [ ! -e /data/dodge-skip-audio ]; then
    bring_up_audio &
    AUDIO_PID=$!
else
    no_sound &
fi
WIFI_PID=""
if [ ! -e "$SKIP" ] && [ ! -e /data/dodge-skip-wlan ]; then
    bring_up_wifi &
    WIFI_PID=$!
else
    no_wifi &
fi
PERIPH_PID=""
if [ ! -e "$SKIP" ]; then
    bring_up_peripherals &
    PERIPH_PID=$!
fi

settled
[ -n "$PERIPH_PID" ] && wait "$PERIPH_PID" || true
[ -n "$AUDIO_PID" ] && wait "$AUDIO_PID" || true
if [ ! -S /dev/dodge_audio.sock ]; then
    no_sound &
fi
[ -n "$WIFI_PID" ] && wait "$WIFI_PID" || true
if [ ! -d /sys/class/net/wlan0 ]; then
    no_wifi &
fi
post_boot_setup
