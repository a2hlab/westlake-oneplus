#!/system/bin/sh
# larry-mounts: the phone's own Android partitions, read-only, under /vendor/android.
#
# OnePlus Nord N30 5G.  OpenHarmony lives in three extra logical partitions of `super`
# (ohroot_a, ohvendor_a, ohdata_a).  The Android ones are untouched and hold what this
# hardware needs and nobody can rebuild: the vendor kernel modules (they fit this kernel,
# which is built from the same source and configuration), the DSP/GPU/Wi-Fi/Bluetooth
# firmware, calibration data and the Android HALs.
#
# init runs this synchronously in pre-init (etc/init/larry_bridge.cfg).  The timing is the
# point: right after pre-init, init builds the "system" and "chipset" sandboxes by copying
# the mount tree under /vendor, so only what is mounted here by then exists for
# OpenHarmony's services -- and this kernel looks a firmware file up in the mount
# namespace of the process that asked for it.
#
#   /vendor/android/system        system_a       Android system (bionic, linker)
#   /vendor/android/vendor        vendor_a       with, as on Android:
#       .../vendor/firmware_mnt   modem_a          DSP, modem and Wi-Fi firmware
#       .../vendor/bt_firmware    bluetooth_a
#       .../vendor/dsp            dsp_a            DSP-side libraries (audio, sensors)
#   /vendor/android/odm           odm_a
#   /vendor/android/vendor_dlkm   vendor_dlkm_a  kernel modules
#   /vendor/android/firmware      one directory with every firmware file, for the kernel
#
# Everything is mounted read-only; nothing here writes to the phone's storage.
export PATH=/system/bin:/vendor/bin
A=/vendor/android
F=$A/firmware
SUPER=/dev/block/oh-super          # the whole `super` partition, made by the first-stage init

log() {   # the kernel log drops lines this early in the boot: keep a copy
    echo "larry-mounts: $*" > /dev/kmsg
    echo "$(cut -d' ' -f1 /proc/uptime) mounts: $*" >> /dev/.larry.log
}

# Crash-loop breaker.  Loading the phone's drivers this early is the one thing here that
# could take the kernel down, and a phone that dies on every boot leaves nobody to fix it.
# So: leave a note on /data that the bridge is being tried; larry-bridge.sh removes it once
# the phone has been up for 40 s.  A note found at boot means the last boot did not get
# that far: skip the whole bridge once (no sound and no GPU on that boot), so the phone
# comes up and can be looked at.  tools/reboot_oh.py removes the note before a deliberate reboot; a
# forced power-off in the first 40 s costs one boot without sound.
MARK=/data/larry-bridge-trying
SKIP=/dev/.larry-bridge-skipped
if [ -e $MARK ]; then
    rm -f $MARK
    sync
    : > $SKIP
    [ -c /dev/kgsl-3d0 ] && chmod 600 /dev/kgsl-3d0     # and no GPU either, see the end
    log "the last boot died in its first 40 s: no driver bridge and no GPU on this boot"
    exit 0
fi
: > $MARK && sync

# Device nodes come from ueventd, which init started a moment ago.  Bounded: init waits
# for this script.
n=0
while [ ! -b $SUPER ] || [ ! -b /dev/block/loop11 ] || [ ! -b /dev/block/by-name/dsp_a ]; do
    n=$((n + 1))
    if [ $n -gt 50 ]; then log "block devices still missing after 5 s, giving up"; exit 1; fi
    sleep 0.1
done

# Logical partitions: byte offset and size inside super, slot 0 of this phone's LP
# metadata (the first-stage init maps ohroot_a/ohvendor_a/ohdata_a the same way, on
# loop4-6).  They change only if the Android side is reinstalled or resized.
part() {  # directory loop-number offset size fstype options
    grep -q " $A/$1 " /proc/mounts && return 0
    losetup -r -o $3 -S $4 /dev/block/loop$2 $SUPER || { log "losetup for $1 failed"; return 1; }
    mount -t $5 -o $6 /dev/block/loop$2 $A/$1 || { log "mount $1 failed"; return 1; }
}
part vendor_dlkm  8 5281677312   10174464 erofs ro
part vendor       9 4898422784  383209472 erofs ro
part odm         10    1048576  578146304 erofs ro
part system      11 3119513600 1179963392 ext4  ro,noload

# Physical partitions, at the places Android mounts them inside /vendor.
byname() {  # directory partition fstype options
    grep -q " $A/vendor/$1 " /proc/mounts && return 0
    mount -t $3 -o $4 /dev/block/by-name/$2 $A/vendor/$1 || { log "mount $1 failed"; return 1; }
}
if grep -q " $A/vendor " /proc/mounts; then
    byname firmware_mnt modem_a     vfat ro
    byname bt_firmware  bluetooth_a vfat ro
    byname dsp          dsp_a       ext4 ro,noload
fi

# One firmware directory.  The kernel's loader takes a single extra path where Android
# searches several: link every file, the first directory that has a name wins (Android's
# order: /odm/firmware, /vendor/firmware, /vendor/firmware_mnt/image, /odm/etc/wifi).
if ! grep -q " $F " /proc/mounts; then
    mount -t tmpfs -o size=4m,mode=755 tmpfs $F || { log "tmpfs for firmware links failed"; exit 1; }
fi
for d in $A/odm/firmware $A/vendor/firmware $A/vendor/firmware_mnt/image $A/odm/etc/wifi \
         $A/vendor/bt_firmware/image; do
    [ -d $d ] && ln -s $d/* $F/ 2> /dev/null
done
# The wlan driver asks for wlan/qca_cld/WCNSS_qcom_cfg.ini.  Android's /vendor/firmware/wlan
# reaches it through absolute symlinks (/odm/vendor/etc/wifi/...), which lead nowhere here.
rm -f $F/wlan
mkdir -p $F/wlan/qca_cld
ln -s $A/odm/vendor/etc/wifi/WCNSS_qcom_cfg.ini $F/wlan/qca_cld/WCNSS_qcom_cfg.ini

echo -n $F > /sys/module/firmware_class/parameters/path
log "$(grep -c " $A/" /proc/mounts) mounts under $A, $(ls $F | wc -l) firmware files"

# The GPU's device node.  On Android it is world read/write (vendor ueventd.rc): every
# process that draws with the GPU opens it.  ueventd makes it root-only here, and it is
# opened up at this point and nowhere else, so that whatever went wrong above (and on the
# boot after a crash, see the top) leaves the GPU closed: the graphics libraries then
# render in software -- very slowly, but nothing fails.  The GPU needs its firmware from
# the directory just set up in any case.
# /data/larry-skip-gpu keeps it closed without a new image.
n=0
while [ ! -c /dev/kgsl-3d0 ] && [ $n -lt 20 ]; do n=$((n + 1)); sleep 0.1; done
if [ ! -c /dev/kgsl-3d0 ]; then
    log "no /dev/kgsl-3d0: software rendering"
elif [ -e /data/larry-skip-gpu ]; then
    chmod 600 /dev/kgsl-3d0
    log "/data/larry-skip-gpu: GPU closed, software rendering"
else
    chmod 666 /dev/kgsl-3d0
fi
exit 0
