#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Idempotent boot helper: grows the root APFS container if the underlying GPT partition
# was extended on the host by scripts/resize-macvm-disk.sh.
set -eu
[ -x /usr/local/bin/apfs-grow ] || exit 0
CONT=$(/usr/sbin/diskutil apfs list 2>/dev/null | /usr/bin/awk '/Container disk/ {print $3; exit}')
[ -n "$CONT" ] || exit 0
/usr/local/bin/apfs-grow "$CONT" 0 >/var/log/xnulinux-apfs-autogrow.log 2>&1 || true
