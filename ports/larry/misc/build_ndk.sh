#!/bin/sh
# Build the pieces that need nothing but the OpenHarmony NDK.
#   out/larry-clock    timekeep/larry_clock.c    FOR THE IMAGE (/vendor/bin/larry-clock)
#   out/as-token       tests/as_token.c          test tool
#   out/vibtest        tests/vibtest.c           test tool
#   out/tap            tests/tap.c               test tool: one finger tap through the touch device
# (The vibrator library and the tools that need OH's own headers: build_oh.py, where the OH tree is.)
set -e
cd "$(dirname "$0")"
SDK=${OHOS_NDK:?set OHOS_NDK to an OpenHarmony native SDK directory (the one with llvm/ and sysroot/)}
cc() { "$SDK/llvm/bin/clang" --target=aarch64-linux-ohos --sysroot="$SDK/sysroot" -O2 -Wall -Wextra "$@"; }
mkdir -p out
cc -o out/larry-clock timekeep/larry_clock.c
cc -o out/as-token tests/as_token.c
cc -o out/vibtest tests/vibtest.c -lohvibrator.z
"$SDK/llvm/bin/llvm-strip" out/larry-clock out/as-token out/vibtest
cc -o out/tap tests/tap.c
ls -l out/larry-clock out/as-token out/vibtest out/tap
