#!/bin/bash
# Apply, in order: the OnePlus port's own OH patches (the same set its init_patch.sh applies), this repo's OH
# patches (common/patches/oh, shared by every model), the kernel patches, and the build.sh Node version. Safe to re-run: applied patches are skipped.
# CHECK_ONLY=1 only reports which patches are applied and applies nothing.
# STAGING="topic ...": also the staged patches of those topics (patches/staging/<topic>: not yet run on the phone,
# see patches/staging/README.md), each after its project's default patches.
set -euo pipefail
. "$(dirname "$0")/config.sh"
for t in $STAGING; do [ -d "$REPO_DIR/patches/staging/$t" ] || die "no staged topic '$t' in patches/staging"; done
cd "$OH_ROOT"

# The 7.0.0.39 source export was made with git archive, so its OH projects have no .git metadata.
export_pinned=0
if [ -f .source-lock.xml ]; then
  cmp -s .source-lock.xml "$COMMON_DIR/manifests/oh70039-full-pinned.xml" || die "unexpected source export pin"
  export_pinned=1
fi

# The patches in order, one "PROJECT_DIR<tab>PATCH" line each.
list_patches() {
  local p b d
  # The port's patches are written for OH 6.1; common/patches/port-7.0 holds the ones rebased onto 7.0 (same file names).
  for p in device/board/oneplus/fajita/patch/*.patch; do
    # file name: NNNN=path@to@project=oh.patch  (as parsed by the port's init_patch.sh)
    b=$(basename "$p"); d=${b#*=}; d=${d%=*}; d=${d//@//}
    if [ -f "$COMMON_DIR/patches/port-7.0/$b" ]; then p=$COMMON_DIR/patches/port-7.0/$b; else p=$OH_ROOT/$p; fi
    printf '%s\t%s\n' "$d" "$p"
  done
  find "$COMMON_DIR/patches/oh" -name '*.patch' | sort | while IFS= read -r p; do
    d=${p#$COMMON_DIR/patches/oh/}; printf '%s\t%s\n' "$(dirname "$d")" "$p"
  done
  staged oh
  for p in "$REPO_DIR"/patches/kernel/*.patch; do printf '%s\t%s\n' "$KERNEL_SRC" "$p"; done
  staged kernel
}

# staged oh|kernel: the staged topics' patches (STAGING), by project, then file name.
staged() {
  local t p d
  for t in $STAGING; do
    [ -d "$REPO_DIR/patches/staging/$t/$1" ] || continue
    find "$REPO_DIR/patches/staging/$t/$1" -name '*.patch' | while IFS= read -r p; do
      if [ "$1" = kernel ]; then d=$KERNEL_SRC; else d=${p#$REPO_DIR/patches/staging/$t/oh/}; d=$(dirname "$d"); fi
      printf '%s\t%s\t%s\n' "$d" "$(basename "$p")" "$p"
    done
  done | sort -t$'\t' -k1,1 -k2,2 | cut -f1,3
}

# applied_count DIR PATCH...: how many of the PATCHes, from the first on, DIR has. A project's patches are checked as
# a series, taken back out last first from a copy of the files they touch: a later patch can change the lines around
# an earlier one, and then the earlier one alone no longer reverse-applies.
applied_count() {
  local dir=$1; shift
  local k i f tmp ok
  for ((k = $#; k > 0; k--)); do
    tmp=$(mktemp -d /tmp/apply-patches.XXXXXX)
    # The files each patch names: its +++ lines, and its diff --git lines for files with none (a binary file).
    for f in $(sed -n -e 's#^+++ b/##p' -e 's#^diff --git a/.* b/##p' "${@:1:k}" | sort -u); do
      if [ -e "$dir/$f" ]; then mkdir -p "$tmp/$(dirname "$f")"; cp -p "$dir/$f" "$tmp/$f"; fi
    done
    ok=1
    for ((i = k; i >= 1; i--)); do
      (cd "$tmp" && git apply -R --whitespace=nowarn "${!i}" >/dev/null 2>&1) || { ok=0; break; }
    done
    rm -rf "$tmp"
    [ $ok = 1 ] && break
  done
  echo "$k"
}

step "patches, each project's in order: the port's (device/board/oneplus/fajita/patch), this repo's (common/patches/oh), the kernel's${STAGING:+; staged: $STAGING}"
mapfile -t entries < <(list_patches)
mapfile -t dirs < <(printf '%s\n' "${entries[@]}" | cut -f1 | awk '!seen[$0]++')
for d in "${dirs[@]}"; do
  [ -d "$d" ] || die "$d missing (sync incomplete?)"
  [ "$export_pinned" = 1 ] || [ -d "$d/.git" ] || [ -f "$d/.git" ] || die "$d is not a git project (sync incomplete?)"
  mapfile -t ps < <(printf '%s\n' "${entries[@]}" | awk -F'\t' -v d="$d" '$1 == d { print $2 }')
  for ((i = 0; i < ${#ps[@]}; i++)); do ps[i]=$(realpath "${ps[i]}"); done
  k=$(applied_count "$d" "${ps[@]}")
  # CHECK_ONLY: the patches not yet applied are checked as a series, each on top of the ones before it, in a copy of
  # the files they touch (checked one by one against the tree, a patch whose context an earlier one adds, such as
  # build 0002 after the port's 0006=build, failed the dry run although the real run applies it).
  chk=""
  if [ "${CHECK_ONLY:-0}" = 1 ] && ((k < ${#ps[@]})); then
    chk=$(mktemp -d /tmp/apply-check.XXXXXX)
    for f in $(sed -n -e 's#^+++ b/##p' -e 's#^diff --git a/.* b/##p' "${ps[@]:k}" | sort -u); do
      if [ -e "$d/$f" ]; then mkdir -p "$chk/$(dirname "$f")"; cp -p "$d/$f" "$chk/$f"; fi
    done
  fi
  for ((i = 0; i < ${#ps[@]}; i++)); do
    p=${ps[i]}; name=${p#$REPO_DIR/}; name=${name#${COMMON_DIR%/common}/}; name=${name#$OH_ROOT/}
    if ((i < k)); then
      echo "  already applied: $name -> ${d#$OH_ROOT/}"
    elif [ -n "$chk" ]; then
      if (cd "$chk" && git apply --whitespace=nowarn "$p" >/dev/null 2>&1); then
        echo "  would apply:     $name -> ${d#$OH_ROOT/}"
      else
        (cd "$chk" && git apply --check --whitespace=nowarn "$p") || true
        rm -rf "$chk"
        die "$p does not apply to $d (after the patches before it)"
      fi
    elif git -C "$d" apply --check --whitespace=nowarn "$p" >/dev/null 2>&1; then
      git -C "$d" apply --verbose --whitespace=nowarn "$p"
      echo "  applied:         $name -> ${d#$OH_ROOT/}"
    else
      git -C "$d" apply --check --whitespace=nowarn "$p" || true
      die "$p does not apply to $d"
    fi
  done
  if [ -n "$chk" ]; then rm -rf "$chk"; fi
done
[ "${CHECK_ONLY:-0}" = 1 ] && exit 0

# build.sh is a copy of build/build_scripts/build.sh made by repo sync (re-copied on every sync).
step "build.sh: expect Node 18"
sed -i 's/^EXPECTED_NODE_VERSION="14.21.1"$/EXPECTED_NODE_VERSION="18.20.1"/' build.sh
grep -n '^EXPECTED_NODE_VERSION=' build.sh
