#!/system/bin/sh
# camhost-test.sh: run OpenHarmony's camera driver host on the phone with a driver library
# and a configuration that are not in the vendor image (yet).  As root, under OpenHarmony.
#
#   camhost-test.sh start         start the host in the background (log: host.log next to this)
#   camhost-test.sh start user    the same under the user and groups init gives the service
#                                 (camera_host; needs the asuser helper next to this script)
#   camhost-test.sh stop          stop it
#
# Wanted next to this script: vdi.so (the driver library under test) and test.hcb (a
# camera_host_config.hcb whose vdiLibList names libperipheral_camera_v4l2_adapter.z.so).
#
# In a mount namespace of its own the host sees
#   /vendor/etc/hdfconfig    a copy of the real directory plus test.hcb as camera_host_config.hcb
#   /vendor/lib64/libperipheral_camera_v4l2_adapter.z.so    vdi.so -- under the name of a
#                            library of the image that nothing loads
# Nothing outside that namespace changes, so there is nothing to undo.
T=/data/local/tmp/camera
SPARE=/vendor/lib64/libperipheral_camera_v4l2_adapter.z.so
# the host names itself after its -n argument: ps shows "camera_host   -i 9 -n camera_host"
pids() {
    ps -ef | grep '[c]amera_host .*-i 9 -n camera_host' | while read -r user pid rest; do echo "$pid"; done
}
case "$1" in
start)
    [ -f $T/vdi.so ] && [ -f $T/test.hcb ] || { echo "need $T/vdi.so and $T/test.hcb"; exit 1; }
    /system/bin/sh "$0" stop
    unshare -m /system/bin/sh "$0" inside "$2" > $T/host.log 2>&1 < /dev/null &
    ;;
inside)
    mount -o rprivate none / || exit 1
    mkdir -p $T/hdfconfig
    cp /vendor/etc/hdfconfig/* $T/hdfconfig/ || exit 1
    cp $T/test.hcb $T/hdfconfig/camera_host_config.hcb || exit 1
    mount -o bind $T/hdfconfig /vendor/etc/hdfconfig || exit 1
    mount -o bind $T/vdi.so $SPARE || exit 1
    if [ "$2" = user ]; then
        # camera_host, with the groups camera_host, uhdf_driver and vendor_mpp_driver
        exec $T/asuser 3028 3028,3066,3061 /vendor/bin/hdf_devhost -i 9 -n camera_host
    fi
    exec /vendor/bin/hdf_devhost -i 9 -n camera_host
    ;;
stop)
    for p in $(pids); do kill "$p"; done
    n=0
    while [ -n "$(pids)" ] && [ $n -lt 20 ]; do n=$((n + 1)); sleep 0.1; done
    for p in $(pids); do kill -9 "$p"; done
    ;;
status)
    ps -ef | grep '[c]amera_host .*-i 9 -n camera_host'
    ;;
*)
    echo "usage: $0 start [user]|stop|status"; exit 1
    ;;
esac
