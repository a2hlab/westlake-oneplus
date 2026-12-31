# westlake-oneplus

OpenHarmony on OnePlus phones, as the base for running [Westlake](https://github.com/a2hlab/westlake) (Android apps
on OpenHarmony): what it takes to build the images we run and to put them on a phone. There is one directory per
phone model and one for what the models share.

| model | codename, SoC | OpenHarmony | start here |
|---|---|---|---|
| OnePlus 6 | `enchilada`, SDM845 | 7.0.0.38 with SceneBoard; 6.1.0.31 before it (the releases up to `v6.1.0.31-r2`) | [ports/enchilada](ports/enchilada/README.md) |
| OnePlus Nord N30 5G (CPH2513) | `larry`, SM6375 | 7.0.0.38 on the phone's own 5.4 kernel, as the only system on the phone | [ports/larry](ports/larry/README.md) |
| CMF Phone 1 by Nothing (A015) | `tetris`, MT6878 | 7.0.0.38 on GKI 6.1.162 (0 KMI diffs), dual-booted beside Nothing OS 4.1 in `super` free tail | [ports/tetris](ports/tetris/README.md) |

## Layout

```
common/                  shared by every model
  manifests/             the OpenHarmony source trees, pinned commit by commit
  patches/oh/            patches for OpenHarmony projects
  patches/port-7.0/      the OnePlus 6/6T community port's own patches, rebased onto OpenHarmony 7.0
  lib/                   how a host script reaches a phone: adb, fastboot, hdc
  tools/                 tools that do not depend on the model: files into an ext4 image, changed blocks onto the
                         running phone, partition backup, the boot slot flag, the screen by its text and in numbers
  westlake/              Android apps with Westlake on a phone that runs these images
ports/<codename>/        one phone model: kernel patches, build, install and boot scripts, tools, documents
  enchilada/             OnePlus 6
  larry/                 OnePlus Nord N30 5G
  tetris/                CMF Phone 1 by Nothing
```

- **`common/`** holds what does not depend on the phone in the hand: which OpenHarmony sources are built, the
  patches to them, how a host script reaches a phone, and the tools. [common/README.md](common/README.md) says
  what is in it, who uses it, on which phone each tool has run, and what "shared" means for the board files
  among those patches.
- **`ports/<codename>/`** holds everything that is one model's own: its kernel, boot image, partition layout,
  flashing, hardware bring-up and the record of how it was done. Each has a `README.md` with its status and its
  instructions, and says where its commands are run from.
- **`common/westlake/`** holds the scripts that run Android apps with Westlake on such a phone; see
  [common/westlake/README.md](common/westlake/README.md). They take the phone's settings from
  `ports/enchilada/scripts/config.sh`.
- **The rule:** a file goes under `ports/<codename>/` only if it names that phone's hardware, partitions or
  build. What would run unchanged on the next phone goes to `common/`. Where a shared script or tool needs a
  value that differs from model to model, the model supplies it from a small file of its own
  (`ports/enchilada/model.sh`, `ports/larry/tools/sync_image.py`) and the shared part does the work.
- A new model gets a new `ports/<codename>/` directory and a row in the table above. It takes from `common/` what
  it can use and keeps its own changes in its own directory;
  [common/README.md](common/README.md#adding-a-model) lists the steps.

Before this layout the OnePlus 6 files sat at the top of the repository (`scripts/`, `patches/`, `manifests/`,
`docs/`, `camera/`, `westlake/`). In a checkout from before, move `scripts/local.sh` to
`ports/enchilada/scripts/local.sh` and `westlake/local.sh` to `common/westlake/local.sh`: the scripts stop and say
so until they are moved. Values in those files that name a file of this repository need its new path as well.

Until it took in the 7.0 line (built up on the `oh-7.0` branch, together with the Nord N30 5G port), this branch
held the OpenHarmony 6.1 build for the OnePlus 6. Commit `1b82785` is its last state, with the 6.1 product patch
and the `libnl` patch, which the 7.0 line replaced and dropped.

## Credits and licenses

Built on [OpenHarmony](https://gitee.com/openharmony) (Apache-2.0), the OnePlus 6T community port at
[gitee.com/ohos_port](https://gitee.com/ohos_port), the Linux kernel (GPL-2.0, the kernel patches are under the
kernel's license) and AOSP `mkbootimg`. The patches here follow the licenses of the projects they apply to. Each
model's README lists what else that port builds on.
