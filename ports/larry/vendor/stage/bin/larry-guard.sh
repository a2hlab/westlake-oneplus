#!/system/bin/sh
# larry-guard: a way back when a test image does not come up.
#
# Before rebooting into something untested, the development host creates
# /data/larry-guard-armed and removes it when it has seen the phone come up
# (tools/reboot_oh.py).  While the file is there:
#  - 3 minutes into a boot, nobody could reach the phone: go to the bootloader, where the
#    host can flash a known-good image without anyone pressing keys;
#  - a second boot (the first one ended in a reboot, as when a critical service crashes
#    in a loop and init restarts the phone): go to the bootloader at once.
# Without the file this does nothing.
export PATH=/system/bin:/vendor/bin
FLAG=/data/larry-guard-armed
SEEN=/data/larry-guard-booted
if [ ! -f $FLAG ]; then rm -f $SEEN; exit 0; fi
if [ -f $SEEN ]; then
    rm -f $FLAG $SEEN
    sync
    echo "larry-guard: second boot while armed, rebooting to the bootloader" > /dev/kmsg
    reboot bootloader
    exit 0
fi
: > $SEEN
sync
echo "larry-guard: armed, waiting 180 s for the host" > /dev/kmsg
sleep 180
[ -f $FLAG ] || { rm -f $SEEN; exit 0; }
rm -f $FLAG $SEEN
sync
echo "larry-guard: host never arrived, rebooting to the bootloader" > /dev/kmsg
reboot bootloader
