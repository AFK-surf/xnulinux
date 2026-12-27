#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# In the hosted system, as root: put the sound device build-darwin.sh made where coreaudiod looks for plug-ins, and
# start the two daemons a disk of scripts/mk-macvm-disk.sh has disabled for want of one (docs/sound.md).
set -euo pipefail
cd "$(dirname "$0")"
[ -x XnuAudio.driver/Contents/MacOS/XnuAudio ] || { echo "$PWD/XnuAudio.driver: not built (build-darwin.sh)" >&2; exit 1; }
loaded() { launchctl print "system/$1" >/dev/null 2>&1; }
rm -rf /Library/Audio/Plug-Ins/HAL/XnuAudio.driver
cp -R XnuAudio.driver /Library/Audio/Plug-Ins/HAL/
# coreaudiod's Bluetooth plug-in asks launchd for bluetoothd's sound service without end while no job has that name
# (bluetoothd is disabled on that disk too), which takes more than a CPU. This job has the name and never answers.
install -m 644 xnulinux.btaudio.plist /Library/LaunchDaemons/	# launchd loads no job file others can write
loaded xnulinux.btaudio || launchctl bootstrap system /Library/LaunchDaemons/xnulinux.btaudio.plist
if loaded com.apple.audio.coreaudiod; then
  # coreaudiod loads devices when it starts. AirPlayXPCHelper registers its driver twice as many times with each
  # coreaudiod it lives to see (2, 4, 8, ...), until coreaudiod answers nobody: it starts again first.
  launchctl kickstart -k system/com.apple.AirPlayXPCHelper
  launchctl kickstart -k system/com.apple.audio.coreaudiod
fi
# Safari shows no video without both of these and a sound device.
for d in com.apple.audio.coreaudiod com.apple.audiomxd; do
  launchctl enable "system/$d"
  loaded "$d" || launchctl bootstrap system "/System/Library/LaunchDaemons/$d.plist"
done
echo "installed: Host Audio"
