#!/bin/sh
# Bluetooth on the running phone WITHOUT a new vendor image: the runtime equivalent of what
# ../vendor/stage puts into the image.  Nothing here survives a reboot except the files under
# /data/local/tmp/bt and /data/vendor/bluetooth.
#
#   out/libbt_vendor.z.so           -> bind mount over /vendor/lib64/libbt_vendor.z.so
#   ueventd.config (vendor/stage)   -> chown blue_host /dev/ttyHS0 /dev/btpower
#   larry_bt.cfg   (vendor/stage)   -> mkdir /data/vendor/bluetooth
#   merge/hdf_devhost.cfg entry     -> blue_host started by hand as uid blue_host, CAP_NET_ADMIN
#
# Do NOT use it on an image that already starts blue_host (it refuses when one is running).
# Undo with phone-runtime-undo.sh.  Then: ohos-bluetoothTool enable-bt (see NOTES.md).
set -e
HERE=$(cd "$(dirname "$0")/.." && pwd)
HDC=${HDC:-hdc}
: "${SERIAL:?set SERIAL to the serial number of the phone, as hdc list targets shows it}"
h() { "$HDC" -t "$SERIAL" "$@"; }

h shell "mkdir -p /data/local/tmp/bt"
if h shell "pidof blue_host" | grep -q '[0-9]'; then
    echo "blue_host is already running on the phone: nothing done" >&2
    exit 1
fi
# a library that is still bind-mounted must not be overwritten in place
h shell "mount | grep -q ' /vendor/lib64/libbt_vendor.z.so ' && umount /vendor/lib64/libbt_vendor.z.so; true"
h file send "$HERE/out/libbt_vendor.z.so" /data/local/tmp/bt/libbt_vendor.z.so
h file send "$HERE/out/runas" /data/local/tmp/bt/runas
h file send "$HERE/out/larry-bttool" /data/local/tmp/bt/larry-bttool
h file send "$HERE/ohtest/out/larry-btohtest" /data/local/tmp/bt/larry-btohtest
h shell "cd /data/local/tmp/bt && chmod 755 runas larry-bttool larry-btohtest && chmod 644 libbt_vendor.z.so &&
mount --bind /data/local/tmp/bt/libbt_vendor.z.so /vendor/lib64/libbt_vendor.z.so &&
mkdir -p /data/vendor/bluetooth && chown 3021:3021 /data/vendor/bluetooth && chmod 770 /data/vendor/bluetooth &&
chown 3021:3021 /dev/ttyHS0 /dev/btpower || exit 1
# a statement of its own, with every descriptor redirected: anything else keeps the hdc shell open
setsid sh -c '/data/local/tmp/bt/runas 3021 3021 12 /vendor/bin/hdf_devhost -i 1 -n blue_host > /data/local/tmp/bt/blue_host.out 2>&1' < /dev/null > /dev/null 2>&1 &
sleep 2; ps -ef | grep blue_host | grep -v grep"
