#!/bin/bash
# v2-apply-oh70-patches.sh — Apply Westlake v2's OpenHarmony 7.0 patch set directly
# from a Westlake v2 checkout ($WESTLAKE_ROOT/src/ohos_patches/) onto $OH_ROOT.
#
# Single-source-of-truth integration: no OH patches are duplicated in this repo.
# Applies unified diffs via `patch -p1 -d "$OH_ROOT"` in deterministic order
# (base diffs before stacked .gms-* overlays), copies android_dexopt_scheduler.{h,cpp},
# and installs adapter SELinux policy domains (zz_adapter_*). Safe to re-run.
#
# Usage:
#   WESTLAKE_ROOT=/path/to/westlake OH_ROOT=/path/to/oh-7.0 \
#     bash common/westlake/v2-apply-oh70-patches.sh [--check-only]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
WESTLAKE_ROOT="${WESTLAKE_ROOT:-$REPO_ROOT/../westlake}"
OH_ROOT="${OH_ROOT:-$HOME/oh}"
CHECK_ONLY=0

for arg in "$@"; do
    case "$arg" in
        --check-only) CHECK_ONLY=1 ;;
        --westlake-root=*) WESTLAKE_ROOT="${arg#--westlake-root=}" ;;
        --oh-root=*) OH_ROOT="${arg#--oh-root=}" ;;
        -h|--help)
            sed -n '2,12p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *)
            echo "ERROR: unknown argument: $arg" >&2
            exit 2
            ;;
    esac
done

PATCH_ROOT="$WESTLAKE_ROOT/src/ohos_patches"
BMS_SRC_ROOT="$WESTLAKE_ROOT/src/framework/app-bridge/package-manager/bms"

[ -d "$PATCH_ROOT" ] || { echo "ERROR: Westlake v2 src/ohos_patches not found at: $PATCH_ROOT (set WESTLAKE_ROOT)" >&2; exit 1; }
[ -d "$OH_ROOT" ] || { echo "ERROR: OH_ROOT directory not found: $OH_ROOT" >&2; exit 1; }
command -v patch >/dev/null 2>&1 || { echo "ERROR: GNU patch not found on PATH" >&2; exit 1; }

STACKED_OVERLAYS=(
    "foundation/bundlemanager/bundle_framework/services/bundlemgr/include/bundle_data_mgr.gms-m403-snapshot.h.patch"
    "foundation/bundlemanager/bundle_framework/services/bundlemgr/include/bundle_data_storage.gms-m403-gsf-self.h.patch"
    "foundation/bundlemanager/bundle_framework/services/bundlemgr/src/bundle_mgr_host_impl.gms-d2.cpp.patch"
    "foundation/bundlemanager/bundle_framework/services/bundlemgr/src/bundle_mgr_host_impl.gms-m403-catalogue.cpp.patch"
    "foundation/bundlemanager/bundle_framework/services/bundlemgr/src/bundle_mgr_host_impl.gms-m403-gsf-self.cpp.patch"
    "foundation/bundlemanager/bundle_framework/services/bundlemgr/src/bundle_permission_mgr.gms-m403-self.cpp.patch"
)

is_stacked() {
    local cand="$1" s
    for s in "${STACKED_OVERLAYS[@]}"; do
        [ "$cand" = "$s" ] && return 0
    done
    return 1
}

applied=0
skipped=0
failed=0

apply_p1_diff() {
    local rel="$1"
    local pfile="$PATCH_ROOT/$rel"
    [ -f "$pfile" ] || { echo "  MISSING patch:   $rel" >&2; failed=$((failed + 1)); return 0; }
    if LC_ALL=C patch -p1 -d "$OH_ROOT" --dry-run --silent --force -F0 -R < "$pfile" >/dev/null 2>&1; then
        echo "  already applied: $rel"
        skipped=$((skipped + 1))
        return 0
    fi
    if LC_ALL=C patch -p1 -d "$OH_ROOT" --dry-run --silent --force -F0 < "$pfile" >/dev/null 2>&1; then
        if [ "$CHECK_ONLY" = 1 ]; then
            echo "  would apply:     $rel"
        else
            LC_ALL=C patch -p1 -d "$OH_ROOT" --silent --force -F0 --no-backup-if-mismatch < "$pfile"
            echo "  applied:         $rel"
        fi
        applied=$((applied + 1))
    else
        echo "  CONFLICT:        $rel" >&2
        failed=$((failed + 1))
    fi
}

copy_file_idempotent() {
    local src="$1" dst="$2" label="$3"
    [ -f "$src" ] || { echo "  MISSING source:  $src" >&2; failed=$((failed + 1)); return 0; }
    if [ -f "$dst" ] && cmp -s "$src" "$dst"; then
        echo "  up to date:      $label"
        skipped=$((skipped + 1))
    else
        if [ "$CHECK_ONLY" = 1 ]; then
            echo "  would copy:      $label"
        else
            mkdir -p "$(dirname "$dst")"
            cp -p "$src" "$dst"
            echo "  copied:          $label"
        fi
        applied=$((applied + 1))
    fi
}

echo "=== Westlake v2 OH 7.0 patch integration (WESTLAKE_ROOT=$WESTLAKE_ROOT, OH_ROOT=$OH_ROOT, check_only=$CHECK_ONLY) ==="

# 1. Base unified diffs from $WESTLAKE_ROOT/src/ohos_patches/
while IFS= read -r pfile; do
    rel="${pfile#$PATCH_ROOT/}"
    is_stacked "$rel" && continue
    apply_p1_diff "$rel"
done < <(find "$PATCH_ROOT" -type f -name '*.patch' | sort)

# 2. Stacked GMS/BMS overlays in canonical order
for rel in "${STACKED_OVERLAYS[@]}"; do
    [ -f "$PATCH_ROOT/$rel" ] && apply_p1_diff "$rel"
done

# 3. Added BMS AOT scheduler sources
BMS_DST="$OH_ROOT/foundation/bundlemanager/bundle_framework/services/bundlemgr"
copy_file_idempotent "$BMS_SRC_ROOT/android_dexopt_scheduler.h" "$BMS_DST/include/aot/android_dexopt_scheduler.h" "bundlemgr/include/aot/android_dexopt_scheduler.h"
copy_file_idempotent "$BMS_SRC_ROOT/android_dexopt_scheduler.cpp" "$BMS_DST/src/aot/android_dexopt_scheduler.cpp" "bundlemgr/src/aot/android_dexopt_scheduler.cpp"

# 4. Adapter SELinux policy files (zz_adapter_*)
SEPOLICY_ROOT="$PATCH_ROOT/base/security/selinux_adapter/sepolicy/ohos_policy"
if [ -d "$SEPOLICY_ROOT" ]; then
    while IFS= read -r src; do
        rel="${src#$PATCH_ROOT/}"
        copy_file_idempotent "$src" "$OH_ROOT/$rel" "$rel"
    done < <(find "$SEPOLICY_ROOT" -path '*/zz_adapter_*' -type f | sort)
fi

echo "Summary: applied/copied=$applied, skipped=$skipped, failed=$failed"
[ "$failed" -eq 0 ]
