#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# What the Makefile promises about the virglrenderer backend, on a copy of it with empty sources and a compiler that only
# writes down how it was called (so this runs with or without virglrenderer installed): gpu/xnu-drm/test/make.sh
set -euo pipefail
cd "$(dirname "$0")/.."; T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
cp Makefile "$T/"; touch -t 201901010000 "$T/xnudrmd.c" "$T/xnudrmd_virgl.c" "$T/xnudrm_proto.h" "$T/xnudrmd.h"
printf '#!/bin/sh\nargs="$*"; while [ $# -gt 1 ]; do [ "$1" = -o ] && out=$2; shift; done; echo "$args" > "$out"; echo "$args" >> calls\n' > "$T/cc"; chmod +x "$T/cc"
mk() { make -s -C "$T" CC="$T/cc" "$@" 2>/dev/null; }	# (2>: pkg-config's complaint where VIRGL=1 is said and there is no virglrenderer)
calls() { wc -l < "$T/calls" | tr -d ' '; }
later() { touch -t 202001010000 "$T/xnudrmd" "$T/.virgl"; }	# rewind built outputs to a fixed past mtime (no sleep)
fail() { echo "FAIL $1: xnudrmd was built with: $(cat "$T/xnudrmd" 2>/dev/null)"; exit 1; }
mk VIRGL=0; ! grep -q xnudrmd_virgl.c "$T/xnudrmd" || fail "without virglrenderer: no backend"
later; mk VIRGL=1; grep -q -e '-DXNUDRM_VIRGL.* xnudrmd_virgl.c' "$T/xnudrmd" || fail "virglrenderer installed after a first build: xnudrmd is built again, with the backend"
later; n=$(calls); mk VIRGL=1; [ "$(calls)" = "$n" ] || fail "nothing changed: nothing is built"
later; mk VIRGL=0; ! grep -q xnudrmd_virgl.c "$T/xnudrmd" || fail "and gone again: built again, without it"
mk clean; mk VIRGL=1 CFLAGS=-O0; grep -q -e '-O0 .*-DXNUDRM_VIRGL.* xnudrmd_virgl.c' "$T/xnudrmd" || fail "CFLAGS on the command line keeps the backend's flags"

# Stand-in pkg-config that only searches PKG_CONFIG_PATH and PKG_CONFIG_LIBDIR
# (like distros that omit /usr/local/lib{,64}/pkgconfig from their default search path).
cat > "$T/pc" <<'EOF'
#!/bin/sh
mode=$1; pkg=$2; found=
search="${PKG_CONFIG_PATH:-}${PKG_CONFIG_PATH:+:}${PKG_CONFIG_LIBDIR:-}"
IFS=:
for d in $search; do
  [ -n "$d" ] && [ -f "$d/$pkg.pc" ] && { found="$d/$pkg.pc"; break; }
done
[ -n "$found" ] || exit 1
case "$mode" in
  --exists) exit 0 ;;
  --cflags) awk -F': ' '/^Cflags:/{print $2}' "$found" ;;
  --libs) awk -F': ' '/^Libs:/{print $2}' "$found" ;;
  --variable=libdir)
    d=$(awk -F'=' '/^libdir=/{print $2}' "$found")
    [ -n "$d" ] && printf '%s%s\n' "${PKG_CONFIG_SYSROOT_DIR%/}" "$d"
    ;;
esac
EOF
chmod +x "$T/pc"
mkdir -p "$T/empty-pc" "$T/local-pc" "$T/override-pc"
printf 'libdir=/local/lib\nCflags: -I/local/include\nLibs: -L/local/lib -lvirglrenderer\n' > "$T/local-pc/virglrenderer.pc"
printf 'libdir=/override/lib\nCflags: -I/override/include\nLibs: -L/override/lib -lvirglrenderer\n' > "$T/override-pc/virglrenderer.pc"

mk clean; PKG_CONFIG_PATH= PKG_CONFIG_LIBDIR= PKG_CONFIG_SYSROOT_DIR= mk PKG_CONFIG="$T/pc" PKG_CONFIG_LOCAL="$T/empty-pc"
! grep -q xnudrmd_virgl.c "$T/xnudrmd" || fail "auto-detect without virglrenderer: no backend"
later; PKG_CONFIG_PATH= PKG_CONFIG_LIBDIR= PKG_CONFIG_SYSROOT_DIR= mk PKG_CONFIG="$T/pc" PKG_CONFIG_LOCAL="$T/local-pc"
grep -q -e '-DXNUDRM_VIRGL -I/local/include.* xnudrmd_virgl.c -L/local/lib -lvirglrenderer -Wl,-rpath,/local/lib' "$T/xnudrmd" \
  || fail "auto-detect finds virglrenderer in /usr/local pkgconfig path and embeds rpath"
later; PKG_CONFIG_PATH="$T/override-pc" PKG_CONFIG_LIBDIR= PKG_CONFIG_SYSROOT_DIR= mk PKG_CONFIG="$T/pc" PKG_CONFIG_LOCAL="$T/local-pc"
grep -q -e '-DXNUDRM_VIRGL -I/override/include.* xnudrmd_virgl.c -L/override/lib -lvirglrenderer -Wl,-rpath,/override/lib' "$T/xnudrmd" \
  || fail "switching PKG_CONFIG_PATH takes precedence over /usr/local fallback and rebuilds without clean"
later; PKG_CONFIG_PATH= PKG_CONFIG_LIBDIR="$T/empty-pc" PKG_CONFIG_SYSROOT_DIR= mk PKG_CONFIG="$T/pc" PKG_CONFIG_LOCAL="$T/local-pc"
! grep -q xnudrmd_virgl.c "$T/xnudrmd" || fail "PKG_CONFIG_LIBDIR skips host /usr/local fallback when cross-compiling"
later; PKG_CONFIG_PATH= PKG_CONFIG_LIBDIR= PKG_CONFIG_SYSROOT_DIR="$T/sysroot" mk PKG_CONFIG="$T/pc" PKG_CONFIG_LOCAL="$T/local-pc"
! grep -q xnudrmd_virgl.c "$T/xnudrmd" || fail "PKG_CONFIG_SYSROOT_DIR skips host /usr/local fallback when cross-compiling"
later; PKG_CONFIG_PATH= PKG_CONFIG_LIBDIR="$T/override-pc" PKG_CONFIG_SYSROOT_DIR="$T/sysroot" mk PKG_CONFIG="$T/pc" PKG_CONFIG_LOCAL="$T/local-pc"
grep -q -e '-Wl,-rpath,/override/lib' "$T/xnudrmd" && ! grep -q -F "$T/sysroot" "$T/xnudrmd" \
  || fail "PKG_CONFIG_SYSROOT_DIR is stripped from rpath when cross-compiling"
mk clean; PKG_CONFIG_PATH= PKG_CONFIG_LIBDIR="$T/override-pc" PKG_CONFIG_SYSROOT_DIR="$T/sysroot/" mk PKG_CONFIG="$T/pc" PKG_CONFIG_LOCAL="$T/local-pc"
grep -q -e '-Wl,-rpath,/override/lib' "$T/xnudrmd" && ! grep -q -F "$T/sysroot" "$T/xnudrmd" \
  || fail "trailing-slash PKG_CONFIG_SYSROOT_DIR is stripped from rpath when cross-compiling"

echo "xnu-drm Makefile: pass"
