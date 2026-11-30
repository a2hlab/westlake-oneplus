# westlake-oneplus

OpenHarmony on OnePlus phones, as the base for running [Westlake](https://github.com/a2hlab/westlake) (Android apps
on OpenHarmony): what it takes to build the images we run and to put them on a phone. There is one directory per
phone model and one for what the models share.

| model | codename, SoC | OpenHarmony | start here |
|---|---|---|---|
| OnePlus 6 | `enchilada`, SDM845 | 6.1.0.31 on this branch (`main`); 7.0.0.38 with SceneBoard on `oh-7.0` | [ports/enchilada](ports/enchilada/README.md) |
| OnePlus Nord N30 5G (CPH2513) | `larry`, SM6375 | 7.0.0.38, on the `oh-7.0` branch only | [ports/larry on `oh-7.0`](https://github.com/a2hlab/westlake-oneplus/tree/oh-7.0/ports/larry) |

## Layout

```
common/                  shared by every model
  manifests/             the OpenHarmony source trees, pinned commit by commit
  patches/oh/            patches for OpenHarmony projects
  westlake/              Android apps with Westlake on a phone that runs these images
ports/<codename>/        one phone model: kernel patches, build, install and boot scripts, tools, documents
  enchilada/             OnePlus 6
```

- **`common/`** holds what does not depend on the phone in the hand: which OpenHarmony sources are built and the
  patches to them. The board, chip and product patches among them are the OnePlus 6's: they are shared as part of
  the one OpenHarmony build (product `fajita`), not as hardware-independent code.
- **`ports/<codename>/`** holds everything that is one model's own: its kernel, boot image, partition layout,
  flashing, hardware bring-up and the record of how it was done. Each has a `README.md` with its status and its
  instructions, and says where its commands are run from.
- **`common/westlake/`** holds the scripts that run Android apps with Westlake on such a phone; see
  [common/westlake/README.md](common/westlake/README.md). They take the phone's settings from
  `ports/enchilada/scripts/config.sh`.
- A new model gets a new `ports/<codename>/` directory and a row in the table above. It takes from `common/` what
  it can use and keeps its own changes in its own directory.

Before this layout the OnePlus 6 files sat at the top of the repository (`scripts/`, `patches/`, `manifests/`,
`docs/`, `westlake/`). In a checkout from before, move `scripts/local.sh` to `ports/enchilada/scripts/local.sh` and
`westlake/local.sh` to `common/westlake/local.sh`: the scripts stop and say so until they are moved. Values in
those files that name a file of this repository need its new path as well.

## Credits and licenses

Built on [OpenHarmony](https://gitee.com/openharmony) (Apache-2.0), the OnePlus 6T community port at
[gitee.com/ohos_port](https://gitee.com/ohos_port), the Linux kernel (GPL-2.0, the kernel patches are under the
kernel's license) and AOSP `mkbootimg`. The patches here follow the licenses of the projects they apply to. Each
model's README lists what else that port builds on.
