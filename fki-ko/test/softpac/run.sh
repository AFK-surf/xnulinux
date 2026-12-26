#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Test fki_arm64.c's soft_pac emulation, user-page rewrite, kernel text rewrite, and die() trap handling
# in user space with AddressSanitizer and UndefinedBehaviorSanitizer.
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
W=${W:-$D/build}; mkdir -p "$W"
{
	sed -n '/^static bool soft_pac;$/,/^EXPORT_SYMBOL(fki_caps);$/p' "$D/../../fki_arm64.c"
	echo 'static DEFINE_PER_CPU(struct fki_pac_keys, fki_soft_keys);'
	sed -n '/^static int fki_pac_execute(/,/^EXPORT_SYMBOL(fki_pac_emulate_user);$/p' "$D/../../fki_arm64.c"
	sed -n '/^static unsigned long fki_fault_lo, fki_fault_hi;$/,/^EXPORT_SYMBOL(fki_fault_unregister);$/p' "$D/../../fki_arm64.c"
} > "$W/softpac_impl.c"
[ -s "$W/softpac_impl.c" ] || { echo "failed to extract soft_pac sections from fki_arm64.c"; exit 1; }
${CC:-cc} -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Wno-unused-parameter \
	-Wno-sign-compare -I"$W" -I"$D" -I"$D/../.." "$D/test.c" -o "$W/softpactest" > "$W/build.log" 2>&1 || { head -60 "$W/build.log"; exit 1; }
[ ! -s "$W/build.log" ] || { head -60 "$W/build.log"; exit 1; }
"$W/softpactest"
