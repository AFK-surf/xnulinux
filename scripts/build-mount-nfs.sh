#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Build tools/puredarwin/mount_nfs.c as an arm64 Darwin Mach-O executable for PureDarwin disks
# (scripts/mk-puredarwin-disk.sh). On macOS, uses the host clang natively; on Linux, cross-compiles
# with clang + ld64.lld against tools/puredarwin/libSystem.tbd (zero Apple SDK or binary inputs).
#   scripts/build-mount-nfs.sh OUT
set -euo pipefail
[ $# -eq 1 ] || { echo "usage: $0 OUT" >&2; exit 2; }
OUT=$1
REPO=$(cd "$(dirname "$0")/.." && pwd)
SRC="$REPO/tools/puredarwin/mount_nfs.c"
TBD="$REPO/tools/puredarwin/libSystem.tbd"

mkdir -p "$(dirname "$OUT")"

if [ "$(uname -s)" = Darwin ]; then
  CC=${CC:-clang}
  "$CC" -arch arm64 -mmacosx-version-min=15.0 -O2 -std=c11 -Wall -Wextra -Werror "$SRC" -o "$OUT"
  exit 0
fi

find_tool() {
  local name
  for name in "$@"; do
    if command -v "$name" >/dev/null 2>&1; then
      command -v "$name"
      return 0
    fi
  done
  return 1
}

CC=${CC:-$(find_tool clang-21 clang-20 clang-19 clang-18 clang \
  /usr/lib/llvm-21/bin/clang /usr/lib/llvm-20/bin/clang /usr/lib/llvm-19/bin/clang /usr/lib/llvm-18/bin/clang || true)}
LD64=${LD64:-$(find_tool ld64.lld-21 ld64.lld-20 ld64.lld-19 ld64.lld-18 ld64.lld \
  /usr/lib/llvm-21/bin/ld64.lld /usr/lib/llvm-20/bin/ld64.lld /usr/lib/llvm-19/bin/ld64.lld /usr/lib/llvm-18/bin/ld64.lld || true)}
LLD_FLAVOR=()
if [ -z "$LD64" ]; then
  LD64=$(find_tool lld-21 lld-20 lld-19 lld-18 lld || true)
  [ -n "$LD64" ] && LLD_FLAVOR=(-flavor darwin)
fi
if [ -z "$CC" ]; then
  echo "build-mount-nfs.sh: clang not found (install clang and lld, or pass MOUNT_NFS=<path>)" >&2
  exit 1
fi
if [ -z "$LD64" ]; then
  echo "build-mount-nfs.sh: ld64.lld / lld not found (install lld, or pass MOUNT_NFS=<path>)" >&2
  exit 1
fi

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
"$CC" --target=arm64-apple-macos15.0 -ffreestanding -DMOUNT_NFS_CROSS_DARWIN -fno-stack-protector \
  -O2 -std=c11 -Wall -Wextra -Werror -c "$SRC" -o "$TMP/mount_nfs.o"
"$LD64" "${LLD_FLAVOR[@]}" -arch arm64 -platform_version macos 15.0 15.0 -o "$OUT" "$TMP/mount_nfs.o" "$TBD"
