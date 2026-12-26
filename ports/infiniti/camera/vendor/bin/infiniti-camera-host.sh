#!/system/bin/sh
# infiniti-camera-host.sh: start OpenHarmony's camera_host once @dodge-camd is
# listening (infiniti-camd needs the Android chroot + ~4s CamX sensor probe).
n=0
while [ $n -lt 120 ] && ! /system/bin/grep -q '00010000 .* @dodge-camd$' /proc/net/unix 2> /dev/null; do
    n=$((n + 1))
    /system/bin/sleep 0.5
done
# Optional comma-separated list of camera indices requiring 180-degree correction.
export DODGE_CAMERA_HALF_TURN=""
exec /vendor/bin/hdf_devhost "$@"
