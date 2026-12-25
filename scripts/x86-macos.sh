#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Apple's macOS Recovery for Intel Macs, from the user's own installer package, on the hosted x86_64 XNU, in a throwaway QEMU/KVM
# guest of the host's kernel. Nothing is loaded into the host's kernel. Root (sudo) is asked for only to read what the user cannot:
# /dev/kvm, and the host's kernel image, which Ubuntu keeps to root (VMLINUZ=<a readable copy of it> does without).
#
#   bash scripts/x86-macos.sh make InstallAssistant.pkg [workdir]	once: the system's disk and the kernel collection (a minute)
#   bash scripts/x86-macos.sh link [workdir]			again after XNU or a kext of ours was rebuilt
#   bash scripts/x86-macos.sh run [workdir]			boots it: a window with the screen, the console in the terminal (Ctrl-] ends)
#
#   bash scripts/x86-macos.sh desktop InstallAssistant.pkg [workdir]	after make, once: a disk with the full system (5 minutes)
#   bash scripts/x86-macos.sh run-desktop [workdir]		boots that one: Finder, the Dock, Safari and the other apps
#
# workdir is the one of scripts/x86-xnu-build.sh and scripts/x86-kc-build.sh (default $HOME/xnu-x86), which both have to have run.
# Everything made here goes to workdir/macos: the parts of macOS stay the user's own copy and are not for passing on.
#
# InstallAssistant.pkg is Apple's full installer for macOS 26 (tested: 26.7.3, 25G342). Needs: python3 with Tk (python3-tk),
# cmake, g++, zlib and bzip2 headers, qemu-system-x86_64, busybox-static, gdisk, hfsprogs, about 9 GB of disk while it makes
# the system's, and 9 GB of memory to run. The desktop takes 16 GB of disk, and 5 GB more while it is made.
#
# The desktop starts as an installed macOS does, but nobody logs in: loginwindow is one of three programs Apple encrypts, which do not
# run here. The session is root's, made by Recovery's recoveryosd, which starts x86-macos/session.sh. What is saved stays, in the data
# volume: workdir/macos/data.img, HFS+, which Linux can mount too.
#
# The kernel collection is our XNU with the kexts this Recovery uses taken from Apple's own Intel collections (kclink's --keep) and
# three of ours for the machine there is: XnuDisk, XnuEthernet, XnuInput.
set -euo pipefail
POC=$(cd "$(dirname "$0")/.." && pwd)
usage() { sed -n '7,12p' "$0" | cut -c3- >&2; exit 2; }
CMD=${1:-}; PKG=
case $CMD in
make | desktop) [ $# -ge 2 ] || usage; PKG=$(realpath "$2"); X=${3:-$HOME/xnu-x86} ;;
link | run | run-desktop | session) X=${2:-$HOME/xnu-x86} ;;
*) usage ;;
esac
X=$(cd "$X" && pwd); M=$X/macos; mkdir -p "$M"
KERNEL=$X/out/obj/DEVELOPMENT_X86_64/kernel.development
KC2=System/Library/KernelCollections/BaseSystemKernelExtensions.kc
APFS_URL=https://github.com/sgan81/apfs-fuse APFS_REV=66b86bd525e8cb90f9012543be89b1f092b75cf3
SYSTEM_MB=21504 DATA_MB=32768	# the desktop's two volumes (their files take what is used of them)
NATIVE=(XnuDisk XnuEthernet XnuInput)
KEEP=(kec.corecrypto kec.pthread iokit.IOStorageFamily filesystems.hfs.kext filesystems.tmpfs filesystems.apfs filesystems.lifs
	AppleFSCompression.AppleFSCompressionTypeZlib AppleFSCompression.AppleFSCompressionTypeDataless iokit.IONetworkingFamily
	iokit.IOHIDFamily iokit.IOSurface iokit.IOGraphicsFamily iokit.IONDRVSupport iokit.IOBluetoothFamily AppleGPUWrangler
	AppleGraphicsDeviceControl driver.DiskImages driver.AppleDiskImages2 security.AppleImage4 driver.AppleMobileFileIntegrity
	driver.AppleCredentialManager security.sandbox security.quarantine AppleSystemPolicy)

need() { [ -e "$1" ] || { echo "x86-macos: no $1: run $2 first" >&2; exit 1; }; }

apfs_tar() {	# the reader, built once
	[ ! -x "$M/apfs-tar" ] || [ "$POC/scripts/x86-macos/apfs-tar.cpp" -nt "$M/apfs-tar" ] || return 0
	local s=$M/apfs-fuse
	if [ ! -d "$s" ]; then
		rm -rf "$s.part"; git init -q "$s.part"
		git -C "$s.part" fetch -q --depth 1 "$APFS_URL" "$APFS_REV"; git -C "$s.part" checkout -q FETCH_HEAD
		git -C "$s.part" submodule update -q --init --depth 1; mv "$s.part" "$s"
	fi
	# (its CMakeLists.txt is older than what cmake 4 takes, and its sources than gcc 13's headers)
	cmake -S "$s" -B "$s/build" -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DCMAKE_CXX_FLAGS='-include cstdint' > "$M/apfs-fuse.log"
	cmake --build "$s/build" --target apfs lzfse crypto -j "$(nproc)" >> "$M/apfs-fuse.log" 2>&1 || { tail -20 "$M/apfs-fuse.log" >&2; exit 1; }
	g++ -O2 -std=c++17 -include cstdint -D_FILE_OFFSET_BITS=64 -I"$s" -I"$s/3rdparty/lzfse/src" "$POC/scripts/x86-macos/apfs-tar.cpp" -o "$M/apfs-tar" \
		"$s/build/libapfs.a" "$s/build/liblzfse.a" "$s/build/libcrypto.a" -lz -lbz2
}

make_disk() {	# the recovery system, on an HFS+ volume Linux can write: a GUID partition table and one partition
	local root=$M/root.tar mb
	"$M/apfs-tar" "$M/BaseSystem.dmg" > "$root"
	mb=$(($(stat -c %s "$root") / 1048576 * 5 / 4 + 256))
	rm -f "$M/hfs.img" "$M/disk.img"
	truncate -s "${mb}M" "$M/hfs.img"; mkfs.hfsplus -v macOS -n c=8192 "$M/hfs.img" >/dev/null
	bash "$POC/xnu-ko/test/x86world/hfs-put.sh" "$M/hfs.img" --tar "$root"
	truncate -s "$((mb + 2))M" "$M/disk.img"
	sgdisk -o -n "1:2048:$((2047 + mb * 2048))" -t 1:AF00 -c 1:macOS "$M/disk.img" >/dev/null
	dd if="$M/hfs.img" of="$M/disk.img" bs=1M seek=1 conv=notrunc,sparse status=none
	rm -f "$root" "$M/hfs.img"
}

link() {
	need "$KERNEL" scripts/x86-xnu-build.sh
	need "$M/$KC2" "scripts/x86-macos.sh make"
	local specs=() keep=() k
	for k in "${NATIVE[@]}"; do need "$X/kc/obj/specs/$k.json" scripts/x86-kc-build.sh; specs+=("$X/kc/obj/specs/$k.json"); done
	for k in "${KEEP[@]}"; do keep+=("com.apple.$k"); done
	python3 "$POC/scripts/kclink/kclink_x86.py" "$KERNEL" "$X/xnu" "$M/kc.bin" --native "${specs[@]}" \
		--apple-kc "$M/BootKernelExtensions.kc" --apple-kc2 "$M/$KC2" --keep "${keep[@]}"
}

put() {	# hfs-put.sh for the desktop's system file, which for Linux's partition code has to be as long as its partition table says
	truncate -s "$((SYSTEM_MB + DATA_MB + 2))M" "$1"
	bash "$POC/xnu-ko/test/x86world/hfs-put.sh" "$@"
	truncate -s "$((SYSTEM_MB + 1))M" "$1"
}

put_tar() {	# the tar's files onto the disk, and the tar is gone
	put "$1" --tar "$2"
	rm "$2"
}

make_desktop() {
	local d=$M/desktop.part names=$M/desktop.names tar=$M/desktop.tar i free data=$(((SYSTEM_MB + 1) * 2048))
	need "$M/disk.img" "scripts/x86-macos.sh make"
	rm -f "$M/desktop.img" "$d" "$tar"*
	free=$(($(stat -f -c '%a * %S' "$M") / 1048576))
	[ "$free" -ge 22000 ] || { echo "x86-macos: the desktop needs 22 GB free in $M while it is made, there are $((free / 1000))" >&2; exit 1; }
	# the system's file: a MiB with the partition table, and the system's partition. The data volume is a file of its own (join)
	# (with a journal: launchd mounts it for writing, and without one XNU refuses it after a run that was cut short)
	truncate -s "${SYSTEM_MB}M" "$d.hfs"; mkfs.hfsplus -J -v macOS -n c=8192 "$d.hfs" >/dev/null
	truncate -s "$((SYSTEM_MB + DATA_MB + 2))M" "$d"
	sgdisk -o -n "1:2048:$((data - 1))" -t 1:AF00 -c 1:macOS -n "2:$data:$((data + DATA_MB * 2048 - 1))" -t 2:AF00 -c 2:Data "$d" >/dev/null
	dd if="$d.hfs" of="$d" bs=1M seek=1 conv=notrunc,sparse status=none
	rm "$d.hfs"

	echo "x86-macos: Recovery's files"
	"$M/apfs-tar" "$M/BaseSystem.dmg" | python3 -I "$POC/scripts/x86-macos/system.py" recovery > "$tar"
	put_tar "$d" "$tar"
	echo "x86-macos: the shared cache"
	python3 -I "$POC/scripts/x86-macos/system.py" cryptex "$PKG" "$M/cryptex.img" "$M/cryptex.forks"
	"$M/apfs-tar" --forks "$M/cryptex.forks" "$M/cryptex.img" > "$tar"
	rm "$M/cryptex.img" "$M/cryptex.forks"
	tar -tf "$tar" > "$names"
	put_tar "$d" "$tar"
	for i in 1 2 3; do
		echo "x86-macos: the system's files, $i of 3"
		python3 -I "$POC/scripts/x86-macos/system.py" files "$PKG" "$i/3" "$tar" "$names"
		put_tar "$d" "$tar"
	done
	rm "$names"
	session "$d"
	mv "$d" "$M/desktop.img"
}

session() {	# what of ours the desktop's disk has: again after a change of session.sh
	local h=$M/settings f files=()
	python3 -I "$POC/scripts/x86-macos/system.py" settings "$h"
	while read -r f; do files+=("$h/$f:/$f"); done < <(cd "$h" && find . -type f -printf '%P\n')
	put "$1" "${files[@]}" "$POC/scripts/x86-macos/boot.sh:/usr/libexec/rc.temporaryDataVolume" \
		"$POC/scripts/x86-macos/session.sh:/System/Library/CoreServices/Language Chooser.app/Contents/MacOS/Language Chooser"
	rm -r "$h"
}

join() {	# the desktop's disk for a run: the system's file, the data volume's, and a MiB for the partition table's second copy
	need "$M/desktop.img" "scripts/x86-macos.sh desktop"
	if [ ! -e "$M/data.img" ]; then
		rm -f "$M/data.part"; truncate -s "${DATA_MB}M" "$M/data.part"
		mkfs.hfsplus -J -v Data "$M/data.part" >/dev/null
		mv "$M/data.part" "$M/data.img"
	fi
	truncate -s 1M "$M/desktop.end"
	{
		printf '%s\n' '# Disk DescriptorFile' version=1 CID=fffffffe parentCID=ffffffff 'createType="twoGbMaxExtentFlat"'
		for f in desktop.img data.img desktop.end; do echo "RW $(($(stat -c %s "$M/$f") / 512)) FLAT \"$f\" 0"; done
	} > "$M/desktop.vmdk"
}

run() {	# run DISK [run-vm.sh's variables]
	need "$M/kc.bin" "scripts/x86-macos.sh make"
	local disk=$1 cpus=$(($(nproc) - 1)) vm=$M/vm
	shift
	[ "$cpus" -le 4 ] || cpus=4
	mkdir -p "$vm"; rm -f "$vm/input.sock"
	# the window opens when the guest is there, and stays until the run ends
	( until [ -S "$vm/input.sock" ]; do sleep 0.2; done
	  exec python3 -I "$POC/tools/hosted/xnu-viewer.py" --fb "$vm/fb.raw" --input "$vm/input.sock" --screen 1280x800 ) &
	viewer=$!
	trap 'kill "$viewer" 2>/dev/null || true' EXIT
	# Linux keeps the memory below 4 GiB, XNU gets its own from above it
	env "$@" INTERACTIVE=1 NET=out FB=1 FB_W=1280 FB_H=800 DISK="$disk" XNU_CPUS=$cpus GUEST_MB=9216 KARGS=mem=3072M XNU_RAM_MB=5632 \
		FKI_ARGS="carve_base=0x100000000 carve_mb=5888" XNU_MODARGS="monitor_cpu=-1 os_environment=recoveryos" \
		RUN_SECONDS=${RUN_SECONDS:-86400} bash "$POC/xnu-ko/test/x86world/run-vm.sh" "$vm" "$M/kc.bin"
}

case $CMD in
make)
	need "$KERNEL" scripts/x86-xnu-build.sh
	need "$X/kc/obj/specs/XnuInput.json" scripts/x86-kc-build.sh
	apfs_tar
	python3 -I "$POC/scripts/x86-macos/installer.py" "$PKG" "$M"
	"$M/apfs-tar" "$M/BaseSystem.dmg" "$KC2" | tar -x -C "$M" --no-same-owner
	make_disk
	link
	echo "x86-macos: made; bash scripts/x86-macos.sh run $X boots it"
	;;
link) link ;;
run)
	need "$M/disk.img" "scripts/x86-macos.sh make"
	run "$M/disk.img"
	;;
session)	# (after a change of session.sh)
	need "$M/desktop.img" "scripts/x86-macos.sh desktop"
	session "$M/desktop.img"
	;;
desktop)
	apfs_tar
	make_desktop
	echo "x86-macos: made; bash scripts/x86-macos.sh run-desktop $X boots it"
	;;
run-desktop)
	join
	run "$M/desktop.vmdk" DISK_KEEP=1
	;;
esac
