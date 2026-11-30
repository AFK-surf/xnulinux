#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# On the Mac or on Linux: PureDarwin's root file system (scripts/puredarwin-root.sh) as the hosted system's disk, a GUID partition table
# with one journaled HFS+ volume (hfs.kext, Apple's or the free collection's, mounts it), and the ROOT_UUID xnu.ko boots it by.
# On Linux (the machine that runs xnu.ko: no Mac is needed) the volume is mkfs.hfsplus's (hfsprogs; sgdisk from gdisk; the
# kernel's hfsplus module), with a journal as hdiutil's has: without one XNU refuses the root after the first run that
# ended without an unmount ("cannot mount dirty non-journaled volumes"), and a hosted system is stopped, never unmounted.
# Linux writes to a journaled volume only with -o force, which is safe on a new one: its journal is empty and stays so.
# The kernel mounts the root read-only; PureDarwin's own images use ext4, whose kext clears that, and its mount(8) has no
# -uw for launchctl's remount, so /sbin/fsck (which launchctl runs first, on a read-only root) remounts it read-write as
# PureDarwin's HFS images do. Nothing checks the disk, here or before a boot (xnulinux-boot.sh runs no fsck.hfsplus).
#   mk-puredarwin-disk.sh ROOT.tar.gz OUT.img [SIZE (1g)]   prints the disk's configuration for xnulinux-boot.sh (MAC_CONF):
#   ROOT_UUID and BOOT_UUID, the partition's GUID (optional DISK_UUID sets a deterministic partition GUID; optional
#   MOUNT_NFS=<path> supplies a prebuilt arm64 Darwin /sbin/mount_nfs instead of building tools/puredarwin/mount_nfs.c)
# With AGENTD=<an xnu-agentd built for the hosted system: tools/agent, `make hosted` on a Mac> the disk runs the
# host's commands: the program as /usr/local/libexec/xnu-agentd and a launchd job that starts it at boot. PureDarwin's
# launchd has no per-user domains, so the job is a daemon's, beside the network's: xnu-agentd starts as root and becomes
# the channel device's owner, the user the commands run as. (No workspace helper and no sudoers rule: nothing mounts
# one there.)
set -euo pipefail
REPO=$(cd "$(dirname "$0")/.." && pwd)
ROOT=$1 OUT=$2 SIZE=${3:-1g}
arm64_executable() {	# what the hosted system can run: said before a disk is made of anything else
  python3 - "$1" <<'PY'
import struct, sys
p = sys.argv[1]
try:
    hdr = open(p, 'rb').read(16)
except OSError as e:
    sys.exit(f'{p}: {e}')
if len(hdr) < 16:
    sys.exit(f'{p}: not an arm64 Mach-O executable')
magic, cputype, _, filetype = struct.unpack('<IiiI', hdr)
if magic != 0xfeedfacf or cputype != 0x0100000c or filetype != 2:
    sys.exit(f'{p}: expected arm64 Mach-O executable (got magic={magic:#x} cputype={cputype:#x} filetype={filetype})')
PY
}
[ -z "${AGENTD:-}" ] || arm64_executable "$AGENTD"
if [ -n "${DISK_UUID:-}" ]; then
  uuid=$(printf '%s' "$DISK_UUID" | tr a-z A-Z)
  if [[ ! "$uuid" =~ ^[0-9A-F]{8}-[0-9A-F]{4}-[0-9A-F]{4}-[0-9A-F]{4}-[0-9A-F]{12}$ ]]; then
    echo "DISK_UUID=$DISK_UUID: expected XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX" >&2
    exit 1
  fi
else
  uuid=""
fi
MOUNT_NFS_TMP=""
cleanup_work() {
  [ -n "${MOUNT_NFS_TMP:-}" ] && rm -f "$MOUNT_NFS_TMP" || true
}
trap cleanup_work EXIT
if [ -n "${MOUNT_NFS:-}" ]; then
  MOUNT_NFS_BIN=$MOUNT_NFS
else
  MOUNT_NFS_TMP=$(mktemp)
  bash "$REPO/scripts/build-mount-nfs.sh" "$MOUNT_NFS_TMP"
  MOUNT_NFS_BIN=$MOUNT_NFS_TMP
fi
arm64_executable "$MOUNT_NFS_BIN"
M=$(mktemp -d); D="$OUT.dmg"
rm -f "$D"
if [ "$(uname -s)" = Linux ]; then
  [ -n "$uuid" ] || uuid=$(tr a-z A-Z < /proc/sys/kernel/random/uuid)
  truncate -s "$(echo "$SIZE" | tr a-z A-Z)" "$D"
  sgdisk -o -n 1:2048:0 -t 1:af00 -c 1:PureDarwin -u 1:"$uuid" "$D" >/dev/null
  sudo modprobe hfsplus
  L=$(sudo losetup --show -fP "$D")
  trap 'sudo umount "$M" 2>/dev/null || true; sudo losetup -d "$L" 2>/dev/null || true; cleanup_work' EXIT
  sudo mkfs.hfsplus -J -v PureDarwin "${L}p1" >/dev/null
  sudo mount -t hfsplus -o rw,force "${L}p1" "$M"
else
  # (hdiutil without -quiet, which closes its stderr too: when it fails, what it says is all there is to go by)
  hdiutil create -size "$SIZE" -fs "Journaled HFS+" -volname PureDarwin -layout GPTSPUD "$D" >/dev/null
  hdiutil attach -owners on -nobrowse -mountpoint "$M" "$D" >/dev/null
  trap 'hdiutil detach -quiet "$M" 2>/dev/null || true; cleanup_work' EXIT
fi
sudo tar -xzf "$ROOT" -C "$M"
if [ "$(uname -s)" = Linux ]; then
  # Linux's hfsplus writes a hard link the old way, without the link chain macOS has kept since 10.5. XNU's hfs marks
  # such a file as having a chain when it first touches it, and from then on fsck finds the volume corrupt ("Incorrect
  # number of file hard links"). The root's few hard links (zsh and zsh-5.9.1) become files of their own here.
  sudo find "$M" -xdev -type f -links +1 -print0 | while IFS= read -r -d '' f; do
    sudo cp -p "$f" "$f.mkpd" && sudo mv -f "$f.mkpd" "$f"
  done
fi
if [ -n "${AGENTD:-}" ]; then
  for d in usr/local/libexec System/Library/LaunchDaemons; do
    p=$M
    for c in ${d//\// }; do	# each directory on the way is the root's own: a link there could lead out of it, to this host's files
      p=$p/$c
      [ ! -L "$p" ] || { echo "${p#"$M"} of the root is a link: the agent is not installed through it" >&2; exit 1; }
      [ -d "$p" ] || sudo install -d -m 755 -o 0 -g 0 "$p"
    done
  done
  sudo install -m 755 -o 0 -g 0 "$AGENTD" "$M/usr/local/libexec/xnu-agentd"
  sudo install -m 644 -o 0 -g 0 "$REPO/tools/hosted/launchd/org.xnulinux.agentd.plist" "$M/System/Library/LaunchDaemons/"
fi
sudo rm -rf "$M/.fseventsd" "$M/.Spotlight-V100"
F=$(mktemp)
cat > "$F" <<'FSCK'
#!/bin/zsh
# xnulinux: no check (nothing checks this disk before a boot); remount the HFS+ root read-write
dev=$(/bin/df / | /bin/awk 'NR==2 {print $1}')
/sbin/mount -t hfs -o update,rw "$dev" / && echo "xnulinux: root $dev remounted read-write"
exit 0
FSCK
sudo install -d -m 755 -o 0 -g 0 "$M/sbin" "$M/System/Library/LaunchDaemons"
sudo install -m 755 -o 0 -g 0 "$F" "$M/sbin/fsck"; rm -f "$F"
sudo install -m 755 -o 0 -g 0 "$MOUNT_NFS_BIN" "$M/sbin/mount_nfs"
cleanup_work
if [ ! -x "$M/usr/sbin/netsetup" ]; then
  echo "mk-puredarwin-disk.sh: $ROOT has no executable /usr/sbin/netsetup" >&2
  exit 1
fi
F=$(mktemp)
cat > "$F" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>Label</key>
	<string>org.xnulinux.network</string>
	<key>ProgramArguments</key>
	<array>
		<string>/usr/sbin/netsetup</string>
		<string>--wait</string>
		<string>30</string>
		<string>en0</string>
		<string>192.168.77.2</string>
		<string>255.255.255.0</string>
		<string>192.168.77.1</string>
		<string>192.168.77.1</string>
		<string>192.168.77.255</string>
	</array>
	<key>RunAtLoad</key>
	<true/>
	<key>StandardOutPath</key>
	<string>/dev/console</string>
	<key>StandardErrorPath</key>
	<string>/dev/console</string>
</dict>
</plist>
PLIST
sudo install -m 644 -o 0 -g 0 "$F" "$M/System/Library/LaunchDaemons/org.xnulinux.network.plist"; rm -f "$F"
if [ "$(uname -s)" = Linux ]; then
  sync; sudo umount "$M"; sudo losetup -d "$L"; trap - EXIT; rmdir "$M"
else
  if [ -z "$uuid" ]; then
    P=$(mktemp); diskutil info -plist "$M" > "$P"; uuid=$(plutil -extract DiskUUID raw "$P"); rm -f "$P"
  fi
  sync; hdiutil detach "$M" >/dev/null; trap - EXIT; rmdir "$M"
  if [ -n "${DISK_UUID:-}" ]; then
    python3 - "$D" "$uuid" <<'PY'
import struct, sys, uuid, zlib

HFS_PLUS = uuid.UUID('48465300-0000-11AA-AA11-00306543ECAC').bytes_le
img, want = sys.argv[1], uuid.UUID(sys.argv[2]).bytes_le


def patch_gpt(f, hdr_lba):
    f.seek(hdr_lba * 512)
    hdr = bytearray(f.read(512))
    if hdr[:8] != b'EFI PART':
        sys.exit(f'{img}: invalid GPT header at LBA {hdr_lba}')
    hsize, = struct.unpack_from('<I', hdr, 12)
    alt_lba, = struct.unpack_from('<Q', hdr, 32)
    part_lba, count, psize = struct.unpack_from('<QII', hdr, 72)
    f.seek(part_lba * 512)
    table = bytearray(f.read(count * psize))
    found = 0
    for i in range(count):
        off = i * psize
        if table[off:off + 16] == HFS_PLUS:
            table[off + 16:off + 32] = want
            found += 1
    if found != 1:
        sys.exit(f'{img}: expected 1 Apple HFS+ partition at LBA {hdr_lba}, found {found}')
    f.seek(part_lba * 512)
    f.write(table)
    struct.pack_into('<I', hdr, 88, zlib.crc32(table) & 0xffffffff)
    struct.pack_into('<I', hdr, 16, 0)
    struct.pack_into('<I', hdr, 16, zlib.crc32(hdr[:hsize]) & 0xffffffff)
    f.seek(hdr_lba * 512)
    f.write(hdr)
    return alt_lba


with open(img, 'r+b') as f:
    alt_lba = patch_gpt(f, 1)
    patch_gpt(f, alt_lba)
PY
  fi
fi
mv "$D" "$OUT"
printf 'ROOT_UUID=%s\nBOOT_UUID=%s\n' "$uuid" "$uuid"
