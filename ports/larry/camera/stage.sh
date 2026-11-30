#!/bin/sh
# Lay out everything the camera adds to the vendor image, as a directory tree that
# common/tools/patch_image.py (at the top of the repository) can apply to a vendor image
# built from ../vendor:
#
#   bin/larry-camd                 the camera daemon (Android side, runs inside the Android root)
#   bin/larry-camd.sh              starts it: private mount namespace, private binder, stand-in libraries
#   bin/larry-camera-host.sh       starts OpenHarmony's camera host once the daemon listens
#   lib64/android-camera/*.so      stand-ins bound over three Android libraries for the daemon only
#   lib64/libcamera_host_vdi_impl_1.0.z.so   the OpenHarmony camera driver library
#   etc/init/larry_camera.cfg      the daemon as an init service
#   etc/init/hdf_devhost.cfg       the vendor stage's file plus the camera host (made here)
#   etc/hdfconfig/camera_host_config.hcb     names the driver library for the stock camera host service
#   sys_prod/etc/camera/CameraProfiles.json  what the Camera application may ask the cameras for
#
# The vendor stage's bin/larry-bridge.sh starts the daemon when bin/larry-camd.sh is there,
# and mounts sys_prod where applications find it.
#
# usage: stage.sh STAGE_DIR [VDI_LIBRARY]
#   STAGE_DIR must not exist yet.  HCGEN names the HDF configuration compiler (hc-gen, built
#   from drivers/hdf_core/framework/tools/hc-gen of the OpenHarmony tree; default
#   deps/hc-gen/hc-gen).  VDI_LIBRARY defaults to out/libcamera_host_vdi_impl_1.0.z.so, where
#   vdi/build_vdi.py's result has to be copied to (it writes vdi/out/ on the build machine).
#
# Then, with the label of each directory for the files that are new in the image:
#   python3 common/tools/patch_image.py VENDOR.img VENDOR-camera.img STAGE_DIR \
#       "bin/=u:object_r:vendor_bin_file:s0,lib64/=u:object_r:vendor_lib_file:s0,etc/=u:object_r:vendor_etc_file:s0,sys_prod/=u:object_r:vendor_etc_file:s0"
set -eu
here=$(cd "$(dirname "$0")" && pwd)
stage=${1:?usage: stage.sh STAGE_DIR [VDI_LIBRARY]}
vdi=${2:-$here/out/libcamera_host_vdi_impl_1.0.z.so}
hcgen=${HCGEN:-$here/deps/hc-gen/hc-gen}
hosts=$here/../vendor/stage/etc/init/hdf_devhost.cfg
[ ! -e "$stage" ] || { echo "$stage exists already" >&2; exit 1; }
for f in "$here/out/larry_camd" "$here/out/stub/libthermalclient.so" "$here/out/stub/libcvface_api.so" \
         "$here/out/stub/libcvface_fd_api.so" "$vdi" "$hcgen" "$hosts"; do
    [ -f "$f" ] || { echo "missing: $f (build first)" >&2; exit 1; }
done
mkdir -p "$stage/bin" "$stage/lib64/android-camera" "$stage/etc/init" "$stage/etc/hdfconfig" "$stage/sys_prod/etc/camera"
cp "$here"/vendor/bin/*.sh "$stage/bin/"
cp "$here/out/larry_camd" "$stage/bin/larry-camd"
chmod 755 "$stage"/bin/*
cp "$here"/out/stub/*.so "$stage/lib64/android-camera/"
cp "$vdi" "$stage/lib64/libcamera_host_vdi_impl_1.0.z.so"
chmod 644 "$stage"/lib64/android-camera/*.so "$stage/lib64/libcamera_host_vdi_impl_1.0.z.so"
cp "$here/vendor/etc/init/larry_camera.cfg" "$stage/etc/init/"
# The driver hosts are all services of one file, and the phone has no camera host yet.
python3 - "$hosts" "$here/vendor/etc/init/camera_host.service.json" "$stage/etc/init/hdf_devhost.cfg" <<'PY'
import json, sys
hosts, entry, out = sys.argv[1:4]
doc = json.load(open(hosts))
service = json.load(open(entry))
if any(s.get('name') == service['name'] for s in doc['services']):
    sys.exit('%s has a %s service already' % (hosts, service['name']))
doc['services'].append(service)
open(out, 'w').write(json.dumps(doc, indent=4) + '\n')
PY
"$hcgen" -o "$stage/etc/hdfconfig/camera_host_config" "$here/config/camera_host_config.hcs" >/dev/null
[ -s "$stage/etc/hdfconfig/camera_host_config.hcb" ] || { echo "hc-gen wrote no camera_host_config.hcb" >&2; exit 1; }
cp "$here/vendor/sys_prod/etc/camera/CameraProfiles.json" "$stage/sys_prod/etc/camera/"
chmod 644 "$stage"/etc/init/*.cfg "$stage/etc/hdfconfig/camera_host_config.hcb" "$stage/sys_prod/etc/camera/CameraProfiles.json"
(cd "$stage" && find . -type f | sort | while read -r f; do ls -l "$f" | cut -c1-10 | tr '\n' ' '; wc -c < "$f" | tr -d ' \n'; echo " $f"; done)
