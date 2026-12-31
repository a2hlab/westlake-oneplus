#!/system/bin/sh
# tetris-camera-host.sh: start OpenHarmony's camera_host once @tetris-camd is
# listening (MediaTek ISP7SP provider init takes ~1.5s).
n=0
while [ $n -lt 120 ] && ! /system/bin/grep -q '00010000 .* @tetris-camd$' /proc/net/unix 2>/dev/null; do
    n=$((n + 1))
    /system/bin/sleep 0.5
done
export TETRIS_CAMERA_HALF_TURN=""
exec /vendor/bin/hdf_devhost "$@"
