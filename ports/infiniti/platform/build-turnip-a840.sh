#!/usr/bin/env bash
# Build standalone Mesa Turnip A8xx (Adreno 840, SM8850) Vulkan ICD for KGSL on OpenHarmony 7.0.
#
# Adds the measured 32-bit KGSL chip_id (0x44050A31, 18 MiB GMEM, 3 slices / 6 CCU) for
# Adreno840v2 alongside upstream Mesa's 64-bit DRM chip_id (0xffff44050A31) in
# src/freedreno/common/freedreno_devices.py, and compiles libvulkan_freedreno.so for
# Mesa 25.0.7 Zink (ZINK_VK_DRIVER=libvulkan_freedreno.so).
#
# Usage:
#   OH_ROOT=~/oh70/src bash platform/build-turnip-a840.sh
set -euo pipefail

OH_ROOT="${OH_ROOT:?set OH_ROOT to the OpenHarmony 7.0 source tree with out/fajita built}"
PRODUCT="${PRODUCT:-fajita}"
TOP="${TOP:-$(cd "$(dirname "$0")" && pwd)/out/turnip-a840}"
MESA_GIT="${MESA_GIT:-https://gitlab.freedesktop.org/mesa/mesa.git}"
MESA_REF="${MESA_REF:-main}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 16)}"

SRC="$TOP/src"
BUILD="$TOP/build"
CROSS="$TOP/cross"
VENV="$TOP/venv"
LLVM="$OH_ROOT/prebuilts/clang/ohos/linux-x86_64/llvm"
OHOUT="$OH_ROOT/out/$PRODUCT"
SYSROOT="$OHOUT/obj/third_party/musl"
TRIPLE="aarch64-linux-ohos"

mkdir -p "$TOP" "$CROSS/pkgconfig"

if [[ ! -d "$SRC/.git" ]]; then
  git init -q "$SRC"
  git -C "$SRC" remote add origin "$MESA_GIT"
  git -C "$SRC" fetch --depth 1 origin "$MESA_REF"
  git -C "$SRC" checkout -q FETCH_HEAD
fi

# Register 32-bit KGSL chip_id 0x44050A31 (measured on OnePlus 15 Adreno840v2) if missing.
python3 - "$SRC/src/freedreno/common/freedreno_devices.py" <<'PY'
import sys
from pathlib import Path
p = Path(sys.argv[1])
text = p.read_text()
needle = '        GPUId(chip_id=0xffff44050A31, name="Adreno (TM) 840"),\n'
add    = '        GPUId(chip_id=0x44050A31, name="Adreno (TM) 840"), # KGSL\n'
assert needle in text, "expected Adreno 840 entry in freedreno_devices.py"
if add not in text:
    p.write_text(text.replace(needle, needle + add, 1))
    print("Patched freedreno_devices.py with KGSL chip_id 0x44050A31")
else:
    print("KGSL chip_id 0x44050A31 already present")
PY

if [[ ! -x "$VENV/bin/meson" ]]; then
  python3 -m venv "$VENV"
  "$VENV/bin/pip" -q install "meson>=1.7.2" mako pyyaml packaging
fi
export PATH="$VENV/bin:$PATH"

pc() {
  printf 'Name: %s\nDescription: %s\nVersion: %s\nLibs: %s\nCflags: %s\n' \
    "$1" "$1" "$2" "$3" "$4" > "$CROSS/pkgconfig/$1.pc"
}
pc libdrm 2.4.121 "-L$OHOUT/packages/phone/system/lib64/chipset-sdk -ldrm" \
  "-I$OH_ROOT/third_party/libdrm -I$OH_ROOT/third_party/libdrm/include/drm"
pc zlib 1.2.12 "$OHOUT/obj/third_party/zlib/libz.a" "-I$OH_ROOT/third_party/zlib"

COMMON="'--target=${TRIPLE}musl', '--sysroot=$SYSROOT'"
CFLAGS="$COMMON, '-fno-emulated-tls', '-fPIC', '-g', '-O2', '-D_FORTIFY_SOURCE=2', '-fstack-protector-all'"
LDFLAGS="$COMMON, '-fPIC', '-L$SYSROOT/usr/lib/$TRIPLE', '-L$LLVM/lib/clang/current/lib/$TRIPLE', '-L$LLVM/lib/$TRIPLE/c++', '--rtlib=compiler-rt'"

cat > "$CROSS/cross_file" <<EOF
[built-in options]
c_args = [$CFLAGS]
cpp_args = [$CFLAGS]
c_link_args = [$LDFLAGS]
cpp_link_args = [$LDFLAGS, '-Wl,--exclude-libs=libunwind_llvm.a', '-Wl,--exclude-libs=libc++_static.a', '-Wl,--warn-shared-textrel']

[binaries]
ar = '$LLVM/bin/llvm-ar'
c = ['ccache', '$LLVM/bin/clang']
cpp = ['ccache', '$LLVM/bin/clang++']
c_ld = 'lld'
cpp_ld = 'lld'
strip = '$LLVM/bin/llvm-strip'
llvm-config = '/usr/bin/false'
pkg-config = '/usr/bin/pkg-config'

[host_machine]
system = 'linux'
cpu_family = 'aarch64'
cpu = 'armv8'
endian = 'little'
EOF

rm -rf "$BUILD"
PKG_CONFIG_PATH="$CROSS/pkgconfig" PKG_CONFIG_LIBDIR="$CROSS/pkgconfig" \
  meson setup "$SRC" "$BUILD" \
    --cross-file="$CROSS/cross_file" --wrap-mode=nofallback \
    --prefix=/vendor --libdir=lib64/chipsetsdk \
    -Dbuildtype=release -Db_ndebug=true -Dcpp_rtti=false \
    -Dplatforms= -Dglx=disabled -Degl=disabled -Dgles1=disabled -Dgles2=disabled \
    -Dopengl=false -Dgbm=disabled -Dgallium-drivers= \
    -Dvulkan-drivers=freedreno -Dfreedreno-kmds=kgsl \
    -Dllvm=disabled -Dlibunwind=disabled -Dvalgrind=disabled \
    -Dxmlconfig=disabled -Dexpat=disabled -Dzlib=enabled -Dzstd=disabled \
    -Dshader-cache=disabled -Dtools= -Dvulkan-layers= -Dbuild-tests=false

ninja -C "$BUILD" -j"$JOBS" src/freedreno/vulkan/libvulkan_freedreno.so
"$LLVM/bin/llvm-strip" --strip-unneeded \
  -o "$TOP/libvulkan_freedreno.so" \
  "$BUILD/src/freedreno/vulkan/libvulkan_freedreno.so"

ls -lh "$TOP/libvulkan_freedreno.so"
sha256sum "$TOP/libvulkan_freedreno.so"
