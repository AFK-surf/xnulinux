#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# fki's host-call dma-buf export and pinning paths (../../fki_hostcall.c, as it is) in user space,
# with AddressSanitizer and UndefinedBehaviorSanitizer. Any host, gcc or clang (CC).
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
W=${W:-$D/build}; mkdir -p "$W/linux" "$W/uapi/linux"
for h in $(sed -n 's|^#include <linux/\(.*\)>.*|\1|p' "$D/../../fki_hostcall.c"); do echo '#include "host.h"' > "$W/linux/$h"; done
for h in $(sed -n 's|^#include <uapi/linux/\(.*\)>.*|\1|p' "$D/../../fki_hostcall.c"); do echo '#include "host.h"' > "$W/uapi/linux/$h"; done
${CC:-cc} -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Wno-unused-parameter \
	-Wno-sign-compare -Wno-pointer-arith -I"$W" -I"$D" -I"$D/../.." "$D/test.c" -o "$W/dmabuftest" > "$W/build.log" 2>&1 || { head -60 "$W/build.log"; exit 1; }
[ ! -s "$W/build.log" ] || { head -60 "$W/build.log"; exit 1; }
"$W/dmabuftest"
