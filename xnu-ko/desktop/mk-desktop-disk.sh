#!/bin/bash
# SPDX-License-Identifier: APSL-2.0
# A copy of a PureDarwin system disk with the desktop (desktop.c) in /usr/local/bin. The original is never touched.
#
#   bash mk-desktop-disk.sh <pd-disk.img> <out.img> <x86-work-dir>      (the work directory of scripts/x86-xnu-build.sh: its SDK)
#
# Needs clang and lld (LLVM 21) and what hfs-put.sh needs.
set -euo pipefail
[ $# = 3 ] || { echo "usage: mk-desktop-disk.sh <pd-disk.img> <out.img> <x86-work-dir>" >&2; exit 2; }
SRC=$1 OUT=$2 X=$3
D=$(cd "$(dirname "$0")" && pwd)
SDK=$X/dvm/toolchains/sdks/MacOSX26.1.sdk
[ -e "$SDK/usr/lib/libSystem.tbd" ] || { echo "mk-desktop-disk: no SDK at $SDK" >&2; exit 1; }
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
/usr/lib/llvm-21/bin/clang -target x86_64-apple-macos12 -isysroot "$SDK" -fuse-ld=lld -Wl,-platform_version,macos,12.0,26.1 \
	-Wall -o "$W/desktop" "$D/desktop.c"
cp "$SRC" "$OUT"
bash "$D/../test/x86world/hfs-put.sh" "$OUT" "$W/desktop:/usr/local/bin/desktop"
echo "mk-desktop-disk: $OUT has /usr/local/bin/desktop"
