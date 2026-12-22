#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Build fki.ko and the x86_64 smoke test against the host's kernel in a scratch copy and run them in a throwaway
# QEMU/KVM guest of that same kernel: the test takes over interrupts and page-table entries, so it never loads on the
# machine it is built on. Needs qemu-system-x86_64 and busybox-static. Root is asked for (SUDO, default sudo) only where the
# user has no access: /dev/kvm, and the host's kernel image (VMLINUZ=<a readable copy of /boot/vmlinuz-$(uname -r)>).
# QEMU_CPU and QEMU_ACCEL choose the CPU: QEMU_ACCEL=tcg QEMU_CPU=max,la57=on is one with 5-level paging.
# Usage: bash run.sh [workdir]   (default: a fresh directory under $TMPDIR). Fails unless the
# guest log has "x86probe: pass" and no "FAIL".
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$D/../../.." && pwd)
W=${1:-$(mktemp -d)}
K=$(uname -r)
B=/lib/modules/$K/build
S=$W/src
rm -rf "$S"; mkdir -p "$S/fki-ko/test/x86probe"
git -C "$R" ls-files -z --cached --others --exclude-standard fki-ko | grep -zv -E '/test/|\.ko$|\.o$' | (cd "$R" && xargs -0 cp --parents -t "$S")
cp "$D/main.c" "$D/Makefile" "$S/fki-ko/test/x86probe/"
make -C "$B" M="$S/fki-ko" modules >/dev/null
make -C "$B" M="$S/fki-ko/test/x86probe" KBUILD_EXTRA_SYMBOLS="$S/fki-ko/Module.symvers" modules >/dev/null
I=$W/initramfs
rm -rf "$I"; mkdir -p "$I"/{bin,dev,proc,sys,mod}
cp "$(command -v busybox)" "$I/bin/busybox"
for c in sh mount insmod rmmod dmesg poweroff; do ln -s busybox "$I/bin/$c"; done
cp "$S/fki-ko/fki.ko" "$S/fki-ko/test/x86probe/x86probe.ko" "$I/mod/"
cat > "$I/init" <<'INIT'
#!/bin/sh
mount -t proc none /proc; mount -t sysfs none /sys; mount -t devtmpfs none /dev
insmod /mod/fki.ko && insmod /mod/x86probe.ko
dmesg | grep -E 'x86probe:'
rmmod x86probe; echo "x86probe rmmod rc=$?"
poweroff -f
INIT
chmod +x "$I/init"
(cd "$I" && find . | cpio -o -H newc --quiet | gzip) > "$W/initramfs.gz"
if [ -n "${VMLINUZ:-}" ]; then cp "$VMLINUZ" "$W/vmlinuz"; else
	${SUDO:-sudo} cp "/boot/vmlinuz-$K" "$W/vmlinuz" && ${SUDO:-sudo} chmod a+r "$W/vmlinuz"
fi
AS_KVM=; [ -r /dev/kvm ] && [ -w /dev/kvm ] || AS_KVM=${SUDO:-sudo}
$AS_KVM timeout 120 qemu-system-x86_64 -accel "${QEMU_ACCEL:-kvm}" -cpu "${QEMU_CPU:-host}" -smp 2 -m 1024 -nographic -no-reboot \
	-kernel "$W/vmlinuz" -initrd "$W/initramfs.gz" -append "console=ttyS0 panic=-1 loglevel=4" | tee "$W/guest.log"
grep -q 'x86probe: pass' "$W/guest.log" && ! grep -q 'x86probe: FAIL' "$W/guest.log" && grep -q 'x86probe rmmod rc=0' "$W/guest.log"
