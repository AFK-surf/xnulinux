#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# tools/hosted/xnulinux-session, the hosted macOS's job that makes each boot's session, on stand-ins for what it asks and
# tells that system: ioreg (the display's provider and the display, as the registry prints them), launchctl, dscl,
# defaults, sudo, DevToolsSecurity, automationmodetool. The script is the repository's, with /etc/kcpassword under a temporary
# directory and a PATH of the stand-ins and the few plain tools it uses (so that a Mac's own automationmodetool is not
# what a test "without one" finds); it runs under /bin/sh, as launchd runs it.
. "$(dirname "$0")/lib.sh"
sandbox_repo tools/hosted
S=$T/repo/tools/hosted/xnulinux-session; R=$T/root; export R
mkdir "$T/plain"; for c in grep awk od tr mv cat rm; do ln -s "$(command -v $c)" "$T/plain/$c"; done
sed -e "s|^PATH=.*|PATH=$T/bin:$T/plain|" -e "s|/etc/kcpassword|$R/etc/kcpassword|" "$REPO/tools/hosted/xnulinux-session" > "$S"

GPU='+-o AppleParavirtGPU  <class AppleParavirtGPU, id 0x100000224, registered, matched, active, busy BUSY (3 ms), retain 7>'
DISPLAY_LINE='  +-o AppleParavirtDisplay  <class AppleParavirtDisplay, id 0x100000230, registered, matched, active, busy 0 (0 ms), retain 9>'
export GPU DISPLAY_LINE
stub ioreg <<'EOF'
# $T/registry: "none" (no provider yet), or "display"/"no-display" after a number of answers in which the provider is still matching
read -r what busy < "$T/registry"
[ "$what" != none ] || exit 0
n=$(cat "$T/asked" 2>/dev/null || echo 0); echo $((n + 1)) > "$T/asked"
if [ "$n" -lt "${busy:-0}" ]; then echo "${GPU/BUSY/1}"; exit 0; fi
echo "${GPU/BUSY/0}"
[ "$what" != display ] || echo "$DISPLAY_LINE"
EOF
stub sleep < /dev/null
stub launchctl <<'EOF'
case "$1 $2" in "print system/"*) [ -e "$T/loaded" ];; esac	# enabled at an earlier boot: launchd has it loaded
EOF
stub dscl <<'EOF'
case $2 in
  -search) [ -e "$T/no-user" ] || printf 'xnu\t\tUniqueID = (\n    501\n)\n';;
  -read) [ "$4" != NFSHomeDirectory ] || echo "NFSHomeDirectory: $R/Users/xnu";;
  -passwd) echo "$4" > "$T/password";;
esac
EOF
stub defaults <<'EOF'
# the automatic login's two settings, as files: read and delete fail for one that is not there, as the real one's do
case $1 in
  write) : > "$T/login.$3";;
  read) [ -e "$T/login.$3" ];;
  delete) [ -e "$T/login.$3" ] && rm "$T/login.$3";;
esac
EOF
stub sudo <<'EOF'
# as the user of uid 501, which the test is: what follows is run as it is
[ "$1 $2 $3" = "-n -u #501" ] || exit 1
shift 3; exec "$@"
EOF
stub DevToolsSecurity <<'EOF'
[ ! -e "$T/devtools-fails" ]
EOF
boot() {	# boot REGISTRY: a boot with that registry; the script's status
  echo "$1" > "$T/registry"; rm -f "$T/asked"; : > "$T/calls"
  /bin/sh "$S" > "$T/out" 2>&1
}
instance() { rm -rf "$R" "$T/password" "$T/loaded" "$T/no-user" "$T/devtools-fails" "$T/bin/automationmodetool" "$T"/login.*; mkdir -p "$R/etc" "$R/Users/xnu/Library"; }	# a new instance of the disk
K=$R/Users/xnu/Library/Keychains
keychains() { mkdir -p "$K/1A2B3C4D-0000-0000-0000-000000000000"; : > "$K/login.keychain-db"; : > "$K/.fl00112233"; : > "$K/1A2B3C4D-0000-0000-0000-000000000000/keychain-2.db"; }	# as a login leaves them
order() { grep -n -E -- "$1" "$T/calls" | head -1 | cut -d: -f1; }	# the line of the first call like that

# ---- no display
instance; boot no-display; s=$?
check 'no display: status 0, and xnu-agentd is started in the user domain' \
  [ $s = 0 -a "$(grep '^launchctl bootstrap' "$T/calls")" = 'launchctl bootstrap user/501 /usr/local/share/xnulinux/org.xnulinux.agentd.tui.plist' ]
check '... no password is made, nothing is enabled' eval '[ ! -e "$T/password" -a ! -e "$R/etc/kcpassword" ] && not called "^launchctl enable"'
check '... WindowServer and loginwindow are disabled, said at every such boot; there is nothing else to take back' eval \
  '[ "$(grep "^launchctl disable" "$T/calls" | tr "\n" ";")" = "launchctl disable system/com.apple.WindowServer;launchctl disable system/com.apple.loginwindow;" ] &&
   not called "^launchctl bootout" && not called "^defaults (delete|write)"'
instance; boot 'no-display 3'; s=$?
check 'no display, the provider still matching at first: decided once it has settled' \
  [ $s = 0 -a "$(cat "$T/asked")" = 5 -a "$(grep -c '^launchctl bootstrap user/501 ' "$T/calls")" = 1 ]

# ---- a display
instance; stub automationmodetool < /dev/null
boot display; s=$?
check 'a display: status 0' [ $s = 0 ]
check '... the user gets a password of 192 random bits' eval '[[ $(cat "$T/password") =~ ^[0-9a-f]{48}$ ]]'
check '... given to the user of uid 501 by name' called "^dscl \. -passwd /Users/xnu $(cat "$T/password")\$"
check "... /etc/kcpassword is that password as loginwindow reads it, and the user's alone" python3 - "$R/etc/kcpassword" "$T/password" <<'EOF'
import os, stat, sys
key = bytes([0x7D, 0x89, 0x52, 0x23, 0xD2, 0xBC, 0xDD, 0xEA, 0xA3, 0xB9, 0x1F])
raw = open(sys.argv[1], 'rb').read()
pw = open(sys.argv[2]).read().strip().encode()
plain = bytes(c ^ key[i % 11] for i, c in enumerate(raw))
assert len(raw) % 12 == 0 and plain == pw + b'\0' * (len(raw) - len(pw)) and len(raw) - len(pw) in range(1, 13), plain
assert stat.S_IMODE(os.stat(sys.argv[1]).st_mode) == 0o600
EOF
check '... automatic login is that user' eval 'called "^defaults write /Library/Preferences/com.apple.loginwindow autoLoginUser -string xnu$" &&
  called "^defaults write /Library/Preferences/com.apple.loginwindow autoLoginUserUID -int 501$"'
check '... developer mode and UI automation are allowed' eval 'called "^DevToolsSecurity -enable$" && called "^automationmodetool enable-automationmode-without-authentication$"'
check '... WindowServer and loginwindow are enabled and started, in that order, after the password' eval \
  '[ "$(order "^dscl . -passwd")" -lt "$(order "^launchctl enable system/com.apple.WindowServer")" ] &&
   [ "$(grep "^launchctl \(enable\|bootstrap\)" "$T/calls" | tr "\n" ";")" = "launchctl enable system/com.apple.WindowServer;launchctl bootstrap system /System/Library/LaunchDaemons/com.apple.WindowServer.plist;launchctl enable system/com.apple.loginwindow;launchctl bootstrap system /System/Library/LaunchDaemons/com.apple.loginwindow.plist;" ]'
check '... and xnu-agentd is not started here: the login session starts it' not called '^launchctl bootstrap user/'
check '... no keychains were there, and nothing is removed' not called '^sudo '
first=$(cat "$T/password"); cp "$R/etc/kcpassword" "$T/kcpassword.first"; : > "$T/loaded"; keychains
boot display; s=$?
check "the same instance booted again: its password and /etc/kcpassword stay" eval \
  '[ $s = 0 ] && not called "^dscl \. -passwd" && cmp -s "$R/etc/kcpassword" "$T/kcpassword.first" && [ "$(cat "$T/password")" = "$first" ]'
check "... and so do the keychains its login made" eval 'not called "^sudo " && [ -e "$K/login.keychain-db" -a -e "$K/.fl00112233" -a -e "$K/1A2B3C4D-0000-0000-0000-000000000000/keychain-2.db" ]'
check '... and what launchd has loaded already is not loaded again' not called '^launchctl bootstrap '
# the same disk, written by a boot with a display, now booted without one, and then with one again
boot no-display; s=$?
check 'no display after a boot with one: status 0, the window server and loginwindow are disabled and taken out' eval \
  '[ $s = 0 ] && [ "$(grep "^launchctl \(disable\|bootout\)" "$T/calls" | tr "\n" ";")" = "launchctl disable system/com.apple.WindowServer;launchctl bootout system/com.apple.WindowServer;launchctl disable system/com.apple.loginwindow;launchctl bootout system/com.apple.loginwindow;" ]'
check '... /etc/kcpassword and the automatic login are gone' eval \
  '[ ! -e "$R/etc/kcpassword" ] && [ -z "$(ls "$T" | grep "^login\.")" ] &&
   called "^defaults delete /Library/Preferences/com.apple.loginwindow autoLoginUser$" && called "^defaults delete /Library/Preferences/com.apple.loginwindow autoLoginUserUID$"'
check '... and xnu-agentd is started in the user domain, after all that' eval \
  '[ "$(order "^launchctl bootstrap user/501 ")" -gt "$(order "^defaults delete .* autoLoginUserUID")" ] && not called "^launchctl enable"'
rm -f "$T/loaded"; boot display; s=$?
check 'a display again after that: a new password, and automatic login as at a first boot' eval \
  '[ $s = 0 ] && [ "$(cat "$T/password")" != "$first" ] && [ -s "$R/etc/kcpassword" ] && [ -e "$T/login.autoLoginUser" -a -e "$T/login.autoLoginUserUID" ]'
check "... the keychains of the password before are gone, every one, removed as the user and before the new password is set" eval \
  '[ -d "$K" ] && [ -z "$(ls -A "$K")" ] && called "^sudo -n -u #501 /bin/sh -c " && [ "$(order "^sudo -n -u #501 ")" -lt "$(order "^dscl \. -passwd")" ]'
instance; boot display; s=$?
check 'another instance: another password' [ $s = 0 -a "$(cat "$T/password")" != "$first" ]
check 'a system without automationmodetool: not asked for, and not an error' not called '^automationmodetool'
instance; boot 'display 4'; s=$?
check 'a display, the provider still matching at first: decided once it has settled' [ $s = 0 -a -s "$R/etc/kcpassword" ]

# ---- what stops it
instance; boot none; s=$?
check "no display's provider at all: status 1, saying so, and no session of either kind" \
  [ $s = 1 -a "$(grep -c "did not come up" "$T/out")" = 1 -a "$(grep -c '^launchctl ' "$T/calls")" = 0 ]
instance; : > "$T/no-user"; boot display; s=$?
check 'a display and no user of uid 501: status 1, nothing enabled' [ $s = 1 -a "$(grep -c '^launchctl ' "$T/calls")" = 0 ]
instance; : > "$T/devtools-fails"; boot display; s=$?
check 'a step that fails stops the job there: the window server is not started' [ $s != 0 -a "$(grep -c '^launchctl ' "$T/calls")" = 0 ]
instance; stub automationmodetool <<'EOF'
echo "automationmodetool: authentication is needed" >&2; exit 1
EOF
boot display; s=$?
check '... also when it is automationmodetool that refuses, and its own words are in the log' \
  [ $s != 0 -a "$(grep -c '^launchctl ' "$T/calls")" = 0 -a "$(grep -c 'authentication is needed' "$T/out")" = 1 ]
[ $FAILED = 0 ] || sed 's/^/    | /' "$T/out" "$T/calls"
finish
