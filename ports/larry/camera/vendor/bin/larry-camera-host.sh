#!/system/bin/sh
# larry-camera-host.sh: OpenHarmony's camera driver host, started when the cameras are there.
#
# The driver manager starts the "camera_host" service early in the boot.  Its driver
# library gets the cameras from the camera daemon (larry-camd.sh), which comes up later: it
# needs the Android root directory, and the phone's camera library takes four seconds to
# look at its sensors.  A host that came up first would tell the camera service that the
# phone has no cameras.  So the service is this script: it waits for the daemon's socket
# and then becomes the host.  After a minute it goes ahead anyway, and the phone has a
# camera service without cameras.
n=0
while [ $n -lt 120 ] && ! /system/bin/grep -q '@larry-camd$' /proc/net/unix 2> /dev/null; do
    n=$((n + 1))
    /system/bin/sleep 0.5
done
exec /vendor/bin/hdf_devhost "$@"
