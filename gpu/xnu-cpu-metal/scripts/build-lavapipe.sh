#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
MESA_SRC="$ROOT/src/mesa"
BUILD_DIR="$ROOT/build/mesa-lvp"
PREFIX="$ROOT/dist/lavapipe"

export CC=/usr/bin/clang
export CXX=/usr/bin/clang++
export OBJC=/usr/bin/clang
export OBJCXX=/usr/bin/clang++
export PATH="$ROOT/build/pyvenv/bin:$ROOT/build/vk-deps/bin:/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin:/opt/homebrew/opt/llvm@22/bin"
export PKG_CONFIG_PATH="/opt/homebrew/lib/pkgconfig:/opt/homebrew/share/pkgconfig"

mkdir -p "$ROOT/build/static-libs"
ln -sf /opt/homebrew/opt/zstd/lib/libzstd.a "$ROOT/build/static-libs/libzstd.a"

if [ ! -f "$BUILD_DIR/build.ninja" ]; then
  meson setup "$BUILD_DIR" "$MESA_SRC" \
    --prefix="$PREFIX" \
    --buildtype=release \
    -Dc_link_args="-L$ROOT/build/static-libs" \
    -Dcpp_link_args="-L$ROOT/build/static-libs" \
    -Dplatforms= \
    -Dgallium-drivers=llvmpipe \
    -Dvulkan-drivers=swrast \
    -Dglx=disabled \
    -Degl=disabled \
    -Dopengl=false \
    -Dgles1=disabled \
    -Dgles2=disabled \
    -Dllvm=enabled \
    -Dshared-llvm=disabled \
    -Dzstd=disabled \
    -Dxmlconfig=disabled \
    -Dshader-cache=enabled \
    -Dshader-cache-max-size=256M \
    -Dvideo-codecs= \
    -Dvalgrind=disabled \
    -Dlibunwind=disabled \
    -Dbuild-tests=false
fi

ninja -C "$BUILD_DIR" -j"$(sysctl -n hw.ncpu)"
ninja -C "$BUILD_DIR" install

# Mesa's entry point tables name every Vulkan function weakly, and the ones this driver lacks stay undefined: on macOS
# each is then looked up by name in every image of the process when the driver is loaded, and found in none. Defined as
# 0 at link time (private, absolute), they are not looked up at all; an entry point the driver lacks is still null.
DYLIB="$PREFIX/lib/libvulkan_lvp.dylib"
NULLS_TXT="$BUILD_DIR/nulls.txt"
nm -arch arm64 -u -m "$DYLIB" | sed -n 's/.* \(_[A-Za-z0-9_]*\) (dynamically looked up)$/\1/p' > "$NULLS_TXT"
if [ -s "$NULLS_TXT" ]; then
  awk '{ print "\t.private_extern " $1 "\n\t.globl " $1 "\n" $1 " = 0" }' "$NULLS_TXT" > "$BUILD_DIR/nulls.S"
  /usr/bin/clang -arch arm64 -c "$BUILD_DIR/nulls.S" -o "$BUILD_DIR/nulls.o"
  meson configure "$BUILD_DIR" \
    -Dc_link_args="-L$ROOT/build/static-libs $BUILD_DIR/nulls.o" \
    -Dcpp_link_args="-L$ROOT/build/static-libs $BUILD_DIR/nulls.o"
  ninja -C "$BUILD_DIR" -j"$(sysctl -n hw.ncpu)"
  ninja -C "$BUILD_DIR" install
fi
left=$(nm -arch arm64 -u -m "$DYLIB" | grep -c 'dynamically looked up' || true)
[ "$left" = 0 ] || { echo "arm64: $left names are still looked up when the driver is loaded" >&2; exit 1; }

echo "=== lavapipe installed to $PREFIX ==="
ls -lh "$PREFIX/lib/" "$PREFIX/share/vulkan/icd.d/"
otool -L "$PREFIX/lib/libvulkan_lvp.dylib"
