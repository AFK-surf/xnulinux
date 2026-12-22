#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# /usr/libexec/rc.temporaryDataVolume on the desktop's disk (scripts/x86-macos.sh desktop): launchd runs it before it starts the
# system's services. It mounts the data volume (Applications, Library, Users, private), as the startup of an installed Mac does;
# Recovery's own program of this name puts it in memory. It is the disk's second volume, and starts with the system's template.
DATA=/System/Volumes/Data

sysctl kern.coredump=0	# (a core file is of several GB)
if ! mount_hfs -o nobrowse /dev/disk0s2 $DATA; then
	echo "xnulinux: cannot mount the data volume: nothing will be kept"
	mount_tmpfs -s 2684354560 $DATA || exit 1
fi
[ -e $DATA/.xnulinux ] || {
	echo "xnulinux: a new data volume"
	ditto /System/Library/Templates/Data $DATA || exit 1
	for i in Desktop Documents Downloads Movies Music Pictures; do mkdir -p $DATA/private/var/root/$i; done
	touch $DATA/.xnulinux
}
# (a Mac has a volume there: CarbonCore, which most programs load, aborts when it finds the system's own)
mount_tmpfs -s 67108864 /System/Volumes/Preboot || exit 1
while read -r at to; do
	[ -d "$DATA/$to" ] || mkdir -p "$DATA/$to"
	sysctl "kern.linux64_firmlink=$at:$DATA/$to" > /dev/null || echo "xnulinux: $at is not the data volume's"
done < /usr/share/firmlinks
# what a start does not find again; an empty keychain is one whose first start was cut short, and stops the session
rm -rf $DATA/private/tmp/* $DATA/private/var/run/* $DATA/Volumes/*
find $DATA/private/var/root/Library/Keychains -name login.keychain-db -size 0 -delete 2>/dev/null
exit 0
