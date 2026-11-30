#!/bin/sh
# Send the test tools that check_drivers.sh and the per-area checks use to the phone
# (/data/local/tmp/<area>/).  They are built by ../build-ndk.sh and, for larry-btohtest,
# ../bt/ohtest/build_ohtest.py; what has not been built is reported and skipped.
#   SERIAL=<serial> push_test_tools.sh          (HDC: path of hdc, default "hdc")
cd "$(dirname "$0")/.."
HDC=${HDC:-hdc}
: "${SERIAL:?set SERIAL to the serial number of the phone, as hdc list targets shows it}"
send() {  # local file   directory under /data/local/tmp   mode
    if [ ! -f "$1" ]; then echo "not built, skipped: $1"; return; fi
    "$HDC" -t "$SERIAL" shell "mkdir -p /data/local/tmp/$2" > /dev/null
    "$HDC" -t "$SERIAL" file send "$1" "/data/local/tmp/$2/${1##*/}" | tail -1
    "$HDC" -t "$SERIAL" shell "chmod $3 /data/local/tmp/$2/${1##*/}" > /dev/null
}
send sensors/out/sensor-client       sensors 755
send misc/out/as-token               misc    755
send misc/out/vibtest                misc    755
send misc/out/tap                    misc    755
send tools/out/fbpaint               tools   755
send tools/out/fbstat                tools   755
send tools/out/jpgstat               tools   755
send tools/tp_picture.sh             tools   755
send tools/panel_cycle.sh            tools   755
send bt/ohtest/out/larry-btohtest    bt      755
send bt/out/larry-bttool             bt      755
send gnss/out/location-client        gnss    755
send gnss/out/gnss-probe             gnss    755
send audio/out/ohplay                audio   755
send audio/test/ohtone.sh            audio   755
send audio/mic-on.txt                audio   644
send audio/mic-off.txt               audio   644
