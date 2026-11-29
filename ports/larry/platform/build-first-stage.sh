#!/bin/sh
set -eu
src=${OH_SOURCE:?set OH_SOURCE to the matching OpenHarmony source tree}
sdk="$src/prebuilts/ohos-sdk/linux/26.0.0/native"
p="$src/third_party/mbedtls"
cc_sha() {
    "$@" -Os -Wall -Wextra -I. -I"$p/include" -DMBEDTLS_CONFIG_FILE='"mini-sha-config.h"' \
        -DMBEDTLS_USER_CONFIG_FILE='"mini-sha-user.h"' -ffunction-sections -fdata-sections -Wl,--gc-sections \
        larry-init.c "$p/library/sha256.c" "$p/library/platform_util.c"
}
printf '%s\n' '#define MBEDTLS_SHA256_C' > mini-sha-config.h
printf '%s\n' '#undef MBEDTLS_ECP_RESTARTABLE' > mini-sha-user.h
cc_sha "$sdk/llvm/bin/clang" --target=aarch64-linux-ohos --sysroot="$sdk/sysroot" -fPIE -pie -o init-larry
cc_sha cc -o inspect-larry
