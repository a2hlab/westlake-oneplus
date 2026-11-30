#!/bin/bash
# Settings shared by every script. Override any of them in the environment or in scripts/local.sh (git-ignored).
SCRIPTS_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO_DIR=$(dirname "$SCRIPTS_DIR")                # this model's directory: <repository>/ports/enchilada
COMMON_DIR=$(cd "$REPO_DIR/../../common" && pwd)  # shared by every model: OH source pins, OH-tree patches
# A local.sh left where it was before the per-model layout is no longer read: stop rather than run with defaults.
if [ -f "$REPO_DIR/../../scripts/local.sh" ] && [ ! -f "$SCRIPTS_DIR/local.sh" ]; then
  echo "ERROR: scripts/local.sh is still at the top of the repository: move it to ports/enchilada/scripts/local.sh" >&2
  case $- in *i*) return 1 ;; *) exit 1 ;; esac
fi
[ -f "$SCRIPTS_DIR/local.sh" ] && . "$SCRIPTS_DIR/local.sh"

# --- where things live (~200 GB after a build, ccache up to 100 GB more: keep ~300 GB free) ---
: "${WORK_DIR:=$HOME/oh61-oneplus6}"
: "${OH_ROOT:=$WORK_DIR/src}"                         # OpenHarmony 6.1 repo client
: "${KERNEL_SRC:=$OH_ROOT/kernel/linux/linux-sdm845}"  # ohos_port linux-sdm845 (pinned in common/manifests/ohport.xml)
: "${KERNEL_OUT:=$WORK_DIR/kernel-out}"
: "${HOST_DIR:=$WORK_DIR/host}"                       # libtinfo5, mkbootimg, repo launcher
: "${IMAGES_DIR:=$OH_ROOT/out/fajita/packages/phone/images}"
: "${BOOT_IMG:=$WORK_DIR/boot-oneplus6.img}"
: "${BACKUP_DIR:=$WORK_DIR/phone-backup}"             # partitions saved by 10-install.sh

# --- sources ---
: "${OH_MANIFEST_URL:=https://gitee.com/openharmony/manifest.git}"
: "${OH_TAG:=OpenHarmony-v6.1-Release}"
MKBOOTIMG_URL=https://android.googlesource.com/platform/system/tools/mkbootimg
MKBOOTIMG_COMMIT=d2bb0af5ba6d3198a3e99529c97eda1be0b5a093
LIBTINFO5_URL=http://archive.ubuntu.com/ubuntu/pool/universe/n/ncurses/libtinfo5_6.3-2_amd64.deb
LIBTINFO5_SHA256=d2597b5aec92a930cf549e1b429ad892595813e72ec7814685ea146a9fb715e5

# --- build ---
: "${JOBS:=6}"            # ninja jobs: ArkUI compiles take 1-2 GB each; 6 fits in ~24 GB RAM
: "${SYNC_JOBS:=6}"
# ccache: hb puts it in $CCACHE_BASE/.ccache (default $HOME/.ccache, up to 100 GB); keep it with the tree
: "${CCACHE_BASE:=$WORK_DIR}"
: "${CCACHE_MAXSIZE:=100G}"
OH_CLANG_BIN=$OH_ROOT/prebuilts/clang/ohos/linux-x86_64/llvm/bin
: "${BOOT_CMDLINE_EXTRA:=}"   # e.g. op6.logdump=1, or "ignore_loglevel" to see every boot message on screen
# Staged patch topics to apply and build with (patches/staging/<topic>, not yet run on the phone; empty: none).
: "${STAGING:=}"

# --- phone: this model's own values, then how the host reaches any phone (shared by every model) ---
. "$REPO_DIR/model.sh"
. "$COMMON_DIR/lib/phone.sh"
