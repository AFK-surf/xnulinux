#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# The desktop's session (scripts/x86-macos.sh desktop). On the desktop's disk this is in the place of Recovery's language chooser,
# which recoveryosd starts, as root, in the Aqua session it has made, and waits for: it starts what loginwindow would start for a
# user, and does not return, so none of Recovery's own windows come.
exec > >(tee /var/log/session.log > /dev/console) 2>&1
echo "session: on"
mount -u -o ro / || echo "session: the system volume stays writable"
for a in Dock.agent Finder; do launchctl kickstart gui/0/com.apple.$a || echo "session: agent $a: $?"; done
# (the first start makes the list of applications, for a minute, and does not know Finder before)
n=0
until open /System/Library/CoreServices/Finder.app; do
	n=$((n + 1)); [ $n -lt 60 ] || { echo "session: no Finder"; break; }
	sleep 2
done
echo "session: started"
# nothing shuts this system down in order: a run ends with the machine
while sleep 10; do sync; done
