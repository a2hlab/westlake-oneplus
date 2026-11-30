#!/bin/sh
# build_compat.sh ANDROID_SYSTEM.img OUT.img [LIST.txt]
#
# Make the "compat" image of the Nord N30: the part of Android's system partition that the
# phone's own driver programs (camera library, sensor daemon, ...) are linked against, and
# nothing else of Android.  Kept, with owner, mode, time and SELinux label as they are:
#
#   /                  every entry of Android's root (the mount points an Android program
#                      expects, and the links bin -> /system/bin and so on), directories empty
#   /system/bin        the dynamic linker (with its "bootstrap" copy), shell and native tools
#   /system/lib64      the C library and the 64-bit native libraries
#   /system/etc        linker and library lists, time-zone and other small configuration
#   /system/usr        time-zone data, key layouts
#   /system/build.prop what build these files came from
#
# Left out: the application framework (framework, app, priv-app), the runtime packages
# (apex), fonts, media, the 32-bit libraries (lib), xbin.
#
# Needs root on Linux with loop devices (a privileged container will do), GNU tar, e2fsprogs.
# The input is not changed.  LIST.txt gets one line per file: sha256, size, path.
set -eu
src=$1
out=$2
list=${3:-}
keep="system/bin system/lib64 system/etc system/usr"
S=$(mktemp -d)
D=$(mktemp -d)
cleanup() { umount "$D" 2> /dev/null || true; umount "$S" 2> /dev/null || true; rmdir "$S" "$D" 2> /dev/null || true; }
trap cleanup EXIT
mount -o loop,ro,noload "$src" "$S"
for d in $keep; do [ -d "$S/$d" ] || { echo "no /$d in $src" >&2; exit 1; }; done
[ -x "$S/system/bin/bootstrap/linker64" ] && [ -f "$S/system/lib64/bootstrap/libc.so" ] ||
    { echo "$src has no bootstrap linker and C library" >&2; exit 1; }

kb=$(cd "$S" && du -sk $keep | awk '{ s += $1 } END { print s }')
mb=$(( kb * 112 / 100 / 1024 + 16 ))
rm -f "$out"
truncate -s "${mb}M" "$out"
# No journal (the image is only ever mounted read-only), and none of the features the
# phone's 5.4 kernel does not know.
mke2fs -q -t ext4 -b 4096 -L ohcompat -m 0 -N 8192 \
    -O '^has_journal,^orphan_file,^metadata_csum_seed,^resize_inode' "$out"
mount -o loop "$out" "$D"
rmdir "$D/lost+found"

# The skeleton: every entry of / and of /system as it is, without what is below it ...
skeleton=$(cd "$S" && for e in ./* ./system/*; do
    case " $keep " in *" ${e#./} "*) continue ;; esac
    [ "$e" = ./lost+found ] && continue
    case "$e" in
    ./system/apex|./system/app|./system/priv-app|./system/framework|./system/fonts|./system/media|./system/lib|./system/xbin|./system/addon.d|./system/system_dlkm) continue ;;
    esac
    echo "$e"
done)
# ... then the kept directories in full.  One archive, so hard links and labels survive.
# shellcheck disable=SC2086
(cd "$S" && tar --xattrs --xattrs-include='*' --numeric-owner --sparse -cf - \
    --no-recursion . $skeleton --recursion $(for d in $keep; do echo "./$d"; done)) |
    (cd "$D" && tar --xattrs --xattrs-include='*' --numeric-owner -xpf -)

# The two directories that just got new entries have a new time: put Android's back.
touch -r "$S/system" "$D/system"
touch -r "$S" "$D"

# Check that the copy is the source: names, contents, owners, modes, times, hard links
# and labels of everything that is not a symbolic link (one archive from each side has to
# come out byte for byte the same), and target, owner and time of every symbolic link.
# (The stored mode of a symbolic link is the one thing that differs: Linux makes them
# 0777.  Their labels are compared further down, from the images.)
members() {
    { echo .; for e in $skeleton; do echo "$e"; done; for d in $keep; do find "./$d"; done; } | LC_ALL=C sort -u
}
content() {
    members | while read -r e; do [ -L "$e" ] || printf '%s\0' "$e"; done |
        tar --no-recursion --xattrs --xattrs-include='*' --numeric-owner --format=pax \
            --pax-option=delete=atime,delete=ctime -cf - --null -T - | sha256sum | cut -d' ' -f1
}
links() {
    members | while read -r e; do if [ -L "$e" ]; then echo "$e"; fi; done |
        xargs -d '\n' stat -c '%n -> %N %u:%g %Y' | sha256sum | cut -d' ' -f1
}
a=$(cd "$S" && content)
b=$(cd "$D" && content)
[ "$a" = "$b" ] || { echo "the copy differs from the source ($a / $b)" >&2; exit 1; }
a=$(cd "$S" && links)
b=$(cd "$D" && links)
[ "$a" = "$b" ] || { echo "the symbolic links differ from the source" >&2; exit 1; }
(cd "$D" && members | while read -r e; do
    if [ -L "$e" ]; then echo "ea_get ${e#.} security.selinux"; fi
done) > "$D.links"

if [ -n "$list" ]; then
    (cd "$D" && find . -type f -print0 | sort -z | xargs -0 sha256sum |
        while read -r sum path; do echo "$sum $(stat -c %s "$path") ${path#.}"; done) > "$list"
fi
files=$(find "$D" -type f | wc -l)
links=$(find "$D" -type l | wc -l)
used=$(du -sm "$D" | cut -f1)
umount "$D"
umount "$S"
e2fsck -fn "$out" > /dev/null 2>&1 || { echo "e2fsck does not accept $out" >&2; exit 1; }
a=$(debugfs -f "$D.links" "$src" 2> /dev/null | grep -v '^debugfs' | sha256sum)
b=$(debugfs -f "$D.links" "$out" 2> /dev/null | grep -v '^debugfs' | sha256sum)
n=$(wc -l < "$D.links")
rm -f "$D.links"
[ "$a" = "$b" ] || { echo "the labels of the symbolic links differ from the source" >&2; exit 1; }
[ "$n" = "$links" ] || { echo "$n symbolic links checked, $links in the image" >&2; exit 1; }
echo "$out: ${mb} MiB, $files files, $links links, $used MiB used"
