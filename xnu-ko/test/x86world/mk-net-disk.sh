#!/bin/bash
# SPDX-License-Identifier: APSL-2.0
# A copy of a PureDarwin system disk with ifcfg (ifcfg.c) in /usr/local/bin, for run-vm.sh's NET=1 test: that root has no
# ifconfig. The original is never touched.
#
#   bash mk-net-disk.sh <pd-disk.img> <out.img> <x86-work-dir>      (the work directory of scripts/x86-xnu-build.sh: its SDK)
#
# Needs clang and lld (LLVM 21) and what hfs-put.sh needs.
set -euo pipefail
[ $# = 3 ] || { echo "usage: mk-net-disk.sh <pd-disk.img> <out.img> <x86-work-dir>" >&2; exit 2; }
SRC=$1 OUT=$2 X=$3
D=$(cd "$(dirname "$0")" && pwd)
SDK=$X/dvm/toolchains/sdks/MacOSX26.1.sdk
[ -e "$SDK/usr/lib/libSystem.tbd" ] || { echo "mk-net-disk: no SDK at $SDK" >&2; exit 1; }
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
/usr/lib/llvm-21/bin/clang -target x86_64-apple-macos12 -isysroot "$SDK" -fuse-ld=lld -Wl,-platform_version,macos,12.0,26.1 \
	-o "$W/ifcfg" "$D/ifcfg.c"
cp "$SRC" "$OUT"
bash "$D/hfs-put.sh" "$OUT" "$W/ifcfg:/usr/local/bin/ifcfg"
echo "mk-net-disk: $OUT has /usr/local/bin/ifcfg"
