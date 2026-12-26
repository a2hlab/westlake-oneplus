#!/system/bin/sh
# infiniti-bridge: OnePlus 15 (CPH2747 / SM8850, slot A) OpenHarmony 7 bring-up helper.
export PATH=/system/bin:/vendor/bin

MARK=/data/infiniti-bridge-trying
SKIP=/dev/.infiniti-bridge-skipped

log() {
    echo "infiniti-bridge: $*" > /dev/kmsg
    line="$(cut -d' ' -f1 /proc/uptime) bridge: $*"
    echo "$line" >> /dev/.infiniti.log
    if [ -d /data/log/infiniti ]; then
        echo "$line" >> /data/log/infiniti/boot.log
    fi
}

crumb() {
    log "step: $*"
    [ -d /data/log/infiniti ] && sync
}

find_rproc() {
    # Locate /sys/class/remoteproc/remoteprocN by name substring (e.g. "remoteproc-adsp", "remoteproc-mss").
    for r in /sys/class/remoteproc/remoteproc*; do
        [ -r "$r/name" ] || continue
        if grep -q "$1" "$r/name" 2> /dev/null; then
            echo "$r"
            return 0
        fi
    done
    return 1
}

lock_suspend() {
    if [ -e /data/infiniti-allow-suspend ]; then
        [ -w /sys/power/wake_unlock ] && echo infiniti_no_suspend > /sys/power/wake_unlock 2> /dev/null || true
        [ -e /sys/power/state ] && chmod 0644 /sys/power/state 2> /dev/null || true
        return 0
    fi
    [ -w /sys/power/wake_lock ] && echo infiniti_no_suspend > /sys/power/wake_lock 2> /dev/null || true
    if [ -e /sys/power/state ]; then
        chown root root /sys/power/state 2> /dev/null || true
        chmod 0444 /sys/power/state 2> /dev/null || true
    fi
}

no_sound() {
    n=0
    while ! pidof audio_server > /dev/null 2>&1 && [ "$n" -lt 600 ]; do
        n=$((n + 1))
        sleep 0.1
    done
    service_control stop audio_server > /dev/null 2>&1 || true
}

no_wifi() {
    n=0
    while ! pidof wifi_manager_service > /dev/null 2>&1 && [ "$n" -lt 600 ]; do
        n=$((n + 1))
        sleep 0.1
    done
    service_control stop wifi_manager_service > /dev/null 2>&1 || true
}

bring_up_audio() {
    # Bring up SM8850 ADSP (remoteproc-adsp), FastRPC audio_pd loaders,
    # canoe-mtp-snd-card (dual tfa98xx smart PAs + WCD939x mics), and infiniti-audiod.
    M=/vendor/android/vendor_dlkm/lib/modules
    n=0
    while [ ! -f "$M/machine_dlkm.ko" ] && [ "$n" -lt 100 ]; do
        n=$((n + 1))
        sleep 0.1
    done

    if [ ! -x /vendor/android/system/data/local/tmp/infiniti-audiod ] && [ ! -e /data/infiniti-force-adsp ]; then
        log "infiniti-audiod not installed yet; deferring ADSP/audio bring-up"
        return 1
    fi

    crumb "audio_dlkms"
    for mod in \
        frpc-adsprpc.ko \
        oplus_mm_kevent.ko oplus_mm_kevent_fb.ko \
        oplus_typec_switch_i2c.ko wcd_usbss_i2c.ko \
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
        oplus_audio_tfa98xx_v6.ko \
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

    start_svc infiniti_pd_mapper pd-mapper || log "infiniti_pd_mapper failed to start"
    start_svc infiniti_adsprpcd adsprpcd || log "infiniti_adsprpcd failed to start"
    start_svc infiniti_audioadsprpcd audioadsprpcd || log "infiniti_audioadsprpcd failed to start"
    if [ ! -d /vendor/android/system/mnt/vendor/persist/sensors/registry ] && [ -x /vendor/bin/infiniti-android-root.sh ]; then
        /vendor/bin/infiniti-android-root.sh up > /dev/null 2>&1 || true
    fi
    start_svc infiniti_sscrpcd sscrpcd || log "infiniti_sscrpcd failed to start"
    sleep 0.5

    ADSP_RP=$(find_rproc "remoteproc-adsp" || true)
    if [ -n "$ADSP_RP" ] && [ -w "$ADSP_RP/state" ]; then
        state=$(cat "$ADSP_RP/state" 2> /dev/null)
        if [ "$state" != "running" ]; then
            crumb "start_adsp($ADSP_RP)"
            echo start > "$ADSP_RP/state" 2> /dev/null || true
        fi
    fi

    if [ -x /vendor/android/system/data/local/tmp/infiniti-btd ]; then
        start_svc infiniti_btd infiniti-btd || log "infiniti_btd failed to start"
    fi

    if [ ! -e /data/infiniti-skip-modem ] && [ -e /dev/block/bootdevice/by-name/modemst1 ]; then
        bring_up_modem &
    fi

    refresh_battery_host || true

    if [ ! -x /vendor/android/system/data/local/tmp/infiniti-audiod ]; then
        log "infiniti-audiod not installed; ADSP+battery started"
        return 1
    fi

    n=0
    while [ ! -e /proc/asound/card0/id ] && [ "$n" -lt 100 ]; do
        n=$((n + 1))
        sleep 0.1
    done
    if [ ! -e /proc/asound/card0/id ]; then
        log "canoe-mtp-snd-card did not register within 10 s"
        return 1
    fi

    start_svc infiniti_audiod infiniti-audiod || log "infiniti_audiod failed to start"
    n=0
    while [ ! -S /dev/dodge_audio.sock ] && [ "$n" -lt 100 ]; do
        n=$((n + 1))
        sleep 0.1
    done
    if [ -S /dev/dodge_audio.sock ]; then
        log "SM8850 audio ready: $(cat /proc/asound/card0/id 2> /dev/null)"
        return 0
    fi
    log "audio socket did not appear within 10 s"
    return 1
}

refresh_battery_host() {
    n=0
    while [ ! -r /sys/class/power_supply/battery/capacity ] && [ "$n" -lt 150 ]; do
        n=$((n + 1))
        sleep 0.1
    done
    if [ ! -r /sys/class/power_supply/battery/capacity ]; then
        log "battery sysfs did not appear within 15 s"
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
    log "SM8850 battery ready: capacity=${cap}% status=${stat} voltage=${volt}uV"
    return 0
}

bring_up_wifi() {
    M=/vendor/android/vendor_dlkm/lib/modules
    RFKILL=/vendor/lib/modules/rfkill.ko
    n=0
    while [ ! -f "$M/cnss2.ko" ] && [ "$n" -lt 100 ]; do
        n=$((n + 1))
        sleep 0.1
    done
    if [ ! -f "$M/cnss2.ko" ] || [ ! -f "$M/qca_cld3_peach_v2.ko" ] || [ ! -f "$RFKILL" ]; then
        log "missing Wi-Fi modules (cnss2/qca_cld3_peach_v2/rfkill)"
        return 1
    fi
    crumb "wifi_cnss"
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
        crumb "wifi_fs_ready"
        echo 1 > /sys/kernel/cnss/fs_ready 2> /dev/null || true
    fi
    insmod "$RFKILL" 2> /dev/null || true
    crumb "wifi_peach_v2"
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
    crumb "wifi_dev_wlan_on"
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
    service_control start infiniti_rmt_storage > /dev/null 2>&1 || true
    service_control start infiniti_tftp_server > /dev/null 2>&1 || true
    sleep 1
    MSS_RP=$(find_rproc "remoteproc-mss" || true)
    if [ -n "$MSS_RP" ] && [ -w "$MSS_RP/state" ]; then
        state=$(cat "$MSS_RP/state" 2> /dev/null)
        if [ "$state" != "running" ]; then
            echo start > "$MSS_RP/state" 2> /dev/null || true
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
    log "SM8850 modem ready: mss=$([ -n "$MSS_RP" ] && cat "$MSS_RP/state" 2> /dev/null || echo none)"
}

bring_up_peripherals() {
    M=/vendor/android/vendor_dlkm/lib/modules
    n=0
    while [ ! -f "$M/msm_video.ko" ] && [ "$n" -lt 100 ]; do
        n=$((n + 1))
        sleep 0.1
    done

    crumb "peripherals_dlkms"
    for mod in stm_nfc_i2c.ko nxp-nci.ko msm_video.ko leds-qcom-flash.ko smmu_proxy_dlkm.ko camera.ko camera_extension.ko frpc-adsprpc.ko msm-eva.ko; do
        [ -f "$M/$mod" ] && insmod "$M/$mod" 2> /dev/null || true
    done

    # Start SM8850 CDSP (remoteproc-cdsp) + cdsprpcd required by CamX JPEG still encoder.
    service_control start infiniti_cdsprpcd > /dev/null 2>&1 || true
    CDSP_RP=$(find_rproc "remoteproc-cdsp" || true)
    if [ -n "$CDSP_RP" ] && [ -w "$CDSP_RP/state" ]; then
        state=$(cat "$CDSP_RP/state" 2> /dev/null)
        if [ "$state" != "running" ]; then
            echo start > "$CDSP_RP/state" 2> /dev/null || true
        fi
    fi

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

    if [ ! -e /data/infiniti-skip-camera ] && [ -x /vendor/bin/infiniti-camd.sh ]; then
        n=0
        while ! grep -q ' /vendor/android/system/data ' /proc/mounts && [ "$n" -lt 100 ]; do
            n=$((n + 1))
            sleep 0.1
        done
        service_control start infiniti_camd > /dev/null 2>&1 || true
    fi
    log "peripherals ready: nfc=$([ -c /dev/nq-nci ] && echo yes || echo no) venc=$([ -c /dev/video33 ] && echo yes || echo no) fp=$([ -c /dev/fingerprint_dev ] && echo yes || echo no)"
}

post_boot_setup() {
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

for r in /sys/class/remoteproc/remoteproc*; do
    [ -w "$r/recovery" ] && echo enabled > "$r/recovery" 2> /dev/null || true
done
for s in /sys/bus/msm_subsys/devices/subsys*; do
    [ -w "$s/restart_level" ] && echo related > "$s/restart_level" 2> /dev/null || true
done

log "udc=$(ls /sys/class/udc 2> /dev/null | tr '\n' ' ') dri=$(ls /dev/dri 2> /dev/null | tr '\n' ' ')"

# Wait for /data mount before reading skip flags or arming the 40-second crash-loop breaker.
n=0
while ! grep -q ' /data ' /proc/mounts && [ "$n" -lt 150 ]; do
    n=$((n + 1))
    sleep 0.1
done
mkdir -p /data/log/infiniti 2> /dev/null || true
if [ -e "$MARK" ]; then
    rm -f "$MARK"
    sync
    : > "$SKIP"
    log "previous boot died within 40 s: skipping extra driver bring-up on this boot"
elif grep -q ' /data ' /proc/mounts; then
    : > "$MARK"
    sync
fi

if [ -e "$SKIP" ]; then
    log "skipped extra bring-up by crash-loop breaker"
fi

if [ -e /data/infiniti-skip-gpu ] && [ -c /dev/kgsl-3d0 ]; then
    chmod 600 /dev/kgsl-3d0
    log "/data/infiniti-skip-gpu active: GPU closed"
fi

AUDIO_PID=""
if [ ! -e "$SKIP" ] && [ ! -e /data/infiniti-skip-audio ]; then
    bring_up_audio &
    AUDIO_PID=$!
else
    no_sound &
fi
WIFI_PID=""
if [ ! -e "$SKIP" ] && [ ! -e /data/infiniti-skip-wlan ]; then
    bring_up_wifi &
    WIFI_PID=$!
else
    no_wifi &
fi
PERIPH_PID=""
if [ ! -e "$SKIP" ] && [ ! -e /data/infiniti-skip-periph ]; then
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
