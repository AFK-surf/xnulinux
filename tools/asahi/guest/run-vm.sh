#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# On an Asahi Linux host (an Apple Silicon Mac, on which the hosted system itself has not run: tools/asahi/README.md):
# the xnulinux guest, arm64 Ubuntu with 4K pages under KVM, on the host's own QEMU and firmware (Fedora:
# qemu-system-aarch64, edk2-aarch64). ssh: 127.0.0.1:2222, key ~/xnuvm/vmkey (tools/dgx-spark/guest/vm.sh).
# CPUSET pins QEMU to host cores of one kind, so that every guest CPU is the same core (on an M1 Pro: 2-7, Firestorm).
# The balloon device is there for free page reporting only: memory the guest's Linux frees goes back to the host, which
# on a 16 GB Mac has little to spare (the guest's page cache after a build of XNU held 6.6 GB of it).
set -euo pipefail
V=~/xnuvm; MEM=${MEM:-10240}; CPUS=${CPUS:-6}
: "${CPUSET:?the host CPUs the guest runs on, cores of one kind (on an M1 Pro: CPUSET=2-7)}"
F=/usr/share/edk2/aarch64
# the hosted system's disk, once there is one (scripts/mk-macvm-disk.sh's mac.img): the guest's
# /dev/disk/by-id/virtio-macimg, which is xnulinux-boot.sh's DISK. Through the host's page cache, not cache=none as
# the guest's own disk: the Mac's NVMe has 4096-byte sectors, direct I/O then needs an image of whole 4096-byte blocks,
# and a 50 GB disk of tart's is 50000000000 bytes, which is not (QEMU: "Image size is not a multiple of request
# alignment"). Its size stays as it is: the backup partition table is in its last 512-byte sector.
MAC=()
[ ! -e $V/mac.img ] || MAC=(-drive if=none,id=mac,file=$V/mac.img,format=raw,discard=unmap
  -device virtio-blk-pci,drive=mac,serial=macimg)
# KERNEL, with APPEND its command line: another kernel than the disk's own, on the disk's root. The host's own
# (/boot/vmlinuz-$(uname -r)) gives a guest with the host's 16K pages; its modules then go in the guest's /lib/modules.
KERN=()
[ -z "${KERNEL:-}" ] || KERN=(-kernel "$KERNEL" -append "${APPEND:?the command line of KERNEL, as /proc/cmdline in the guest has it}")
if [ -e $V/qemu.pid ] && kill -0 "$(cat $V/qemu.pid)" 2>/dev/null; then
  echo "the guest is running (QEMU pid $(cat $V/qemu.pid)): stop it first" >&2; exit 1
fi
taskset -c "$CPUSET" qemu-system-aarch64 -machine virt,gic-version=host -accel kvm -cpu host -smp "$CPUS" -m "$MEM" \
  -drive if=pflash,format=raw,readonly=on,file=$F/QEMU_EFI-pflash.raw -drive if=pflash,format=raw,file=$V/vars.fd \
  -drive if=none,id=d0,file=$V/disk.img,format=raw,cache=none,aio=native,discard=unmap -device virtio-blk-pci,drive=d0 \
  -drive if=none,id=cd,file=$V/seed.iso,format=raw,readonly=on -device virtio-blk-pci,drive=cd "${MAC[@]}" "${KERN[@]}" \
  -netdev user,id=n0,hostfwd=tcp:127.0.0.1:2222-:22 -device virtio-net-pci,netdev=n0 \
  -device virtio-rng-pci -device virtio-balloon-pci,free-page-reporting=on \
  -display none -serial file:$V/console.log -monitor unix:$V/mon.sock,server,nowait \
  -daemonize -pidfile $V/qemu.pid
echo "guest started: QEMU pid $(cat $V/qemu.pid), console $V/console.log"
