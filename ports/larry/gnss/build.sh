#!/bin/sh
# Build the N30's GNSS vendor library (out/vendorGnssAdapter.so, for the image) and the
# test tools with an OH NDK.  The library is the OnePlus 6 port's with one addition
# (make_adapter.py takes it from this repository's own patch under common/).
#
# Read from outside this directory, nothing of it is copied into the repository:
#   $OH_ROOT/drivers/peripheral/location/gnss/hdi_service/location_vendor_lib.h
#               the interface the library implements (OpenHarmony 7.0)
#   QCOM_SRC    qrtr/lib of the OpenHarmony tree, for loc-probe: default
#               $OH_ROOT/device/soc/qualcomm/sm8150/systemability
#
# usage: OHOS_NDK=/path/to/native OH_ROOT=/path/to/oh/src ./build.sh
set -e
cd "$(dirname "$0")"
SDK=${OHOS_NDK:?set OHOS_NDK to an OpenHarmony native SDK directory (the one with llvm/ and sysroot/)}
HDI=${GNSS_HDI_INCLUDE:-${OH_ROOT:+$OH_ROOT/drivers/peripheral/location/gnss/hdi_service}}
Q=${QCOM_SRC:-${OH_ROOT:+$OH_ROOT/device/soc/qualcomm/sm8150/systemability}}
[ -f "$HDI/location_vendor_lib.h" ] || { echo "no location_vendor_lib.h in '$HDI': set OH_ROOT or GNSS_HDI_INCLUDE" >&2; exit 1; }
[ -f "$Q/qrtr/lib/qrtr.c" ] || { echo "no qrtr sources in '$Q': set OH_ROOT or QCOM_SRC" >&2; exit 1; }
CC="$SDK/llvm/bin/clang --target=aarch64-linux-ohos --sysroot=$SDK/sysroot -O2 -Wall"
CXX="$SDK/llvm/bin/clang++ --target=aarch64-linux-ohos --sysroot=$SDK/sysroot -O2 -Wall -std=c++17"
B=../bridge/qcom-daemons
mkdir -p out/src out/stub
python3 make_adapter.py out/src/larry_gnss_adapter.cpp
$CC -shared -fPIC -nostdlib -Wl,-soname=libhilog.so -o out/stub/libhilog.so stub/hilog_stub.c
$CXX -shared -fPIC -fno-exceptions -fno-rtti -nostdlib++ -fvisibility=hidden -Ishim -I"$HDI" \
    -Wl,-soname=vendorGnssAdapter.so -Wl,-z,now -o out/vendorGnssAdapter.so out/src/larry_gnss_adapter.cpp -Lout/stub -lhilog
$CXX -static-libstdc++ -I"$HDI" -o out/gnss-probe gnss-probe.cpp
$CC -fmacro-prefix-map="$Q"/= -include $B/shim.h -I"$Q/qrtr/lib" -I"$Q/qrtr/src" -o out/loc-probe loc-probe.c "$Q/qrtr/lib/qrtr.c" "$Q/qrtr/lib/qmi.c" "$Q/qrtr/lib/logging.c"
$CC -o out/location-client location-client.c -llocation_ndk
"$SDK/llvm/bin/llvm-strip" out/vendorGnssAdapter.so out/gnss-probe out/loc-probe
"$SDK/llvm/bin/llvm-readelf" -d out/vendorGnssAdapter.so | grep -E 'NEEDED|SONAME'
"$SDK/llvm/bin/llvm-nm" -D out/vendorGnssAdapter.so | grep -v ' U ' | grep -v ' w '
ls -la out
