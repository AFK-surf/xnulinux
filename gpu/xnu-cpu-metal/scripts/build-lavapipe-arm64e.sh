#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
MESA_SRC="$ROOT/src/mesa"
BUILD_DIR="$ROOT/build/mesa-lvp-arm64e"
PREFIX="$ROOT/dist/lavapipe-arm64e"
LLVM_BIN="$ROOT/build/llvm-arm64e-install/bin"

export CC=/usr/bin/clang
export CXX=/usr/bin/clang++
export OBJC=/usr/bin/clang
export OBJCXX=/usr/bin/clang++
export PATH="$ROOT/build/pyvenv/bin:$ROOT/build/vk-deps/bin:/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin:$LLVM_BIN"
export PKG_CONFIG_PATH="/opt/homebrew/lib/pkgconfig:/opt/homebrew/share/pkgconfig"

if [ ! -f "$BUILD_DIR/build.ninja" ]; then
  meson setup "$BUILD_DIR" "$MESA_SRC" \
    --prefix="$PREFIX" \
    --buildtype=release \
    -Dc_args="-arch arm64e" \
    -Dcpp_args="-arch arm64e" \
    -Dobjc_args="-arch arm64e" \
    -Dobjcpp_args="-arch arm64e" \
    -Dc_link_args="-arch arm64e" \
    -Dcpp_link_args="-arch arm64e" \
    -Dobjc_link_args="-arch arm64e" \
    -Dobjcpp_link_args="-arch arm64e" \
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
nm -arch arm64e -u -m "$DYLIB" | sed -n 's/.* \(_[A-Za-z0-9_]*\) (dynamically looked up)$/\1/p' > "$NULLS_TXT"
if [ -s "$NULLS_TXT" ]; then
  awk '{ print "\t.private_extern " $1 "\n\t.globl " $1 "\n" $1 " = 0" }' "$NULLS_TXT" > "$BUILD_DIR/nulls.S"
  /usr/bin/clang -arch arm64e -c "$BUILD_DIR/nulls.S" -o "$BUILD_DIR/nulls.o"
  meson configure "$BUILD_DIR" \
    -Dc_link_args="-arch arm64e $BUILD_DIR/nulls.o" \
    -Dcpp_link_args="-arch arm64e $BUILD_DIR/nulls.o"
  ninja -C "$BUILD_DIR" -j"$(sysctl -n hw.ncpu)"
  ninja -C "$BUILD_DIR" install
fi
left=$(nm -arch arm64e -u -m "$DYLIB" | grep -c 'dynamically looked up' || true)
[ "$left" = 0 ] || { echo "arm64e: $left names are still looked up when the driver is loaded" >&2; exit 1; }

echo "=== lavapipe arm64e installed to $PREFIX ==="
file "$PREFIX/lib/libvulkan_lvp.dylib"
otool -L "$PREFIX/lib/libvulkan_lvp.dylib"
