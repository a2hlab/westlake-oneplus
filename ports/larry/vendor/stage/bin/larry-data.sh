#!/system/bin/sh
# larry-data: which data partition this boot runs on, and what to do when it is the spare.
#
# OpenHarmony's data live on the phone's own data partition, `userdata`.  A system without
# /data does not come up at all, and nobody could reach the phone then, not even to look:
# right after its own mount of /data, and before any script of ours can run, init reads
# every service's access token from a file there, which it must be able to lock.  With
# nothing mounted, or something read-only, or something mounted later, every service
# starts without a token, the token service crashes and init restarts the phone, again
# and again (all three were tried).  So init itself is given two lines (etc/fstab.larry):
#
#     /dev/block/loop6             /data  ext4  ...   the spare: ohdata_a inside `super`,
#                                                     mapped by the first-stage init
#     /dev/block/by-name/userdata  /data  ext4  ...   the real one, mounted over it
#
# init mounts both, in that order; a mount that fails is skipped.  Normally the second one
# covers the first, which then just sits underneath: nothing can reach it, and nothing is
# written to it but the bookkeeping of mounting.  When userdata cannot be mounted --
# erased, damaged, or its device node late -- the spare is what /data shows, and init has
# read tokens and settings from it like on any other boot.
#
# This script runs right after, synchronously in pre-init (etc/init/larry_bridge.cfg):
#  - /data is userdata: nothing to do;
#  - /data is the spare: say so.  The phone then runs on the spare data -- whatever they
#    were when userdata was set up.  /dev/.larry-data-rescue exists,
#    the boot log has a line, and /data/log/larry/data-rescue.*.txt keeps what the kernel
#    and the system said 20, 60 and 150 seconds after the start.  userdata is not written,
#    and nothing is ever formatted here (docs/FLASHING.md, section 10, says how userdata
#    is set up);
#  - there is no /data at all: nothing can run on that.  The phone restarts into the
#    bootloader, where a computer can reach it without anyone pressing keys.
export PATH=/system/bin:/vendor/bin
DATA=/dev/block/by-name/userdata
SPARE=/dev/block/loop6
D=/data
NOTE=/dev/.larry-data
OPTS=nosuid,nodev,noatime

log() {
    echo "larry-data: $*" > /dev/kmsg
    echo "$(cut -d' ' -f1 /proc/uptime) data: $*" >> /dev/.larry.log
}

keep_record() {   # runs on beside the boot; init does not wait for it
    (
        mkdir -p $D/log/larry
        for t in 20 60 150; do
            while [ "$(cut -d. -f1 /proc/uptime)" -lt $t ]; do sleep 1; done
            {
                echo "== data-rescue, $(cut -d' ' -f1 /proc/uptime) s after the start"
                cat /dev/.larry.log
                echo "-- mounts"; cat /proc/mounts
                echo "-- processes"; ps -A
                echo "-- kernel"; dmesg
                echo "-- system"; timeout 15 hilog -x | tail -n 4000
            } > $D/log/larry/data-rescue.$t.txt 2>&1
            sync
        done
    ) > /dev/null 2>&1 &
}

# What is mounted on /data: the last line for it is the one on top.
top=
while read -r dev dir rest; do
    [ "$dir" = $D ] && top=$dev
done < /proc/mounts

case "$top" in
$DATA)
    exit 0
    ;;
$SPARE)
    if blkid $DATA 2> /dev/null | grep -q 'TYPE="ext4"'; then
        why="$DATA holds a file system that init could not mount"
    elif [ -b $DATA ]; then
        why="$DATA holds no ext4 file system"
    else
        why="there is no $DATA"
    fi
    if ! touch $D/.larry-data-probe 2> /dev/null && ! mount -o remount,rw,$OPTS $D; then
        log "$why, and the spare data partition cannot be written; restarting into the bootloader"
        sleep 4
        larry-reset bootloader
        exit 1
    fi
    rm -f $D/.larry-data-probe
    : > $NOTE-rescue
    log "RESCUE: $why; running on the spare data partition (ohdata_a)"
    keep_record
    exit 0
    ;;
esac
log "no /data at all (on top of it: ${top:-nothing}); restarting into the bootloader"
sleep 4
larry-reset bootloader      # init is waiting for this script and cannot be asked to
exit 1
