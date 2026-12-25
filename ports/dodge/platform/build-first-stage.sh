#!/usr/bin/env bash
# Build dodge-init (aarch64-linux-ohos PID 1 first stage), dodge-touchd
# (aarch64-linux-ohos uinput touchscreen bridge), and inspect-dodge (host tool).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT_DIR="${OUT_DIR:-$SCRIPT_DIR/out}"
mkdir -p "$OUT_DIR"

echo "==> Building host inspector: $OUT_DIR/inspect-dodge"
cc -Os -Wall -Wextra -Werror \
  -I"$SCRIPT_DIR" \
  "$SCRIPT_DIR/dodge-init.c" -o "$OUT_DIR/inspect-dodge"

SDK_NATIVE="${OHOS_NATIVE_SDK:-}"
if [[ -z "$SDK_NATIVE" ]]; then
  for cand in \
    "$(cd "$SCRIPT_DIR/../../.." && pwd)/.ohos-tools/sdk/26.0.0/native" \
    "$(cd "$SCRIPT_DIR/../../../.." && pwd)/.ohos-tools/sdk/26.0.0/native"; do
    if [[ -x "$cand/llvm/bin/clang" ]]; then
      SDK_NATIVE="$cand"
      break
    fi
  done
fi

CLANG="${SDK_NATIVE:+$SDK_NATIVE/llvm/bin/clang}"
SYSROOT="${SDK_NATIVE:+$SDK_NATIVE/sysroot}"
if [[ -z "$CLANG" || ! -x "$CLANG" ]]; then
  echo "NOTE: OHOS native clang not found (set OHOS_NATIVE_SDK to build ARM64 binaries)" >&2
  file "$OUT_DIR/inspect-dodge"
  exit 0
fi

echo "==> Building ARM64 OpenHarmony first-stage init: $OUT_DIR/init-dodge"
"$CLANG" --target=aarch64-linux-ohos --sysroot="$SYSROOT" \
  -Os -Wall -Wextra -Werror \
  -I"$SCRIPT_DIR" \
  -ffunction-sections -fdata-sections -Wl,--gc-sections \
  -fPIE -pie \
  "$SCRIPT_DIR/dodge-init.c" -o "$OUT_DIR/init-dodge"

echo "==> Building ARM64 OpenHarmony touchscreen bridge: $OUT_DIR/dodge-touchd"
"$CLANG" --target=aarch64-linux-ohos --sysroot="$SYSROOT" \
  -Os -Wall -Wextra -Werror \
  -ffunction-sections -fdata-sections -Wl,--gc-sections \
  -fPIE -pie \
  "$SCRIPT_DIR/dodge-touchd.c" -o "$OUT_DIR/dodge-touchd"

echo "==> Building ARM64 OpenHarmony persistent RTC helper: $OUT_DIR/dodge-clock"
"$CLANG" --target=aarch64-linux-ohos --sysroot="$SYSROOT" \
  -Os -Wall -Wextra -Werror \
  -ffunction-sections -fdata-sections -Wl,--gc-sections \
  -fPIE -pie \
  "$SCRIPT_DIR/dodge-clock.c" -o "$OUT_DIR/dodge-clock"

file "$OUT_DIR/init-dodge" "$OUT_DIR/dodge-touchd" "$OUT_DIR/dodge-clock" "$OUT_DIR/inspect-dodge"
