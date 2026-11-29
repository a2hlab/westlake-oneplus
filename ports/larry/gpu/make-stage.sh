#!/bin/sh
# Lay out the GPU libraries as the two stage trees that common/tools/patch_image.py puts
# into the system and the vendor image.
#
#   make-stage.sh GPU_OUT STAGE_DIR
#     GPU_OUT    the out/ directory of build-gpu.sh (it holds vendor/lib64/chipsetsdk/)
#     STAGE_DIR  gets system/ and vendor/
#
# The same five libraries go to both images: the system image loads them through
# /system/lib64 (libEGL_mesa.so is Mesa's libEGL under the name the system's EGL wrapper
# opens), the vendor image keeps the copies under /vendor/lib64/chipsetsdk that the
# software-rendering image had, and gets image/vendor/etc/init.larry.cfg (zink instead of
# the software renderer).  Then, from the repository root:
#   python3 common/tools/patch_image.py SYSTEM.img SYSTEM-gpu.img STAGE_DIR/system
#   python3 common/tools/patch_image.py VENDOR.img VENDOR-gpu.img STAGE_DIR/vendor u:object_r:vendor_lib_file:s0
# Both images must be on the phone together.
set -e
here=$(cd "$(dirname "$0")" && pwd)
[ $# = 2 ] || { echo "usage: $0 GPU_OUT STAGE_DIR" >&2; exit 2; }
lib=$1/vendor/lib64/chipsetsdk
sys=$2/system/system/lib64
ven=$2/vendor/lib64/chipsetsdk
for f in libEGL.so.1.0.0 libGLESv1_CM.so.1.1.0 libGLESv2.so.2.0.0 libgallium_dri.so libvulkan_freedreno.so; do
    [ -f "$lib/$f" ] || { echo "missing $lib/$f" >&2; exit 1; }
done
mkdir -p "$sys" "$ven" "$2/vendor/etc"
cp "$lib/libEGL.so.1.0.0" "$sys/libEGL_mesa.so"
for f in libGLESv1_CM.so.1.1.0 libGLESv2.so.2.0.0 libgallium_dri.so libvulkan_freedreno.so; do cp "$lib/$f" "$sys/$f"; done
for f in libEGL.so.1.0.0 libGLESv1_CM.so.1.1.0 libGLESv2.so.2.0.0 libgallium_dri.so libvulkan_freedreno.so; do cp "$lib/$f" "$ven/$f"; done
cp "$here/image/vendor/etc/init.larry.cfg" "$2/vendor/etc/init.larry.cfg"
find "$2" -type f | sort
