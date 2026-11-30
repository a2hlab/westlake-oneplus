#!/bin/sh
# Build the Qualcomm helper daemons for the N30's OpenHarmony (musl, aarch64) with an OH NDK.
#   pd-mapper    protection-domain mapper (answers the kernel's service locator)
#   rmtfs        the modem's remote file system (EFS), and with -s it keeps the modem running
#   tqftpserv    the modem's TFTP-over-QRTR file server
#   larry-wlfw   hands the Wi-Fi firmware its board data, regulatory database and MAC address
#   qrtr-lookup  lists the QRTR services that are up (diagnosis)
#
# Nothing of the upstream projects is kept in this repository.  Their sources are read from
#   QCOM_SRC    pd-mapper/ qrtr/ rmtfs/ tqftpserv/ (linux-msm projects) as the OpenHarmony tree
#               carries them: default $OH_ROOT/device/soc/qualcomm/sm8150/systemability
#               (ohos_port device_soc_qualcomm, pinned in common/manifests/ohport.xml)
#   ATH10K_SRC  qmi_wlfw_v01.[ch], the kernel's WLFW message tables (ISC): default
#               $KERNEL_SRC/drivers/net/wireless/ath/ath10k of the phone's kernel source
# and the N30 parts are here: larry/ (files that replace upstream ones, one patch, the
# generator for tqftpserv.c) and wlfw/.  Everything is written to out/.
#
# usage: OHOS_NDK=/path/to/native OH_ROOT=/path/to/oh/src KERNEL_SRC=/path/to/kernel ./build.sh
set -e
cd "$(dirname "$0")"
SDK=${OHOS_NDK:?set OHOS_NDK to an OpenHarmony native SDK directory (the one with llvm/ and sysroot/)}
Q=${QCOM_SRC:-${OH_ROOT:+$OH_ROOT/device/soc/qualcomm/sm8150/systemability}}
K=${ATH10K_SRC:-${KERNEL_SRC:+$KERNEL_SRC/drivers/net/wireless/ath/ath10k}}
[ -f "$Q/qrtr/lib/qrtr.c" ] || { echo "no qrtr sources in '$Q': set OH_ROOT or QCOM_SRC" >&2; exit 1; }
[ -f "$K/qmi_wlfw_v01.c" ] || { echo "no qmi_wlfw_v01.c in '$K': set KERNEL_SRC or ATH10K_SRC" >&2; exit 1; }
# -fmacro-prefix-map: assert() puts __FILE__ into the binaries; keep the host's directory names out of them
CC="$SDK/llvm/bin/clang --target=aarch64-linux-ohos --sysroot=$SDK/sysroot -O2 -Wall -include shim.h -I$Q/qrtr/lib -I$Q/qrtr/src -fmacro-prefix-map=$Q/="
QRTR="$Q/qrtr/lib/qrtr.c $Q/qrtr/lib/qmi.c $Q/qrtr/lib/logging.c larry/linebuf.c"
mkdir -p out/src
# pd-mapper: upstream plus one patch, applied to a copy
cp "$Q/pd-mapper/pd-mapper.c" out/src/pd-mapper.c
patch -s -p2 -d out/src < larry/pd-mapper-jsn-dirs.patch
$CC -fmacro-prefix-map=out/src/=pd-mapper/ -iquote "$Q/pd-mapper" -o out/pd-mapper out/src/pd-mapper.c "$Q/pd-mapper/assoc.c" "$Q/pd-mapper/json.c" \
    "$Q/pd-mapper/servreg_loc.c" $QRTR
$CC -I"$Q/rmtfs" -o out/rmtfs "$Q/rmtfs/rmtfs.c" "$Q/rmtfs/qmi_rmtfs.c" "$Q/rmtfs/util.c" \
    larry/rmtfs_sharedmem_uio.c larry/rmtfs_rproc_subsys.c larry/rmtfs_storage.c $QRTR
python3 larry/make_tqftpserv.py "$Q/tqftpserv/tqftpserv.c" out/src/tqftpserv.c > /dev/null
$CC -iquote "$Q/tqftpserv" -o out/tqftpserv out/src/tqftpserv.c larry/tqftpserv_translate.c $QRTR
# larry-wlfw: ours (wlfw/larry-wlfw.c); the message tables are the kernel's ath10k ones
$CC -Iwlfw/compat -I"$K" -o out/larry-wlfw wlfw/larry-wlfw.c "$K/qmi_wlfw_v01.c" $QRTR
# qrtr-lookup: upstream as it is
$CC -o out/qrtr-lookup "$Q/qrtr/src/lookup.c" "$Q/qrtr/src/util.c" "$Q/qrtr/lib/qrtr.c" "$Q/qrtr/lib/qmi.c" \
    "$Q/qrtr/lib/logging.c"
"$SDK/llvm/bin/llvm-strip" out/pd-mapper out/rmtfs out/tqftpserv out/larry-wlfw out/qrtr-lookup
ls -la out
