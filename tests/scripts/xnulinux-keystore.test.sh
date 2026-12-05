#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Offline lifecycle with real files. No module, Apple keybag, or cloud service is exercised.
. "$(dirname "$0")/lib.sh"
KS="$T/store with spaces"
# As in the boot tests, change only the host path, never add a production bypass for the active-module check.
sed "s|/sys/module/xnu|$T/sys/module/xnu|g" "$REPO/scripts/xnulinux-keystore.py" > "$T/keystore.py"
store() { python3 "$T/keystore.py" "$@" > "$T/out" 2>&1; }
digest() { python3 -c 'import hashlib,sys; print(hashlib.sha256(open(sys.argv[1], "rb").read()).hexdigest())' "$KS"; }

store resume "$KS"; s=$?
check 'resume never creates a missing store' [ "$s" = 1 -a ! -e "$KS" ]
store init "$KS"; s=$?
check 'init creates a store, even with spaces in its path' [ "$s" = 0 ]
check 'the initialized store has a valid empty XEAN header, 1 MiB and mode 0600' python3 - "$KS" <<'PY'
import os, stat, struct, sys
p = sys.argv[1]
assert stat.S_IMODE(os.stat(p).st_mode) == 0o600
assert open(p, 'rb').read() == struct.pack('<II', 0x5845414e, 0) + bytes(1024 * 1024 - 8)
PY
check 'a newly initialized store can be resumed' store resume "$KS"

# A fixture independent of the implementation: little-endian 'XEAN', opaque data, a zero-length blob, stale padding.
python3 - "$KS" <<'PY'
import struct, sys
image = struct.pack('<IIII', 0x5845414e, 2, 0x78727443, 7) + b'opaque!'
image += struct.pack('<II', 0x78727450, 0)
open(sys.argv[1], 'wb').write(image + b'\xa5' * (1024 * 1024 - len(image)))
PY
before=$(digest)
store resume "$KS"; s=$?
check 'resume preserves every byte, including padding and zero-length blobs' [ "$s" = 0 -a "$(digest)" = "$before" ]
store init "$KS"; s=$?
check 'init refuses to overwrite an existing store' [ "$s" = 1 -a "$(digest)" = "$before" ]
mkdir -p "$T/sys/module/xnu"
for op in resume reset init; do
  store "$op" "$KS"; s=$?
  check "$op refuses access while XNU is loaded" \
    [ "$s" = 1 -a "$(digest)" = "$before" -a "$(grep -c 'stop the hosted system' "$T/out")" = 1 ]
done
rmdir "$T/sys/module/xnu"

ln -s "$KS" "$T/link"
for op in init resume reset; do
  store "$op" "$T/link"; s=$?
  check "$op refuses a symlink without changing its target" [ "$s" = 1 -a "$(digest)" = "$before" -a -L "$T/link" ]
done
ln "$KS" "$T/hardlink"
for op in resume reset; do
  store "$op" "$KS"; s=$?
  check "$op refuses a shared inode" [ "$s" = 1 -a "$(digest)" = "$before" ]
done
rm "$T/hardlink"
mkfifo "$T/fifo"
check 'resume refuses a FIFO without waiting for a writer' not store resume "$T/fifo"
check 'reset refuses a directory' not store reset "$T"
check 'reset refuses a missing store' not store reset "$T/missing"
check 'unsupported migration is an error, not a successful no-op' not store migrate "$KS"

# Real EFBIG from the kernel: staging a reset fails, while the old file remains intact.
# Ignore SIGXFSZ so Python reports the write error and exercises cleanup rather than dying from the signal.
(trap '' XFSZ; ulimit -f 1; store reset "$KS"); s=$?
check 'a failed reset write preserves the previous store' [ "$s" != 0 -a "$(digest)" = "$before" ]
check 'a failed reset removes its staging file' [ -z "$(find "$T" -name '.xnulinux-keystore-*' -print)" ]

for bad in empty zero magic count length duplicate short long overflow; do
  python3 - "$KS" "$bad" <<'PY'
import struct, sys
p, bad = sys.argv[1:]
size = 1024 * 1024
image = struct.pack('<II', 0x5845414e, 0) + bytes(size - 8)
if bad == 'empty': image = b''
if bad == 'zero': image = bytes(size)
if bad == 'magic': image = b'FAIL' + image[4:]
if bad == 'count': image = image[:4] + struct.pack('<I', 17) + image[8:]
if bad == 'length': image = struct.pack('<IIII', 0x5845414e, 1, 1, 65537) + image[16:]
if bad == 'duplicate': image = struct.pack('<IIIIII', 0x5845414e, 2, 1, 0, 1, 0) + image[24:]
if bad == 'short': image = image[:-1]
if bad == 'long': image += b'\0'
if bad == 'overflow':
    image = struct.pack('<II', 0x5845414e, 16)
    image += b''.join(struct.pack('<II', i, 65536) + bytes(65536) for i in range(16))
    image = image[:size]
open(p, 'wb').write(image)
PY
  before=$(digest); store resume "$KS"; s=$?
  check "resume rejects $bad and leaves the file unchanged" [ "$s" = 1 -a "$(digest)" = "$before" ]
done
store reset "$KS"; s=$?
check 'explicit reset replaces a damaged regular store with a valid empty store' [ "$s" = 0 ]
check 'the reset store can be resumed' store resume "$KS"
finish
