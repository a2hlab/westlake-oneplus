#!/system/bin/sh
# move_data.sh: the one-time move of OpenHarmony's data from the spare data partition
# (ohdata_a inside `super`, on loop6) to the phone's own data partition, `userdata`.
#
# Runs on the phone, from a running OpenHarmony whose /data is the spare (larry-data.sh
# says "RESCUE" in /dev/.larry.log on such a boot) and whose `userdata` is blank:
#
#   hdc file send ports/larry/tools/move_data.sh /dev/.larry-move.sh
#   hdc shell 'nohup sh /dev/.larry-move.sh > /dev/.larry-move.log 2>&1 &'
#   hdc shell cat /dev/.larry-move.log          # until it says DONE or STOPPED
#
# Start it detached and keep its output off /data, as above: while the file system is
# frozen, whatever writes to /data waits, a shell included.
#
# What it does: checks that the target is blank and larger than the source; freezes /data,
# copies the partition block for block, thaws (about ten seconds for 1.5 GiB); checks the
# copy, grows it to the size of the target, checks again; mounts it read-only beside the
# live one and compares the file counts and init's token file.  It stops at the first
# thing that is not as expected, and it never writes a target that holds a file system.
# After DONE: reboot.  init then mounts `userdata` over the spare (etc/fstab.larry).
#
# What is written to /data between the thaw and the reboot stays on the spare and is not
# in the copy: reboot right after.
#
#   move_data.sh [SOURCE TARGET DIRECTORY]      other devices, for trying it on stand-ins
export PATH=/system/bin:/vendor/bin
SRC=${1:-/dev/block/loop6}
DST=${2:-/dev/block/by-name/userdata}
DIR=${3:-/data}
TRIAL=/dev/.larry-move-trial

say() { echo "$(cut -d' ' -f1 /proc/uptime) $*"; }
stop() { say "STOPPED: $*"; exit 1; }
count() { find "$1" -xdev -type f 2> /dev/null | wc -l; }

[ -b "$SRC" ] && [ -b "$DST" ] || stop "no block device $SRC or $DST"
real=$(readlink -f "$DST")
size=$(blockdev --getsize64 "$SRC")
room=$(blockdev --getsize64 "$DST")
# The sizes are beyond what this shell's arithmetic holds: compare them as MiB.
size_mb=$(( $(blockdev --getsz "$SRC") / 2048 ))
room_mb=$(( $(blockdev --getsz "$DST") / 2048 ))
[ "$size_mb" -gt 0 ] && [ "$room_mb" -ge "$size_mb" ] || stop "$DST ($room bytes) is smaller than $SRC ($size bytes)"
top=
while read -r dev dir rest; do
    [ "$dir" = "$DIR" ] && top=$dev
    [ "$dev" = "$DST" ] || [ "$dev" = "$real" ] && stop "$DST is mounted on $dir"
done < /proc/mounts
[ "$top" = "$SRC" ] || stop "$DIR is on ${top:-nothing}, not on $SRC"
found=$(blkid "$DST" 2> /dev/null)
[ -z "$found" ] || stop "$DST is not blank: $found"

sync
say "freezing $DIR"
fsfreeze -f "$DIR" || stop "freeze failed"
say "copying $size bytes from $SRC to $DST"
dd if="$SRC" of="$DST" bs=4194304 2>&1 | tail -n 1
sync
blockdev --flushbufs "$DST"
fsfreeze -u "$DIR" || stop "$DIR IS STILL FROZEN: thaw it with fsfreeze -u $DIR"
say "$DIR thawed"

say "checking the copy"
e2fsck -fy "$DST" > /dev/.larry-move-fsck.txt 2>&1
rc=$?
tail -n 1 /dev/.larry-move-fsck.txt
[ $rc -le 1 ] || stop "e2fsck on the copy ended with $rc (see /dev/.larry-move-fsck.txt)"
say "growing it to $room bytes"
resize2fs "$DST" 2>&1 | tail -n 2 | head -n 1
e2fsck -fn "$DST" > /dev/.larry-move-fsck.txt 2>&1 || stop "e2fsck after growing ended with $? (see /dev/.larry-move-fsck.txt)"
tail -n 1 /dev/.larry-move-fsck.txt

mkdir -p $TRIAL
mount -t ext4 -o ro,noatime "$DST" $TRIAL || stop "the copy does not mount"
a=$(count "$DIR")
b=$(count $TRIAL)
t=service/el0/access_token/nativetoken.json
same=yes
if [ -f "$DIR/$t" ]; then
    [ "$(sha256sum < "$DIR/$t")" = "$(sha256sum < $TRIAL/$t 2> /dev/null)" ] || same=no
fi
df -h $TRIAL | tail -n 1
umount -D $TRIAL 2> /dev/null || umount $TRIAL     # -D: a stand-in on a loop device stays attached
rmdir $TRIAL
say "files: $a on $DIR now, $b in the copy; init's token file the same: $same"
# The live side goes on changing after the thaw, so the counts may differ by the few files
# the system made or removed in these seconds; the token file may not differ.
[ $same = yes ] || stop "the copy's token file differs from the live one"
[ "$b" -gt 0 ] || stop "the copy holds no files"
say "DONE: reboot now"
