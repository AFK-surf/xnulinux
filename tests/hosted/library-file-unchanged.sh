#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# A library whose pointer authentication instructions trapped: with soft_pac=1 its code is rewritten in memory
# (xnu-patches/0031), and its file must read as before. In the hosted macOS, with the Command Line Tools:
#
#   sh library-file-unchanged.sh
#
# Exit status 1: the file reads differently, its signature does not fit, or a copy of it does not run.
set -eu
dir=$(mktemp -d /tmp/library-file.XXXXXX)
trap 'rm -rf "$dir"' EXIT
cat > "$dir/lib.c" <<'C'
long value(long x) {
	__asm__(".arch_extension pauth\n\tpaciza %0\n\tautiza %0" : "+r"(x));
	return x;
}
C
cat > "$dir/main.c" <<'C'
#include <dlfcn.h>
#include <stdio.h>
int main(int argc, char **argv) {
	void *lib = argc > 1 ? dlopen(argv[1], RTLD_NOW) : 0;
	long (*value)(long) = lib ? (long (*)(long))dlsym(lib, "value") : 0;
	if (!value) return fprintf(stderr, "%s\n", dlerror()), 2;
	for (long i = 0; i < 100; i++) if (value(i) != i) return fprintf(stderr, "wrong value\n"), 1;
	return 0;
}
C
cc -arch arm64 -O1 -dynamiclib -o "$dir/lib.dylib" "$dir/lib.c"
cc -arch arm64 -O1 -o "$dir/main" "$dir/main.c"
before=$(shasum -a 256 < "$dir/lib.dylib")
fail=0
"$dir/main" "$dir/lib.dylib" && "$dir/main" "$dir/lib.dylib" || { echo "FAIL: the library"; fail=1; }
[ "$(shasum -a 256 < "$dir/lib.dylib")" = "$before" ] || { echo "FAIL: the file reads differently"; fail=1; }
codesign -v "$dir/lib.dylib" || { echo "FAIL: the signature"; fail=1; }
cp "$dir/lib.dylib" "$dir/copy.dylib"
"$dir/main" "$dir/copy.dylib" || { echo "FAIL: a copy of the library"; fail=1; }
[ $fail -eq 0 ] && echo "ok"
exit $fail
