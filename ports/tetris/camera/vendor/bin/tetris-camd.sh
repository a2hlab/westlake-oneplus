#!/system/bin/sh
# tetris-camd.sh: start CMF Phone 1 (tetris / MT6878) MediaTek ISP7SP camera
# daemon inside the Android chroot. Unlike Qualcomm CamX, MediaTek's
# IACameraProvider runs entirely in-process with zero binder/servicemanager.
export PATH=/system/bin:/vendor/bin
R=/vendor/android/system
BIN=${CAMD_BIN:-/vendor/bin/tetris-camd}
SHIMS=${CAMD_SHIMS:-/vendor/lib64/android-camera}

dir=/data/log/tetris
log=$dir/tetris-camd.log
mkdir -p "$dir"
if [ -f "$log" ] && [ "$(stat -c %s "$log" 2>/dev/null || echo 0)" -gt 524288 ]; then
    mv -f "$log" "$log.old"
fi
exec >> "$log" 2>&1 || exec > /dev/null 2>&1

echo "--- tetris-camd started at uptime $(cut -d' ' -f1 /proc/uptime) s"

n=0
while [ $n -lt 60 ] && [ ! -d "$R/data" ]; do
    n=$((n + 1))
    sleep 0.5
done
if [ ! -d "$R/data" ] || [ ! -x "$BIN" ]; then
    echo "tetris-camd.sh: missing chroot ($R/data) or binary ($BIN)"
    sleep 10
    exit 1
fi

# Stage daemon binary and bionic shims into chroot tmpfs /data/camlib
mkdir -p "$R/data/camlib" "$R/data/local/tmp"
cp -f "$BIN" "$R/data/camlib/tetris-camd"
chmod 755 "$R/data/camlib/tetris-camd"
for f in libcam_heap_shim.so libmediandk.so libmtkperf_client_vendor.so libvega_face.so; do
    if [ -f "$SHIMS/$f" ]; then
        cp -f "$SHIMS/$f" "$R/data/camlib/$f"
        chmod 644 "$R/data/camlib/$f"
    fi
done
ln -sf /system/lib64/libc++.so "$R/data/camlib/libc++_shared.so"
ln -sf /system/lib64/android.hardware.graphics.common-V6-ndk.so "$R/data/camlib/android.hardware.graphics.common-V4-ndk.so"

# Mirror any media/video/camera dev nodes created by late module loads
for d in /dev/media* /dev/video* /dev/v4l-subdev* /dev/mtk* /dev/camera* /dev/flashlight*; do
    [ -e "$d" ] || continue
    b="${d##*/}"
    [ -e "$R/dev/$b" ] || cp -a "$d" "$R/dev/$b" 2>/dev/null || true
done

# 3028: OpenHarmony camera_host uid (the only non-root client allowed).
exec chroot "$R" /system/bin/env \
    LD_LIBRARY_PATH=/data/camlib:/vendor/lib64:/vendor/lib64/mt6878:/vendor/lib64/hw:/system/lib64 \
    LD_PRELOAD=/data/camlib/libcam_heap_shim.so \
    /data/camlib/tetris-camd --uid 3028
