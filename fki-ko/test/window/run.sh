#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Test the top foreign window implementation in ../../fki_arm64.c in user space
# with AddressSanitizer and UndefinedBehaviorSanitizer.
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
W=${W:-$D/build}; mkdir -p "$W"
sed -n '/^\/\* ---- top foreign window ---- \*\/$/,/^\/\* ---- Linux-compliant alternate stack/p' \
	"$D/../../fki_arm64.c" | sed '$d' > "$W/window_impl.c"
[ -s "$W/window_impl.c" ] || { echo "failed to extract window section from fki_arm64.c"; exit 1; }
${CC:-cc} -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Wno-unused-parameter \
	-I"$W" -I"$D" -I"$D/../.." "$D/test.c" -o "$W/wintest" > "$W/build.log" 2>&1 || { head -60 "$W/build.log"; exit 1; }
[ ! -s "$W/build.log" ] || { head -60 "$W/build.log"; exit 1; }
"$W/wintest"
