#!/system/bin/sh
# larry-bridge: bring up the phone's hardware that needs more than a built-in kernel driver.
# Started once by init in pre-init, after larry-mounts.sh (etc/init/larry_bridge.cfg); runs
# beside the rest of the boot.
#
# Audio: load the phone's own audio kernel modules and boot the audio DSP.  About 4 s later
# the sound card "holi-qrdsku1-snd-card" registers, and OpenHarmony's audio HDI host uses
# it through ALSA (lib64/libaudio_render_adapter.z.so, libaudio_capture_adapter.z.so).
#
# Modem: tqftpserv (its file server) and rmtfs (its storage; rmtfs also holds the modem
# running) are started as init services.  rmtfs serves RAM copies of the modem's storage
# partitions (-r): what the modem writes is gone at the next boot, and the partitions --
# the only copy of the phone's radio calibration and identity -- are never written.
#
# Wi-Fi: the WLAN firmware runs inside the modem.  larry-wlfw gives it board data,
# regulatory database and MAC address; when the kernel reports it ready the phone's own
# wlan driver module is loaded and switched on, and wlan0 appears.
#
# Bluetooth: nothing runs here.  OpenHarmony's HCI host drives the chip through
# lib64/libbt_vendor.z.so; this script only loads the power driver and sets node owners.
#
# Sensors: all of them sit behind the audio DSP.  It lists none until the phone's own
# sensor daemon (sscrpcd, an Android program) serves it their configuration, so that
# daemon runs in a chroot made of the phone's Android partitions (larry-android-root.sh).
# OpenHarmony then reads the sensors over QMI (lib64/libhdi_sensor_impl.z.so).
#
# Cameras: the phone's own camera library runs in the same chroot, inside the camera daemon
# (larry-camd.sh).  OpenHarmony's camera driver host gets the pictures from it over a
# socket (lib64/libcamera_host_vdi_impl_1.0.z.so) and waits for it at boot
# (larry-camera-host.sh).  Only in a vendor image that has the camera files (../camera).
#
# Video encoder: the kernel's driver is the phone's own; all it needs from here is the
# right owner on its device node.  The camera driver and lib64/passthrough/indirect/
# libavcenc_ohos.z.so (../venc) do the encoding.
#
# Product settings for applications: an application sees next to nothing of /vendor/etc,
# but it does see /sys_prod, the product layer of OpenHarmony's configuration search --
# an empty directory of the system image on this phone.  The vendor image's sys_prod
# directory goes over it (the Camera application looks for etc/camera/CameraProfiles.json).
#
# To leave a part out without a new image: touch /data/larry-skip-modem (no modem, no
# Wi-Fi), /data/larry-skip-wlan (modem, but the wlan driver is not loaded),
# /data/larry-skip-sensors or /data/larry-skip-camera.
export PATH=/system/bin:/vendor/bin
A=/vendor/android
M=$A/vendor_dlkm/lib/modules

MARK=/data/larry-bridge-trying     # crash-loop breaker, see larry-mounts.sh
SKIP=/dev/.larry-bridge-skipped

log() {   # the kernel log drops lines when it is flooded early in the boot: keep a copy
    echo "larry-bridge: $*" > /dev/kmsg
    echo "$(cut -d' ' -f1 /proc/uptime) bridge: $*" >> /dev/.larry.log
}

no_sound() {
    # audio_server without a sound card makes SceneBoard's calls into it block: the lock
    # screen and desktop freeze and restart for ever.  No sound is the lesser evil.
    n=0
    while ! pidof audio_server > /dev/null && [ $n -lt 600 ]; do n=$((n + 1)); sleep 0.1; done
    service_control stop audio_server > /dev/null 2>&1
}

settled() {   # the phone got through the bridge and stayed up: drop the crash-loop note
    while [ "$(cut -d. -f1 /proc/uptime)" -lt 40 ]; do sleep 1; done
    rm -f $MARK
    sync
}

# Never suspend: nothing has shown yet that this kernel resumes under OpenHarmony, and a
# phone that does not come back needs a hand on the power key.  (Screen off still works;
# only the kernel's suspend-to-RAM is held off.)
echo larry_no_suspend > /sys/power/wake_lock

if [ -d /vendor/sys_prod ]; then
    mount -o bind /vendor/sys_prod /sys_prod || log "mount on /sys_prod failed: applications get no product settings"
fi

if [ -e $SKIP ]; then log "skipped on this boot (see larry-mounts)"; no_sound; exit 0; fi

# The GPU (its device node was opened by larry-mounts.sh).  The render service is a
# "critical" service: five deaths within a minute and init reboots the phone.  A GPU
# driver that crashed it at every start would be a reboot loop with nobody able to stop
# it.  So its first five minutes are watched: at its second death the GPU's device node
# is closed to everybody, and the graphics libraries fall back to software rendering --
# very slow, but the phone stays up and says why -- until the next boot.
gpu_watch() {
    [ "$(stat -c %a /dev/kgsl-3d0 2> /dev/null)" = 666 ] || return 0
    last=
    deaths=0
    n=0
    while [ $n -lt 1500 ]; do
        pid=$(pidof render_service)
        if [ -n "$pid" ] && [ "$pid" != "$last" ]; then
            [ -n "$last" ] && deaths=$((deaths + 1))
            last=$pid
            if [ $deaths -ge 2 ]; then
                chmod 600 /dev/kgsl-3d0
                log "render_service died twice: GPU closed, software rendering until the next boot"
                return 0
            fi
        fi
        n=$((n + 1))
        sleep 0.2
    done
}
gpu_watch &

if [ ! -d $M ]; then
    log "no kernel modules at $M (larry-mounts.sh failed?)"
    no_sound; settled; exit 1
fi

# Three rules, each learned the hard way:
#  - a DSP crash must restart that DSP only.  The default restart level is "system": the
#    whole phone resets.
#  - every module is in before pd-mapper runs.  q6_pdr asks the kernel's service locator
#    for the audio domain when it loads; the answer is delivered once, and if it comes
#    before q6_notifier has registered for it the sound card never appears.
#  - pd-mapper must be answering within 300 s of boot.  After that the kernel's service
#    locator gives up until the next boot ("servloc: ... Unable to connect to service
#    locator!, rc = -62").
for s in /sys/bus/msm_subsys/devices/subsys*; do echo related > $s/restart_level; done
for m in snd_event_dlkm q6_pdr_dlkm q6_notifier_dlkm apr_dlkm adsp_loader_dlkm q6_dlkm \
         swr_dlkm wcd_core_dlkm mbhc_dlkm stub_dlkm pa_manager_dlkm pinctrl_lpi_dlkm bolero_cdc_dlkm \
         swr_ctrl_dlkm wcd9xxx_dlkm wsa881x_analog_dlkm va_macro_dlkm rx_macro_dlkm tx_macro_dlkm \
         wcd937x_slave_dlkm wcd938x_slave_dlkm wcd937x_dlkm wcd938x_dlkm sia81xx_dlkm aw87xxx_dlkm \
         aw882xx_dlkm tfa98xx-v6_dlkm btpower bt_fm_slim machine_dlkm platform_dlkm native_dlkm; do
    grep -q "^$(echo $m | sed 's/-/_/g') " /proc/modules || insmod $M/$m.ko || log "insmod $m failed"
done

service_control start pd_mapper > /dev/null 2>&1
sleep 1
if ! pidof pd-mapper > /dev/null; then
    log "init did not start pd_mapper, starting it here"
    /vendor/bin/pd-mapper $A/vendor/firmware_mnt/image > /dev/null 2>&1 &
    sleep 1
fi
echo 1 > /sys/kernel/boot_adsp/boot

modem=no
if [ -e /data/larry-skip-modem ]; then
    log "/data/larry-skip-modem: the modem stays off"
elif [ ! -e $A/vendor/firmware_mnt/image/modem.mdt ]; then
    log "no modem firmware at $A/vendor/firmware_mnt: the modem stays off"
else
    modem=yes
    service_control start tqftpserv > /dev/null 2>&1
    service_control start larry_wlfw > /dev/null 2>&1
    service_control start rmtfs > /dev/null 2>&1          # boots the modem
fi

sound=yes
n=0
while [ ! -e /proc/asound/card0/id ]; do
    n=$((n + 1))
    if [ $n -gt 200 ]; then
        log "no sound card 20 s after the DSP was started: stopping audio_server"
        sound=no
        break
    fi
    sleep 0.1
done
[ $sound = yes ] && log "sound card $(cat /proc/asound/card0/id) is up"

# Bluetooth.  OpenHarmony's HCI host (blue_host, uid 3021) powers the chip and loads its
# firmware itself when Bluetooth is switched on (lib64/libbt_vendor.z.so); all it needs
# from here is the btpower module (loaded above) and the two device nodes.
# etc/ueventd.config hands them over; this does the same again in case ueventd did not.
for n in /dev/btpower /dev/ttyHS0; do
    if [ -e $n ]; then chown 3021:3021 $n; chmod 0660 $n; else log "no $n: Bluetooth will not switch on"; fi
done

# Video encoder.  The camera driver host (uid 3028) encodes recordings on it, the codec
# service (group vcodec, 3073) everything else that asks OpenHarmony for H.264.
# etc/ueventd.config says so too; the system image's rule for /dev/video* comes first there.
if [ -e /dev/video33 ]; then
    chown 3028:3073 /dev/video33
    chmod 0660 /dev/video33
else
    log "no /dev/video33: no video encoder, recordings will have no picture"
fi

# Sensors.  They hang off the audio DSP ("sensor core"), which configures them from files
# that an Android daemon, sscrpcd, serves to it.  Without it the DSP lists no sensors at
# all.  That daemon is closed, so the phone's own copy runs in a chroot made of the
# phone's Android partitions (larry-android-root.sh).  /vendor/bin/ssc-probe shows the result.
sensors=no
[ $sound = yes ] && [ ! -e /data/larry-skip-sensors ] && sensors=yes
camera=no
[ -x /vendor/bin/larry-camd.sh ] && [ ! -e /data/larry-skip-camera ] && camera=yes
if [ $sensors = yes ] || [ $camera = yes ]; then
    if sh /vendor/bin/larry-android-root.sh up > /dev/null 2>> /dev/.larry.log; then
        if [ $sensors = yes ]; then
            service_control start sscrpcd > /dev/null 2>&1
            log "sensor daemon started"
        fi
        # Cameras.  The daemon loads the camera kernel module itself and says in
        # /data/log/larry/larry-camd.log how it got on.
        if [ $camera = yes ]; then
            service_control start larry_camd > /dev/null 2>&1
            log "camera daemon started"
        fi
    else
        log "no Android root: no sensors, no cameras"
    fi
fi

# Wi-Fi driver.  Loading the module only creates /dev/wlan; "ON" written there starts the
# driver, which needs the firmware ready (the write gives up after a few seconds if not).
if [ $modem = yes ] && [ ! -e /data/larry-skip-wlan ]; then
    n=0
    until grep -q fwstatus_ready /sys/bus/platform/drivers/icnss2/firmware_ready 2> /dev/null; do
        n=$((n + 1))
        [ $n -gt 400 ] && break
        sleep 0.1
    done
    if [ $n -gt 400 ]; then
        log "Wi-Fi firmware not ready 40 s after the modem was started: wlan driver not loaded"
    else
        grep -q "^wlan " /proc/modules || insmod $M/qca_cld3_wlan.ko || log "insmod qca_cld3_wlan failed"
        n=0
        while [ ! -c /dev/wlan ] && [ $n -lt 50 ]; do n=$((n + 1)); sleep 0.1; done
        echo -n ON > /dev/wlan || log "switching the wlan driver on failed"
        n=0
        while [ ! -e /sys/class/net/wlan0 ] && [ $n -lt 100 ]; do n=$((n + 1)); sleep 0.1; done
        if [ -e /sys/class/net/wlan0 ]; then log "wlan0 is up"; else log "no wlan0 10 s after the driver was switched on"; fi
    fi
fi

[ $sound = no ] && no_sound
settled
[ $sound = yes ] || exit 2
exit 0
