# common: what every model shares

| | |
|---|---|
| [`manifests/ohport.xml`](manifests/ohport.xml) | the OnePlus 6/6T community port's repositories ([gitee.com/ohos_port](https://gitee.com/ohos_port)) pinned to the tested commits; a `repo` local manifest |
| [`manifests/oh61-full-pinned.xml`](manifests/oh61-full-pinned.xml) | every project of the tested OpenHarmony 6.1 tree with its commit |
| [`manifests/oh70-full-pinned.xml`](manifests/oh70-full-pinned.xml) | the same for the OpenHarmony 7.0 tree |
| [`patches/oh/<project path>/`](patches/oh) | patches for OpenHarmony projects, in the directory layout of the source tree |
| [`patches/port-7.0/`](patches/port-7.0) | the community port's own patches that needed a rebase onto 7.0 (same file names as the port's) |
| [`patches/westlake-v2/`](patches/westlake-v2) | opt-in OpenHarmony 7.0 system-service & SELinux patch set synchronized from Westlake v2 (AOSP 17 + persistent Bionic `zygote-x`), applied via [`westlake/v2-apply-oh70-patches.sh`](westlake/v2-apply-oh70-patches.sh) |
| [`lib/phone.sh`](lib/phone.sh) | how a host script reaches a phone: which `adb`, `fastboot` and `hdc` to call and how (also Windows tools from WSL), and the helpers `die` and `step`; for bash, read after the model's own values |
| [`tools/`](tools) | tools that do not depend on the model: the table [below](#tools) |
| [`westlake/`](westlake) | the scripts that run Android apps with [Westlake](https://github.com/a2hlab/westlake) on a phone that runs these images; their own page is [westlake/README.md](westlake/README.md) |

## The rule

A file goes under `ports/<codename>/` only if it names that phone's hardware, partitions or build. What would run
unchanged on the next phone goes here. Where a shared script or tool needs a value that differs from model to
model, the model supplies it from a small file of its own and the shared part does the work:

| shared part | the model's part | what the model's part supplies |
|---|---|---|
| [`lib/phone.sh`](lib/phone.sh) | [`ports/enchilada/model.sh`](../ports/enchilada/model.sh), both read by `ports/enchilada/scripts/config.sh` | kernel release, boot command line, default hdc target, partition sizes |
| [`tools/sync_image.py`](tools/sync_image.py) | [`ports/larry/tools/sync_image.py`](../ports/larry/tools/sync_image.py) | the two OpenHarmony partitions and where the phone has them mapped inside `super` |
| [`tools/backup_parts.py`](tools/backup_parts.py) | [`ports/larry/tools/backup_parts.py`](../ports/larry/tools/backup_parts.py) | which partitions a backup leaves out |
| [`tools/fps_probe.py`](tools/fps_probe.py) | [`ports/larry/tools/fps_probe.py`](../ports/larry/tools/fps_probe.py) | the gestures for its screen and desktop |

The model's part keeps the command line it had before the split, so nothing changes for whoever runs it. It finds
the shared part by its place in the repository: a copy of one directory alone does not run.

## Tools

| tool | what it does | where it has run |
|---|---|---|
| [`patch_image.py`](tools/patch_image.py) | replaces or adds files in a copy of an ext4 image (an OpenHarmony system or vendor image); a replaced file goes into free blocks and the old one's blocks stay as they were, so the changed blocks can be written under a phone that runs from the old image; needs e2fsprogs | on the N30's images, for every image change of that port |
| [`sync_image.py`](tools/sync_image.py) | writes the blocks in which two images differ to a partition of the running phone, through hdc: only if the phone holds the old image, and the result is read back and compared | on the N30, as a byte range of `super`; on the OnePlus 6 against a scratch loop device only, not against a partition |
| [`backup_parts.py`](tools/backup_parts.py) | saves the device-unique and firmware partitions through hdc, each compared with its hash on the phone; leaves out the user's data and, unless told otherwise, everything above 512 MiB | a full backup on the N30; on the OnePlus 6 the listing and one partition |
| [`slot_flag.py`](tools/slot_flag.py) | works out, from copies of the partition table and without writing anything, the four sectors that mark the active boot slot "successful" on a Qualcomm A/B phone | on copies of both phones' tables; for the OnePlus 6 its result is byte for byte what `sgdisk` wrote on the phone. Its sectors have not been written to the N30 |
| [`lp_extents.py`](tools/lp_extents.py) | lists the logical partitions inside an Android `super` with their byte ranges, from a copy of its first MiB | on copies of the N30's `super` (the OnePlus 6 has no `super`) |
| [`fps_probe.py`](tools/fps_probe.py) | frame pacing of the render service during scripted gestures; it taps and swipes on the phone | N30 |
| [`ui.py`](tools/ui.py) | drives a phone's OpenHarmony screen by its visible text, through hdc | N30 |
| [`fbdump.c`](tools/fbdump.c), [`fb2png.py`](tools/fb2png.py) | the buffer the display controller is scanning out, as a raw dump, and that dump as a PNG | N30 |
| [`fbstat.c`](tools/fbstat.c), [`fbglyph.c`](tools/fbglyph.c), [`jpgstat.c`](tools/jpgstat.c) | say something about a picture without taking it off the phone: numbers about what the panel is being sent, one small control as characters, numbers about a JPEG file | N30 |
| [`fbpaint.c`](tools/fbpaint.c) | paints a test pattern into the scan-out buffer | N30 |
| [`build.sh`](tools/build.sh) | builds the C tools above with an OpenHarmony NDK into `tools/out/` (git-ignored) | the four `fb*` tools come out byte for byte as before they were moved here |

"Where it has run" is the whole claim: a tool listed with one phone has not been tried on the other. All of them
were written during the N30 port; nothing in their code depends on that phone.

The tools that talk to a phone take it from `HDC_TARGET` (the target as `hdc list targets` shows it) and, when
that is not set, from `SERIAL`. `SERIAL` is the name the N30's own scripts use for the hdc target; in the OnePlus 6
scripts it is the adb and fastboot serial and `HDC_TARGET` is the hdc target, so with that phone's settings
exported the tools here pick the right one. `sync_image.py`, `backup_parts.py` and `fps_probe.py` refuse to run
with neither set.

## Who uses it

The OnePlus 6 scripts ([`ports/enchilada/scripts`](../ports/enchilada/scripts)) create the source tree from the
manifests (`01-sync.sh`, `verify-pins.sh`) and apply the patches (`03-apply-patches.sh`). They find this directory
through `COMMON_DIR` in their `config.sh`, which reads `lib/phone.sh` from it; nothing under `manifests/` or
`patches/` is run by itself. They do not use `tools/` so far.

The Westlake scripts ([`westlake/`](westlake)) are run for the OnePlus 6 so far: their `config.sh` reads
`ports/enchilada/scripts/config.sh` for the phone's settings.

The Nord N30 5G ([`ports/larry`](../ports/larry)) has no OpenHarmony product of its own: its system image is the
image of this same build (product `fajita`), adapted afterwards, and its vendor image starts from this build's
vendor image. So it depends on the manifests and patches without running anything from them. The tools in
`tools/` were written for it. Its shell scripts do not read `lib/phone.sh`: they take `HDC` and `SERIAL` from the
environment.

The CMF Phone 1 ([`ports/tetris`](../ports/tetris)) follows the same pattern on MediaTek Dimensity 7300 (`MT6878`)
and its own GKI 6.1.162 kernel: it reuses this build's `fajita` system and vendor images, adapted by
`ports/tetris/platform/adapt_images.py` (LZ4HC EROFS `ohroot_a` + 64 MiB `ohvendor_a` + 2,064 MiB `ohdata_a` inside
`super`'s unmapped free tail) alongside ARM Mali-G615 MC2 over Venus + Mesa 25.0.7 Zink, `mediatek-drm` display
patches, native `fts_ts` evdev touch, `mt6878-mt6369` + `aw882xx` ALSA audio, MT6878 ISP7SP camera, and
Android-bridge HALs.

## What "shared" means here

There is one OpenHarmony build: the community port's product `fajita`, with these patches. Its source pins and
framework patches (`build`, `foundation`, `third_party`, `drivers/peripheral`, ...) do not depend on the phone.
The patches under `patches/oh/device/board/oneplus`, `patches/oh/device/soc/qualcomm` and
`patches/oh/vendor/oneplus` are the OnePlus 6's board, SoC and product files. They are here because they are part
of that one build, not because they suit other hardware: a model that reuses the build inherits them, and puts what
its own hardware needs in `ports/<codename>/`. A model that gets an OpenHarmony product of its own would take its
board patches along into its own directory.

The steps of that build (`00-host-setup.sh` to `05-build-oh.sh`) are in
[`ports/enchilada/scripts`](../ports/enchilada/scripts) and not here, because they are not independent of the
OnePlus 6: the system image packs the modules of that phone's kernel, so `05-build-oh.sh` refuses to run before
`04-build-kernel.sh` has put them into the board directory, and `03-apply-patches.sh` applies that kernel's patches
along with the ones here. A model that reuses the build takes its result (`out/fajita/packages/phone`), as the N30
does. A model with a product of its own needs those steps with another product name, kernel and manifest: that is
the time to move them here with those as settings, with a second build to try them on.

A patch that only one model needs, and that is not part of the shared build, belongs in that model's directory
(the OnePlus 6 keeps its kernel patches and its staged, not yet proven patches in
[`ports/enchilada/patches`](../ports/enchilada/patches)).

## Adding a model

1. A directory `ports/<codename>/` with a `README.md` (the status, where its commands are run from) and a row in
   the table of the top-level [README](../README.md).
2. If it runs the `fajita` images, as the N30 does, it needs the result of that build and nothing else from here;
   what its hardware needs goes into its own directory. If it gets an OpenHarmony product of its own, its board,
   chip and product patches and its build steps go into its directory (see above).
3. Its values in a `ports/<codename>/model.sh`, read by its scripts before `lib/phone.sh`
   ([`ports/enchilada/model.sh`](../ports/enchilada/model.sh) is the example).
4. For each tool here that needs a value of the model (where its partitions lie, what a backup leaves out), a
   short file under `ports/<codename>/tools/` that supplies it. The other tools are called as they are.
5. A tool written for the new model that names nothing of it goes here, with the phones it has run on in the table
   above.

## Paths inside the patch files

The patches were written while everything sat at the top of the repository, and their header text still names
paths that way: `scripts/...` is `ports/enchilada/scripts/...`, `patches/oh/...` is `common/patches/oh/...`. The
patch files were moved unchanged (they carry CRLF lines in places and are never rewritten, see `.gitattributes`).
