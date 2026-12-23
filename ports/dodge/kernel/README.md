# OnePlus 13 common kernel baseline

The kernel payload inside slot B's boot image matched the [Google release image](https://ci.android.com/builds/submitted/15863337/kernel_aarch64/latest/raw/Image) byte for byte. Both have 36,801,024 bytes. The release is [android15-6.6-2026-01_r37](https://source.android.com/static/docs/core/architecture/kernel/gki-android15-6_6-release-builds.json), build 15863337 with 4 KiB pages.

The [CI manifest](https://ci.android.com/builds/submitted/15863337/kernel_aarch64/latest/raw/manifest_15863337.xml) is saved alongside this file. It pins all 33 projects, including [the Android common kernel](https://android.googlesource.com/kernel/common/+/c4127a25dcf3c8923daffa62632816f6acf0e135). The OnePlus driver and device tree candidate in `sources.json` comes from a different OxygenOS release. The kernel match does not establish a vendor source match.

## Reproduce on Linux

This is the proposed first build on an x86-64 Linux host. Only the manifest and downloaded CI image checks have run so far. Use a fresh work directory with Python 3, Git and Google's Repo tool. The manifest references Linux x86 host tools. See [Repo static manifests](https://gerrit.googlesource.com/git-repo/+/refs/heads/main/subcmds/init.py) and [Android kernel builds](https://source.android.com/docs/setup/build/building-kernels).

Run from the directory containing `kernel_inputs.py` and `sources.json`. No phone connection, image backup or root permissions are needed.

```sh
set -eu
inputs="$PWD"
python3 -B kernel_inputs.py
workspace=$(mktemp -d "$PWD/dodge-kernel.XXXXXXXX")
cd "$workspace"
repo init --standalone-manifest -u "file://$inputs/kernel/manifest_15863337.xml"
repo sync -j4
python3 -B "$inputs/kernel_inputs.py" --tree "$workspace"
tools/bazel run //common:kernel_aarch64_dist -- --destdir="$workspace/out/dodge-baseline"
```

The checkout check compares project revisions and tracked changes. The optional `--image` argument compares a raw kernel against the exact release bytes. A local build may include a different build ID. Before adapting the kernel, compare its configuration, release string, module version information and exported symbol ABI against the device. Follow [Android's kernel ABI checks](https://source.android.com/docs/core/architecture/kernel/abi-monitor).

## Porting order

1. Build the unmodified baseline (`./kernel/build-dodge-kernel.sh --baseline-only <workspace>`) on an x86-64 Linux host and establish compatibility with the captured vendor modules. Keep the running 4 KiB configuration as the reference.
2. Apply [`0001-ohos-ipc-and-logging-6.6.patch`](0001-ohos-ipc-and-logging-6.6.patch) and [`ohos-dodge.fragment`](ohos-dodge.fragment) (automated by [`build-dodge-kernel.sh`](build-dodge-kernel.sh)):
   - Preserves GKI KMI ABI in `struct task_struct` via `ANDROID_KABI_USE(7, u64 token)` / `ANDROID_KABI_USE(8, u64 ftoken)`.
   - Ports `drivers/accesstokenid/`, Binder token/sender ioctls (`BINDER_FEATURE_SET`, `BINDER_GET_ACCESS_TOKEN`, `BINDER_GET_SENDER_INFO`), `hilog`, and `hievent` with Linux 6.6 API updates (`class_create`, `iter_iov`, `__poll_t`, `-Wmissing-prototypes`).
   - Verified forward and reverse via `git apply --check` against the exact Linux 6.6.118 GKI files; compilation on the x86-64 Linux Kleaf builder remains **unverified** until run there.
3. Package the v4 boot pair with [`../platform/build_boot_v4.py`](../platform/build_boot_v4.py) and [`../platform/dodge-init.c`](../platform/dodge-init.c) (built via `../platform/build-first-stage.sh` for `aarch64-linux-ohos`), which parses OnePlus 13 slot B LP v10.2 `super` metadata and maps fragmented multi-extent EROFS/ext4 volumes via Linux Device-Mapper (`/dev/mapper/control`). Validate a reversible boot test and recovery plan before any device write.
4. For a first display test, use the DSI connector (`card0-DSI-1`, 1440 × 3168) and validate the Synaptics TCM touch path (`0002-synaptics-tcm-axis-ranges.patch` provides the reference axis-range fix for `syna_tcm2.c`).
5. Bring up the OpenHarmony runtime, sign the Studio HAP for the target, and verify it on the phone with HDC. A successful Android run cannot establish that result.
