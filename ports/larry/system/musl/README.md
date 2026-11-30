# The C library: memory region names that stay

One change of 2026-11-30: the system image's C library, `/system/lib/ld-musl-aarch64.so.1`
(also reached as `/lib/ld-musl-aarch64.so.1`: `/lib` is a link to `/system/lib`), rebuilt
with two patches.

## Goodreads crashed on every start

**How it showed.** Goodreads (installed from the Play Store through Westlake) crashed about
9 seconds after every start, in its crash reporter's native library:

```
Reason:Signal:SIGSEGV(SEGV_MAPERR)@0x0000000000000010
Tid:11662, Name:Bugsnag Default
#00 pc 0000000000077998 libbugsnag-ndk.so
```

On a OnePlus 6 the same app opened.

**What the crash is.** The dump's offsets are 0x18000 too high for this library. The code
at `0x5f998` matches the registers: a load from a call's return address plus 0x1c, through a
register that is 0. That is the `refreshSymbolTable` entry of Bugsnag's native bridge. It
swaps the unwinder that Bugsnag made at its start for a new one and frees the old one,
without asking whether there was one. Kernel probes on the library's code, one launch:

```
com.goodreads-18812     bs_init        Bugsnag's unwinder set-up
com.goodreads-18812     bs_init_fail   ... which gives up: no unwinder
Bugsnag Default-18838   bs_refresh     5 s later: frees the unwinder that is not there
```

The set-up gives up when it cannot parse `/proc/self/maps`. Its parser (libunwindstack's,
`android::procinfo`) rejects the whole file when any line is not
`start-end perms offset major:minor inode [name]`.

**Cause.** Lines of the maps file were broken by the names of anonymous memory regions:
`[anon:` followed by bytes that change from read to read, newlines among them. On the N30
nearly every thread stack's name was such garbage; on the OnePlus 6 they read `stack:1234`,
`guard:1234`, `signal_stack:1234`.

The C library names regions with `prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME, addr, len, name)`.
In two places it formats the name into a buffer on its own stack:

- every thread's stack, guard page and signal stack (`src/thread/pthread_create.c`);
- every library's `.bss` (the loader, `ldso/dynlink.c`).

Linux copies the name since 5.17, and so does the OnePlus 6's 5.10 kernel. This phone's
5.4 kernel has Android's older version of the call. It keeps the address and reads the
name from the process at every read of the maps file. That buffer soon holds something
else.

Measured on the phone with [`mapsprobe.c`](mapsprobe.c). It starts 16 threads, writes over
its own stack, then parses its maps file the strict way. First with the system's library,
then through the rebuilt one (`ld-musl-aarch64.so.1 ./mapsprobe`, which runs a program with
that library and nothing installed):

```
system library:   163 lines, 3 do not parse; regions named stack 0, guard 0, signal_stack 0
rebuilt library:  149 lines, 0 do not parse; regions named stack 16, guard 16, signal_stack 17
```

Three runs with the system library all failed. Five runs with the rebuilt one all parsed.

**Fix.** Both patches give the kernel a name that stays where it is:

- [`stack-names-constant.patch`](stack-names-constant.patch): the threads' regions are
  named with string constants (`stack`, `guard`, `signal_stack`). They lose the thread id.
- [`bss-names-kept.patch`](bss-names-kept.patch): the loader keeps one copy of each `.bss`
  name (`libhilog.so.bss`, ...) for the life of the process. A library loaded again uses
  the same copy. If memory is short it names the region `.bss`.

Both apply to the tree's `third_party/musl/porting/linux/user` sources too, and belong in
the next build of the image.

## Building the library

The phone runs an image built earlier, so this one library was made again outside the
tree. The method is that of [`../c_utils`](../c_utils), and so is most of the code:

```sh
# where the OpenHarmony build is; needs patch, xz and the tree's own compiler
OH_ROOT=OH_ROOT OH_OUT=out/fajita python3 ports/larry/system/musl/build_musl.py
#   -> system/musl/work/fixed/libc.so
#   TOOLCHAIN_NINJA=FILE: a readable copy of out/fajita/toolchain.ninja, if that one is not readable
```

[`build_musl.py`](build_musl.py) only reads the tree:

1. It compiles the build's own `pthread_create.c` and `dynlink.c` with the commands the
   build recorded. These are the copies the build makes under
   `out/fajita/obj/third_party/musl/intermidiates/`, which are the files it compiled. The
   objects (LLVM bitcode; musl is built with LTO) are the build's, byte for byte.
2. It links the build's objects and archives with the recorded link command (1396 objects;
   LTO makes the code here) and strips the result the way the build's wrapper does. Both
   libraries are the build's, byte for byte. The stripped one is `a3af24840758de70…`,
   which is the file on the phone before the change.
3. It does the same again with the two patched sources. The result offers the same 1910
   names and needs the same libraries.

The library in the image: 1478536 bytes, SHA-256
`d05f97ed5312ac82…`. Stock: 1478496 bytes, `a3af24840758de70…`.

## On the phone

Put in with `common/tools/patch_image.py`, which keeps mode, owner and label
(`u:object_r:system_lib_file:s0`). Written with the loop of
[`../../docs/FLASHING.md`](../../docs/FLASHING.md), section 7: 368 blocks.

Before the image was written, the rebuilt library ran these system programs, through
`ld-musl-aarch64.so.1 PROGRAM`:

- `aa dump`, `bm dump`, `hidumper`, `param get`;
- `uitest dumpLayout` (it talks to the window service);
- `hilog`, `ps`, `sh`.

All gave their usual output.

A broken C library is the one change the boot guard cannot catch. Its way back to the
bootloader is `reboot bootloader`, which needs the C library. That is why the library was
tried on the running phone first.

After the reboot (2026-11-30):

- the phone came up in 27 s, with no crash reports from the boot;
- the boot service had started the spawn router, the installer helper and both Play hosts;
- the Play Store's maps file parsed: 0 bad lines, where there had been 2;
- Goodreads opened from its icon to its welcome screen and was still running a minute
  later;
- the other eight installed apps opened from their icons (`reboot_check.py --no-reboot`).

On the first of three opens, the Play Store crashed in `libhwui`'s RenderThread at
address 0x11, and opened on the two after. That resembles an intermittent crash already
known from the OnePlus 6, not this library.

## Not changed

Other code on the phone may name regions from buffers too; Westlake's apps' maps files
parsed after the change. The complete fix for a kernel before 5.17 is in the kernel: copy
the name, as Linux does since 5.17.
