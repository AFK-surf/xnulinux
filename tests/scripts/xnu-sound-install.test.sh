#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# tools/hosted/xnu-sound/install-darwin.sh on stand-ins. launchctl knows which jobs are loaded ($T/loaded: `bootstrap`
# adds one) and, as cp, install and rm, writes down how it is called: nothing outside the temporary directory is touched.
. "$(dirname "$0")/lib.sh"
sandbox_repo tools/hosted/xnu-sound
S=$T/repo/tools/hosted/xnu-sound
/bin/rm -rf "$S/XnuAudio.driver"	# a device built in the repository is not part of it
stub cp < /dev/null
stub install < /dev/null
stub rm <<'EOF2'
case "$*" in *"$T"*) exec /bin/rm "$@";; esac	# the sandbox's own cleaning
EOF2
stub launchctl <<'EOF2'
case $1 in
  print) grep -qx "${2#system/}" "$T/loaded" ;;
  bootstrap) j=$(basename "$3" .plist); [ "$j" != "${BOOTSTRAP_FAILS:-}" ] || exit 5; echo "$j" >> "$T/loaded" ;;
esac
EOF2
run() { : > "$T/calls"; BOOTSTRAP_FAILS=${1:-} /bin/bash "$S/install-darwin.sh" > "$T/out" 2>&1; }	# run [JOB that does not load]
did() { grep -v '^launchctl print ' "$T/calls" | tr '\n' ','; }	# what was done, in order
FILES='rm -rf /Library/Audio/Plug-Ins/HAL/XnuAudio.driver,cp -R XnuAudio.driver /Library/Audio/Plug-Ins/HAL/,install -m 644 xnulinux.btaudio.plist /Library/LaunchDaemons/,'
D=/System/Library/LaunchDaemons

: > "$T/loaded"
check 'without a built device the script fails' not run
check '... saying so, and does nothing' eval 'grep -q "XnuAudio.driver: not built" "$T/out" && [ ! -s "$T/calls" ]'

mkdir -p "$S/XnuAudio.driver/Contents/MacOS"
check 'a device without its program (a build that stopped) is not built either' eval 'not run && [ ! -s "$T/calls" ]'

: > "$S/XnuAudio.driver/Contents/MacOS/XnuAudio"; chmod +x "$S/XnuAudio.driver/Contents/MacOS/XnuAudio"
check 'on a disk of mk-macvm-disk.sh (no sound daemon loaded) the script succeeds' run
check '... the device and the job are put in place, the job is loaded, and the two daemons are enabled and loaded' [ "$(did)" = \
  "${FILES}launchctl bootstrap system /Library/LaunchDaemons/xnulinux.btaudio.plist,launchctl enable system/com.apple.audio.coreaudiod,launchctl bootstrap system $D/com.apple.audio.coreaudiod.plist,launchctl enable system/com.apple.audiomxd,launchctl bootstrap system $D/com.apple.audiomxd.plist," ]

check 'on a system that runs them already the script succeeds' run
check '... coreaudiod starts again, after AirPlayXPCHelper, and nothing is loaded twice' [ "$(did)" = \
  "${FILES}launchctl kickstart -k system/com.apple.AirPlayXPCHelper,launchctl kickstart -k system/com.apple.audio.coreaudiod,launchctl enable system/com.apple.audio.coreaudiod,launchctl enable system/com.apple.audiomxd," ]

: > "$T/loaded"
check 'the job not loading ends the script' not run xnulinux.btaudio
check '... there, with no daemon started' [ "$(did)" = "${FILES}launchctl bootstrap system /Library/LaunchDaemons/xnulinux.btaudio.plist," ]
: > "$T/loaded"
check 'a daemon not loading ends the script' not run com.apple.audiomxd
check '... there, without saying that the device is installed' eval \
  '[ "$(did | tr "," "\n" | tail -1)" = "launchctl bootstrap system $D/com.apple.audiomxd.plist" ] && not grep -q installed "$T/out"'
check "the job has bluetoothd's sound service and a program that stays" python3 - "$S/xnulinux.btaudio.plist" <<'EOF2'
import plistlib, sys
p = plistlib.load(open(sys.argv[1], 'rb'))
assert p['Label'] == 'xnulinux.btaudio' and p['MachServices'] == {'com.apple.BTAudioHALPlugin.xpc': True}, p
assert p['ProgramArguments'][0] == '/bin/sleep', p
EOF2
finish
