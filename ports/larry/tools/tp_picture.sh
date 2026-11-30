#!/bin/sh
# Runs on the phone.  Is the liquid crystal following the scan-out buffer?
#
#   tp_picture.sh OUT_DIR [CYCLES]
#
# Needs the display reported off with the panel still powered and the backlight at 0, so
# that nobody draws and nothing is visible: panel_cycle.sh leaves the phone in that state.
# Paints white / black / half-and-half patterns into the scan-out buffer (fbpaint) and
# reads the in-cell touch sensor's raw capacitance map after each (the touch driver's
# "baseline" debug read, which reloads the touch firmware every time).  The buffer is put
# back at the end, and the run stops at once if the system wakes up meanwhile.
# Copy OUT_DIR to the computer and analyse it with tp_picture.py.
D=${1:?usage: tp_picture.sh OUT_DIR [CYCLES]}; N=${2:-4}
case "$0" in */*) P=${0%/*}/fbpaint ;; *) P=./fbpaint ;; esac     # fbpaint lies next to this script
B=/proc/touchpanel/debug_info/baseline
BL=/sys/class/backlight/panel0-backlight/brightness
mkdir -p $D; rm -f $D/*.txt $D/saved.raw
awake() { hidumper -s 3301 -a -s 2>/dev/null | grep "Current State" | grep -q AWAKE; }
ready() { ! awake && [ "$(cat $BL)" = 0 ] && [ "$(cat /sys/class/drm/card0-DSI-1/dpms)" = On ]; }
if ! ready; then
  echo "needs the display off with the panel still powered and the backlight at 0: run panel_cycle.sh first"
  exit 1
fi
$P save $D/saved.raw > /dev/null || exit 1
echo "start $(cut -d' ' -f1 /proc/uptime) dpms $(cat /sys/class/drm/card0-DSI-1/dpms) bl $(cat $BL)" > $D/log.txt
stop=0
for i in $(seq 1 $N); do
  for pat in "fill ffffff" "fill 000000" "lr ffffff 000000" "lr 000000 ffffff" "tb ffffff 000000" "tb 000000 ffffff"; do
    if ! ready; then stop=1; break; fi
    name=$(echo "$pat" | sed 's/ /_/g')
    $P $pat > /dev/null
    sleep 0.6
    for k in 1 2 3; do cat $B > $D/$name-$i-$k.txt; sleep 0.2; done
  done
  [ $stop = 1 ] && break
done
$P restore $D/saved.raw > /dev/null && rm -f $D/saved.raw
echo "end $(cut -d' ' -f1 /proc/uptime) stopped_early $stop bl $(cat $BL)" >> $D/log.txt
cat $D/log.txt
