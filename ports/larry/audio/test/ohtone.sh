#!/bin/sh
# Play a tone through OH's audio service while recording the microphones straight from ALSA.
# usage: ohtone.sh OUT.wav [hz] [seconds] [dBFS]
cd /data/local/tmp/audio
out=$1; hz=${2:-1000}; secs=${3:-3}; db=${4:--30}
hilog -r >/dev/null 2>&1
dmesg -c >/dev/null
amixer -D hw:0 -s -q < mic-on.txt
(arecord -D hw:0,0 -f S16_LE -r 48000 -c 2 -d $((secs + 3)) $out > arecord.log 2>&1 &)
sleep 1
./ohplay $hz $secs $db 2>&1 | tail -2
sleep 3
ls -la $out
echo "--- amplifier on/off in the kernel log:"
dmesg | grep -E 'sia81xx_speaker_enable, 914' | cut -c1-110 | head -8
echo "--- audio HDI errors:"
hilog -x 2>/dev/null | grep -E 'HDF_AUDIO' | grep -i -E 'error|fail|err:' | cut -c1-200 | sort | uniq -c -f 4 | head -8
