#!/bin/sh
# Runs on the phone.  Powers the N30's panel down and up for real, N times, then leaves the
# display "off" with the panel powered and the backlight at 0, which is the state
# tp_picture.sh needs to check whether the glass shows a picture.
#
#   panel_cycle.sh [CYCLES]        default 1
#
# The composer powers the panel down unless /data/local/tmp/larry-panel-keep-powered
# exists; this script removes that file for the cycles and creates it for the dark state at
# the end.  Remove it again afterwards to return to the normal behaviour:
#   rm /data/local/tmp/larry-panel-keep-powered
N=${1:-1}
K=/data/local/tmp/larry-panel-keep-powered
st() { echo "$1: $(hidumper -s 3301 -a -s 2>/dev/null | grep 'Current State' | cut -c16-28) dpms $(cat /sys/class/drm/card0-DSI-1/dpms) bl $(cat /sys/class/backlight/panel0-backlight/brightness) up $(cut -d' ' -f1 /proc/uptime)"; }
st "start"
rm -f $K
power-shell wakeup > /dev/null 2>&1; sleep 2
for i in $(seq 1 $N); do
  power-shell suspend > /dev/null 2>&1; sleep 3; st "cycle $i, off"
  power-shell wakeup > /dev/null 2>&1; sleep 3; st "cycle $i, on"
done
touch $K
power-shell suspend > /dev/null 2>&1; sleep 2; st "dark, panel kept powered"
