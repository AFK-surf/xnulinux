#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# fki's common core (../../fki_common.c, as it is) in user space with AddressSanitizer and
# UndefinedBehaviorSanitizer: lazy world-MM hooks, hardirq yield fast path, lockless net recv, and file helpers.
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
W=${W:-$D/build}; mkdir -p "$W/linux" "$W/asm"
for h in $(sed -n 's|^#include <linux/\(.*\)>.*|\1|p' "$D/../../fki_common.c"); do
	mkdir -p "$(dirname "$W/linux/$h")"
	echo '#include "host.h"' > "$W/linux/$h"
done
for h in $(sed -n 's|^#include <asm/\(.*\)>.*|\1|p' "$D/../../fki_common.c"); do
	mkdir -p "$(dirname "$W/asm/$h")"
	echo '#include "host.h"' > "$W/asm/$h"
done
${CC:-cc} -O1 -g -DCONFIG_ARM64 -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Wno-unused-parameter \
	-Wno-pointer-arith -I"$W" -I"$D" -I"$D/../.." "$D/test.c" -o "$W/commontest" > "$W/build.log" 2>&1 || { head -60 "$W/build.log"; exit 1; }
[ ! -s "$W/build.log" ] || { head -60 "$W/build.log"; exit 1; }
"$W/commontest"
