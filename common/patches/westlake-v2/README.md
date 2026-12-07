# Westlake v2 OpenHarmony 7.0 Patch Integration (Single Source of Truth)

Westlake v2's OpenHarmony 7.0 system-service patches and SELinux domains are maintained **exclusively** in [`a2hlab/westlake`](https://github.com/a2hlab/westlake) (`src/ohos_patches/` + `src/framework/app-bridge/package-manager/bms/android_dexopt_scheduler.{h,cpp}`) to avoid duplicating patches across board repositories.

## Applying onto a OnePlus OpenHarmony 7.0 Tree

Run [`common/westlake/v2-apply-oh70-patches.sh`](../../westlake/v2-apply-oh70-patches.sh) pointing `WESTLAKE_ROOT` at your `a2hlab/westlake` (v2) checkout and `OH_ROOT` at your OpenHarmony 7.0 tree:

```bash
# Dry-run check
WESTLAKE_ROOT=/path/to/westlake OH_ROOT=/path/to/oh-7.0 \
  bash common/westlake/v2-apply-oh70-patches.sh --check-only

# Apply all diffs, android_dexopt_scheduler.{h,cpp}, and zz_adapter_* SELinux domains
WESTLAKE_ROOT=/path/to/westlake OH_ROOT=/path/to/oh-7.0 \
  bash common/westlake/v2-apply-oh70-patches.sh
```

> **Note:** Existing OnePlus hardware bring-up patches under `common/patches/oh/` and `ports/enchilada/scripts/03-apply-patches.sh` are untouched.

## Disjoint Hunk Ranges with `common/patches/port-7.0/`

Four OpenHarmony 7.0 files are touched by both `common/patches/port-7.0/` and Westlake v2's `src/ohos_patches/`. Their hunk line ranges are completely disjoint:

| File | `port-7.0/` hunks | Westlake v2 hunks |
|---|---|---|
| `base/account/os_account/services/accountmgr/src/osaccount/inner_os_account_manager.cpp` | lines 2904–2938 (`ActivateOsAccount`) | lines 14–2199, 3363–3707 |
| `foundation/bundlemanager/bundle_framework/services/bundlemgr/BUILD.gn` | line 672 (`installs`) | lines 316, 383 |
| `foundation/bundlemanager/bundle_framework/services/bundlemgr/src/installd/installd_host_impl.cpp` | lines 66, 3473 (`RestoreconPath`) | lines 19, 30, 2036–2094 (`CopyFile`, `Mkdir`) |
| `foundation/bundlemanager/bundle_framework/services/bundlemgr/src/installd/installd_operator.cpp` | lines 61, 2773, 3773 | lines 717, 2175, 5185–5748 |
