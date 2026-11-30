# common: what every model shares

| | |
|---|---|
| [`manifests/ohport.xml`](manifests/ohport.xml) | the OnePlus 6/6T community port's repositories ([gitee.com/ohos_port](https://gitee.com/ohos_port)) pinned to the tested commits; a `repo` local manifest |
| [`manifests/oh61-full-pinned.xml`](manifests/oh61-full-pinned.xml) | every project of the tested OpenHarmony 6.1 tree with its commit |
| [`manifests/oh70-full-pinned.xml`](manifests/oh70-full-pinned.xml) | the same for the OpenHarmony 7.0 tree |
| [`patches/oh/<project path>/`](patches/oh) | patches for OpenHarmony projects, in the directory layout of the source tree |
| [`patches/port-7.0/`](patches/port-7.0) | the community port's own patches that needed a rebase onto 7.0 (same file names as the port's) |
| [`tools/patch_image.py`](tools/patch_image.py) | replaces or adds files in a copy of an ext4 image (an OpenHarmony system or vendor image); a replaced file goes into free blocks and the old one's blocks stay as they were, so the changed blocks can be written under a phone that runs from the old image; needs e2fsprogs |
| [`tools/ui.py`](tools/ui.py) | drives a phone's OpenHarmony screen by its visible text, through hdc |

## Who uses it

The OnePlus 6 scripts ([`ports/enchilada/scripts`](../ports/enchilada/scripts)) create the source tree from the
manifests (`01-sync.sh`, `verify-pins.sh`) and apply the patches (`03-apply-patches.sh`). They find this directory
through `COMMON_DIR` in their `config.sh`; nothing under `manifests/` or `patches/` is run by itself. They do not
use `tools/` so far.

The Nord N30 5G ([`ports/larry`](../ports/larry)) has no OpenHarmony product of its own: its system image is the
image of this same build (product `fajita`), adapted afterwards, and its vendor image starts from this build's
vendor image. So it depends on the manifests and patches without running anything from them. The two tools in
`tools/` were written for it; nothing in them is specific to the model.

## What "shared" means here

There is one OpenHarmony build: the community port's product `fajita`, with these patches. Its source pins and
framework patches (`build`, `foundation`, `third_party`, `drivers/peripheral`, ...) do not depend on the phone.
The patches under `patches/oh/device/board/oneplus`, `patches/oh/device/soc/qualcomm` and
`patches/oh/vendor/oneplus` are the OnePlus 6's board, SoC and product files. They are here because they are part
of that one build, not because they suit other hardware: a model that reuses the build inherits them, and puts what
its own hardware needs in `ports/<codename>/`. A model that gets an OpenHarmony product of its own would take its
board patches along into its own directory.

A patch that only one model needs, and that is not part of the shared build, belongs in that model's directory
(the OnePlus 6 keeps its kernel patches and its staged, not yet proven patches in
[`ports/enchilada/patches`](../ports/enchilada/patches)).

## Paths inside the patch files

The patches were written while everything sat at the top of the repository, and their header text still names
paths that way: `scripts/...` is `ports/enchilada/scripts/...`, `patches/oh/...` is `common/patches/oh/...`. The
patch files were moved unchanged (they carry CRLF lines in places and are never rewritten, see `.gitattributes`).
