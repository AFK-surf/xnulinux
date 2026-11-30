#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# scripts/mk-puredarwin-disk.sh on this host, Linux or a Mac: a disk from a small root file system made here, then the
# disk looked at from outside (check.py: the partition and its GUID against what the script printed, the HFS+ volume
# and its journal, every file with its owner, mode and content). Like the script it needs sudo; on Linux hfsprogs,
# gdisk and the kernel's hfsplus module, which it must be able to load: a host without them fails, it does not skip.
#   tests/puredarwin-disk/run.sh [SCRIPT]	(SCRIPT: another copy of mk-puredarwin-disk.sh to try)
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
SCRIPT=${1:-$HERE/../../scripts/mk-puredarwin-disk.sh}
W=$(mktemp -d); M="$W/mnt"; mkdir "$M"
trap 'rm -rf "$W"' EXIT
python3 "$HERE/check.py" --make-root "$W/root.tar.gz"

check_disk() {	# check_disk IMG CONF [AGENTD PLIST]
  local img=$1 conf=$2; shift 2
  [ ! -e "$img.dmg" ] || { echo "the script left its work file $img.dmg"; exit 1; }
  if [ "$(uname -s)" = Linux ]; then
    local L
    L=$(sudo losetup --show -fP -r "$img")
    trap 'sudo umount "$M" 2>/dev/null || true; sudo losetup -d "$L" 2>/dev/null || true; rm -rf "$W"' EXIT
    sudo fsck.hfsplus -fn "${L}p1"
    sudo mount -t hfsplus -o ro "${L}p1" "$M"
    sudo python3 "$HERE/check.py" "$img" "$conf" "$W/root.tar.gz" "$M" "$@"
    sudo umount "$M"
    sudo losetup -d "$L"
    trap 'rm -rf "$W"' EXIT
  else
    trap 'sudo hdiutil detach -quiet "$M" 2>/dev/null || true; rm -rf "$W"' EXIT
    sudo hdiutil attach -readonly -owners on -nobrowse -imagekey diskimage-class=CRawDiskImage -mountpoint "$M" "$img" >/dev/null
    sudo python3 "$HERE/check.py" "$img" "$conf" "$W/root.tar.gz" "$M" "$@"
    sudo hdiutil detach "$M" >/dev/null	# (not -quiet: a failure here is to say why)
    trap 'rm -rf "$W"' EXIT
  fi
}

bash "$SCRIPT" "$W/root.tar.gz" "$W/pd.img" 64m > "$W/pd.conf"
cat "$W/pd.conf"
check_disk "$W/pd.img" "$W/pd.conf"

# Deterministic DISK_UUID (lowercase input normalized to uppercase)
WANT_UUID="12345678-9ABC-4DEF-8123-456789ABCDEF"
DISK_UUID="12345678-9abc-4def-8123-456789abcdef" bash "$SCRIPT" "$W/root.tar.gz" "$W/pd-det.img" 64m > "$W/pd-det.conf"
cat "$W/pd-det.conf"
grep -qx "ROOT_UUID=$WANT_UUID" "$W/pd-det.conf" || { echo "expected ROOT_UUID=$WANT_UUID"; exit 1; }
grep -qx "BOOT_UUID=$WANT_UUID" "$W/pd-det.conf" || { echo "expected BOOT_UUID=$WANT_UUID"; exit 1; }
check_disk "$W/pd-det.img" "$W/pd-det.conf"

# Invalid DISK_UUID must fail before creating a disk
if DISK_UUID="not-a-uuid" bash "$SCRIPT" "$W/root.tar.gz" "$W/pd-bad.img" 64m >/dev/null 2>&1; then
  echo "expected invalid DISK_UUID to fail"
  exit 1
fi
[ ! -e "$W/pd-bad.img" ] || { echo "invalid DISK_UUID created $W/pd-bad.img"; exit 1; }

# AGENTD: the disk runs the host's commands (a stand-in for the program, with the header of an arm64 Mach-O executable:
# what is checked is that it is one, where it is put, and whose it is)
printf '\xcf\xfa\xed\xfe\x0c\x00\x00\x01\x00\x00\x00\x00\x02\x00\x00\x00stand-in xnu-agentd\n' > "$W/xnu-agentd"
AGENTD="$W/xnu-agentd" bash "$SCRIPT" "$W/root.tar.gz" "$W/pd-agent.img" 64m > "$W/pd-agent.conf"
check_disk "$W/pd-agent.img" "$W/pd-agent.conf" "$W/xnu-agentd" "$HERE/../../tools/hosted/launchd/org.xnulinux.agentd.plist"
if AGENTD="$W/no-such-agentd" bash "$SCRIPT" "$W/root.tar.gz" "$W/pd-noagent.img" 64m >/dev/null 2>&1; then
  echo "expected a missing AGENTD to fail"
  exit 1
fi
[ ! -e "$W/pd-noagent.img" ] || { echo "a missing AGENTD made $W/pd-noagent.img"; exit 1; }
printf 'not a program of the hosted system\n' > "$W/not-agentd"
if AGENTD="$W/not-agentd" bash "$SCRIPT" "$W/root.tar.gz" "$W/pd-notagent.img" 64m >/dev/null 2>&1; then
  echo "expected an AGENTD that is no arm64 Mach-O executable to fail"
  exit 1
fi
[ ! -e "$W/pd-notagent.img" ] || { echo "an AGENTD that is no program made $W/pd-notagent.img"; exit 1; }

echo "mk-puredarwin-disk.sh on $(uname -s): ok"
