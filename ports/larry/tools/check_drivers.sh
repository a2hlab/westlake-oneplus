#!/bin/sh
# Post-boot check of the N30's bridged hardware under OpenHarmony.  Run on the host.
#   SERIAL=<serial> check_drivers.sh [quick]      (HDC: path of hdc, default "hdc")
# Uses the test tools on the phone under /data/local/tmp/{sensors,misc,bt} (push_test_tools.sh).
HDC=${HDC:-hdc}
: "${SERIAL:?set SERIAL to the serial number of the phone, as hdc list targets shows it}"
p() { "$HDC" -t "$SERIAL" shell "$@"; }

echo "== boot log (/dev/.larry.log), uptime $(p 'cut -d" " -f1 /proc/uptime')"
p 'cat /dev/.larry.log'
echo "== DSPs"
p 'for s in /sys/bus/msm_subsys/devices/subsys*; do echo "  $(cat $s/name) $(cat $s/state) crashes=$(cat $s/crash_count)"; done; echo "  sound card: $(cat /proc/asound/card0/id 2>&1)"; echo "  wake lock: $(cat /sys/power/wake_lock)"; ls /sys/class/net | grep -E "wlan|p2p|rmnet_ipa" | xargs echo "  net:"'
echo "== services and driver hosts"
p 'for n in pd-mapper tqftpserv rmtfs larry-wlfw larry-touchd larry-clock sscrpcd audio_server render_service composer_host allocator_host audio_host wifi_host sensor_host vibrator_host blue_host sensors bluetooth_service wifi_manager_service locationhub; do pid=$(pidof $n); if [ -n "$pid" ]; then echo "  $n: pid $pid user $(stat -c %U /proc/${pid%% *})"; else echo "  $n: NOT RUNNING"; fi; done'
echo "== device nodes"
p 'ls -la /dev/btpower /dev/ttyHS0 /dev/kgsl-3d0 /sys/class/leds/vibrator/activate | cut -c1-90'
echo "== clock"
p '/vendor/bin/larry-clock status; date -u +"  phone %Y-%m-%d %H:%M:%S UTC"'; date -u +"  host  %Y-%m-%d %H:%M:%S UTC"
echo "== data partition and boot slots"
p 'top=; while read -r dev dir rest; do [ "$dir" = /data ] && top=$dev; done < /proc/mounts; r=; [ -e /dev/.larry-data-rescue ] && r=" (RESCUE: this is the spare partition)"; set -- $(df -h /data | tail -n 1); echo "  /data on $top$r: $2 in all, $3 used, $4 free"; for s in a b; do l=$(readlink /dev/block/by-name/boot_$s); n=${l##*/sd?}; f=$(sgdisk -i $n ${l%$n} 2> /dev/null | grep "Attribute flags" | cut -d: -f2); f=${f# }; b=${f#??}; b=$((0x${b%????????????})); echo "  slot $s: priority $((b & 3)), active $(((b >> 2) & 1)), tries $(((b >> 3) & 7)), successful $(((b >> 6) & 1)), unbootable $(((b >> 7) & 1)) (flags $f)"; done'
[ "$1" = quick ] && exit 0
echo "== sensors: what OpenHarmony's sensor service lists"
p 'hidumper -s 3601 -a -l 2>&1 | grep -c "isMockSensor:false" | xargs echo "  real sensors:"; hidumper -s 3601 -a -l 2>&1 | grep -c "isMockSensor:true" | xargs echo "  mock sensors:"'
echo "== sensors: events through the public interface (5 s: accelerometer 100 ms, barometer 200 ms, proximity, light)"
p 'cd /data/local/tmp/sensors && ./sensor-client 5 1:100 8:200 12 5 2>&1 | tail -6'
echo "== sensors needing permissions, as the msdp service (gyroscope 100 ms, pedometer)"
p 'cd /data/local/tmp/sensors && /data/local/tmp/misc/as-token msdp ./sensor-client 4 2:100 266 2>&1 | tail -4'
echo "== vibrator"
p '/data/local/tmp/misc/as-token foundation /system/bin/cli_tool/executable/ohos-vibratorControl isSupportEffect --effectId haptic.effect.hard 2>&1 | tail -1; cd /data/local/tmp/misc && ./as-token foundation ./vibtest once 60 2>&1 | tail -2'
echo "== Bluetooth: on, state, 6 s BLE scan, off"
p '/system/bin/cli_tool/executable/ohos-bluetoothTool enable-bt 2>&1 | tail -1; sleep 8; /system/bin/cli_tool/executable/ohos-bluetoothTool get-state 2>&1 | tail -1; /data/local/tmp/bt/larry-btohtest lescan 6 2>&1 | tail -1; /system/bin/cli_tool/executable/ohos-bluetoothTool disable-bt 2>&1 | tail -1; sleep 3; cat /sys/class/tty/ttyHS0/device/power/runtime_status; hilog -x 2>/dev/null | grep bt_vendor_larry | grep -E "up in|Permission" | sed -e "s/[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:/xx:xx:xx:xx:xx:/g" | tail -2 | cut -c1-200'
