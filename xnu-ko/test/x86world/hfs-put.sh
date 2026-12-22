#!/bin/bash
# SPDX-License-Identifier: APSL-2.0
# Put files on the HFS+ volume of a disk image (its first partition, or the whole image), in place, without root: a throwaway QEMU guest of the host's
# kernel mounts it (force: a journaled volume is written without its journal) and copies them.
#
#   bash hfs-put.sh <disk.img> [--tar <file.tar>] <host-file>:</path/in/volume> ... </directory/> ...
#
# --tar unpacks a tar at the volume's root first, with its owners and modes.
# Files get mode 755 and root's ownership. An argument that ends in / is a directory to make. VMLINUZ: as in run-vm.sh.
set -euo pipefail
[ $# -ge 2 ] || { echo "usage: hfs-put.sh <disk.img> [--tar <file.tar>] <host-file>:</path> ... </directory/> ..." >&2; exit 2; }
DISK=$1; shift
TAR=(); [ "$1" != --tar ] || { TAR=(-drive "file=$2,format=raw,if=virtio,readonly=on"); shift 2; }
K=$(uname -r)
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
I=$W/i; mkdir -p "$I"/{bin,dev,proc,put,mnt}
cp "$(command -v busybox)" "$I/bin/busybox"
for m in nls/nls_utf8 hfsplus/hfsplus; do
	M=/lib/modules/$K/kernel/fs/$m.ko
	if [ -e "$M" ]; then cp "$M" "$I/"; else zstd -qdc "$M.zst" > "$I/${m#*/}.ko"; fi
done
{
	echo '#!/bin/busybox sh'
	echo 'set -e; b=/bin/busybox; $b mount -t devtmpfs none /dev; $b insmod /nls_utf8.ko; $b insmod /hfsplus.ko; v=/dev/vda1; [ -e $v ] || v=/dev/vda; $b mount -t hfsplus -o rw,force $v /mnt'
	[ ${#TAR[@]} = 0 ] || echo '$b tar -x -p -f /dev/vdb -C /mnt; $b chown 0:0 /mnt; $b chmod 755 /mnt'
	n=0
	for a in "$@"; do
		case $a in
		*:/*) n=$((n + 1)); cp "${a%%:/*}" "$I/put/$n"; p=/mnt/${a#*:/}
			printf '$b mkdir -p "%s"; $b cp /put/%s "%s"; $b chmod 755 "%s"\n' "$(dirname "$p")" "$n" "$p" "$p";;
		/*/) printf '$b mkdir -p "/mnt%s"\n' "$a";;
		*) echo "hfs-put: $a is neither <file>:</path> nor </directory/>" >&2; exit 2;;
		esac
	done
	echo '$b sync; $b umount /mnt; echo hfs-put: done; $b poweroff -f'
} > "$I/init"
chmod +x "$I/init"
(cd "$I" && find . | cpio -o -H newc --quiet | gzip -1) > "$W/initramfs.gz"
if [ -r "${VMLINUZ:=/boot/vmlinuz-$K}" ]; then cp "$VMLINUZ" "$W/vmlinuz"; else ${SUDO:-sudo} cat "$VMLINUZ" > "$W/vmlinuz"; fi
AS_KVM=; [ -r /dev/kvm ] && [ -w /dev/kvm ] || AS_KVM=${SUDO:-sudo}
$AS_KVM timeout 600 qemu-system-x86_64 -enable-kvm -cpu host -m 1024 -nographic -no-reboot -drive "file=$DISK,format=raw,if=virtio" "${TAR[@]}" \
	-kernel "$W/vmlinuz" -initrd "$W/initramfs.gz" -append "console=ttyS0 panic=-1 loglevel=4" </dev/null > "$W/log" 2>&1 || true
grep -q 'hfs-put: done' "$W/log" || { echo "hfs-put: the guest failed:" >&2; sed '/Kernel panic/q' "$W/log" | tail -20 >&2; exit 1; }
