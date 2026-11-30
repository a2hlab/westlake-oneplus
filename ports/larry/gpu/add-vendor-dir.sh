#!/bin/sh
# Give an N30 vendor image the directory that the graphics libraries live in.
#
#   add-vendor-dir.sh VENDOR.img        (changed in place: work on a copy)
#
# The vendor image that platform/build-vendor.py makes has no /vendor/lib64/chipsetsdk.
# During the port that directory came with the software-rendering Mesa build, which was
# installed by hand.  This creates it with the six links that OpenHarmony's EGL wrapper
# and Mesa's loader look for, with the modes, owners and SELinux labels they have in the
# image the port runs.  The libraries themselves then go in with
# common/tools/patch_image.py (see make-stage.sh).  An image that already has the
# directory is left as it is.
# Needs debugfs and e2fsck (e2fsprogs) on PATH; on macOS run it in a Linux container.
set -e
img=${1:?usage: add-vendor-dir.sh VENDOR.img}
d=/lib64/chipsetsdk
if debugfs -R "stat $d" "$img" 2>/dev/null | grep -q 'Type: directory'; then
    echo "$d is already in $img"
    exit 0
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/n30-chipsetsdk.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
printf 'u:object_r:vendor_lib_file:s0\0' > "$tmp/label"
{
    echo "mkdir $d"
    echo "sif $d mode 040755"
    echo "sif $d uid 0"
    echo "sif $d gid 0"
    echo "ea_set -f $tmp/label $d security.selinux"
    while read -r link target; do
        echo "symlink $d/$link $target"
        echo "ea_set -f $tmp/label $d/$link security.selinux"
    done <<LINKS
libEGL_impl.so libEGL.so.1.0.0
libGLESv1_impl.so libGLESv1_CM.so.1.1.0
libGLESv2_impl.so libGLESv2.so.2.0.0
libGLESv3_impl.so libGLESv2.so.2.0.0
kms_swrast_dri.so libgallium_dri.so
swrast_dri.so libgallium_dri.so
LINKS
} > "$tmp/batch"
errors=$(debugfs -w -f "$tmp/batch" "$img" 2>&1 | grep -v -e '^debugfs ' -e '^debugfs:' -e 'Allocated inode' || true)
if [ -n "$errors" ]; then
    echo "debugfs: $errors" >&2
    exit 1
fi
e2fsck -fn "$img" > /dev/null 2>&1 || { echo "e2fsck reports errors in $img" >&2; exit 1; }
echo "$d created in $img with $(debugfs -R "ls -l $d" "$img" 2>/dev/null | grep -c ' 120777 ') links"
