#!/bin/sh
# add-westlake.sh OH_PACKAGE OLD_SYSTEM.img OLD_VENDOR.img OUT_DIR
# Westlake (Android apps as OpenHarmony apps) into a pair of N30 images built before the fajita build carried it:
#   vendor: etc/init/westlake.cfg, the boot service that starts Westlake's spawn router, installer helper and Play
#           hosts once boot completes (westlake-oneplus oh-7.0 patch device/board/oneplus 0007);
#   system: the bundle manager extension that installs Westlake's managed bundles unsigned (patch 0008):
#           lib64/libwestlake_bms_ext.z.so, etc/app/bms-extensions.json, etc/westlake/managed-host.hap.
# OH_PACKAGE: out/fajita/packages/phone of an OpenHarmony build with those patches (the files are taken from it).
# Images built from such a build have the files already. Write the result with tools/sync_image.py (FLASHING.md,
# section 7), then reboot.
set -eu
pkg=$1 sys=$2 ven=$3 out=$4
here=$(cd "$(dirname "$0")" && pwd); top=$(cd "$here/../../.." && pwd)
stage=$(mktemp -d); trap 'rm -rf "$stage"' EXIT
mkdir -p "$stage/vendor/etc/init" "$stage/system/system/lib64" "$stage/system/system/etc/app" "$stage/system/system/etc/westlake" "$out"
cp "$pkg/vendor/etc/init/westlake.cfg" "$stage/vendor/etc/init/"
cp "$pkg/system/lib64/libwestlake_bms_ext.z.so" "$stage/system/system/lib64/"
cp "$pkg/system/etc/app/bms-extensions.json" "$stage/system/system/etc/app/"
cp "$pkg/system/etc/westlake/managed-host.hap" "$stage/system/system/etc/westlake/"
chmod 644 "$stage"/system/system/lib64/*.so
python3 "$top/common/tools/patch_image.py" "$ven" "$out/vendor.img" "$stage/vendor" u:object_r:vendor_etc_file:s0
python3 "$top/common/tools/patch_image.py" "$sys" "$out/system.img" "$stage/system" \
  "system/lib64/=u:object_r:system_lib_file:s0,system/etc/=u:object_r:system_etc_file:s0"
