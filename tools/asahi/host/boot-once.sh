#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# On the Asahi host, as root: a boot entry beside the default one, for the same kernel, with ARGS added to its command
# line, and the next boot (that one only) set to it. The default entry is not touched: a boot after that one, or after
# one that failed, is the usual one again. "remove" takes the entry away.
#
# cma=6G@0x10180000000: Linux keeps all of its memory, and 6 GiB of it from 0x10180000000 are an area only movable
# pages go to, which fki.ko takes when it loads (run.sh's reserve_mb). mem=6G instead (ARGS="mem=6G nokaslr") takes
# the memory away from Linux, and with it the pages at the top of RAM the GPU driver needs ("ttb at 0x103fff78000 is
# not mapped", no render node). nokaslr: the kernel stays where the boot loader put it, and Linux's own tables stay
# out of the hosted kernel's address window. The addresses are a 16 GB M1 Pro's (README.md, "On the host").
set -euo pipefail
ARGS=${ARGS:-cma=6G@0x10180000000 nokaslr}
E=/boot/loader/entries
[ "$(id -u)" = 0 ] || { echo "as root: sudo bash $0" >&2; exit 1; }
if [ "${1:-}" = remove ]; then
  rm -f "$E"/*-xnulinux.conf; grub2-editenv - unset next_entry
  echo "removed: the xnulinux boot entry, and any next boot set to it"; exit 0
fi
ID=$(grub2-editenv - list | sed -n 's/^saved_entry=//p')
[ -n "$ID" ] && [ -f "$E/$ID.conf" ] || { echo "no file for the default entry ($ID) in $E" >&2; exit 1; }
case $ID in
  *"-$(uname -r)") ;;
  *) echo "the default entry ($ID) is not this kernel's ($(uname -r)), which the modules are built for" >&2; exit 1 ;;
esac
N=$ID-xnulinux
sed -E -e "s/^(title .*)\$/\1 [xnulinux: $ARGS]/" -e "s/^(options .*)\$/\1 $ARGS/" "$E/$ID.conf" > "$E/$N.conf"
chmod 644 "$E/$N.conf"
grep -q "^options .* $ARGS\$" "$E/$N.conf" || { rm -f "$E/$N.conf"; echo "$E/$ID.conf has no options line to add to" >&2; exit 1; }
grub2-editenv - set next_entry="$N"
echo "new entry $E/$N.conf:"; sed 's/^/    /' "$E/$N.conf"
echo "grub environment:"; grub2-editenv - list | sed 's/^/    /'
echo "the next boot is this entry, once. Reboot, then: sudo bash $(cd "$(dirname "$0")" && pwd)/run.sh"
