#!/usr/bin/env bash
# Build the CMF Phone 1 (tetris / MT6878) Linux 6.1.162 GKI kernel on an x86-64 Linux host.
#
# Usage:
#   ./build-tetris-kernel.sh [--baseline-only] <workspace-dir>
#
# Prerequisites on the x86-64 Linux builder:
#   - Python 3.11+, Git, Google's `repo` tool, ~50 GB free disk
set -euo pipefail

BASELINE_ONLY=0
if [[ "${1:-}" == "--baseline-only" ]]; then
  BASELINE_ONLY=1
  shift
fi

if [[ $# -ne 1 ]]; then
  echo "Usage: $0 [--baseline-only] <workspace-dir>" >&2
  exit 2
fi

WORKSPACE="$(realpath -m "$1")"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MANIFEST="$SCRIPT_DIR/manifest_15242664.xml"
PATCH="$SCRIPT_DIR/0001-ohos-ipc-and-logging-6.1.patch"

if [[ "$(uname -s)" != "Linux" || "$(uname -m)" != "x86_64" ]]; then
  echo "ERROR: Kleaf/Android GKI manifest_15242664.xml requires an x86-64 Linux build host." >&2
  exit 1
fi

mkdir -p "$WORKSPACE"
cd "$WORKSPACE"

if [[ ! -d .repo ]]; then
  echo "==> Initializing standalone manifest ($MANIFEST)"
  repo init --standalone-manifest -u "file://$MANIFEST"
fi

echo "==> Syncing pinned GKI 6.1.162 projects (build 15242664)"
repo sync -j"$(nproc)"

if [[ "$BASELINE_ONLY" -eq 1 ]]; then
  OUT_DIR="$WORKSPACE/out/tetris-baseline"
  echo "==> Building unmodified GKI 6.1.162 baseline into $OUT_DIR"
  tools/bazel run //common:kernel_aarch64_dist -- --destdir="$OUT_DIR"
  sha256sum "$OUT_DIR/Image"
  strings "$OUT_DIR/Image" | grep -m1 "Linux version " || true
  exit 0
fi

echo "==> Applying OpenHarmony 7 IPC/logging patch to common/"
if git -C "$WORKSPACE/common" apply --reverse --check "$PATCH" 2>/dev/null; then
  echo "    Patch already applied."
else
  git -C "$WORKSPACE/common" apply --check "$PATCH"
  git -C "$WORKSPACE/common" apply "$PATCH"
fi

echo "==> Enabling OHOS configs in common/arch/arm64/configs/gki_defconfig"
GKI_DEFCONFIG="$WORKSPACE/common/arch/arm64/configs/gki_defconfig"
python3 - "$GKI_DEFCONFIG" <<'PY'
import sys
from pathlib import Path
p = Path(sys.argv[1])
text = p.read_text()
if "CONFIG_HILOG=y\n" not in text:
    anchor = "CONFIG_ASHMEM=y\n"
    assert anchor in text, "missing CONFIG_ASHMEM=y anchor in gki_defconfig"
    text = text.replace(anchor, anchor + "CONFIG_HILOG=y\nCONFIG_HIEVENT=y\n", 1)
if "CONFIG_ACCESS_TOKENID=y\n" not in text:
    anchor = "CONFIG_LIBNVDIMM=y\n"
    assert anchor in text, "missing CONFIG_LIBNVDIMM=y anchor in gki_defconfig"
    text = text.replace(anchor, anchor + "CONFIG_ACCESS_TOKENID=y\n", 1)
if "hardware=tetris" not in text:
    needle = 'CONFIG_CMDLINE="console=ttynull stack_depot_disable=on cgroup_disable=pressure kasan.page_alloc.sample=10 kasan.stacktrace=off kvm-arm.mode=protected bootconfig ioremap_guard"'
    assert needle in text, "missing CONFIG_CMDLINE anchor in gki_defconfig"
    text = text.replace(
        needle,
        needle[:-1] + ' hardware=tetris default_boot_device=soc/112b0000.ufshci"',
        1,
    )
p.write_text(text)
PY

OUT_DIR="$WORKSPACE/out/tetris-ohos"
echo "==> Building OHOS-enabled GKI 6.1.162 kernel + GKI modules (incl. rfkill.ko) into $OUT_DIR"
tools/bazel run --config=stamp //common:kernel_aarch64_dist -- --destdir="$OUT_DIR"

echo "==> Recording build receipt"
sha256sum "$OUT_DIR/Image" | tee "$OUT_DIR/Image.sha256"
strings "$OUT_DIR/Image" | grep -m1 "Linux version " | tee "$OUT_DIR/kernel-release.txt" || true
ls -lh "$OUT_DIR/Image" "$OUT_DIR/rfkill.ko" 2>/dev/null || ls -lh "$OUT_DIR/Image"
echo "==> Done: $OUT_DIR/Image"
