#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Deterministic sandbox tests of scripts/mk-puredarwin-disk.sh (network bring-up and /sbin/mount_nfs
# installation, prebuilt MOUNT_NFS validation, and DISK_UUID handling) without requiring root or hfsplus.
. "$(dirname "$0")/lib.sh"
sandbox_repo tools/puredarwin
R=$T/repo

# Create a minimal synthetic arm64 Mach-O executable header (magic=0xfeedfacf, cputype=ARM64, filetype=MH_EXECUTE)
python3 - "$T/fake-mount_nfs" "$T/bad-mount_nfs" <<'PY'
import struct, sys
open(sys.argv[1], 'wb').write(struct.pack('<IiiI', 0xfeedfacf, 0x0100000c, 0, 2) + b'\0' * 16)
open(sys.argv[2], 'wb').write(b'\x7fELF' + b'\0' * 28)
PY
chmod +x "$T/fake-mount_nfs" "$T/bad-mount_nfs"

# Minimal root tarball (includes PureDarwin's /usr/sbin/netsetup) and one missing it
mkdir -p "$T/root/sbin" "$T/root/usr/sbin"
printf '#!/bin/sh\nexit 0\n' > "$T/root/usr/sbin/netsetup"
chmod 755 "$T/root/usr/sbin/netsetup"
tar -C "$T/root" -czf "$T/root.tar.gz" .
mkdir -p "$T/root-no-netsetup/sbin"
tar -C "$T/root-no-netsetup" -czf "$T/root-no-netsetup.tar.gz" .

# Stand-in build-mount-nfs.sh that writes a valid arm64 Mach-O header and records the call
cat > "$R/scripts/build-mount-nfs.sh" <<EOF
#!/bin/sh
echo "build-mount-nfs \$1" >> "$T/calls"
cp "$T/fake-mount_nfs" "\$1"
EOF
chmod +x "$R/scripts/build-mount-nfs.sh"

# Stand-ins for host disk commands (both Linux and macOS branches) so the test runs anywhere without root
stub sudo <<'EOF'
if [ "$1" = modprobe ] || [ "$1" = mkfs.hfsplus ] || [ "$1" = umount ]; then
  exit 0
elif [ "$1" = losetup ]; then
  if [ "$2" = --show ]; then echo "/dev/loop99"; fi
  exit 0
elif [ "$1" = mount ]; then
  exit 0
elif [ "$1" = install ]; then
  shift
  args=()
  while [ $# -gt 0 ]; do
    case "$1" in
      -o|-g) shift 2 ;;
      *) args+=("$1"); shift ;;
    esac
  done
  exec /usr/bin/install "${args[@]}"
else
  exec "$@"
fi
EOF
stub sgdisk <<'EOF'
exit 0
EOF
stub hdiutil <<'EOF'
if [ "$1" = create ]; then
  for a in "$@"; do last=$a; done
  : > "$last"
fi
exit 0
EOF
stub diskutil <<'EOF'
echo '<plist version="1.0"><dict><key>DiskUUID</key><string>AAAAAAAA-BBBB-4CCC-8DDD-EEEEEEEEEEEE</string></dict></plist>'
EOF

# Intercept mktemp -d so we can inspect the populated root tree before cleanup
mkdir -p "$T/mnt"
stub mktemp <<'EOF'
if [ "${1:-}" = -d ]; then
  echo "$T/mnt"
else
  /usr/bin/mktemp "$@"
fi
EOF
stub rmdir <<'EOF'
exit 0
EOF
stub sync <<'EOF'
exit 0
EOF

# 1. Default invocation builds mount_nfs and installs /sbin/fsck, /sbin/mount_nfs, and netsetup LaunchDaemon
out=$(/bin/bash "$R/scripts/mk-puredarwin-disk.sh" "$T/root.tar.gz" "$T/out.img" 64m 2>"$T/err"); s=$?
check 'mk-puredarwin-disk.sh builds and installs mount_nfs and network LaunchDaemon' [ $s = 0 ]
check '... invoked build-mount-nfs.sh when MOUNT_NFS is unset' called '^build-mount-nfs '
check '... installed /sbin/mount_nfs as arm64 Mach-O' cmp -s "$T/fake-mount_nfs" "$T/mnt/sbin/mount_nfs"
check '... installed /sbin/fsck remount script' grep -q -- '-o update,rw' "$T/mnt/sbin/fsck"
check '... installed org.xnulinux.network.plist calling /usr/sbin/netsetup directly' python3 -c '
import plistlib
pl = plistlib.load(open("'"$T/mnt/System/Library/LaunchDaemons/org.xnulinux.network.plist"'", "rb"))
assert pl["Label"] == "org.xnulinux.network" and pl["RunAtLoad"] is True
assert pl["ProgramArguments"] == [
    "/usr/sbin/netsetup", "--wait", "30", "en0",
    "192.168.77.2", "255.255.255.0", "192.168.77.1", "192.168.77.1", "192.168.77.255",
]
'
check '... does not install an extra xnulinux-net-up wrapper' [ ! -e "$T/mnt/usr/libexec/xnulinux-net-up" ]
check '... printed ROOT_UUID and BOOT_UUID' eval 'printf "%s\n" "$out" | grep -q "^ROOT_UUID=" && printf "%s\n" "$out" | grep -q "^BOOT_UUID="'
[ $FAILED = 0 ] || sed 's/^/    | /' "$T/err"

# 2. Invalid (non-Mach-O) MOUNT_NFS must be rejected before touching the disk
f=$FAILED
MOUNT_NFS="$T/bad-mount_nfs" /bin/bash "$R/scripts/mk-puredarwin-disk.sh" "$T/root.tar.gz" "$T/bad.img" 64m >"$T/out2" 2>"$T/err2"; s=$?
check 'mk-puredarwin-disk.sh rejects non-arm64-Mach-O MOUNT_NFS' [ $s != 0 ]
check '... reports Mach-O validation error' grep -q 'expected arm64 Mach-O executable' "$T/err2"
check '... does not create output image' [ ! -e "$T/bad.img" ]
[ $FAILED = $f ] || sed 's/^/    | /' "$T/err2"

# 3. Prebuilt valid MOUNT_NFS skips build-mount-nfs.sh
f=$FAILED
: > "$T/calls"
rm -rf "$T/mnt"/*
MOUNT_NFS="$T/fake-mount_nfs" /bin/bash "$R/scripts/mk-puredarwin-disk.sh" "$T/root.tar.gz" "$T/pre.img" 64m >"$T/out3" 2>"$T/err3"; s=$?
check 'mk-puredarwin-disk.sh with prebuilt MOUNT_NFS succeeds' [ $s = 0 -a -s "$T/mnt/sbin/mount_nfs" ]
check '... skips build-mount-nfs.sh' not called '^build-mount-nfs '
[ $FAILED = $f ] || sed 's/^/    | /' "$T/err3"

# 4. Root tarball missing /usr/sbin/netsetup fails cleanly
f=$FAILED
rm -rf "$T/mnt"/*
MOUNT_NFS="$T/fake-mount_nfs" /bin/bash "$R/scripts/mk-puredarwin-disk.sh" "$T/root-no-netsetup.tar.gz" "$T/nonet.img" 64m >"$T/out4" 2>"$T/err4"; s=$?
check 'mk-puredarwin-disk.sh rejects root without /usr/sbin/netsetup' [ $s != 0 ]
check '... reports missing /usr/sbin/netsetup' grep -q 'no executable /usr/sbin/netsetup' "$T/err4"
[ $FAILED = $f ] || sed 's/^/    | /' "$T/err4"

finish
