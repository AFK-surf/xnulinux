#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# A hosted XNU in QEMU, with Linux at EL1 and at EL2 (VHE): fki.ko and xnu.ko built against KDIR (a tree from
# build-kernel.sh), the kernel collection KC (kc-free.bin: no Apple binaries), and a GPT disk with one journaled HFS+
# partition whose /sbin/launchd is launchd.c. XNU boots from that disk and runs launchd at EL0, which prints EL0HELLO
# lines; each of them must appear at both exception levels when KC's kernel was built for the guest kernel's translation
# page size (XNU_PAGE), and xnu.ko must refuse it when it was not.
#   run-xnu.sh KDIR KC 4k|16k WORK [CPUS (1)]        (4k|16k: the XNU_PAGE KC was built with, 4096 or 16384)
# Needs clang, ld64.lld (LD64 to name it), mkfs.hfsplus, sgdisk and cpio. The init program is built with $CC (default cc).
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd); P=$(cd "$D/../.." && pwd)
K=$(cd "$1" && pwd); KC=$(cd "$(dirname "$2")" && pwd)/$(basename "$2"); KC_GRANULE=$3; W=$4; CPUS=${5:-1}
case $KC_GRANULE in 4k|16k) ;; *) echo "the collection's granule: 4k or 16k, not $KC_GRANULE" >&2; exit 1 ;; esac
LD64=${LD64:-$(command -v ld64.lld || ls /usr/lib/llvm-*/bin/ld64.lld 2>/dev/null | sort -V | tail -1)}
[ -x "$LD64" ] || { echo "no ld64.lld (LD64=)" >&2; exit 1; }
rm -rf "$W"; mkdir -p "$W/root/dev" "$W/root/proc" "$W/root/mnt" "$W/root/lib/firmware/xnu"
cp -r "$P/fki-ko" "$P/xnu-ko" "$P/xnu-patches" "$W/"
make -s -C "$K" M="$W/fki-ko" KBUILD_MODPOST_WARN=1 modules
make -s -C "$K" M="$W/xnu-ko" KBUILD_EXTRA_SYMBOLS="$W/fki-ko/Module.symvers" KBUILD_MODPOST_WARN=1 modules

# launchd: a static image (mkstatic.py) of ld64.lld's ad-hoc signed output
clang --target=arm64-apple-macos13 -O1 -ffreestanding -fno-stack-protector -fno-builtin -fPIC -c "$D/launchd.c" -o "$W/launchd.o"
"$LD64" -arch arm64 -platform_version macos 13.0 13.0 -pie -e _start -headerpad 0x400 -o "$W/launchd.dyn" "$W/launchd.o"
python3 "$D/mkstatic.py" "$W/launchd.dyn" "$W/root/launchd"

# the disk: GPT, one partition from sector 2048 to the end, HFS+ made on a file of exactly its size
uuid=$(tr a-z A-Z < /proc/sys/kernel/random/uuid)
truncate -s 64M "$W/root/disk.img"
sgdisk -o -n 1:2048:0 -t 1:af00 -c 1:smoke -u 1:"$uuid" "$W/root/disk.img" > /dev/null
last=$(sgdisk -i 1 "$W/root/disk.img" | awk '/^Last sector/ { print $3 }')
sectors=$((last - 2048 + 1))
truncate -s $((sectors * 512)) "$W/part.img"
mkfs.hfsplus -J -v smoke "$W/part.img" > /dev/null
dd if="$W/part.img" of="$W/root/disk.img" bs=512 seek=2048 conv=notrunc status=none

# QEMU's RAM starts at 0x40000000: Linux keeps 3 GiB (mem=3G), the 4 GiB above are fki's carve-out
xnu_args="mode=3 cpus=$CPUS ram_mb=3072 image=xnu/kc-free.bin disk=/disk.img root_uuid=$uuid boot_uuid=$uuid preboot_uuid=$uuid bootargs=\\\"amfi_get_out_of_my_way=1 -v\\\""
${CC:-cc} -O1 -static -nostdlib -ffreestanding -fno-stack-protector -fno-builtin -I"$D" \
  -DPART_OFF="(2048UL * 512)" -DPART_LEN="(${sectors}UL * 512)" -DFKI_ARGS="\"carve_base=0x100000000 carve_mb=4096\"" \
  -DXNU_ARGS="\"$xnu_args\"" -o "$W/root/init" "$D/init-xnu.c"
cp "$W/fki-ko/fki.ko" "$W/root/fki.ko"; cp "$W/xnu-ko/xnu.ko" "$W/root/xnu.ko"; cp "$KC" "$W/root/lib/firmware/xnu/kc-free.bin"
(cd "$W/root" && find . | cpio -o -H newc --quiet > "$W/initramfs.cpio")

host=4k; grep -q '^CONFIG_ARM64_16K_PAGES=y' "$K/.config" && host=16k
bad=0
for el in 1 2; do
  virt=off; [ $el = 2 ] && virt=on
  log="$W/el$el.log"
  timeout 1500 qemu-system-aarch64 -M virt,virtualization=$virt,gic-version=3 -cpu max,pauth-impdef=on -smp 4 -m 8G \
    -nographic -no-reboot -kernel "$K/arch/arm64/boot/Image" -initrd "$W/initramfs.cpio" \
    -append "console=ttyAMA0 loglevel=7 rdinit=/init mem=3G panic=1 arm64.nolva arm64.nomops nokaslr" < /dev/null |
    tr -d '\r' > "$log" || true
  grep -q "All CPU(s) started at EL$el" "$log" || { echo "EL$el: Linux did not start at EL$el"; bad=1; continue; }
  if [ $host != "$KC_GRANULE" ]; then
    if grep -q "xnu: is not the host's" "$log" && grep -q '^INIT: xnu.ko = -95$' "$log"; then
      echo "EL$el: xnu.ko refused a $KC_GRANULE kernel on a $host host, as it must"
    else
      echo "EL$el: xnu.ko did not refuse a $KC_GRANULE kernel on a $host host"; bad=1
    fi
    continue
  fi
  for l in "hello from XNU user space" "getpid() = 1" "child after fork" "parent reaped child; halting"; do
    if grep -qF "EL0HELLO: $l" "$log"; then echo "EL$el $CPUS CPU(s): $l"; else echo "EL$el $CPUS CPU(s): MISSING: $l"; bad=1; fi
  done
  grep -E "^fki: xnu: monitor" "$log" | tail -1 | grep -oE "el0exc=[0-9]+ kfaults=[0-9]+" | sed "s/^/  EL$el /" || true
  ! grep -q 'Internal error: Oops' "$log" || { echo "EL$el: kernel oops"; grep -A20 'Internal error: Oops' "$log" | head -30; bad=1; }
done
exit $bad
