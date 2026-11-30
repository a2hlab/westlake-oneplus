#!/system/bin/sh
# Runs on the phone, under OpenHarmony, as root:
#     unshare -m sh camrun.sh [-t SECONDS] PROGRAM [ARGS]
#
# Runs one Android program inside the Android root directory (/vendor/android/system, set
# up at boot by larry-android-root.sh) with binder devices of its own.  The phone's camera
# library asks Android's service manager for helper services; none of them exist here,
# and without a service manager each question would wait for ever.  OpenHarmony uses the
# same kernel binder driver for its own services, so the Android side gets a second binderfs
# instance that only this mount namespace can see, and a vendor service manager on it that
# answers "no such service".
set -eu
root=/vendor/android/system
limit=60
if [ "${1:-}" = -t ]; then limit=$2; shift 2; fi
if [ "$(readlink /proc/self/ns/mnt)" = "$(readlink /proc/1/ns/mnt)" ]; then
    echo "camrun.sh: run me under unshare -m" >&2
    exit 1
fi
mount -o rprivate none /
mount -t binder binder "$root/dev/binderfs"
if [ "$(stat -c %t:%T "$root/dev/binderfs/vndbinder")" = "$(stat -c %t:%T /dev/binderfs/vndbinder)" ]; then
    echo "camrun.sh: the binder devices are OpenHarmony's, not going on" >&2
    exit 1
fi
chroot "$root" /system/bin/toybox env LD_LIBRARY_PATH=/vendor/lib64:/system/lib64 \
    /vendor/bin/vndservicemanager /dev/vndbinder &
manager=$!
trap 'kill "$manager" 2>/dev/null || true; wait "$manager" 2>/dev/null || true' EXIT
sleep 1
if ! kill -0 "$manager" 2>/dev/null; then
    echo "camrun.sh: the vendor service manager did not stay up" >&2
    exit 1
fi
# Stand-in libraries take the place of the phone's own in this mount namespace only; the
# phone's files are not touched.  libthermalclient.so: no thermal daemon to talk to
# (thermal_stub.c).  libcvface_api.so, libcvface_fd_api.so: SenseTime's face code is left
# out (cvface_stub.c).
for stub in "$root"/data/local/tmp/camstub/*.so; do
    mount -o bind "$stub" "$root/vendor/lib64/${stub##*/}"
done
chroot "$root" /system/bin/toybox env LD_LIBRARY_PATH=/odm/lib64:/vendor/lib64/hw:/vendor/lib64:/system/lib64 \
    /system/bin/toybox timeout -k 3 "$limit" "$@"
