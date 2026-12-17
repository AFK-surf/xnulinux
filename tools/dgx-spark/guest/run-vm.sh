#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# the xnulinux guest: arm64 Ubuntu under KVM, QEMU from a container (no QEMU on the host). ssh: 127.0.0.1:2222, key ~/xnuvm/vmkey
# CPUSET= pins it (on the GB10: 5-9,15-19, the X925 cores)
# VENUS=1 adds a virtual GPU on the host's NVIDIA GPU (image xnuvm-qemu-venus, from Dockerfile.venus; README.md)
V=~/xnuvm; MEM=${MEM:-24576}; CPUS=${CPUS:-10}
IMG=xnuvm-qemu MACH=virt FW=/usr/share/AAVMF/AAVMF_CODE.fd DEV=() GPU=(-display none)
if [ "${VENUS:-0}" = 1 ]; then
  # the firmware stays the one vars.fd was made for; each GPU client holds many open files
  IMG=xnuvm-qemu-venus MACH=virt-8.2 FW=/vm/AAVMF_CODE.fd DEV=(--device nvidia.com/gpu=all --ulimit nofile=1048576:1048576)
  GPU=(-device virtio-gpu-gl-pci,venus=on,blob=on,hostmem=16G -display egl-headless,rendernode=/dev/dri/renderD128)
  [ -f $V/AAVMF_CODE.fd ] || { echo "no $V/AAVMF_CODE.fd: copy it from the xnuvm-qemu image (tools/dgx-spark/README.md)" >&2; exit 1; }
fi
docker rm -f xnuvm >/dev/null 2>&1
docker run -d --name xnuvm "${DEV[@]}" --device /dev/kvm --group-add $(stat -c %g /dev/kvm) --network host ${CPUSET:+--cpuset-cpus "$CPUSET"} -v $V:/vm $IMG \
  qemu-system-aarch64 -machine $MACH,gic-version=host -accel kvm -cpu host -smp $CPUS -m $MEM \
  -drive if=pflash,format=raw,readonly=on,file=$FW -drive if=pflash,format=raw,file=/vm/vars.fd \
  -drive if=none,id=d0,file=/vm/disk.img,format=raw,cache=none,aio=native,discard=unmap -device virtio-blk-pci,drive=d0 \
  -drive if=none,id=cd,file=/vm/seed.iso,format=raw,readonly=on -device virtio-blk-pci,drive=cd \
  -drive if=none,id=mac,file=/vm/mac.img,format=raw,cache=none,aio=native,discard=unmap -device virtio-blk-pci,drive=mac,serial=macimg \
  -netdev user,id=n0,hostfwd=tcp:127.0.0.1:2222-:22 -device virtio-net-pci,netdev=n0 \
  -device virtio-rng-pci "${GPU[@]}" -serial file:/vm/console.log -monitor unix:/vm/mon.sock,server,nowait
