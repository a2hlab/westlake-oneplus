#!/bin/bash
# Set a phone up so that apps the Play Store installs become apps on its home screen, with no PC (westlake
# installer branch: OhAppInstaller in the Store's process, westlake_installd as root), and so that the phone's
# Westlake apps and Play hosts start after every boot (the init service westlake_boot, image patch
# device/board/oneplus 0007, runs common/westlake/boot/westlake-boot.sh). Run once the Play services and Play Store hosts
# run as managed bundles (the Store's bundle owns Westlake's published packages).
#
# On the phone afterwards:
#   /data/local/tmp/a2hlab-installed/       westlake-boot.sh, westlake_installd, router/ (the spawn router: appspawn-x
#                                           and its libraries, linked from the Store's runtime)
#   /data/service/el1/public/appspawnx/installer/   the Store's (its uid owns it): host.hap (the unsigned host
#                                           every app's bundle is made from), sign/ (OpenHarmony's public sample
#                                           development credentials and profile template), hap-sign-tool (OH's
#                                           C++ signing tool, built by ports/enchilada/scripts/05-build-oh.sh with vendor/oneplus patch 0006),
#                                           board-global-exports.txt and executable-exports.txt (the names OH's
#                                           loader shows every library; the app libraries' rewrite needs them)
# On an image with Westlake's bundle manager extension (device/board/oneplus patch 0008), bundles install
# unsigned and the signing files go unused.
#
# Needs (local.sh): WL_SC, WL_WESTLAKE (a checkout with native/westlake_installd.c), WL_HOST_BUILD, and
# WL_HAP_SIGN_TOOL (out/<product>/developtools/hapsigner/hap-sign-tool of the OH build).
set -euo pipefail
. "$(dirname "$0")/config.sh"
wl_need WL_SC WL_WESTLAKE WL_HOST_BUILD WL_HAP_SIGN_TOOL
I=/data/local/tmp/a2hlab-installed
A=/data/service/el1/public/appspawnx/installer
REG=/data/service/el1/public/westlake-registry/managed
src=$WL_WESTLAKE/native/westlake_installd.c
[ -f "$src" ] || die "$src: the westlake checkout has no installer (branch installer/on-device-bundles)"
host=$(wl_build "$WL_HOST_BUILD")/imehost-unsigned.hap
dist=$WL_SC/verify/android-source/oh-hapsigner/dist
for f in "$host" "$WL_HAP_SIGN_TOOL" "$dist/OpenHarmony.p12" "$dist/OpenHarmonyApplication.pem" \
         "$dist/OpenHarmonyProfileRelease.pem" "$dist/UnsgnedReleasedProfileTemplate.json" \
         "$WL_SC/verify/board-global-exports.txt" "$WL_SC/verify/executable-exports.txt"; do
  [ -f "$f" ] || die "missing $f"
done
# Westlake's published packages (InstalledPackages): the Play Store host's. A phone where the Store has not
# published anything yet has no such directory: it is made, owned by the Store's bundle uid.
store=$(wl_hdc shell "stat -c %u /data/service/el1/public/appspawnx/installed 2>/dev/null; exit 0" | tr -d '\r')
if [ -z "$store" ]; then
  # The whole dump first: grep -m1 stopped reading while hdc still wrote, and under pipefail that SIGPIPE (141)
  # ended the script without a word (a fresh OnePlus 8T, 12-01).
  dump=$(wl_hdc shell "bm dump -n com.android.vending" | tr -d '\r')
  store=$(printf '%s\n' "$dump" | grep -o '"uid": [0-9]*' | head -n 1 | grep -o '[0-9]*$' || true)
  [ -n "$store" ] || die "no Play Store host: com.android.vending is not installed as a managed bundle"
  wl_hdc shell "mkdir -p /data/service/el1/public/appspawnx/installed && chmod 755 /data/service/el1/public/appspawnx &&
    chown $store:$store /data/service/el1/public/appspawnx/installed && chmod 755 /data/service/el1/public/appspawnx/installed" >/dev/null
  echo "  appspawnx/installed made for the Play Store (uid $store)"
fi
runtime=$(wl_hdc shell "sed -n 's/.*source_app_namespace \([^ ]*\) .*/\1/p' $REG/com.android.vending.start 2>/dev/null; exit 0" | tr -d '\r')
[ -n "$runtime" ] || die "the Play Store does not run as a managed bundle ($REG/com.android.vending.start)"

step "westlake_installd"
out=$WL_OUT/installer; rm -rf "$out"; mkdir -p "$out/sign"
sdk=$WL_SC/verify/toolchains/ohos-sdk/native
"$sdk/llvm/bin/clang" --target=aarch64-linux-ohos --sysroot="$sdk/sysroot" -O2 -Wall -Wextra -Werror \
  -Wno-unused-result -o "$out/westlake_installd" "$src"
cp "$host" "$out/host.hap"; cp "$WL_HAP_SIGN_TOOL" "$out/hap-sign-tool"
cp "$dist"/{OpenHarmony.p12,OpenHarmonyApplication.pem,OpenHarmonyProfileRelease.pem,UnsgnedReleasedProfileTemplate.json} "$out/sign/"
cp "$WL_SC/verify/board-global-exports.txt" "$WL_SC/verify/executable-exports.txt" "$out/"
cp "$WL_DIR/boot/westlake-boot.sh" "$out/"

step "to the phone"
wl_hdc shell "rm -rf /data/local/tmp/wl-installer; mkdir -p /data/local/tmp/wl-installer/sign" >/dev/null
for f in westlake_installd westlake-boot.sh host.hap hap-sign-tool board-global-exports.txt executable-exports.txt \
         sign/OpenHarmony.p12 sign/OpenHarmonyApplication.pem sign/OpenHarmonyProfileRelease.pem \
         sign/UnsgnedReleasedProfileTemplate.json; do
  wl_hdc file send "$(wl_tool_path "$out/$f")" "/data/local/tmp/wl-installer/$f" >/dev/null
done
# The installer inputs are the Store's: its process reads them and the signer runs as its uid. The helper, the boot
# script and the router are root's. The router's files are hard links to the Store's runtime (its appspawn-x and
# libraries), so it runs the build the Play hosts run.
wl_hdc shell "set -e; T=/data/local/tmp/wl-installer
  mkdir -p $A/sign $I $I/router
  cp \$T/host.hap \$T/hap-sign-tool \$T/board-global-exports.txt \$T/executable-exports.txt $A/; cp \$T/sign/* $A/sign/
  chown -R $store:$store $A; chmod 755 $A $A/sign $A/hap-sign-tool
  pidof westlake_installd >/dev/null && kill \$(pidof westlake_installd) || true
  cp \$T/westlake_installd \$T/westlake-boot.sh $I/; chown root:root $I/westlake_installd $I/westlake-boot.sh
  chmod 700 $I/westlake_installd $I/westlake-boot.sh
  for f in $runtime/*; do [ -f \"\$f\" ] && ln -f \"\$f\" $I/router/ ; done
  rm -rf \$T
  nohup $I/westlake_installd >/dev/null 2>&1 </dev/null &
  sleep 1; pidof westlake_installd >/dev/null; exit 0" | tr -d '\r'
wl_hdc shell "ls $A $I/router | head -3; tail -1 $I/installd.log" | tr -d '\r'
for host in com.google.android.gms:gms.ability com.android.vending:store.ability; do
  # The abilities the boot script starts: the hosts' managed bundles' main abilities.
  pkg=${host%%:*}
  ability=$(wl_hdc shell "bm dump -n $pkg" | tr -d '\r' | grep -o '"mainAbility": "[^"]*"' | head -1 | cut -d'"' -f4)
  if [ -n "$ability" ]; then
    wl_hdc shell "echo $ability > $I/${host#*:}" >/dev/null; echo "$pkg: $ability"
  fi
done
step "done: the next boot starts the router, the helper and the Play hosts (westlake_boot)"
