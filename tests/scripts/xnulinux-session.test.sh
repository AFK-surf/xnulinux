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
mkdir "$T/plain"; for c in grep awk sed od tr mv cat rm; do ln -s "$(command -v $c)" "$T/plain/$c"; done
sed -e "s|^PATH=.*|PATH=$T/bin:$T/plain|" -e "s|/etc/kcpassword|$R/etc/kcpassword|" "$REPO/tools/hosted/xnulinux-session" > "$S"

GPU='+-o AppleParavirtGPU  <class AppleParavirtGPU, id 0x100000224, registered, matched, active, busy BUSY (3 ms), retain 7>'
DISPLAY_LINE='  +-o AppleParavirtDisplay  <class AppleParavirtDisplay, id 0x100000230, registered, matched, active, busy 0 (0 ms), retain 9>'
export GPU DISPLAY_LINE
stub ioreg <<'EOF'
# $T/registry: "none" (no provider yet), or "display"/"no-display" after a number of answers in which the provider is
# still matching, or, with "fails" after the number, in which ioreg fails having printed a settled provider without a
# display. The settled answer is given once: an ioreg asked again after it fails.
read -r what busy early < "$T/registry"
[ "$what" != none ] || exit 0
[ ! -e "$T/settled" ] || exit 1
n=$(cat "$T/asked" 2>/dev/null || echo 0); echo $((n + 1)) > "$T/asked"
if [ "$n" -lt "${busy:-0}" ]; then
  [ "$early" != fails ] || { echo "${GPU/BUSY/0}"; exit 1; }
  echo "${GPU/BUSY/1}"; exit 0
fi
echo "${GPU/BUSY/0}"; : > "$T/settled"
[ "$what" != display ] || echo "$DISPLAY_LINE"
EOF
stub sleep < /dev/null
stub launchctl <<'EOF'
case "$1 $2" in "print system/"*) [ -e "$T/loaded" ];; esac	# enabled at an earlier boot: launchd has it loaded
EOF
stub dscl <<'EOF'
case $2 in
  -search) [ -e "$T/no-user" ] || printf 'xnu\t\tUniqueID = (\n    501\n)\n';;
  # the home directory as the real one prints it, or what $T/home-answer has in its place; $T/no-home: the read fails
  -read)
    [ "$4" = NFSHomeDirectory ] || exit 1
    [ ! -e "$T/no-home" ] || { echo '<dscl_cmd> DS Error: -14136 (eDSRecordNotFound)' >&2; exit 56; }
    if [ -e "$T/home-answer" ]; then cat "$T/home-answer"; else echo "NFSHomeDirectory: $R/Users/xnu"; fi;;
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
  echo "$1" > "$T/registry"; rm -f "$T/asked" "$T/settled"; : > "$T/calls"
  /bin/sh "$S" > "$T/out" 2>&1
}
instance() {	# a new instance of the disk
  rm -rf "$R" "$T/password" "$T/loaded" "$T/no-user" "$T/no-home" "$T/home-answer" "$T/devtools-fails" "$T/bin/automationmodetool" "$T"/login.*
  mkdir -p "$R/etc" "$R/Users/xnu/Library"
}
K=$R/Users/xnu/Library/Keychains
keychains() {	# keychains [DIRECTORY]: as a login leaves them, and the user's own ($MADE) beside them
  local k=${1:-$K} m
  mkdir -p "$k/1A2B3C4D-0000-0000-0000-000000000000"; : > "$k/1A2B3C4D-0000-0000-0000-000000000000/keychain-2.db"
  : > "$k/login.keychain-db"; for m in $MADE; do : > "$k/$m"; done
}
# what the user made, each with a password of its own: names that begin as the login keychain's and the local items'
# do, and a file (no directory) with a whole UUID for its name
MADE='0123ABCD-build.keychain-db 1A2B3C4D-0000-0000-0000-000000000001 build.keychain-db login.keychain-backup.keychain-db'
listing() { LC_ALL=C ls -A "$1" | tr '\n' ' '; }	# the names in a directory, in one order everywhere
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
check 'no display, the provider still matching at first: decided once it has settled, by the answer that said so' \
  [ $s = 0 -a "$(grep -c '^ioreg ' "$T/calls")" = 4 -a "$(grep -c '^launchctl bootstrap user/501 ' "$T/calls")" = 1 ]

# ---- a display
instance; stub automationmodetool < /dev/null
boot display; s=$?
check 'a display: status 0, the registry asked once' [ $s = 0 -a "$(grep -c '^ioreg ' "$T/calls")" = 1 ]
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
check "... and so do the keychains its login made" eval 'not called "^sudo " && [ -e "$K/login.keychain-db" -a -e "$K/1A2B3C4D-0000-0000-0000-000000000000/keychain-2.db" ]'
check '... and what launchd has loaded already is not loaded again' not called '^launchctl bootstrap '
# ... a boot that was stopped once it had written /etc/kcpassword: the automatic login was never said
rm -f "$T"/login.*; boot display; s=$?
check 'a boot after one stopped behind /etc/kcpassword: the password stays, and the automatic login is said now' eval \
  '[ $s = 0 ] && not called "^dscl \. -passwd" && not called "^sudo " && cmp -s "$R/etc/kcpassword" "$T/kcpassword.first" &&
   [ -e "$T/login.autoLoginUser" -a -e "$T/login.autoLoginUserUID" ]'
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
check "... the login keychain and the local items of the password before are gone, removed as the user and before the new password is set" eval \
  '[ ! -e "$K/login.keychain-db" -a ! -e "$K/1A2B3C4D-0000-0000-0000-000000000000" ] && called "^sudo -n -u #501 /bin/sh -c " &&
   [ "$(order "^sudo -n -u #501 ")" -lt "$(order "^dscl \. -passwd")" ]'
check "... and the keychains the user made are left, every one: their passwords are their own" [ "$(listing "$K")" = "$MADE " ]
instance; boot display; s=$?
check 'another instance: another password' [ $s = 0 -a "$(cat "$T/password")" != "$first" ]
check 'a system without automationmodetool: not asked for, and not an error' not called '^automationmodetool'
instance; boot 'display 4'; s=$?
check 'a display, the provider still matching at first: decided once it has settled' [ $s = 0 -a -s "$R/etc/kcpassword" ]
instance; boot 'display 2 fails'; s=$?
check 'a display, ioreg failing at first: what a failed one printed is not an answer, and it is asked again' eval \
  '[ $s = 0 -a "$(grep -c "^ioreg " "$T/calls")" = 3 -a -s "$R/etc/kcpassword" ] && not called "^launchctl disable"'
instance; mkdir -p "$R/Users/x nu/Library"; keychains "$R/Users/x nu/Library/Keychains"; printf 'NFSHomeDirectory:\n %s\n' "$R/Users/x nu" > "$T/home-answer"
boot display; s=$?
check 'a home directory with a space in its name, as dscl prints one: its keychains are the ones removed' \
  [ $s = 0 -a "$(listing "$R/Users/x nu/Library/Keychains")" = "$MADE " ]

# ---- what stops it
instance; boot none; s=$?
check "no display's provider at all: status 1, saying so, and no session of either kind" \
  [ $s = 1 -a "$(grep -c "did not come up" "$T/out")" = 1 -a "$(grep -c '^launchctl ' "$T/calls")" = 0 ]
instance; : > "$T/no-user"; boot display; s=$?
check 'a display and no user of uid 501: status 1, nothing enabled' [ $s = 1 -a "$(grep -c '^launchctl ' "$T/calls")" = 0 ]
# (a home directory that is not known stops it before anything is removed or set: the keychains are there, untouched)
kept() { [ "$(listing "$K")" = "${MADE/-build.keychain-db /-build.keychain-db 1A2B3C4D-0000-0000-0000-000000000000 } login.keychain-db " ]; }
unset_up() { not called '^sudo ' && not called '^dscl \. -passwd' && [ ! -e "$R/etc/kcpassword" -a "$(grep -c '^launchctl ' "$T/calls")" = 0 ]; }
instance; keychains; : > "$T/no-home"; boot display; s=$?
check "a display and a dscl that fails on the user's home directory: status 1, saying so, before anything is removed" eval \
  '[ $s = 1 -a "$(grep -c "no home directory of xnu: dscl failed" "$T/out")" = 1 ] && kept && unset_up'
for answer in 'No such key: NFSHomeDirectory' 'NFSHomeDirectory: /' 'NFSHomeDirectory: Users/xnu' 'NFSHomeDirectory:'; do
  instance; keychains; echo "$answer" > "$T/home-answer"; boot display; s=$?
  check "... or answers '$answer': status 1, saying so, nothing removed" eval \
    '[ $s = 1 -a "$(grep -c "no home directory of xnu: dscl says" "$T/out")" = 1 ] && kept && unset_up'
done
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
