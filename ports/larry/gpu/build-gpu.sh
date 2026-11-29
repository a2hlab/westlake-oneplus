#!/bin/bash
# Adreno 619 (KGSL) EGL/GLES + Vulkan userspace for OpenHarmony 7.0 on the
# OnePlus Nord N30 5G (larry).
#
#   GLES   = Mesa zink            (libgallium_dri.so, behind libEGL/libGLESv2)
#   Vulkan = Mesa turnip, KGSL    (libvulkan_freedreno.so, /dev/kgsl-3d0)
#
# Mesa source: $TOP/src = the OpenHarmony/Oniro Mesa 25.0.7 fork
# ($MESA_GIT at commit $MESA_BASE) plus $TOP/patches/0*.patch in order:
# 0001 is what the port already carried for software rendering, the rest is the
# GPU work (one n30 patch for EGL/zink, backports of upstream turnip-KGSL and
# zink fixes, one EGL workaround). "source" creates that tree when it is missing
# and never touches an existing one.
#
# Run on the host that built the OpenHarmony tree. The compile runs inside a
# Docker container ($CONTAINER, default "oh") that has the host tools (ninja,
# pkg-config, glslang, bison, flex, ccache) and sees $TOP and $OH at the same
# paths; the script re-executes itself there unless it already runs in one.
# The OpenHarmony tree is only read (toolchain, musl sysroot, a few libraries
# to link against); everything written lands under $TOP (default: the directory
# of this script, where src/ build/ cross/ out/ stage/ are git-ignored).
# OH or OH_ROOT: the OpenHarmony source tree whose out/$PRODUCT is built.
#
# usage: build-gpu.sh [all|source|setup|build|install|clean]      (default: all)
set -euo pipefail

TOP=${TOP:-$(cd "$(dirname "$0")" && pwd)}
OH=${OH:-${OH_ROOT:?set OH_ROOT (or OH) to the OpenHarmony source tree that built product fajita}}
PRODUCT=${PRODUCT:-fajita}
JOBS=${JOBS:-32}
CONTAINER=${CONTAINER:-oh}
MESA_GIT=${MESA_GIT:-https://github.com/frankplus/third_party_mesa3d.git}
MESA_BASE=${MESA_BASE:-4b39f42}

if [ ! -f /.dockerenv ]; then
    exec docker exec -u builder -e HOME="$TOP/home" -e TOP="$TOP" -e OH="$OH" \
        -e PRODUCT="$PRODUCT" -e JOBS="$JOBS" -e MESA_GIT="$MESA_GIT" -e MESA_BASE="$MESA_BASE" \
        ${SRC:+-e SRC="$SRC"} "$CONTAINER" \
        bash "$TOP/build-gpu.sh" "$@"
fi

SRC=${SRC:-$TOP/src}
BUILD=$TOP/build
CROSS=$TOP/cross
OUT=$TOP/out
LLVM=$OH/prebuilts/clang/ohos/linux-x86_64/llvm
OHOUT=$OH/out/$PRODUCT
SYSROOT=$OHOUT/obj/third_party/musl
TRIPLE=aarch64-linux-ohos

export CCACHE_DIR=$TOP/ccache
export PATH=$TOP/venv/bin:$PATH
mkdir -p "$TOP/home" "$CCACHE_DIR"

source_tree() {
    if [ -d "$SRC/.git" ]; then
        echo "source: $SRC exists ($(git -C "$SRC" rev-parse --short HEAD)), left as it is"
        return 0
    fi
    git clone -q "$MESA_GIT" "$SRC"
    git -C "$SRC" checkout -q -b n30-gpu "$MESA_BASE"
    git -C "$SRC" -c user.name=n30-gpu -c user.email=n30-gpu@localhost am -q "$TOP"/patches/0*.patch
    echo "source: $SRC = $MESA_BASE + $(ls "$TOP"/patches/0*.patch | wc -l) patches = $(git -C "$SRC" rev-parse --short HEAD)"
}

venv() {
    [ -x "$TOP/venv/bin/meson" ] && return 0
    python3 -m venv "$TOP/venv"
    "$TOP/venv/bin/pip" -q install meson==1.7.2 mako pyyaml packaging
}

pc() {  # name version libs cflags
    printf 'Name: %s\nDescription: %s\nVersion: %s\nLibs: %s\nCflags: %s\n' \
        "$1" "$1" "$2" "$3" "$4" > "$CROSS/pkgconfig/$1.pc"
}

cross() {
    mkdir -p "$CROSS/pkgconfig"
    rm -f "$CROSS"/pkgconfig/*.pc

    # What Mesa links against, all taken from the OpenHarmony product build.
    pc libdrm 2.4.121 "-L$OHOUT/packages/phone/system/lib64/chipset-sdk -ldrm" \
        "-I$OH/third_party/libdrm -I$OH/third_party/libdrm/include/drm"
    pc zlib 1.2.12 "$OHOUT/obj/third_party/zlib/libz.a" "-I$OH/third_party/zlib"
    pc libhilog 2.4.1 "-L$OHOUT/hiviewdfx/hilog -lhilog" \
        "-I$OH/base/hiviewdfx/hilog/interfaces/native/innerkits/include"
    pc libhitrace 2.4.1 "-L$OHOUT/hiviewdfx/hitrace -lhitrace_meter" \
        "-I$OH/base/hiviewdfx/hitrace/interfaces/native/innerkits/include"
    pc libbegetutil 1.0.0 "-L$OHOUT/startup/init -lbegetutil.z" \
        "-I$OH/base/startup/init/interfaces/innerkits/include"
    pc libqos 1.0.0 "-L$OHOUT/resourceschedule/qos_manager -lqos" \
        "-I$OH/foundation/resourceschedule/qos_manager/interfaces/kits/c"
    pc libsurface 2.4.1 "-L$OHOUT/graphic/graphic_surface -lsurface.z" \
        "-I$OH/foundation/graphic/graphic_surface/interfaces/inner_api/surface -I$OH/drivers/interface/display/composer/common/include -I$OH/drivers/hdf_core/interfaces/inner_api/hdi/base"

    local common="'--target=${TRIPLE}musl', '--sysroot=$SYSROOT'"
    local cflags="$common, '-fno-emulated-tls', '-fPIC', '-g', '-O2', '-D_FORTIFY_SOURCE=2', '-fstack-protector-all'"
    local ldflags="$common, '-fPIC', '-L$SYSROOT/usr/lib/$TRIPLE', '-L$LLVM/lib/clang/current/lib/$TRIPLE', '-L$LLVM/lib/$TRIPLE/c++', '--rtlib=compiler-rt'"
    cat > "$CROSS/cross_file" <<EOF
[built-in options]
c_args = [$cflags]
cpp_args = [$cflags]
c_link_args = [$ldflags]
cpp_link_args = [$ldflags, '-Wl,--exclude-libs=libunwind_llvm.a', '-Wl,--exclude-libs=libc++_static.a', '-Wl,--warn-shared-textrel']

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
}

setup() {
    venv
    cross
    # zink + turnip are the GPU path; softpipe keeps the kms_swrast/swrast
    # software fallback of the same EGL working (no LLVM, so no llvmpipe).
    # freedreno-kmds needs msm next to kgsl: a kgsl-only turnip switches libdrm
    # off for the whole build, and EGL/zink need it for dma-buf import.
    # zink-vk-driver makes zink open turnip directly (no Vulkan loader).
    PKG_CONFIG_PATH=$CROSS/pkgconfig PKG_CONFIG_LIBDIR=$CROSS/pkgconfig \
    meson setup "$SRC" "$BUILD" ${RECONF:+--reconfigure} \
        --cross-file="$CROSS/cross_file" --wrap-mode=nofallback \
        --prefix=/vendor --libdir=lib64/chipsetsdk \
        -Dbuildtype=release -Db_ndebug=true -Dcpp_rtti=false \
        -Dplatforms=ohos -Degl-native-platform=ohos \
        -Degl=enabled -Dgles1=enabled -Dgles2=enabled -Dopengl=true \
        -Dglx=disabled -Dglvnd=disabled -Dgbm=disabled -Dshared-glapi=enabled \
        -Dgallium-drivers=zink,softpipe -Dzink-vk-driver=libvulkan_freedreno.so \
        -Dvulkan-drivers=freedreno -Dfreedreno-kmds=msm,kgsl \
        -Dunversion-libgallium=true -Ddri-drivers-path=/vendor/lib64/chipsetsdk \
        -Dllvm=disabled -Dlibunwind=disabled -Dvalgrind=disabled \
        -Dxmlconfig=disabled -Dexpat=disabled -Dzlib=enabled -Dzstd=disabled \
        -Dshader-cache=disabled \
        -Dgallium-va=disabled -Dgallium-vdpau=disabled -Dgallium-xa=disabled \
        -Dtools= -Dvulkan-layers= -Dbuild-tests=false
}

build() {
    ninja -C "$BUILD" -j"$JOBS"
}

install() {
    # meson stages the libraries (and drops the build-tree RUNPATHs); then collect
    # exactly what goes on the device, stripped, under $OUT/vendor/...
    rm -rf "$OUT" "$TOP/stage"
    DESTDIR="$TOP/stage" meson install -C "$BUILD" --no-rebuild > "$TOP/install.log" 2>&1
    local staged=$TOP/stage/vendor/lib64/chipsetsdk
    local lib=$OUT/vendor/lib64/chipsetsdk
    mkdir -p "$lib" "$OUT/unstripped" "$OUT/vendor/etc/vulkan/icd.d"
    put() {  # staged name, name on the device
        cp "$staged/$1" "$OUT/unstripped/$2"
        "$LLVM/bin/llvm-strip" --strip-unneeded -o "$lib/$2" "$staged/$1"
    }
    put libEGL.so              libEGL.so.1.0.0
    put libGLESv2.so.2.0.0     libGLESv2.so.2.0.0
    put libGLESv1_CM.so.1.1.0  libGLESv1_CM.so.1.1.0
    put libgallium_dri.so      libgallium_dri.so
    put libvulkan_freedreno.so libvulkan_freedreno.so
    ( cd "$lib"
      ln -s libEGL.so.1.0.0 libEGL_impl.so
      ln -s libGLESv2.so.2.0.0 libGLESv2_impl.so
      ln -s libGLESv2.so.2.0.0 libGLESv3_impl.so
      ln -s libGLESv1_CM.so.1.1.0 libGLESv1_impl.so
      # nothing loads these any more (libEGL links libgallium_dri.so itself);
      # kept only because the current vendor image has them
      ln -s libgallium_dri.so kms_swrast_dri.so
      ln -s libgallium_dri.so swrast_dri.so )
    # Only needed if OpenHarmony's own Vulkan loader is to offer turnip too
    # (GLES does not use it: zink opens libvulkan_freedreno.so itself).
    cp "$TOP"/stage/vendor/share/vulkan/icd.d/freedreno_icd.*.json \
        "$OUT/vendor/etc/vulkan/icd.d/freedreno_icd.json"
    ( cd "$SRC" && git rev-parse HEAD && git status --short ) > "$OUT/SOURCE" 2>&1 || true
    ( cd "$OUT" && find vendor -type f -exec sha256sum {} + | sort -k2 ) > "$OUT/SHA256SUMS"
    ( cd "$OUT" && tar czf "$TOP/n30-gpu-vendor.tgz" vendor SOURCE SHA256SUMS )
    ls -la "$lib" "$TOP/n30-gpu-vendor.tgz"
}

case "${1:-all}" in
    source)  source_tree ;;
    setup)   setup ;;
    build)   build ;;
    install) install ;;
    clean)   rm -rf "$BUILD" "$OUT" "$CROSS" ;;
    all)     source_tree; [ -f "$BUILD/build.ninja" ] || setup; build; install ;;
    *)       echo "usage: $0 [all|source|setup|build|install|clean]" >&2; exit 2 ;;
esac
