# Adreno 619 GPU userspace for OpenHarmony 7.0 on the OnePlus Nord N30 5G (larry)

Working notes of the GPU part of the port, written on 2026-11-29 **before** the libraries
went into the images. Sections 1 and 3 to 9 are those notes as they were written, with
these changes only:

- directories of the build machine and of the port's working directory are written the
  way the scripts name them: `$TOP` is the directory `build-gpu.sh` works in, `$OH_ROOT`
  the OpenHarmony source tree, `$KERNEL_SRC` the phone's kernel source, and the port's
  own files are under `ports/larry/gpu/`;
- section 2 was rewritten for the repository, and one paragraph about the author line of
  two patches was added at the end of section 4.

`logs/NAME.log`, `build3/`, `rebuild-check/` and the other result directories named below
are kept with the port's evidence, outside the repository: no binary and no log is
committed. Where the notes say "today", "now" or "the installed stack", they mean the
phone as it was then: software rendering (llvmpipe) and the vendor image `vendor-bridge2`.

Final build of the notes: Mesa commit `36c5445ef7` (2026-11-29), files in `build3/`. The
same source tree is the tip `e1aa846` of the Mesa repository on the build machine (commit
messages and committer names were tidied after the tests, see the end of section 4).

State when the notes were written: GLES 3.2 renders on the Adreno 619 (KGSL) in
standalone tests on the phone, including the real OpenHarmony window-buffer path.
**Nothing was installed in the vendor/system image and nothing had run inside
render_service yet**; section 7 is the list for that step.

## What happened after these notes

All on 2026-11-29. Paths in this list are relative to `ports/larry/` unless they start with
`common/`.

- The five libraries of `build3` went into both images as section 7 lists, with
  `common/tools/patch_image.py` on two stage trees (`gpu/make-stage.sh` was written
  afterwards and lays out the same two trees), and `/vendor/etc/init.larry.cfg` was
  reduced to the one export (`gpu/image/vendor/etc/init.larry.cfg`). `tools/sync_image.py`
  wrote the two images to the running phone (24.1 MiB and 23.8 MiB of changed blocks),
  and the reboot was done with the guard held (`tools/reboot_oh.py --guard --hold`).
- On that boot the render service itself named the renderer
  (`hidumper -s RenderService -a gles`):
  `GL_RENDERER: zink Vulkan 1.3(Turnip Adreno (TM) 619 (MESA_TURNIP))`.
- Frame pacing of the system's own screens, measured with `tools/fps_probe.py`, one run
  per configuration (the figure is the longest run of consecutive frames of the
  animation):

  | Gesture | GPU | llvmpipe |
  |---|---|---|
  | open Settings | 19.9 fps (29 frames, mean 50.3 ms) | 4.2 fps (3 frames, mean 237.7 ms) |
  | scroll the Settings list | 73.4 fps (77 frames, mean 13.6 ms) | 4.2 fps (8 frames, mean 237.1 ms) |
  | back to the desktop | 76.5 fps (53 frames, mean 13.1 ms) | 6.0 fps (3 frames, mean 166.8 ms) |
  | pull down the notification panel | 86.6 fps (67 frames, mean 11.5 ms) | 3.5 fps (2 frames, mean 283.5 ms) |
  | close it | 65.8 fps (25 frames, mean 15.2 ms) | 3.6 fps (2 frames, mean 275.2 ms) |

- The render service kept one process id and
  `/sys/class/kgsl/kgsl-3d0/snapshot/faultcount` read 0 every time it was looked at on
  that boot (last at 859 s of uptime), across three screen off/on cycles.
- The post-boot check of the bridged hardware (`tools/check_drivers.sh`) was run on the
  GPU boot: sound card, modem, wlan0, 15 sensors, vibrator, Bluetooth and clock as in the
  status table of [`../../README.md`](../../README.md).
- The owner of the phone saw the picture on the glass on a boot of this image pair, the
  one of 11:31 ("worked this time" at 11:33, after the screen had been unlocked to the
  desktop from the host). The panel had not been powered down on that boot: the screen
  timeout had been set to one hour from the host.

Of what section 8 lists as not verified, this settles the first point only: the render
service and the system's applications draw with the GPU. Still not done: SELinux in
enforcing mode, suspend and resume, long runs, video and camera buffers, and a kernel
build that proves the cause of defect 2. The acquire fences that the composer receives
and the render service's partial redraw become active with this stack (6.4 and 6.5);
neither was examined on its own after the integration. The first-buffer cache flush
(patch 0023) is still a workaround inside Mesa; section 7.5 says where the fix belongs.

Contents: 1 decisions, 2 where things are, 3 build, 4 source changes, 5 defects found,
6 phone tests with literal results, 7 integration list, 8 limits and what is not
verified, 9 work log.

---------------------------------------------------------------------------------------

## 1. Decisions

**Approach A: Mesa zink (GLES on Vulkan) on Turnip with its KGSL backend.**

- Turnip has an upstream KGSL backend (`src/freedreno/vulkan/tu_knl_kgsl.cc`,
  `-Dfreedreno-kmds=kgsl`) and it is already in the Mesa 25.0.7 OpenHarmony fork the
  port uses. It talks to `/dev/kgsl-3d0` directly; no DRM render node is needed.
- Approach B (Freedreno Gallium on KGSL) was dropped at once: upstream Freedreno
  Gallium only has DRM backends (msm, virtio), no KGSL one.
- zink gives OpenGL ES 3.2 on top of Turnip, inside the same `libgallium_dri.so` /
  `libEGL` the port already ships, so the OpenHarmony EGL wrapper and
  `platform_ohos.c` stay the entry points.

Other choices:

| Choice | Reason |
|---|---|
| zink opens `libvulkan_freedreno.so` itself (new build option `zink-vk-driver`, env `ZINK_VK_DRIVER`) | The OpenHarmony Vulkan loader on the phone has no driver registered (it returns `VK_ERROR_INCOMPATIBLE_DRIVER`), and GLES does not need the loader: Turnip-KGSL has no window-system part to hook into it anyway. One dependency less. |
| No Vulkan swapchain. EGL keeps the OpenHarmony buffer queue: each dequeued buffer's dma-buf is imported as the render target (modifier not given, taken as LINEAR), a fence fd goes out with the queued buffer | Turnip-KGSL has no `VK_KHR_swapchain` / `VK_OHOS_native_buffer`. The window buffers are dumb buffers of the display driver, which is exactly the dma-buf import case. |
| Build without LLVM: software fallback is softpipe, not llvmpipe | Small and simple build (25 MB instead of 110 MB of libraries). Cost: the fallback is very slow, and `GALLIUM_DRIVER=llvmpipe` must not stay exported (section 7). |
| Shader disk cache off (`-Dshader-cache=disabled`) | One unknown less; costs shader compiles at each process start. |
| Backport fixes instead of moving to a newer Mesa | The fork is the port's baseline. 24 upstream fixes for `tu_knl_kgsl.cc` and zink apply to it. |
| Own Mesa tree and build directory, the OpenHarmony tree only read | The OpenHarmony tree is shared with another build and must not be written. |

---------------------------------------------------------------------------------------

## 2. Where things are

In the repository, under `ports/larry/gpu/`:

| Path | What |
|---|---|
| `build-gpu.sh` | the build script (section 3) |
| `patches/` | `0001` … `0027` (git format-patch on base `4b39f42`) |
| `make-stage.sh`, `add-vendor-dir.sh`, `image/vendor/etc/init.larry.cfg` | what puts the build into the two images; written after these notes, see [`../FLASHING.md`](../FLASHING.md) |
| `tests/` | test sources, `build-tests.sh`, `gpu-env.sh` |
| `run-phone.sh` | runs a command on the phone and saves the literal output as `logs/NAME.log` under `$ARTIFACTS` |
| `symbolize.sh` | `module+0xoffset` → function names with `out/unstripped` |

On the build machine, under `$TOP`:

| Path | What |
|---|---|
| `src/` | Mesa git tree: base `4b39f42` of `https://github.com/frankplus/third_party_mesa3d.git` (branch `OpenHarmony-7.0-Release`) + 27 commits, HEAD `e1aa846026e921941529476986cb2c5b930cf72b`, tree `10bef65fbaacc71a3b23f586a3fa02cb773b21cf`. Tags: `build3-tested` = `36c5445ef747f0fd86705367728d1c9156bb6d21` (the commit the tested binaries name; same tree), `build2-tested` = `d7c850b` |
| `build/`, `cross/`, `venv/`, `ccache/`, `home/`, `stage/` | meson build dir, cross file + pkg-config stubs, meson 1.7.2 venv, ccache, HOME for the container user, staged install |
| `out/vendor/…`, `out/unstripped/`, `out/SOURCE`, `out/SHA256SUMS` | what goes on the device (stripped), the same with debug info, source commit, checksums |
| `n30-gpu-vendor.tgz` | `out/vendor` + `SOURCE` + `SHA256SUMS` |
| `upstream-patches/`, `n30-gpu-all-in-one.diff` | the downloaded upstream patches with the scripts that adapted the ones that did not apply as they are, and one diff that repeats patches 0002 to 0027; neither is in the repository |

Outside the repository, with the port's evidence:

| Directory | What |
|---|---|
| `build3/` | **the final build**: `n30-gpu-vendor.tgz`, `vendor/`, `SOURCE`, `SHA256SUMS` |
| `logs/` | literal output of every test in section 6 |
| `phone-current/` | the Mesa EGL/GLES libraries that were installed on the phone when the work started |
| `rebuild-check/` | output and log of the from-scratch run of the build script (section 3); same source, not the tested binaries |
| `old-build1-superseded/`, `old-build2-superseded/` | earlier builds (`14b931a` baseline, `d7c850b`). They have the defects of section 5 and must not be installed |

On the phone during the tests, only `/data/local/tmp/gpu/`:

| Path | What |
|---|---|
| `lib/` | the five libraries of `build3` (sha256 checked against `SHA256SUMS` on 2026-11-29) |
| `impl/` | symlinks to `../lib/*` under the names the system EGL wrapper loads |
| `egl_offscreen`, `dmabuf_window`, `window_surface`, `partial_update`, `shared_ctx`, `vk_probe`, `kgsl_memflags`, `as_user`, `libleaktrace.so`, `gpu-env.sh` | test programs |
| `out/` | empty scratch directory |

`build3/vendor`:

```
vendor/lib64/chipsetsdk/libEGL.so.1.0.0          359208  7652070542a981eb3b6b8ef1b0d8f0e6a397ccb79e4038c7412f81f320736d1f
vendor/lib64/chipsetsdk/libGLESv1_CM.so.1.1.0     28144  dc073f2eed8d61e5d4c29578ff342a558b026953b1e622a5488c70d76c6c8c2f
vendor/lib64/chipsetsdk/libGLESv2.so.2.0.0        65280  fec4cbb8678f1f8bb44cd5667c1f19ee88f71bb5a0c84aa9a2dcf806f0c101c1
vendor/lib64/chipsetsdk/libgallium_dri.so      15317600  f64aac87b1322cd53919b3a77b65a82e0e13e33c63fbcfbb715b5a3b775234a8
vendor/lib64/chipsetsdk/libvulkan_freedreno.so  9593456  c250ea37a882ebcf6eaf5de3cece01efbaa582a1b1d3822f67203fc6886c4cfb
vendor/lib64/chipsetsdk/libEGL_impl.so    -> libEGL.so.1.0.0
vendor/lib64/chipsetsdk/libGLESv1_impl.so -> libGLESv1_CM.so.1.1.0
vendor/lib64/chipsetsdk/libGLESv2_impl.so -> libGLESv2.so.2.0.0
vendor/lib64/chipsetsdk/libGLESv3_impl.so -> libGLESv2.so.2.0.0
vendor/lib64/chipsetsdk/kms_swrast_dri.so -> libgallium_dri.so     (not loaded by anything; kept for parity)
vendor/lib64/chipsetsdk/swrast_dri.so     -> libgallium_dri.so     (same)
vendor/etc/vulkan/icd.d/freedreno_icd.json               ebb9aba514228ceca389d30180e4e1c3fd3ce005130c6e77725aab77d3dce429
```

---------------------------------------------------------------------------------------

## 3. Build

Environment: the build machine, docker container `oh` (user `builder`), OpenHarmony
clang 15.0.4 from `$OH_ROOT/prebuilts/clang/ohos/linux-x86_64/llvm`, musl
sysroot `$OH_ROOT/out/fajita/obj/third_party/musl`, meson 1.7.2 (own venv),
ninja 1.11.1, ccache. The OpenHarmony tree is only read: toolchain, sysroot, and the
libraries Mesa links against (`libdrm.so`, `libhilog.so`, `libhitrace_meter.so`,
`libbegetutil.z.so`, `libqos.so`, `libsurface.z.so`, `libz.a`) through hand-written
pkg-config files in `cross/pkgconfig`.

Exact commands (on the build machine; during the port `build-gpu.sh` and `patches/` were copied into `$TOP`
there; in the repository the script is `ports/larry/gpu/build-gpu.sh`, and `TOP` defaults to its directory):

```sh
cd $TOP
bash build-gpu.sh            # = all
#   source   clone $MESA_GIT, check out $MESA_BASE (4b39f42), git am patches/0*.patch
#            (only when src/ does not exist; an existing tree is never touched)
#   setup    venv (meson 1.7.2), cross file, meson setup        (only when not configured)
#   build    ninja -C build -j32
#   install  meson install into stage/, strip, collect out/vendor, out/unstripped,
#            SOURCE, SHA256SUMS, n30-gpu-vendor.tgz
bash build-gpu.sh build && bash build-gpu.sh install      # after a source change
```

meson options (from `build-gpu.sh`):

```
--cross-file=cross/cross_file --wrap-mode=nofallback --prefix=/vendor --libdir=lib64/chipsetsdk
-Dbuildtype=release -Db_ndebug=true -Dcpp_rtti=false
-Dplatforms=ohos -Degl-native-platform=ohos
-Degl=enabled -Dgles1=enabled -Dgles2=enabled -Dopengl=true
-Dglx=disabled -Dglvnd=disabled -Dgbm=disabled -Dshared-glapi=enabled
-Dgallium-drivers=zink,softpipe -Dzink-vk-driver=libvulkan_freedreno.so
-Dvulkan-drivers=freedreno -Dfreedreno-kmds=msm,kgsl
-Dunversion-libgallium=true -Ddri-drivers-path=/vendor/lib64/chipsetsdk
-Dllvm=disabled -Dlibunwind=disabled -Dvalgrind=disabled
-Dxmlconfig=disabled -Dexpat=disabled -Dzlib=enabled -Dzstd=disabled
-Dshader-cache=disabled
-Dgallium-va=disabled -Dgallium-vdpau=disabled -Dgallium-xa=disabled
-Dtools= -Dvulkan-layers= -Dbuild-tests=false
```

C flags: `--target=aarch64-linux-ohosmusl --sysroot=… -fno-emulated-tls -fPIC -g -O2
-D_FORTIFY_SOURCE=2 -fstack-protector-all`; linker lld, `--rtlib=compiler-rt`.

Things that cost time, for whoever changes the build:

- `-Dfreedreno-kmds=kgsl` alone switches libdrm off for the whole Mesa build; EGL and
  zink need libdrm for dma-buf import. Hence `msm,kgsl` (the msm backend is built and
  never used on this phone).
- The device files are named differently from what meson installs: `libEGL.so` →
  `libEGL.so.1.0.0`, plus the `*_impl.so` symlinks the OpenHarmony wrapper loads.
  `install` in the script does that.
- The libraries are built with `-g`; `out/unstripped/` keeps them for `symbolize.sh`.

Reproducibility checks:

- `MESA_GIT=$TOP/src SRC=$TOP/verify-src bash build-gpu.sh source`
  printed `4b39f42 + 27 patches`, and the tree hash of the result equals the built tree
  (`10bef65f…`). So `patches/` is the complete source change.
- From scratch, in an empty directory with only `build-gpu.sh` and `patches/`
  (`TOP=$TOP/verify MESA_GIT=$TOP/src JOBS=32 bash build-gpu.sh all`):
  exit 0 after 53 s, 1270 build steps, `source: … = 4b39f42 + 27 patches = 29bfc4e`.
  Same tree hash, same meson options and the same 1115 compile commands as the tested
  build (compared from `meson-info` and `compile_commands.json`).
  `libEGL.so.1.0.0`, `libGLESv1_CM.so.1.1.0`, `libGLESv2.so.2.0.0` came out
  bit-identical. `libgallium_dri.so` and `libvulkan_freedreno.so` did not: the version
  string carries the commit id, which `git am` makes anew (`git-29bfc4e8cd` instead of
  `git-36c5445ef7`), and Mesa's code generators are not deterministic (for example
  `src/freedreno/isa/encode.h` came out with its statements in another order; the
  register headers carry source paths and file times in a comment). Dynamic symbol
  lists are identical.
  The rebuilt libraries were run on the phone (`logs/rebuilt-from-scratch-smoke.log`):
  `GL_VERSION:  OpenGL ES 3.2 Mesa 25.0.7 (git-29bfc4e8cd)`, offscreen PASS (blend6
  5.08 ms, blur13 3.35 ms), `dmabuf_window` 6 of 6, 100 window frames PASS, 60
  partial-redraw frames PASS. They are kept in `rebuild-check/`; the directory on the
  build machine was removed again. `build3/` remains the build that all of section 6 ran on.
- Only the first run cloned from GitHub; this check cloned from the local tree.
- After the series was re-committed (end of section 4), `build-gpu.sh source` with the
  regenerated `patches/` again gave tree `10bef65f…`.

Test programs are built on the development host with an OpenHarmony NDK (`OHOS_NDK`) and sent to the phone
(`SERIAL`):

```sh
ports/larry/gpu/tests/build-tests.sh push
```

---------------------------------------------------------------------------------------

## 4. Source changes: 27 patches on `4b39f42`

Totals against the baseline (`git diff 14b931a..HEAD`): `meson_options.txt` +10,
`src/egl/drivers/dri2/platform_ohos.c` +151, `src/freedreno/vulkan/tu_knl_kgsl.cc`
451 lines changed, `src/gallium/drivers/zink/meson.build` +7,
`src/gallium/drivers/zink/zink_screen.c` +113.

| Patch | What | Origin |
|---|---|---|
| 0001 | baseline: what the port already carried for software rendering (its patch 0002 + `cross_softpipe.py`) | port |
| 0002 | **n30: GLES on the Adreno 619 through zink on turnip (KGSL).** `platform_ohos.c`: when zink is selected, make a kopper screen without a DRM fd (`pipe_loader_vk_probe_dri`), give it the image loader so window buffers keep coming from the buffer queue as dma-bufs (imported with `DRM_FORMAT_MOD_INVALID`); a kopper loader extension with a NULL `SetSurfaceCreateInfo` keeps drawables off Vulkan swapchains; the software path (kms_swrast on the display node) is unchanged and stays the fallback. zink: option `zink-vk-driver` / env `ZINK_VK_DRIVER` = a Vulkan driver library opened directly through `vk_icdGetInstanceProcAddr`, falling back to the Vulkan loader. | new |
| 0003 | tu/kgsl: Fix KGSL syncobj lifetime in no CB submit | upstream e4359cc49ccf |
| 0004 | tu/kgsl: Fix memory type support detection for unsupported flags (**defect 1**) | upstream 7395ae7494de |
| 0005 | turnip/kgsl: close the dma-buf fd of our own allocations | upstream 9f955af118d0, adapted to 25.0.7 |
| 0006 | tu/kgsl: Fix double-close on load failure | upstream c96b2e4c5667 |
| 0007 | tu/kgsl: Don't leak the device/dma_fd on UBWC init failure | upstream 35f59101b32a |
| 0008 | tu: Add some error handling in `bo_init_new_ion_legacy()` | upstream 90b7cff158f7 |
| 0009 | tu: Add some error handling in `kgsl_bo_init_dmabuf()` | upstream c4aa23ef9c74 |
| 0010 | tu/kgsl: Prevent overflow in kgsl_queue_wait_fence | upstream b889ab52c6b4 |
| 0011 | tu/kgsl: Distinguish timestamp and sync wait errors | upstream b7ad24ada3e6 |
| 0012 | tu/kgsl: Prevent indefinite wait times for 0 timeout waits | upstream e984ef294eaf |
| 0013 | tu/kgsl: Always round up the wait timeout | upstream 6cb65e613254 |
| 0014 | tu/kgsl: Prevent OOB array access in kgsl_syncobj_foreach_state | upstream 9a6269f65f43 |
| 0015 | tu/kgsl: Select the earliest timestamp for wait-any | upstream 59c291f64035 |
| 0016 | tu/kgsl: Correctly interpret `poll` result in wait_any | upstream 9dea49d13340 |
| 0017 | freedreno: replace dup() with os_dupfd_cloexec() | upstream bbb3069d0590, only the `tu_knl_kgsl.cc` part |
| 0018 | tu/kgsl: Propagate syncobj export failures | upstream 11b1a235aca8 |
| 0019 | tu/kgsl: Handle syncobj errors in queue_submit | upstream 7e0a2b88e74f |
| 0020 | tu/kgsl: Correctly merge timestamps and sync files | upstream 1da50a1b9402, context adjusted |
| 0021 | tu/kgsl: Handle FD-only waits in wait_any | upstream 2e30bbd3b7d0 |
| 0022 | tu/kgsl: Fix single-queue timestamp waits in wait_any | upstream baa85bd07822 |
| 0023 | **egl/ohos: clean the CPU cache of new window buffers before the GPU draws** (workaround for **defect 2**; `MESA_OHOS_CLEAN_NEW_BUFFERS=0` disables it) | new |
| 0024 | zink: unlock instance mutex if creation fails (**defect 3**) | upstream cb6dfc4169c2 |
| 0025 | zink: Handle null instance in 2nd create_screen (**defect 3**) | upstream 7d974c32ce56 |
| 0026 | zink: Clean up file descriptor closing in export_dmabuf_semaphore() (**defect 4**) | upstream de4224a57cc8 |
| 0027 | tu/kgsl: Fix profile obj leak and check suballoc result (**defect 5**) | upstream dc671cbf0f76, applied by hand (the surrounding code differs in 25.0.7) |

Upstream KGSL commits looked at and not taken: 18437c7a65a9, fbdc5814ad98,
118ec7f45b13 (workaround for a 32-bit IB rollover in old firmware), a51a418991f8
(error handling in the profiling path). None showed up as a problem in the tests.

Commit metadata: the two patches written here (0002, 0023), the baseline commit (0001)
and the four backports that had to be adapted (0005, 0017, 0020, 0027) end with
`Co-Authored-By: Claude Fable 5.2 <noreply@anthropic.com>`; the other backports are
upstream commits as they are, with their `cherry picked from` line. The series was
re-committed once after the tests for this (trailers on five commits, and the tip
commit had a wrong committer name): tip `36c5445` became `e1aa846`, the tree hash
(`10bef65f…`) and `n30-gpu-all-in-one.diff` are unchanged, and `36c5445` stays in the
Mesa repository on the build machine as tag `build3-tested`.

In the copies of the series in this repository (`ports/larry/gpu/patches/`) the author line
of patches 0002 and 0023 reads `n30-gpu <n30-gpu@localhost>`: the original named the build
machine. The diffs are unchanged, so the source tree that `git am` produces should be the
one named in these notes, under other commit ids (every `git am` makes new ones). This was
not re-run after the edit; `git mailinfo` parses both files.

How a process ends up on the GPU with these libraries:

1. `eglInitialize` reads `MESA_LOADER_DRIVER_OVERRIDE`. `zink` selects the zink path
   at once. (`eglGetDisplay` sets it to `zink` when the variable is not set at all;
   the OpenHarmony wrapper enters through another call, so there the first attempt goes
   to the display node, fails with `kmsro: driver missing`, and Mesa's built-in retry
   then takes zink. Same result, one wasted attempt; setting the variable avoids it.)
2. `dri2_initialize_ohos` → `ohos_probe_zink`: kopper screen with fd -1.
3. zink dlopens `libvulkan_freedreno.so` (bare name, or `ZINK_VK_DRIVER`), Turnip
   opens `/dev/kgsl-3d0`.
4. If any of this fails: software, `kms_swrast` on the display node with softpipe.

---------------------------------------------------------------------------------------

## 5. Defects found on the way

All five were reproduced on the phone, fixed, and the fix verified there.

**1. Stale pixels on readback.** Turnip/KGSL advertised cached, coherent memory although
this kernel drops `KGSL_MEMFLAGS_IOCOHERENT`. `kgsl_memflags` on the phone:
`IOCOHERENT | cache mode WRITEBACK      requested 0x8c000000 -> granted 0x0c0c0000: REQUESTED BITS DROPPED (cache mode 3)`.
Fix: upstream 7395ae7494de (patch 0004). The driver now offers memory types `0x7` and
`0xb` (`vk-probe.log`).

**2. First frame into a new window buffer has runs of zero pixels.** 16 to about 22000
wrong pixels per 1080x2400 frame, all zero, every run starting on a 64-byte boundary of
the buffer, only in the first frame drawn into a freshly allocated buffer. Cause, read
in the kernel source (`$KERNEL_SRC/techpack/display/msm/msm_gem.c`):
`get_pages()` flushes the CPU cache over newly allocated pages only through
`dma_map_sg(aspace_dev, …)`, and only when `msm_gem_get_aspace_device(msm_obj->aspace)`
returns a device. A new dumb buffer has no address space yet, so the function logs
`[drm:get_pages] *ERROR* failed to get aspace_device` (seen in the phone's dmesg) and
skips the flush. The pages were zeroed through the kernel's cacheable mapping; user
mappings of these buffers are write-combine (`MSM_BO_WC`), and dma-buf attach uses
`DMA_ATTR_SKIP_CPU_SYNC`. So dirty cache lines of zeroes stay in the CPU cache and are
written to memory later, also after the GPU (not cache coherent) rendered into the
buffer. With llvmpipe nobody notices: it writes the whole buffer through the CPU
afterwards.
Workaround in Mesa (patch 0023): at the first dequeue of a window buffer in a process
(buffers are recognised by the inode of their dma-buf), map it and clean the cache over
it (`dc cvac`), about 3.6 ms once per 10 MB buffer, only for the GPU screen. Evidence in
section 6 (`window-gpu.log` against `window-gpu-noclean.log`).
The proper fix is one of: the kernel flushes new pages in `get_pages()` also when there
is no address space; or the buffer allocator cleans the cache after allocating. The
Mesa workaround covers window buffers drawn through an EGL window surface only.

**3. Deadlock in `eglInitialize` when the Vulkan driver cannot be loaded.** zink kept
its instance mutex locked on the failure path; EGL's retry then blocked forever
(observed: a test process sitting in futex). Fix: upstream cb6dfc4169c2 + 7d974c32ce56
(patches 0024, 0025). The fallback to software now works (`fallback-no-vulkan-driver.log`).

**4. One leaked dma-buf fd per use of an imported buffer** (3 per window frame; 34 → 52
open fds over 6 frames). zink exports an implicit-sync semaphore with
`DMA_BUF_IOCTL_EXPORT_SYNC_FILE`, which kernel 5.4 does not have, and lost the fd on
that path. Fix: upstream de4224a57cc8 (patch 0026).

**5. One leaked heap block per GPU submit.** `kgsl_queue_submit` allocated an object
array for every submit and never freed it (zero bytes when tracing is off, so only the
malloc header leaked: about 1 kB per window frame in RSS). Found with the LD_PRELOAD
heap tracer `tests/leaktrace.c` (+2000 zero-byte blocks per 2000 submits from
`kgsl_queue_submit`). Fix: upstream dc671cbf0f76, applied by hand (patch 0027).

Not a defect, but looks like one: in a fast loop zink keeps up to about 25 destroyed
dma-buf imports alive in pending batch states (open fds go up to a plateau of about 42
and KGSL's `imported_mem` to 282 MB of accounting, then stay there).

---------------------------------------------------------------------------------------

## 6. Tests on the phone: literal results

All with build `36c5445ef7` on 2026-11-29, phone booted from `vendor-bridge2.img`, from
the hdc root shell (SELinux permissive), no manual setup after boot. Every block is in
`logs/NAME.log` with its command in the first lines. `sh gpu-env.sh CMD` removes the
software-rendering variables that init exports and sets `LD_LIBRARY_PATH` to the GPU
libraries; `--libs DIR` is the directory the test dlopens EGL/GLES from.

The "known scene" is drawn with GLES 3 and mirrored on the CPU, so every pixel is
checked: clear, a per-pixel coordinate pattern, four solid rectangles on exact pixel
edges, a depth-tested pair, a 256x256 texture drawn 1:1, a blended rectangle (the only
part with a tolerance of 1).

### 6.1 Vulkan driver alone (`vk-probe.log`, `kgsl-memflags.log`)

```
# sh gpu-env.sh ./vk_probe /data/local/tmp/gpu/lib/libvulkan_freedreno.so
device: Turnip Adreno (TM) 619
  type 1 vendor 0x5143 device 0x06010901
  api 1.3.305 driver 0x06400007
  memory type 0: heap 0 flags 0x7
  memory type 1: heap 0 flags 0xb
  device extensions: 133
    VK_EXT_external_memory_dma_buf       yes
    VK_EXT_image_drm_format_modifier     yes
    VK_KHR_external_fence_fd             yes
    VK_EXT_physical_device_drm           NO
    VK_KHR_swapchain                     NO
    VK_OHOS_native_buffer                NO
vkCreateDevice: result 0
vk_probe: OK
```

### 6.2 Offscreen 1080x2400, and speed against the installed llvmpipe stack

`offscreen-gpu.log` (`sh gpu-env.sh ./egl_offscreen --libs /data/local/tmp/gpu/lib --repeat 3 --frames 400`,
with a sysfs sampler in the background):

```
GL_RENDERER: zink Vulkan 1.3(Turnip Adreno (TM) 619 (MESA_TURNIP))
GL_VERSION:  OpenGL ES 3.2 Mesa 25.0.7 (git-36c5445ef7)
GL extensions: 160, GL_MAX_TEXTURE_SIZE 16384
scene pass 0: draw+finish 72.6 ms (includes shader compiles), full readback 48.3 ms, glGetError 0x0
offscreen scene: 1080x2400 = 2592000 pixels checked, 0 wrong, 0 off by one in the blended area, max channel error 0, fnv1a 6f6ebbc3 -> PASS
scene pass 1: draw+finish 5.3 ms, full readback 27.3 ms, glGetError 0x0
offscreen scene: 1080x2400 = 2592000 pixels checked, 0 wrong, 0 off by one in the blended area, max channel error 0, fnv1a 6f6ebbc3 -> PASS
  [sysfs] gpu_busy_percentage 73 %, gpuclk 840000000
  [sysfs] gpu_busy_percentage 91 %, gpuclk 840000000
bench blend6 (6 blended textured layers, 1080x2400): 5.31 ms/frame = 188.3 fps over 400 frames; then 1-pixel readback 0.34 ms, value 86,99,62,129
bench blur13 (13-tap full-target pass, 1080x2400): 3.42 ms/frame = 292.6 fps over 400 frames; then 1-pixel readback 0.22 ms, value 10,128,128,255
== egl_offscreen: PASS
```

`offscreen-llvmpipe.log` (`./egl_offscreen --libs /vendor/lib64/chipsetsdk --frames 10`, the
shell's inherited environment = what init exports):

```
GL_RENDERER: llvmpipe (LLVM 15.0.4, 128 bits)
GL_VERSION:  OpenGL ES 3.2 Mesa 25.0.7 (git-82d2a611e7)
scene pass 0: draw+finish 695.9 ms (includes shader compiles), full readback 4.4 ms, glGetError 0x0
offscreen scene: 1080x2400 = 2592000 pixels checked, 0 wrong, 0 off by one in the blended area, max channel error 0, fnv1a 6f6ebbc3 -> PASS
bench blend6 (6 blended textured layers, 1080x2400): 281.96 ms/frame = 3.5 fps over 10 frames; then 1-pixel readback 0.04 ms, value 105,99,189,129
bench blur13 (13-tap full-target pass, 1080x2400): 338.65 ms/frame = 3.0 fps over 10 frames; then 1-pixel readback 0.04 ms, value 61,127,127,255
```

| Workload at 1080x2400, each frame ended with glFinish | GPU, 400 frames | GPU, 10 frames | llvmpipe, 10 frames | Ratio |
|---|---|---|---|---|
| blend6: 6 full-screen blended textured layers | 5.31 ms | 8.92 ms | 281.96 ms | 53x (32x on 10 frames) |
| blur13: one full-screen 13-tap pass | 3.42 ms | 6.62 ms | 338.65 ms | 99x (51x on 10 frames) |

The same scene checksum (`6f6ebbc3`) on both stacks. The 10-frame GPU numbers
(`offscreen-gpu-10frames.log`) are slower because the GPU clock is still ramping up.

### 6.3 DRM dumb buffer as render target and texture (`dmabuf-gpu.log`)

`sh gpu-env.sh ./dmabuf_window --libs /data/local/tmp/gpu/lib`: dumb buffers from
`/dev/dri/renderD128` (`DRM_IOCTL_MODE_CREATE_DUMB`, PRIME export), imported with
`EGL_EXT_image_dma_buf_import`, attached to a framebuffer, scene drawn, checked through
the CPU mapping of the dumb buffer.

```
drm: dumb buffers come from /dev/dri/renderD128
dumb buffer 1080x2400: handle 1, pitch 4352 (1088 px), size 10444800, dma-buf fd 4, CPU map: DRM_IOCTL_MODE_MAP_DUMB + mmap of the DRM fd, plus mmap of the dma-buf fd; CPU cache cleaned over the new buffer
   CPU mmap of the dumb buffer after glFinish: 1080x2400 = 2592000 pixels checked, 0 wrong, 0 off by one in the blended area, max channel error 0, fnv1a 6f6ebbc3 -> PASS
-- A. render target, ABGR8888 (R,G,B,A bytes; OHOS RGBA_8888), modifier not given: PASS
-- A. render target, ABGR8888 (R,G,B,A bytes; OHOS RGBA_8888), modifier LINEAR: PASS
-- A. render target, ARGB8888 (B,G,R,A bytes; OHOS BGRA_8888), modifier not given: PASS
   round 0: fence fd 11; signalled right after flush: no; poll -> 1 (revents 0x1) 65.5 ms after flush (flush+dup took 0.0 ms)
   CPU mmap of the dumb buffer after the fence: 1080x2400 = 2592000 pixels checked, 0 wrong, 0 off by one in the blended area, max channel error 0, fnv1a 6f6ebbc3 -> PASS
-- B. native fence fd: PASS
   1080x2400 = 2592000 pixels sampled from the CPU-filled dumb buffer, 0 wrong, framebuffer status 0x8cd5, glGetError 0x0
-- C. texture source, ABGR8888 (R,G,B,A bytes; OHOS RGBA_8888): PASS
-- C. texture source, ARGB8888 (B,G,R,A bytes; OHOS BGRA_8888): PASS
== dmabuf_window: 0 of 6 tests failed -> PASS
```

The test cleans the CPU cache over its new dumb buffers (defect 2). One run before it
did that (`dmabuf-gpu-uncleaned-buffer-failure.log`) failed once:
`glReadPixels of the same framebuffer: … 16 wrong … -> FAIL`, columns 272..287 of one
row near the end of the buffer = one cache line. Later, 8 of 8 runs passed with
`--no-clean` and 8 of 8 with cleaning, so on raw dumb buffers the failure is rare.

### 6.4 The real OpenHarmony window path (`window-gpu*.log`)

`window_surface`: a consumer surface (`OH_ConsumerSurface_Create`) gives a real
`OHNativeWindow` whose buffers come from the system allocator; `eglCreateWindowSurface`
on it with the stack under test; scene, `eglSwapBuffers`; the consumer acquires the
buffer and its fence, waits, and checks it three ways: W1 CPU mmap, W2 as
`GL_TEXTURE_2D` from an `EGL_NATIVE_BUFFER_OHOS` image, W3 as `GL_TEXTURE_EXTERNAL_OES`
(what the render service samples buffers with). Then it overwrites the buffer with a
poison value.

`window-gpu.log` (`sh gpu-env.sh ./window_surface --libs /data/local/tmp/gpu/lib --frames 8`):

```
GL_RENDERER: zink Vulkan 1.3(Turnip Adreno (TM) 619 (MESA_TURNIP))
frame 0: draw calls 5.6 ms, eglSwapBuffers 7.7 ms; acquired buffer 0x7fa7fb2ea0: fd 11 (dma-buf inode 74370), 1080x2400, stride 4352, size 10444800, format 12, usage 0x9; fence fd 14
         fence signalled 3.1 ms after the wait started (poll -> 1)
   W1 CPU mmap of the window buffer: 1080x2400 = 2592000 pixels checked, 0 wrong, 0 off by one in the blended area, max channel error 0, fnv1a bea415c3 -> PASS
   W2 sampled as GL_TEXTURE_2D from EGL_NATIVE_BUFFER_OHOS: 1080x2400 = 2592000 pixels checked, 0 wrong, 0 off by one in the blended area, max channel error 0, fnv1a bea415c3 -> PASS
   W3 sampled as GL_TEXTURE_EXTERNAL_OES (samplerExternalOES): 1080x2400 = 2592000 pixels checked, 0 wrong, 0 off by one in the blended area, max channel error 0, fnv1a bea415c3 -> PASS
…
8 of 8 queued buffers carried a fence fd; 2 different buffers (by fd) went through the queue; W1-W3 checked on 8 frames
== window_surface: PASS
```

`window-gpu-noclean.log` (the same with `MESA_OHOS_CLEAN_NEW_BUFFERS=0`, 6 frames): defect 2 without the workaround:

```
   W1 CPU mmap of the window buffer: 1080x2400 = 2592000 pixels checked, 12688 wrong, 0 off by one in the blended area, max channel error 255, fnv1a 223ed6ca -> FAIL
== window_surface: FAIL
```

`window-gpu-300frames.log` (`--frames 300 --brief`, all 300 frames checked W1-W3):

```
resources after frame 5: 16 open fds (…), VmRSS 74336 kB (anon 27728, file 46400, shmem 208); KGSL: user=0 kernel=41713664 gpumem_mapped=27848704 ion=20889600 gpumem_unmapped=13864960 imported_mem=20889600 …
resources after the last frame: 16 open fds (…), VmRSS 74720 kB (anon 27732, file 46780, shmem 208); KGSL: … (unchanged)
frames 4..299: draw calls 0.47 ms, eglSwapBuffers 0.43 ms (max 2.58 ms), fence wait 3.93 ms on average
since frame 5: open fds +0, anonymous memory +4 kB (13.9 bytes per frame) -> PASS
300 of 300 queued buffers carried a fence fd; 2 different buffers (by fd) went through the queue; W1-W3 checked on 300 frames
== window_surface: PASS
```

`window-gpu-6000frames.log` (`--frames 6001 --brief --check-every 6000`, leak run):

```
resources after frame 1500: 42 open fds, VmRSS 63572 kB (anon 35024, file 28340, shmem 208); KGSL: … kernel=27377664 gpumem_mapped=13512704 ion=282009600 …
resources after frame 5500: 42 open fds, VmRSS 63496 kB (anon 35032, file 28256, shmem 208); KGSL: … kernel=29605888 gpumem_mapped=15740928 ion=282009600 …
frames 4..6000: draw calls 0.82 ms, eglSwapBuffers 0.70 ms (max 1.66 ms), fence wait 3.74 ms on average
since frame 1500: open fds -3, anonymous memory +4 kB (0.9 bytes per frame) -> PASS
6001 of 6001 queued buffers carried a fence fd; 2 different buffers (by fd) went through the queue; W1-W3 checked on 7 frames
== window_surface: PASS
```

Control on the installed stack (`window-llvmpipe.log`, `window-llvmpipe-2000frames.log`,
`./window_surface --libs /vendor/lib64/chipsetsdk …`): `GL_RENDERER: llvmpipe (LLVM 15.0.4, 128 bits)`,
PASS, `frames 4..2000: draw calls 1.74 ms, eglSwapBuffers 21.75 ms (max 27.81 ms), fence wait 0.00 ms on average`,
`0 of 2001 queued buffers carried a fence fd`. So for this simple scene a frame costs
about 4.8 ms on the GPU (draw + swap + fence wait) against 23.5 ms on the CPU, and
**queued buffers now carry fences, which they never did with llvmpipe.**

### 6.5 Buffer age and partial redraw (`partial-update-*.log`)

The render service queries `EGL_BUFFER_AGE_KHR` and calls `eglSetDamageRegionKHR`
(`foundation/graphic/graphic_2d/rosen/modules/2d_graphics/src/render_context/new_render_context/render_context_gl.cpp`
lines 375 and 42/409). `partial_update` does the same through the window path: frames
that redraw only a rectangle (scissor only, or damage region + scissor) are compared on
the CPU with the buffer's previous content.

GPU stack (`partial-update-gpu.log`):

```
advertised: EGL_KHR_partial_update yes, EGL_EXT_buffer_age no, swap_buffers_with_damage no; eglSetDamageRegionKHR found
frame 2: buffer age 2 (this buffer was last queued 2 frames ago); F full scene, buffer inode 111787
frame 3: buffer age 2 (this buffer was last queued 2 frames ago); S scissor only 359x933 at (220,440), buffer inode 111791
   redrawn area: 0 wrong of 334947 pixels; kept area: 0 changed of 2257053 pixels -> PASS
frame 4: buffer age 2 (this buffer was last queued 2 frames ago); D damage region + scissor 412x300 at (281,553), buffer inode 111787, eglSetDamageRegionKHR -> 1
   redrawn area: 0 wrong of 123600 pixels; kept area: 0 changed of 2468400 pixels -> PASS
…
23 frames: 7 full, 8 scissor only, 8 with a damage region; 2 different buffers; buffer age: 0 queries failed, 0 wrong values
== partial_update: PASS
```

Through the system wrapper, 300 frames (`partial-update-gpu-wrapper-300frames.log`):
`300 frames: 62 full, 119 scissor only, 119 with a damage region; 2 different buffers; buffer age: 0 queries failed, 0 wrong values`, PASS.

Installed llvmpipe stack (`partial-update-llvmpipe.log`):
`advertised: EGL_KHR_partial_update no, EGL_EXT_buffer_age no`, and every frame
`buffer age query failed, error 0x3004`. **So the render service's partial redraw is a
path that the installed software stack never took and the GPU stack switches on.** The
EGL side of it works in this test; the render service side was not run.

### 6.6 Through the system EGL wrapper (`wrapper-offscreen.log`, `wrapper-window.log`)

`GPU_LIBS=/data/local/tmp/gpu/impl sh gpu-env.sh ./egl_offscreen --libs /system/lib64/platformsdk --frames 100`:
the test dlopens OpenHarmony's `libEGL.so` + `libGLESv3.so`, which load `libEGL_impl.so`
and `libGLESv*_impl.so` by name; `LD_LIBRARY_PATH` points at a directory with the GPU
libraries under those names.

```
loaded: /data/local/tmp/gpu/lib/libGLESv2.so.2.0.0
loaded: /data/local/tmp/gpu/lib/libGLESv1_CM.so.1.1.0
loaded: /data/local/tmp/gpu/lib/libgallium_dri.so
loaded: /data/local/tmp/gpu/lib/libEGL.so.1.0.0
loaded: /system/lib64/platformsdk/libGLESv3.so
loaded: /system/lib64/platformsdk/libEGL.so
kmsro: driver missing
EGL 1.5  vendor: OpenHarmony  version: 1.5 OpenHarmony EGL
GL_RENDERER: zink Vulkan 1.3(Turnip Adreno (TM) 619 (MESA_TURNIP))
offscreen scene: 1080x2400 = 2592000 pixels checked, 0 wrong, 0 off by one in the blended area, max channel error 0, fnv1a 6f6ebbc3 -> PASS
bench blend6 (6 blended textured layers, 1080x2400): 5.48 ms/frame = 182.4 fps over 100 frames; …
```

`kmsro: driver missing` is the wasted first attempt described in section 4; with
`MESA_LOADER_DRIVER_OVERRIDE=zink` it is gone. `wrapper-window.log` (that variable set,
`window_surface … --frames 300 --brief`): `EGL 1.5  vendor: OpenHarmony`, same renderer,
300 frames checked W1-W3, PASS, `eglSwapBuffers 0.43 ms (max 0.65 ms)`.

### 6.7 Which init variables matter (`init-env-matrix.log`)

Through the wrapper, GPU libraries first in the library path, starting from the
environment init exports today
(`GALLIUM_DRIVER=llvmpipe LIBGL_ALWAYS_SOFTWARE=1 LIBGL_DRIVERS_PATH=/system/lib64/dri LP_NUM_THREADS=4 MESA_LOADER_DRIVER_OVERRIDE=kms_swrast`):

| # | Environment | Result |
|---|---|---|
| 1 | unchanged | `eglInitialize failed: 0x3001` |
| 2 | only `MESA_LOADER_DRIVER_OVERRIDE=zink` | `eglInitialize failed: 0x3001` |
| 3 | `LIBGL_ALWAYS_SOFTWARE` removed, override `zink`, rest left | GPU, PASS |
| 4 | `LIBGL_ALWAYS_SOFTWARE` and `GALLIUM_DRIVER` removed, override `zink`, rest left | GPU, PASS |
| 5 | as 4 but override left at `kms_swrast` | `GL_RENDERER: softpipe` (652 ms for the scene) |
| 6 | as 3, Vulkan driver made unloadable | `eglInitialize failed: 0x3001` (no fallback while `GALLIUM_DRIVER=llvmpipe`) |
| 7 | as 4, Vulkan driver made unloadable | `GL_RENDERER: softpipe`, PASS |

**Replacing the libraries without changing the variables leaves the system with no EGL
at all (row 1).**

### 6.8 Fallback, other users, several processes, shared contexts, leaks

- `fallback-no-vulkan-driver.log` (`ZINK_VK_DRIVER=/nonexistent/libvulkan_none.so … ./egl_offscreen … --no-bench`):
  `GL_RENDERER: softpipe`, scene PASS, `draw+finish 652.6 ms`; twice on stderr
  `mesa: Kopper interface not found!` (cosmetic).
- As the render service's identity, no capabilities
  (`./as_user 1003 1000,1065,3036,3070 sh gpu-env.sh …`): `as-graphics-uid-offscreen.log`
  GPU, PASS, blend6 5.37 ms; `as-graphics-uid-window.log` 100 window frames, PASS.
  As an application uid (`./as_user 20010029 20010029 …`, `as-app-uid-offscreen.log`):
  GPU, PASS. This tests file permissions only: SELinux is permissive and the shell's
  mount namespace is not a service sandbox.
- `concurrent-4-processes.log`: two `egl_offscreen --repeat 3 --frames 600`, one
  `window_surface --frames 300 --brief`, one `partial_update --frames 200` at the same
  time: `processes with a KGSL context while running: 4`, all four PASS, blend6
  9.67 / 9.70 ms per frame in the two benchmark processes.
- `shared-ctx-gpu.log`: two contexts of one share group on two threads (the render
  service draws on helper threads with shared contexts). A worker thread draws the
  scene into one of two shared textures while the main thread samples, reads back and
  checks the other one, then poisons it. With the worker ending in `glFinish` and in an
  EGL fence sync + `glFlush`:
  `100 rounds checked on the main thread (all 2592000 pixels each), worker errors 0; 56.5 ms per round, of which 5.5 ms on the worker`,
  PASS both times.
- `dmabuf-gpu-leak.log` (12000 iterations) and `dmabuf-gpu-leak-60000.log` (60000): four
  loops (draw + flush; + fence fd; import dma-buf as EGLImage/texture/FBO + draw +
  destroy; that + fence fd = one window frame). 60000 iterations each:
  `anonymous memory +60 kB over the loop, +4 kB over its last three quarters (0.1 bytes per iteration)`,
  `+184 kB … +0 kB`, `+32 kB … +0 kB`, `+4 kB … +0 kB`; `open fds +0` in all four. KGSL
  memory of the process (`kernel`): steps of 0.1 and 2.1 MB during the first loop, then
  flat except for one 28 kB step (25260032 → 25288704) over the other 180000 iterations.
- After everything: `/sys/class/kgsl/kgsl-3d0/snapshot/faultcount` = `0` (no GPU fault
  snapshot since boot); `reset_count` was 825, which counts GPU power-ups
  (`a6xx_gpu_boot` increments it), not faults.

### 6.9 Extension lists, GPU stack against the installed stack

EGL display extensions: the GPU stack has everything the installed one has, plus
`EGL_ANDROID_native_fence_sync`, `EGL_KHR_partial_update`, `EGL_MESA_drm_image`.
GLES (160 against 158): only in the installed llvmpipe stack:
`GL_ARM_shader_framebuffer_fetch_depth_stencil`, `GL_EXT_shader_framebuffer_fetch`,
`GL_EXT_shader_framebuffer_fetch_non_coherent`, `GL_EXT_texture_filter_minmax`,
`GL_NV_alpha_to_coverage_dither_control`; only in the GPU stack:
`GL_AMD_performance_monitor`, `GL_EXT_demote_to_helper_invocation`,
`GL_EXT_multisampled_render_to_texture`, `GL_EXT_multisampled_render_to_texture2`,
`GL_EXT_semaphore`, `GL_EXT_semaphore_fd`, `GL_OVR_multiview_multisampled_render_to_texture`.
If something in the system relies on framebuffer fetch, it has to take another path.

---------------------------------------------------------------------------------------

## 7. Integration list

This list was carried out on 2026-11-29 (see "What happened after these notes" at the top). It
is kept as it was written, as the description of what has to change in an image.

State of the phone this is written against (2026-11-29, `vendor-bridge2.img`):

```
/system/lib64/libEGL_impl.so -> libEGL_mesa.so          /vendor/lib64/chipsetsdk/libEGL_impl.so -> libEGL.so.1.0.0
/system/lib64/libEGL_mesa.so              410056        /vendor/lib64/chipsetsdk/libEGL.so.1.0.0         410056
/system/lib64/libGLESv1_CM.so.1.1.0        96072        /vendor/lib64/chipsetsdk/libGLESv1_CM.so.1.1.0    96072
/system/lib64/libGLESv1_impl.so -> libGLESv1_CM.so.1.1.0   (same link in chipsetsdk)
/system/lib64/libGLESv2.so.2.0.0          235440        /vendor/lib64/chipsetsdk/libGLESv2.so.2.0.0      235440
/system/lib64/libGLESv2_impl.so, libGLESv3_impl.so -> libGLESv2.so.2.0.0   (same links in chipsetsdk)
/system/lib64/libgallium_dri.so        109776072        /vendor/lib64/chipsetsdk/libgallium_dri.so    109776072
/system/lib64/dri/{kms_swrast,swrast,virtio_gpu}_dri.so -> ../libgallium_dri.so
                                                        /vendor/lib64/chipsetsdk/{kms_swrast,swrast}_dri.so -> libgallium_dri.so
```

The `/system/lib64` and `/vendor/lib64/chipsetsdk` copies are byte-identical today
(sha256 compared). The linker's default namespace searches
`/system/lib64:/vendor/lib64:/vendor/lib64/chipsetsdk:…`, so **the `/system/lib64`
copies win**: render_service has `/system/lib64/libEGL_mesa.so`, `libGLESv1_CM.so.1.1.0`,
`libGLESv2.so.2.0.0`, `libgallium_dri.so` mapped; even a test that opens the vendor
`libEGL.so.1.0.0` by path gets `/system/lib64/libgallium_dri.so` for its dependency
(`offscreen-llvmpipe.log`); com.ohos.sceneboard has both `/system/lib64/libEGL_mesa.so`
and `/vendor/lib64/chipsetsdk/libEGL.so.1.0.0` mapped.

### 7.1 Files

From `build3/vendor/lib64/chipsetsdk/` (or `n30-gpu-vendor.tgz`). Replace **both** sets
with the same build, as they are identical today; a mix of old and new files of this
set must not happen (libEGL and libgallium_dri.so are one build).

| Build file | Vendor image (`u:object_r:vendor_lib_file:s0`, root:root 0644) | System image (`u:object_r:system_lib_file:s0`) |
|---|---|---|
| `libEGL.so.1.0.0` | `/vendor/lib64/chipsetsdk/libEGL.so.1.0.0` | `/system/lib64/libEGL_mesa.so` |
| `libGLESv1_CM.so.1.1.0` | `/vendor/lib64/chipsetsdk/libGLESv1_CM.so.1.1.0` | `/system/lib64/libGLESv1_CM.so.1.1.0` |
| `libGLESv2.so.2.0.0` | `/vendor/lib64/chipsetsdk/libGLESv2.so.2.0.0` | `/system/lib64/libGLESv2.so.2.0.0` |
| `libgallium_dri.so` | `/vendor/lib64/chipsetsdk/libgallium_dri.so` | `/system/lib64/libgallium_dri.so` |
| `libvulkan_freedreno.so` (**new**) | `/vendor/lib64/chipsetsdk/libvulkan_freedreno.so` | `/system/lib64/libvulkan_freedreno.so` (optional: the vendor copy is on the same search path) |
| symlinks `libEGL_impl.so`, `libGLESv1_impl.so`, `libGLESv2_impl.so`, `libGLESv3_impl.so`, `kms_swrast_dri.so`, `swrast_dri.so` | exist already, unchanged | exist already, unchanged |
| `vendor/etc/vulkan/icd.d/freedreno_icd.json` | optional, not needed for GLES; only if OpenHarmony's Vulkan loader should list Turnip (not tested) | |

Sizes: the five files are 25.4 MB; they replace 110.5 MB in each image.

Alternative without touching the system image, tested from the shell only (6.6): put
the files in the vendor directory and export `LD_LIBRARY_PATH /vendor/lib64/chipsetsdk`
in init. Not tested for services or applications; a process started through a domain
transition may ignore `LD_LIBRARY_PATH` once SELinux is enforcing.

### 7.2 Environment in `/vendor/etc/init.larry.cfg` (pre-init exports, lines 16-20 today)

| Today | Change to | Why (6.7) |
|---|---|---|
| `export LIBGL_ALWAYS_SOFTWARE 1` | remove | forces software |
| `export GALLIUM_DRIVER llvmpipe` | remove | there is no llvmpipe in this build: EGL fails to initialise in software mode, and the fallback fails too |
| `export MESA_LOADER_DRIVER_OVERRIDE kms_swrast` | `export MESA_LOADER_DRIVER_OVERRIDE zink` | `kms_swrast` = softpipe; `zink` = GPU without the wasted first attempt |
| `export LIBGL_DRIVERS_PATH /system/lib64/dri` | may stay or go | not read by this build |
| `export LP_NUM_THREADS 4` | may stay or go | llvmpipe only |

So the graphics exports shrink to one line:

```
"export MESA_LOADER_DRIVER_OVERRIDE zink"
```

The libraries and these lines have to change in the same image write. Optional
variables: `MESA_OHOS_CLEAN_NEW_BUFFERS=0` (switch the defect 2 workaround off),
`ZINK_VK_DRIVER=/path/libvulkan_freedreno.so` (another Vulkan driver file).

Rollback: old files back and the five lines as they are today.

### 7.3 Device nodes

| Node | Now | Needed |
|---|---|---|
| `/dev/kgsl-3d0` | `crw-rw-rw- root root`, label `u:object_r:dev_file:s0` | read/write for every GPU client: render_service (uid graphics 1003, gid system 1000, groups 1065 3036 3070) and applications. 0666 does it. |
| `/dev/dri/card0`, `/dev/dri/renderD128` | `crw-rw-rw- root graphics`, `dev_dri_file` | unchanged (allocator, composer, software fallback) |
| `/dev/ion` | `crw-rw-r-- system system`, `dev_file` | must be openable read-only by every GPU client: Turnip opens `/dev/dma_heap/system` (absent on this kernel) or else `/dev/ion` when it starts (`tu_knl_kgsl.cc`, for exportable allocations). World-readable today, so it works; a running test process holds exactly `/dev/kgsl-3d0` and `/dev/ion`. |

SELinux is permissive. In enforcing mode `/dev/kgsl-3d0` needs its own label and allow
rules for every domain that renders (denials for `dev_file` are logged now).

### 7.4 Firmware

The kernel loads, at the first open of `/dev/kgsl-3d0` after boot, `a630_sqe.fw`,
`a619_gmu.bin` and the zap shader `a615_zap.mdt` + `a615_zap.b00`…`b02`
(`a615_zap.elf` is there too) from the firmware path (`/vendor/android/firmware`), once
per boot (`adreno_zap_shader_load` and the GMU load are guarded; read in
`$KERNEL_SRC/drivers/gpu/msm/`). The files must be visible in the mount
namespace of the process that opens the GPU first.

- render_service's sandbox sees them (`ls /proc/<render_service>/root/vendor/android/firmware`).
- An application sandbox does **not**: `/proc/<com.ohos.sceneboard>/root/vendor` has
  only `etc`, `lib`, `lib64`. So the first GPU user after boot must be a system
  service. With render_service initialising EGL at start this holds; if an application
  could ever be first, the firmware directory has to be added to the application
  sandbox.

### 7.5 Source

Mesa: the 27 patches of section 4, nothing else. No change in the OpenHarmony EGL
wrapper (`foundation/graphic/graphic_2d/frameworks/opengl_wrapper`), in `graphic_surface`
or in the allocator.

Recommended outside Mesa:

- Kernel, `techpack/display/msm/msm_gem.c` `get_pages()`: flush the CPU cache over newly
  allocated pages also when the object has no address space (today: `failed to get
  aspace_device` and no flush). That removes defect 2 for every consumer, not only EGL
  window surfaces.
- Display composer (`device/soc/qualcomm/sdm845/hardware/display/src/display_device/`):
  buffers from the render service now come with an acquire fence. By reading the
  source, `hdi_drm_composition.cpp` passes it to the plane's `IN_FENCE_FD` and the
  kernel waits (`drm_atomic_helper_wait_for_fences` in `msm_atomic.c`). Not exercised.

---------------------------------------------------------------------------------------

## 8. Known limitations, and what is not verified

Not verified (inferred or untested):

- Nothing ran inside render_service, composer_host or an application. No pixel on the
  panel has come from the GPU. All results are from standalone programs started from
  the hdc root shell.
- Service and application sandboxes: only looked at through `/proc/<pid>/root`.
- The acquire-fence path of the composer and the render service's partial-redraw code
  (both become active with the GPU stack; 6.4, 6.5).
- The `LD_LIBRARY_PATH` install variant outside the shell; SELinux enforcing.
- System suspend/resume (the phone holds a wake lock). GPU power collapse between
  frames did happen all the time (reset_count 825) without a fault.
- Long runs: the longest were 6001 window frames and 4 x 60000 loop iterations.
- YUV, video, camera and protected buffers; only RGBA_8888 and BGRA_8888 were tested.
- The kernel cause of defect 2 is read from source and matches every observation, but
  no kernel was built to prove it.

Limitations:

- Software fallback is softpipe: about 650 ms for the test scene, unusable as a UI
  fallback. It only keeps EGL from failing.
- No Vulkan for applications: Turnip-KGSL has no swapchain / `VK_OHOS_native_buffer`.
- Shader cache disabled: shaders are compiled at every process start (first scene
  frame 73 ms instead of 5 ms).
- Each window frame is a new dma-buf import in zink (about 0.9 ms per frame for import,
  draw calls and swap in the tests), and zink keeps about 25 destroyed imports alive
  for a while in fast loops.
- The defect 2 workaround covers EGL window buffers only (see 7.5).
- `mesa: Kopper interface not found!` appears on stderr when the software fallback is
  taken; harmless.
- Fences that come in with a dequeued buffer are waited for on the CPU.
- Four upstream KGSL commits are not backported (section 4).

Side effects of the work on the phone outside `/data/local/tmp/gpu`: two crash logs of
the test program `dmabuf_window` written by the system fault logger while the heap tracer was being
debugged (`/data/log/faultlog/faultlogger/cppcrash-dmabuf_window-0-19700207041704047.log`
and `…041709536.log`), and audit/hilog lines. One hung test process (defect 3)
was killed. No service was touched.

---------------------------------------------------------------------------------------

## 9. Work log

1. Baseline: own copy of the Mesa fork, build script, build of the port's software
   configuration (`14b931a`, `old-build1-superseded/`) to prove the toolchain setup.
2. Turnip-KGSL built (`-Dfreedreno-kmds=msm,kgsl`); `vk_probe` on the phone: device
   found, `vkCreateDevice` works. KGSL needs the zap firmware; the port's boot setup
   (`larry-mounts.sh`) provides the firmware path and the node permissions.
3. zink on Turnip without the Vulkan loader (`zink-vk-driver`), kopper screen without a
   DRM fd in `platform_ohos.c`; offscreen scene correct after the memory-type fix
   (defect 1); 20 upstream turnip-KGSL fixes backported (`d7c850b`,
   `old-build2-superseded/`).
4. dma-buf import of dumb buffers (`dmabuf_window`), native fence fds.
5. Real window path (`window_surface`): defect 2 found, narrowed down with buffer dumps
   (zero runs on 64-byte boundaries) and a pre-clean experiment (6 of 6 pass against
   6 of 6 fail), worked around in EGL; kernel cause read from source.
6. Fallback test hung: defect 3. fd count grew: defect 4. RSS grew: heap tracer written,
   defect 5.
7. Phone rebooted into `vendor-bridge2.img`; the whole final series
   of section 6 was run after that on build `36c5445`.
8. Added at the end: wrapper path, environment matrix, other user ids, buffer age and
   partial redraw, four concurrent processes, shared contexts on two threads.
9. From-scratch run of the build script in an empty directory and a smoke test of its
   output on the phone (section 3).
10. Series re-committed with corrected commit metadata (section 4); patch copies
    refreshed; source tree unchanged.
