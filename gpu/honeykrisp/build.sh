#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# On the Asahi host, in a Fedora toolbox (the host's /usr stays as it is): build Mesa's Vulkan driver for Apple's GPUs
# (Honeykrisp) with our patches (patches/), into a prefix of its own that only xnudrmd is pointed at (run.sh: VK_DRIVER_FILES
# when $PREFIX/share/vulkan/icd.d/asahi_icd.*.json is there). Then list the device through that ICD.
#   PREFIX (~/xnuvm/host/mesa): where it is installed; the ICD names the library by this path, so build it in place
#   W (~/w/honeykrisp): the work directory
#   LLVM (the release's own): a versioned LLVM to build with instead, as LLVM=22 for Fedora's llvm22, clang22, libclc22 and
#        spirv-llvm-translator22 (under /usr/lib64/llvm22) where the release's own LLVM has no libclc: clang, LLVM, libclc
#        and the SPIR-V translator have to be of one version
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
MESA=26.3.1
PREFIX=${PREFIX:-$HOME/xnuvm/host/mesa}
W=${W:-$HOME/w/honeykrisp}; mkdir -p "$W"; cd "$W"; W=$PWD
# Honeykrisp's shader library (libagx) is compiled from OpenCL C at build time: clang, LLVM, libclc and the SPIR-V
# translator besides Mesa's usual build tools. Libraries by what they provide (pkgconfig(...)): their packages change
# names between releases (libclc-devel is a subpackage of llvm from Fedora 45 on)
V=${LLVM:-}
if [ -n "$V" ]; then
  CL=(llvm$V-devel clang$V-devel libclc$V-devel spirv-llvm-translator$V-devel)
  L=/usr/lib64/llvm$V
else
  CL=(llvm-devel clang-devel 'pkgconfig(libclc)' 'pkgconfig(LLVMSPIRVLib)')
fi
sudo dnf install -y -q meson ninja-build gcc gcc-c++ python3-mako python3-pyyaml python3-packaging bison flex \
  glslang "${CL[@]}" 'pkgconfig(SPIRV-Tools)' 'pkgconfig(libdrm)' 'pkgconfig(expat)' 'pkgconfig(zlib)' \
  'pkgconfig(libzstd)' 'pkgconfig(libudev)' 'pkgconfig(vulkan)' vulkan-tools > /dev/null
NATIVE=()
if [ -n "$V" ]; then
  [ -x "$L/bin/llvm-config" ] || { echo "no $L/bin/llvm-config: is llvm$V-devel installed?" >&2; exit 1; }
  printf "[binaries]\nllvm-config = '%s'\n" "$L/bin/llvm-config" > "$W/llvm.ini"; NATIVE=(--native-file "$W/llvm.ini")
  # the versioned packages' pkgconfig files (libclc, LLVMSPIRVLib) are under their own prefix
  export PKG_CONFIG_PATH=$(find "$L" -type d -name pkgconfig 2>/dev/null | paste -sd:)${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}
  export PATH=$L/bin:$PATH
fi
# (under another name until it is whole: an error page or a transfer cut short is not the tarball of the next run)
[ -f mesa-$MESA.tar.xz ] || { curl -fsSL --connect-timeout 30 --retry 5 --retry-all-errors --retry-delay 10 -o mesa-$MESA.tar.xz.part https://archive.mesa3d.org/mesa-$MESA.tar.xz; mv mesa-$MESA.tar.xz.part mesa-$MESA.tar.xz; }
rm -rf mesa && mkdir mesa && tar -C mesa --strip-components=1 -xf mesa-$MESA.tar.xz
for p in "$HERE"/patches/*.patch; do patch -d mesa -p1 --no-backup-if-mismatch -s < "$p"; done
meson setup mesa/build mesa "${NATIVE[@]}" --prefix="$PREFIX" --buildtype=release -Dvulkan-drivers=asahi -Dgallium-drivers= \
  -Dplatforms= -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled \
  -Dvideo-codecs= -Dllvm=enabled > setup.log 2>&1 || { tail -30 setup.log; exit 1; }
ninja -C mesa/build install > ninja.log 2>&1 || { grep -E "error|FAILED" ninja.log | head -30; exit 1; }
ICD=$(ls "$PREFIX"/share/vulkan/icd.d/asahi_icd.*.json)
VK_DRIVER_FILES="$ICD" vulkaninfo 2>/dev/null | grep -E "deviceName|driverInfo|shaderTileImageColorReadAccess" | sort -u
# The patch's check (test/tile-image.c): a tile image's read (VK_EXT_shader_tile_image), as metal2vulkan's framebuffer fetch
# is, compiles to a read of the tile at one sample and at four, for the formats macOS's surfaces take among others, and is
# refused where the formats are not known
glslangValidator -V "$HERE"/test/fullscreen.vert -o fullscreen.spv > /dev/null
glslangValidator -V "$HERE"/test/tile-image.frag -o tile-image.spv > /dev/null
glslangValidator -V -DSAMPLES "$HERE"/test/tile-image.frag -o tile-image-ms.spv > /dev/null
cc -O2 "$HERE"/test/tile-image.c -o tile-image -lvulkan
export MESA_SHADER_CACHE_DISABLE=1	# (a cached shader is not printed)
for fmt in 9 37 44 50 64 97 122; do
  for samples in 1 4; do
    VK_DRIVER_FILES="$ICD" FMT=$fmt SAMPLES=$samples AGX_MESA_DEBUG=shaders ./tile-image > tile.log 2>&1 &&
      grep -q ld_tile tile.log || { echo "format $fmt, $samples sample(s): no tile image read of the tile (tile.log)" >&2; exit 1; }
  done
done
VK_DRIVER_FILES="$ICD" ./tile-image library > library.log 2>&1 ||
  { echo "a tile image read without the formats was not refused (library.log)" >&2; exit 1; }
echo "installed: $ICD (tile image reads from the tile: checked)"
