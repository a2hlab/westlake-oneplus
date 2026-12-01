# What the N30 changes in the system image, after developer mode and the GPU libraries

Three changes, all from 2026-11-30. The first two made `system-cam2.img`; Westlake's files
([`../westlake/README.md`](../westlake/README.md)) and the third came after
([`../docs/FLASHING.md`](../docs/FLASHING.md), sections 4.3 and 4.7).

| Change | In the image | Described in |
|---|---|---|
| the C library rebuilt with two patches, so that the names of memory regions stay readable on this kernel (parsers of `/proc/PID/maps` failed: Goodreads crashed) | `/system/lib/ld-musl-aarch64.so.1` | [`musl/`](musl) |
| `libutils.z.so` rebuilt with one patch, so that OpenHarmony's services can remove directories on this kernel | `/system/lib64/chipset-sdk-sp/libutils.z.so` | this page, [`c_utils/`](c_utils) |
| the stock Camera application's two packages with their direction tables corrected | `/system/app/com.ohos.camera/Camera.hap`, `cameraPicker.hap` | [`../camera/README.md`](../camera/README.md), [`../camera/app/patch_camera_app.py`](../camera/app/patch_camera_app.py) |

## No service could remove a directory that held anything

**How it showed.** Installing a changed copy of an application that has native libraries,
over the installed one, failed:

```
$ bm install -r -p Camera.hap
error: failed to install bundle.
code:9568356
error: installd rename dir failed.
```

The installer had asked for the old library directory to be removed, had been told that
this had worked, and then could not rename the new directory onto it. The copies it had
made stayed behind. Once the cause was known, the same thing showed everywhere:
`bm clean -n BUNDLE -c` answered `clean bundle cache files successfully.` and left the
cache as it was, and an application's data directory still held a directory named
`temp_useless…`, the name the installer gives a directory before it deletes it.

**Cause.** OpenHarmony's services remove directory trees with two functions of its utility
library, `ForceRemoveDirectory` and `ForceRemoveDirectoryBMS`
(`commonlibrary/c_utils/base/src/directory_ex.cpp`). Before every unlink they ask whether
the name exists, without following a link:
`faccessat(dir, name, F_OK, AT_SYMLINK_NOFOLLOW)`. With a flag, that call needs the system
call `faccessat2`, which Linux has had since version 5.8. This phone's kernel is 5.4. There
the C library has nothing to make the call with and returns "invalid argument". The six
places that ask all take a failure for "not there", so nothing is unlinked; and the last
line of both functions, which reports whether the directory is gone, asks the same way, so
the answer is "gone". Nothing is removed, and success is reported.

Measured on the phone ([`c_utils/faccprobe.c`](c_utils/faccprobe.c), built by
`build-ndk.sh`), for a name that exists; for one that does not, the second line is the same:

```
faccessat2 system call: -1 (Function not implemented)
faccessat(/data, F_OK, AT_SYMLINK_NOFOLLOW): -1 (Invalid argument)
faccessat(/data, F_OK, 0): 0 (ok)
fstatat(/data, AT_SYMLINK_NOFOLLOW): 0 (ok)
```

**Fix.** [`c_utils/remove-without-faccessat2.patch`](c_utils/remove-without-faccessat2.patch)
asks the same question with `fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW)`, which every
kernel answers. It is a patch to the OpenHarmony tree and belongs into the next build of
the image.

The phone runs an image that was built days earlier, by a build that is not this port's to
run again. So this one library was made again outside the tree:

```sh
# where the OpenHarmony build is; needs patch, xz and the tree's own compiler
OH_ROOT=OH_ROOT OH_OUT=out/fajita python3 ports/larry/system/c_utils/build_utils.py
#   -> system/c_utils/work/fixed/libutils.z.so   and   work/rmtest
```

[`c_utils/build_utils.py`](c_utils/build_utils.py) only reads the tree. It first proves
that it can make the library the build made, and only then makes the patched one:

1. it compiles the tree's own `directory_ex.cpp` with the command the build recorded. The
   object is the build's, byte for byte;
2. it links the build's 22 objects with the recorded link command and strips the result as
   the build's link wrapper does. The library before stripping is the build's, byte for
   byte. The stripped one is the build's outside its packed symbol table, which another
   version of `xz` packs 8 bytes longer (unpacked, the table is the same);
3. it does both again with the patched source in the place of the stock one. The result
   offers the same 533 names, needs the same libraries, and no longer asks the C library
   for `faccessat`.

So the library on the phone is the stock one plus the patch: same compiler, flags, objects
and order. 226936 bytes, SHA-256 `5eac1ea1be49…` (stock: 226752 bytes, `327103d65761…`).

Status: **done as written** on 2026-11-30 with the script as it is here; its output is the
file in the image.

**Into the image**, with the Camera packages of the same day, by the loop of
[`../docs/FLASHING.md`](../docs/FLASHING.md), section 7:

```sh
mkdir -p WORK/sys/system/lib64/chipset-sdk-sp
cp ports/larry/system/c_utils/work/fixed/libutils.z.so WORK/sys/system/lib64/chipset-sdk-sp/
python3 common/tools/patch_image.py OLD-SYSTEM.img NEW-SYSTEM.img WORK/sys "system/=u:object_r:system_file:s0"
```

Nearly every process of the system has this library mapped. `patch_image.py` therefore
writes a replaced file into free blocks and leaves the old file's blocks as they were, so
that a phone running from the old image keeps reading an intact library while
`sync_image.py` writes the changed blocks under it.

**Checks on the phone**, 2026-11-30, by the host. [`c_utils/rmtest.cpp`](c_utils/rmtest.cpp)
plants a small tree (files, nested directories, a link to nowhere, a link to a directory
outside) and removes it with both functions of whichever `libutils.z.so` it runs with:

| Check | Result |
|---|---|
| `rmtest` with the stock library, before the change | both functions return true; the tree is still there |
| `rmtest` with the patched library from a directory of its own (`LD_LIBRARY_PATH`), before it went into the image | both return true; the tree is gone; the directory outside is untouched. `bm`, `hidumper`, `param` and `aa` ran with it the same way |
| the boot of the image with it | the hdc shell answers 30 s after the reboot command, as on the boots before; at 100 s of uptime the access token service, `foundation`, the desktop, the render service and the camera host are running and the kernel log has no `critical service crashed`; the driver check as on the boots before |
| `rmtest` with the library of the image | as above: gone, the directory outside untouched |
| `bm clean -n com.ohos.camera -c` with a directory and a file planted in the cache | before the change: "successfully", both still there. After: both gone |

## Who else in the image makes that call

`libutils.z.so` is where the services get the two functions from, but it is not the only
file that was built from that source. [`c_utils/faccessat_users.py`](c_utils/faccessat_users.py)
reads an image and lists every file that takes `faccessat` from the C library, with the
flag of each call:

```sh
python3 ports/larry/system/c_utils/faccessat_users.py SYSTEM.img     # needs debugfs; only reads
```

On 2026-11-30, by the host, on the image files (the vendor image has no such file):

| Files of the system image | Calls | With the flag | On this kernel |
|---|---|---|---|
| `bin/toybox`, `bin/modprobe` | 4 and 3 | none | work |
| `lib64/libbpf.so` | 6 | `AT_EACCESS` | work: the C library serves this flag without the new system call |
| `lib64/chipset-sdk-sp/libutils.z.so` | 6 in `system-cam1.img`, **none in `system-cam2.img`** | `AT_SYMLINK_NOFOLLOW` | **fixed** |
| the eleven `libhistreamer…` libraries of the media framework (four in `lib64`, seven in `lib64/media/histreamer_plugins`), `lib64/libsys_installer.z.so`, `lib64/platformsdk/libmission_manager.z.so`, `lib64/platformsdk/libupdater_shared.z.so` | 6 each | `AT_SYMLINK_NOFOLLOW` | **not fixed**: each has a copy of the same two functions linked in |
| `lib64/libutils_rust.dylib.so`, the Rust binding of the utility library | 3 | `AT_SYMLINK_NOFOLLOW` | **not fixed**: its own copy of `ForceRemoveDirectory` |

So 16 files had the defect and 15 still have it. What is known about the 15:

- none of the fourteen C++ libraries calls its copy itself (read from their code: the two
  functions are offered to other libraries under the same names as in `libutils.z.so`, and
  nothing inside calls them). A copy would be used only if another library's call were
  bound to it instead of to `libutils.z.so`; which of the two a process's linker finds
  first was not examined;
- on the phone, after a boot and with no application open, no process had one of the
  fourteen loaded;
- the Rust binding is loaded by six services. In the Rust sources of the OpenHarmony tree
  nothing but the binding's own test removes a directory through it.

No use of a copy was found, and none was ruled out: the libraries' callers were not
followed, and what is packed inside application packages was not searched.

## What is not done

- The failure that started it, an update of an application with native libraries
  (`bm install -r`), was not tried again after the fix. What was tried is the removal that
  it failed on.
- The fifteen files above. A build of the image from the patched source fixes all of them
  at once, since they are all built from that one file.
- The kernel still has no `faccessat2`. Any program that asks this way, the fifteen files
  and an application's own native code alike, gets the same answer. The fix for all of them
  is the system call in the kernel: a small backport from Linux 5.8, which means a new boot
  image and somebody at the phone ([`../docs/FLASHING.md`](../docs/FLASHING.md), section 9).
- What earlier removals left behind stays: `temp_useless…` directories in applications'
  data directories, and anything a service "removed" before 2026-11-30.

## The Camera application's packages

The application's own tables for which way the phone is held are wrong for an ordinary
phone, and three more tables assume a back camera this phone does not have.
[`../camera/app/patch_camera_app.py`](../camera/app/patch_camera_app.py) corrects them in
the packages of the image, a few bytes each; [`../camera/README.md`](../camera/README.md),
"Which way up", has the measurements and the steps. The packages are prebuilt and are not
in this repository, patched or not.
