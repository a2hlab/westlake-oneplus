#!/system/bin/sh
# tetris-gpu: run bionic virgl_test_server (Venus Vulkan proxy) backed by stock
# ARM Mali-G615 MC2 (libGLES_mali.so r44p1) inside the read-only Android chroot.
export PATH=/system/bin:/vendor/bin

if [ -e /data/tetris-skip-gpu ] || [ ! -c /dev/mali0 ]; then
    echo "tetris-gpu: skipping Mali Venus server (skip flag or /dev/mali0 missing)" > /dev/kmsg
    sleep 3600
    exit 0
fi

chmod 0666 /dev/mali0 /dev/dma_heap/system /dev/dma_heap/system-uncached 2> /dev/null || true
mkdir -p /dev/socket
chmod 0755 /dev/socket
rm -f /dev/socket/virgl_test
umask 000
ulimit -n 8192 2> /dev/null || true

exec chroot /vendor/android/system /system/bin/env \
    LD_PRELOAD=/data/libmali_stub.so \
    LD_LIBRARY_PATH=/data/vklib:/vendor/lib64/egl/mt6878:/vendor/lib64/hw/mt6878:/vendor/lib64:/vendor/lib64/hw:/system/lib64:/odm/lib64 \
    /data/virgl_test_server --no-fork --multi-clients --no-virgl --venus --socket-path /dev/socket/virgl_test
