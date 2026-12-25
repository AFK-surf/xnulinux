#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# A hosted XNU on the Asahi host itself with no Apple binary: the collection without Apple's kexts (kc-free.bin, built
# for 16 KiB pages: .github/workflows/qemu-smoke.yml's kc-free-16k artifact, or scripts/free-kc) and a 64 MiB GPT disk
# with one journaled HFS+ volume whose only program is /sbin/launchd, tools/qemu-smoke/launchd.c. XNU boots from it and
# runs launchd at EL0, which writes EL0HELLO lines to the hosted console (fki: darwin console: in the kernel log),
# forks, reaps its child and halts the hosted system. tools/qemu-smoke/run-xnu.sh is the same in QEMU.
# Two halves, for a host whose compilers are in a container that may not load modules (fki-ko/test/iface/run.sh):
#   smoke.sh build KDIR KC OUT    where the kernel tree and the compilers are: fki.ko and xnu.ko against KDIR, launchd,
#                                 the disk; KC copied in. Needs make, cc, clang, ld64.lld, python3, sgdisk, mkfs.hfsplus
#                                 and modinfo (Fedora: gdisk, hfsplus-tools, lld, kmod).
#                                 HFSPLUS_SRC: fs/hfsplus of the kernel's own version, built into hfsplus.ko for a
#                                 kernel without it (RHEL's: no CONFIG_HFSPLUS_FS); the run loads it for the copy.
#   sudo smoke.sh run OUT         on the host, as root: launchd onto the disk (the host kernel's hfsplus), both modules
#                                 loaded, XNU booted, its EL0HELLO lines waited for, both modules unloaded.
#     CPUS (1), CPU_LIST (8,9: an M2 Pro's last two performance cores), RAM_MB (2048: asked of Linux in one piece),
#     TIMEOUT (300 s for the four lines)
# Exit status 0: all four lines; 1: not; 2: could not run.
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd); P=$(cd "$D/../../.." && pwd); Q=$P/tools/qemu-smoke
HELLO=("hello from XNU user space" "getpid() = 1" "child after fork" "parent reaped child; halting")

build() {
  local K=$1 KC=$2 O=$3 uuid last sectors
  [ -f "$K/Makefile" ] || { echo "$K: no kernel tree" >&2; exit 2; }
  [ -f "$KC" ] || { echo "$KC: no collection" >&2; exit 2; }
  LD64=${LD64:-$(command -v ld64.lld || true)}
  [ -n "$LD64" ] || { echo "no ld64.lld (LD64=; Fedora: lld)" >&2; exit 2; }
  mkdir -p "$O/fw/xnu"; W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
  cp -r "$P/fki-ko" "$P/xnu-ko" "$P/xnu-patches" "$W/"
  make -s -C "$K" M="$W/fki-ko" modules
  make -s -C "$K" M="$W/xnu-ko" KBUILD_EXTRA_SYMBOLS="$W/fki-ko/Module.symvers" modules
  cp "$W/fki-ko/fki.ko" "$W/xnu-ko/xnu.ko" "$O/"
  if [ -n "${HFSPLUS_SRC:-}" ]; then
    [ -f "$HFSPLUS_SRC/super.c" ] || { echo "HFSPLUS_SRC=$HFSPLUS_SRC: no fs/hfsplus there" >&2; exit 2; }
    cp -r "$HFSPLUS_SRC" "$W/hfsplus"
    make -s -C "$K" M="$W/hfsplus" CONFIG_HFSPLUS_FS=m modules
    cp "$W/hfsplus/hfsplus.ko" "$O/"
  else
    rm -f "$O/hfsplus.ko"
  fi
  cp "$KC" "$O/fw/xnu/kc-free.bin"
  # launchd: a static image (mkstatic.py) of ld64.lld's ad-hoc signed output
  clang --target=arm64-apple-macos13 -O1 -ffreestanding -fno-stack-protector -fno-builtin -fPIC -c "$Q/launchd.c" -o "$W/launchd.o"
  "$LD64" -arch arm64 -platform_version macos 13.0 13.0 -pie -e _start -headerpad 0x400 -o "$W/launchd.dyn" "$W/launchd.o"
  python3 "$Q/mkstatic.py" "$W/launchd.dyn" "$O/launchd"
  # the disk: GPT, one partition from sector 2048 to the end, HFS+ made on a file of exactly its size
  uuid=$(tr a-z A-Z < /proc/sys/kernel/random/uuid)
  rm -f "$O/disk.img"; truncate -s 64M "$O/disk.img"
  sgdisk -o -n 1:2048:0 -t 1:af00 -c 1:smoke -u 1:"$uuid" "$O/disk.img" > /dev/null
  last=$(sgdisk -i 1 "$O/disk.img" | awk '/^Last sector/ { print $3 }')
  sectors=$((last - 2048 + 1))
  truncate -s $((sectors * 512)) "$W/part.img"
  mkfs.hfsplus -J -v smoke "$W/part.img" > /dev/null
  dd if="$W/part.img" of="$O/disk.img" bs=512 seek=2048 conv=notrunc status=none
  printf 'UUID=%s\nPART_OFF=%s\nPART_LEN=%s\n' "$uuid" $((2048 * 512)) $((sectors * 512)) > "$O/disk.conf"
  echo "built in $O for $(modinfo -F vermagic "$O/xnu.ko" | cut -d' ' -f1): on the host, sudo bash $0 run $O"
}

run() {
  local O=$1 m f lo mnt T0 bad=0 log
  pid=
  [ "$(id -u)" = 0 ] || { echo "as root: sudo bash $0 run $O" >&2; exit 2; }
  O=$(cd "$O" && pwd)
  for f in fki.ko xnu.ko launchd disk.img disk.conf fw/xnu/kc-free.bin; do [ -f "$O/$f" ] || { echo "no $O/$f: $0 build first" >&2; exit 2; }; done
  for m in fki xnu; do
    [ "$(modinfo -F vermagic "$O/$m.ko" | cut -d' ' -f1)" = "$(uname -r)" ] || { echo "$m.ko is not built for $(uname -r)" >&2; exit 2; }
    [ ! -d /sys/module/$m ] || { echo "$m.ko is loaded: not beside it (a hosted system: stop.sh)" >&2; exit 2; }
  done
  . "$O/disk.conf"
  CPUS=${CPUS:-1}; CPU_LIST=${CPU_LIST:-8,9}; RAM_MB=${RAM_MB:-2048}; TIMEOUT=${TIMEOUT:-300}

  # launchd onto the volume: Linux's hfsplus mounts a journaled one only with force. A kernel without it gets the
  # build's hfsplus.ko (HFSPLUS_SRC) for the copy, unloaded after it
  local own_hfsplus=
  grep -qw hfsplus /proc/filesystems || modprobe hfsplus 2>/dev/null || true
  if ! grep -qw hfsplus /proc/filesystems && [ -f "$O/hfsplus.ko" ]; then
    [ "$(modinfo -F vermagic "$O/hfsplus.ko" | cut -d' ' -f1)" = "$(uname -r)" ] || { echo "hfsplus.ko is not built for $(uname -r)" >&2; exit 2; }
    # what it uses of other modules first (a kernel with CONFIG_CDROM=m: cdrom.ko, for HFS+ on a CD), as modprobe would
    for m in $(modinfo -F depends "$O/hfsplus.ko" | tr , ' '); do modprobe "$m" || { echo "hfsplus.ko needs $m, which did not load" >&2; exit 2; }; done
    insmod "$O/hfsplus.ko" && own_hfsplus=1
  fi
  grep -qw hfsplus /proc/filesystems || { echo "this kernel has no hfsplus (CONFIG_HFSPLUS_FS): build with HFSPLUS_SRC=<its fs/hfsplus>" >&2; exit 2; }
  lo=$(losetup --find --show --offset "$PART_OFF" --sizelimit "$PART_LEN" "$O/disk.img")
  mnt=$(mktemp -d)
  if mount -t hfsplus -o force "$lo" "$mnt"; then
    mkdir -p "$mnt/sbin" "$mnt/dev"	# (dev: devfs's mount point)
    install -m 0755 "$O/launchd" "$mnt/sbin/launchd"
    umount "$mnt"; m=0
  else m=1; fi
  rmdir "$mnt"; losetup -d "$lo"; sync
  [ -z "$own_hfsplus" ] || rmmod hfsplus
  [ $m = 0 ] || { echo "the disk's volume did not mount" >&2; exit 2; }

  # the collection through the kernel's firmware path, given back at the end
  cat /sys/module/firmware_class/parameters/path > "$O/firmware-path.was"
  finish() {
    if [ -d /sys/module/xnu ]; then
      echo 1 > /sys/module/xnu/parameters/stop_run
      for _ in $(seq 1 150); do [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null || break; sleep 0.2; done
      rmmod xnu || echo "xnu.ko is still loaded" >&2
    fi
    [ ! -d /sys/module/fki ] || rmmod fki || echo "fki.ko is still loaded" >&2
    tr -d '\n' < "$O/firmware-path.was" > /sys/module/firmware_class/parameters/path; rm -f "$O/firmware-path.was"
  }
  trap finish EXIT
  printf %s "$O/fw" > /sys/module/firmware_class/parameters/path

  T0="smoke: run $$ $RANDOM"; echo "$T0" > /dev/kmsg
  insmod "$O/fki.ko" cpu_list="$CPU_LIST" || { echo "fki.ko did not load" >&2; exit 2; }
  sync; echo 3 > /proc/sys/vm/drop_caches; echo 1 > /proc/sys/vm/compact_memory	# XNU's DRAM: one block from Linux
  insmod "$O/xnu.ko" mode=3 cpus="$CPUS" ram_mb="$RAM_MB" image=xnu/kc-free.bin disk="$O/disk.img" \
    root_uuid="$UUID" boot_uuid="$UUID" preboot_uuid="$UUID" bootargs='"amfi_get_out_of_my_way=1 -v"' > "$O/insmod.log" 2>&1 &
  pid=$!
  since() { dmesg | awk -v m="$T0" 'f { sub(/^\[[^]]*\] */, ""); print } index($0, m) { f = 1 }'; }
  for _ in $(seq 1 $((TIMEOUT * 2))); do
    since | grep -qF "EL0HELLO: ${HELLO[3]}" && break
    kill -0 "$pid" 2>/dev/null || break
    sleep 0.5
  done
  log=$(since); printf '%s\n' "$log" > "$O/kernel.log"
  for l in "${HELLO[@]}"; do
    if grep -qF "EL0HELLO: $l" <<< "$log"; then echo "$l"; else echo "MISSING: $l"; bad=1; fi
  done
  grep -E '^fki: xnu: monitor' <<< "$log" | tail -1 | grep -oE 'el0exc=[0-9]+ kfaults=[0-9]+' | sed 's/^/  /' || true
  if [ $bad = 1 ]; then
    echo "the kernel log of the run: $O/kernel.log, insmod's: $O/insmod.log; its last lines:"
    grep -E '^fki: ' <<< "$log" | tail -15 | cut -c1-200 | sed 's/^/  /'
  fi
  exit $bad
}

case ${1:-} in
  build) [ $# = 4 ] || { echo "usage: $0 build KDIR KC OUT" >&2; exit 2; }; build "$2" "$3" "$4" ;;
  run) [ $# = 2 ] || { echo "usage: $0 run OUT" >&2; exit 2; }; run "$2" ;;
  *) echo "usage: $0 build KDIR KC OUT | run OUT" >&2; exit 2 ;;
esac
