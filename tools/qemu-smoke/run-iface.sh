#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# fki-ko/test/iface in QEMU, with Linux at EL1 and at EL2 (VHE): build fki.ko and the test module against KDIR (a tree
# from build-kernel.sh), boot that kernel twice with an initramfs whose PID 1 (init-iface.c) loads them, and judge
# each group's verdict line.
#   run-iface.sh KDIR WORK
# The init program is built with $CC (default cc; set it to a cross compiler on a host that is not arm64).
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd); P=$(cd "$D/../.." && pwd)
K=$(cd "$1" && pwd); W=$2
GROUPS_RUN=(enter cpus mem window fault undef)
rm -rf "$W"; mkdir -p "$W/iface/fki-ko" "$W/root/dev" "$W/root/proc"
cp -r "$P/fki-ko" "$W/"
cp "$P"/fki-ko/test/iface/{main.c,asm.S,Makefile} "$W/iface/"; cp "$P/fki-ko/fki.h" "$W/iface/fki-ko/"
make -s -C "$K" M="$W/fki-ko" KBUILD_MODPOST_WARN=1 modules
make -s -C "$K" M="$W/iface" KBUILD_EXTRA_SYMBOLS="$W/fki-ko/Module.symvers" KBUILD_MODPOST_WARN=1 modules
list=$(printf '"t=%s",' "${GROUPS_RUN[@]}")
${CC:-cc} -O1 -static -nostdlib -ffreestanding -fno-stack-protector -fno-builtin -DGROUPS="${list%,}" -I"$D" \
  -o "$W/root/init" "$D/init-iface.c"
cp "$W/fki-ko/fki.ko" "$W/iface/ifacetest.ko" "$W/root/"
(cd "$W/root" && find . | cpio -o -H newc --quiet > "$W/initramfs.cpio")

bad=0
for el in 1 2; do
  virt=off; [ $el = 2 ] && virt=on
  log="$W/el$el.log"
  # -cpu max: PAC (pauth-impdef: QEMU's fast algorithm); arm64.nolva: fki refuses LPA2; arm64.nomops: QEMU 8.2's MOPS
  # memset faults in load_module at any exception level
  timeout 900 qemu-system-aarch64 -M virt,virtualization=$virt,gic-version=3 -cpu max,pauth-impdef=on -smp 4 -m 2G \
    -nographic -no-reboot -kernel "$K/arch/arm64/boot/Image" -initrd "$W/initramfs.cpio" \
    -append "console=ttyAMA0 loglevel=8 rdinit=/init cma=128M panic=1 arm64.nolva arm64.nomops" < /dev/null |
    tr -d '\r' > "$log" || true
  grep -q "All CPU(s) started at EL$el" "$log" || { echo "EL$el: Linux did not start at EL$el"; bad=1; continue; }
  for g in "${GROUPS_RUN[@]}"; do
    v=$(grep -E "^ifacetest: $g: (ok|FAIL)$" "$log" | awk '{ print $3 }' || true)
    if [ "$v" = ok ]; then
      echo "EL$el $g: ok"
    else
      echo "EL$el $g: ${v:-no verdict}"; bad=1
    fi
  done
  grep -E '^ifacetest: (FAIL|L1\[)' "$log" | sed "s/^/  EL$el /" || true
  ! grep -q 'Internal error: Oops' "$log" || { echo "EL$el: kernel oops"; grep -A20 'Internal error: Oops' "$log" | head -30; bad=1; }
done
exit $bad
