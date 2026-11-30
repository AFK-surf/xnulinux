#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# scripts/mk-macvm-disk.sh, its first step first: which attached disk images it detaches before it makes its clone, and
# that a run stopped there unmounts nothing (it has mounted nothing: what is mounted in $W then is another run's).
# hdiutil is a stand-in: `info -plist` lists five attached images, `detach` is only written down, and `attach` fails,
# which ends the script there (on Linux its `cp -c` does, one line earlier). No image is touched; diskutil and sudo
# are stand-ins that fail, should the script ever get to them. The full run further down has stand-ins of its own.
. "$(dirname "$0")/lib.sh"
sandbox_repo tools/hosted tools/agent
check 'mk-macvm-disk.sh syntax ok' bash -n "$REPO/scripts/mk-macvm-disk.sh"
check 'mk-puredarwin-disk.sh syntax ok' bash -n "$REPO/scripts/mk-puredarwin-disk.sh"

V=$HOME/.tart/vms; mkdir -p "$V/xnumac" "$V/xnupoc" "$T/other" "$T/macvm"; printf 'fake-disk\n' > "$V/xnumac/disk.img"; : > "$V/xnupoc/disk.img"; printf 'other-installed\n' > "$HOME/installed.img"; : > "$T/other/mac.img"; printf 'existing-work-img\n' > "$T/macvm/mac.img"
# attached: disk21 an earlier run's clone ($T/macvm/mac.img), disk22 the default SRC ($V/xnumac/disk.img),
# disk23 another VM's disk.img, disk24 another image ($HOME/installed.img), disk25 another directory's mac.img
python3 - "$T/macvm/mac.img" "$V/xnumac/disk.img" "$V/xnupoc/disk.img" "$HOME/installed.img" "$T/other/mac.img" > "$T/info.plist" <<'EOF'
import plistlib, sys
image = lambda path, n: {'image-path': path, 'system-entities': [
    {'dev-entry': f'/dev/disk{n}', 'content-hint': 'GUID_partition_scheme'}, {'dev-entry': f'/dev/disk{n}s2', 'content-hint': 'Apple_APFS'}]}
sys.stdout.buffer.write(plistlib.dumps({'images': [image(p, 21 + i) for i, p in enumerate(sys.argv[1:])]}))
EOF
stub hdiutil <<'EOF'
case $1 in
  info) [ -z "${INFO_FAILS:-}" ] || { echo 'hdiutil: info failed' >&2; exit 1; }; cat "$T/info.plist";;
  detach) [ -z "${DETACH_FAILS:-}" ] || { echo 'hdiutil: detach failed - Resource busy' >&2; exit 1; };;
  attach) exit 1;;
esac
EOF
for c in diskutil sudo; do stub $c <<'EOF'
exit 1
EOF
done
detached() { grep '^hdiutil detach ' "$T/calls" | sed 's|.*/dev/||; s| .*||' | sort | tr '\n' ' '; }

# 1. Missing SRC must fail before deleting existing $W/mac.img
: > "$T/calls"
check 'missing SRC fails fast' not env SRC="$T/no-such-src.img" /bin/bash "$T/repo/scripts/mk-macvm-disk.sh" > "$T/out" 2>&1
check 'missing SRC preserves existing W/mac.img' bash -c '[ "$(cat "$1")" = "existing-work-img" ]' _ "$T/macvm/mac.img"

# 2. Attached SRC must be rejected without calling hdiutil detach on SRC
: > "$T/calls"
check 'attached SRC is refused' not /bin/bash "$T/repo/scripts/mk-macvm-disk.sh" >> "$T/out" 2>&1
check 'attached SRC never calls hdiutil detach' not called '^hdiutil detach '
check 'attached SRC unmounts nothing' not called '^diskutil unmount'

# 2a. ... also when SRC is another name (a hard link) of the attached image
ln "$V/xnumac/disk.img" "$HOME/src-link.img"
: > "$T/calls"
check 'SRC attached under another hard link is refused' not env SRC="$HOME/src-link.img" /bin/bash "$T/repo/scripts/mk-macvm-disk.sh" > "$T/link.out" 2>&1
check 'hard-linked SRC is reported as attached' grep -q "^SRC=$HOME/src-link.img is currently attached" "$T/link.out"
check 'hard-linked SRC never calls hdiutil detach' not called '^hdiutil detach '
check 'hard-linked SRC unmounts nothing' not called '^diskutil unmount'

printf 'fresh-src\n' > "$HOME/fresh.img"	# an SRC that is not attached
# 2b. hdiutil info failing ends the run with nothing detached or unmounted
: > "$T/calls"
check 'failing hdiutil info fails the run' not env INFO_FAILS=1 SRC="$HOME/fresh.img" /bin/bash "$T/repo/scripts/mk-macvm-disk.sh" >> "$T/out" 2>&1
check 'failing hdiutil info never calls hdiutil detach' not called '^hdiutil detach '
check 'failing hdiutil info unmounts nothing' not called '^diskutil unmount'

# 2c. A busy old $W/mac.img (its detach fails) ends the run with W/mac.img as it was and nothing unmounted
: > "$T/calls"
check 'busy old W/mac.img fails the run' not env DETACH_FAILS=1 SRC="$HOME/fresh.img" /bin/bash "$T/repo/scripts/mk-macvm-disk.sh" >> "$T/out" 2>&1
check 'busy old W/mac.img is detached once, without -force, and not attached again' [ "$(grep -c '^hdiutil ' "$T/calls") $(grep '^hdiutil detach' "$T/calls")" = '2 hdiutil detach /dev/disk21' ]
check 'busy old W/mac.img is preserved' bash -c '[ "$(cat "$1")" = "existing-work-img" ]' _ "$T/macvm/mac.img"
check 'busy old W/mac.img unmounts nothing' not called '^diskutil unmount'

# 3. Unattached SRC + attached old $W/mac.img + attached /other/mac.img: detach only $W/mac.img (without -force)
: > "$T/calls"
SRC="$HOME/fresh.img" /bin/bash "$T/repo/scripts/mk-macvm-disk.sh" >> "$T/out" 2>&1
check 'detaches only this run W/mac.img (not /other/mac.img or other VMs)' [ "$(detached)" = 'disk21 ' ]
check 'hdiutil detach on old W/mac.img does not use -force' not called '^hdiutil detach .* -force'

# 4. Existing OUT_DIR must be rejected without modifying its contents
mkdir -p "$T/existing-out"
printf 'keep-me\n' > "$T/existing-out/sentinel"
check 'existing OUT_DIR is refused' not env SRC="$HOME/fresh.img" OUT_DIR="$T/existing-out" /bin/bash "$T/repo/scripts/mk-macvm-disk.sh" >> "$T/out" 2>&1
check 'existing OUT_DIR contents remain intact' bash -c '[ "$(cat "$1/sentinel")" = "keep-me" ]' _ "$T/existing-out"

# Fast fail on invalid optional toolchain paths and SRC overlap (including mac.conf / trustcache.bin)
check 'missing XCODE_APP fails fast' not env SRC="$HOME/fresh.img" XCODE_APP="$T/no-such-xcode.app" /bin/bash "$T/repo/scripts/mk-macvm-disk.sh" >> "$T/out" 2>&1
check 'missing CLT_PKG fails fast' not env SRC="$HOME/fresh.img" CLT_PKG="$T/no-such-clt.pkg" /bin/bash "$T/repo/scripts/mk-macvm-disk.sh" >> "$T/out" 2>&1
mkdir -p "$T/overlap"
: > "$T/overlap/mac.img"; : > "$T/overlap/mac.conf"; : > "$T/overlap/trustcache.bin"
check 'SRC overlapping W/mac.img fails fast' not env SRC="$T/overlap/mac.img" W="$T/overlap" /bin/bash "$T/repo/scripts/mk-macvm-disk.sh" >> "$T/out" 2>&1
check 'SRC overlapping W/mac.conf fails fast' not env SRC="$T/overlap/mac.conf" W="$T/overlap" /bin/bash "$T/repo/scripts/mk-macvm-disk.sh" >> "$T/out" 2>&1
check 'SRC overlapping OUT_DIR/trustcache.bin fails fast' not env SRC="$T/overlap/trustcache.bin" W="$T/overlap" /bin/bash "$T/repo/scripts/mk-macvm-disk.sh" >> "$T/out" 2>&1

# Full offline prebuilt staging run (PREBUILT=1, OUT_DIR, XCODE_APP, CLT_PKG, ZERO_FREE=1)
# Build fake mounted APFS volumes, fake Xcode.app (plus a decoy $APPS/Xcode.app), fake CLT.pkg, and stubs for macOS disk tools.
mkdir -p "$T/pywrap" "$T/vols/data/private/var/db/dslocal/nodes/Default/users" \
  "$T/vols/data/private/var/db/dslocal/nodes/Default/groups" \
  "$T/vols/data/private/var/keybags" "$T/vols/data/private/etc" \
  "$T/vols/data/private/var/folders/.hidden" "$T/vols/data/private/var/folders/zz" \
  "$T/vols/data/private/var/vm" "$T/vols/data/private/var/log" \
  "$T/vols/data/Library/Caches/com.example" "$T/vols/data/Library/LaunchDaemons" \
  "$T/vols/data/.fseventsd" "$T/vols/data/.Spotlight-V100" \
  "$T/vols/sys/System/Library/User Template/Non_localized/Desktop" \
  "$T/vols/sys/System/Library/CoreServices" \
  "$T/vols/preboot/11111111-2222-3333-4444-555555555555/cryptex1/current" \
  "$T/fake-xcode.app/Contents/Resources" "$T/fake-xcode.app/Contents/Developer" \
  "$T/fake-apps/Xcode.app" \
  "$T/fake-clt-src/CLTools_Executables.pkg/Payload/usr/bin"
: > "$T/vols/data/private/var/keybags/old.kb"
: > "$T/vols/data/private/var/folders/.hidden/dotfile"
: > "$T/vols/data/private/var/folders/zz/tmpfile"
: > "$T/vols/data/private/var/vm/sleepimage"
: > "$T/vols/data/private/var/log/system.log"
: > "$T/vols/data/Library/Caches/com.example/cache"
: > "$T/vols/data/.fseventsd/0001"
: > "$T/vols/data/.Spotlight-V100/store"
: > "$T/vols/data/Library/LaunchDaemons/xnulinux.shell.plist"
: > "$T/vols/preboot/11111111-2222-3333-4444-555555555555/cryptex1/current/os.dmg"
: > "$T/vols/preboot/11111111-2222-3333-4444-555555555555/cryptex1/current/app.dmg"
: > "$T/fake-clt.pkg"
printf 'explicit-xcode\n' > "$T/fake-xcode.app/Contents/marker"
printf 'stale-apps-xcode\n' > "$T/fake-apps/Xcode.app/marker"
printf '#!/bin/sh\n' > "$T/fake-clt-src/CLTools_Executables.pkg/Payload/usr/bin/clang"
cat > "$T/fake-clt-src/CLTools_Executables.pkg/PackageInfo" <<'EOF'
<pkg-info install-location="/Library/Developer/CommandLineTools"/>
EOF
cat > "$T/vols/sys/System/Library/CoreServices/SystemVersion.plist" <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>ProductVersion</key><string>27.2</string>
  <key>ProductBuildVersion</key><string>26B123</string>
</dict></plist>
EOF
python3 - "$T/fake-xcode.app" <<'EOF'
import os, plistlib, sys
app = sys.argv[1]
with open(os.path.join(app, 'Contents/Resources/LicenseInfo.plist'), 'wb') as f:
    plistlib.dump({'licenseID': 'EA2002', 'licenseType': 'GM'}, f)
with open(os.path.join(app, 'Contents/Info.plist'), 'wb') as f:
    plistlib.dump({'CFBundleShortVersionString': '27.0'}, f)
EOF
cat > "$T/pywrap/sitecustomize.py" <<'EOF'
import os
if os.geteuid() != 0:
    os.chown = lambda *a, **kw: None
EOF
cat > "$T/repo/scripts/extract-trustcache.py" <<'EOF'
import sys
open(sys.argv[1], 'wb').write(b'FAKE-TC')
EOF
cat > "$T/repo/scripts/vm.sh" <<'EOF'
#!/bin/bash
echo "vm.sh $*" >> "$T/calls"
exit 99
EOF
chmod +x "$T/repo/scripts/vm.sh"

stub sleep <<'EOF'
exit 0
EOF
stub chown <<'EOF'
exit 0
EOF
stub cp <<'EOF'
if [ "${1:-}" = "-c" ]; then shift; fi
exec /bin/cp "$@"
EOF
stub ditto <<'EOF'
[ -z "${DITTO_CX_FAILS:-}" ] || [ "${1##*/}" != cx ] || { echo 'ditto: the stand-in was told to fail on a cryptex' >&2; exit 1; }
mkdir -p "$2"
exec /bin/cp -Rp "$1/." "$2/"
EOF
stub pkgutil <<'EOF'
[ "$1" = "--expand-full" ] || exit 1
[ ! -e "$3" ] || { echo "pkgutil: destination exists: $3" >&2; exit 1; }
mkdir -p "$3"
exec /bin/cp -Rp "$T/fake-clt-src/." "$3/"
EOF
stub dd <<'EOF'
for a in "$@"; do
  case "$a" in of=*) : > "${a#of=}" ;; esac
done
echo "${DD_FAKE_ERR:-dd: error writing file: No space left on device}" >&2
exit 1
EOF
stub fsck_apfs <<'EOF'
exit 0
EOF
stub install <<'EOF'
# what is installed is root's: said in the call (checked below), not done here, where nobody is root
args=(); while [ $# -gt 0 ]; do case $1 in -o|-g) shift 2;; *) args+=("$1"); shift;; esac; done
exec /usr/bin/install "${args[@]}"
EOF
stub codesign <<'EOF'
exit 0
EOF
stub make <<'EOF'
# tools/agent's programs for the hosted system: built where O= says, as make reads it: from the directory of -C, and
# as the targets' directory, which a name with a space in it cannot be
o=; for a in "$@"; do case $a in O=*) o=${a#O=};; esac; done
case " $* " in *" -C tools/agent hosted "*) ;; *) exit 2;; esac
case $o in *[[:space:]]*) echo "make: *** No rule to make target '${o%%[[:space:]]*}'.  Stop." >&2; exit 2;; esac
[ -z "${MAKE_FAILS:-}" ] || { echo 'make: the stand-in was told to fail' >&2; exit 2; }
cd tools/agent && printf 'built-agentd\n' > "$o/xnu-agentd" && printf 'built-helper\n' > "$o/xnu-mount-workspace"
EOF
stub sudo <<'EOF'
if [ "${1:-}" = "-n" ]; then shift; fi
env_vars=()
while [[ "${1:-}" == *=* ]]; do env_vars+=("$1"); shift; done
PYTHONPATH="$T/pywrap${PYTHONPATH:+:$PYTHONPATH}" env "${env_vars[@]}" "$@"
EOF
stub hdiutil <<'EOF'
case $1 in
  info) printf '<?xml version="1.0"?><plist version="1.0"><dict><key>images</key><array/></dict></plist>\n' ;;
  attach)
    if [[ "$*" == *"-mountpoint"* ]]; then
      mp=""; while [ $# -gt 0 ]; do [ "$1" = "-mountpoint" ] && { mp="$2"; break; }; shift; done
      mkdir -p "$mp"
    else
      echo "/dev/disk25          GUID_partition_scheme"
    fi ;;
  detach) [[ "hdiutil $*" != ${RELEASE_FAILS:-} ]] || exit 1 ;;
esac
EOF
stub diskutil <<'EOF'
case $1 in
  # (answers in one write, as the real one's are: under the script's pipefail, a `diskutil info | grep -q` whose grep
  # has its match and is gone before a second write would end as a failed pipeline, now and then)
  list)
    exec cat <<'X'
   1: APFS Volume Macintosh HD disk25s1
   2: APFS Volume Data disk25s2
   3: APFS Volume Preboot disk25s3
X
    ;;
  info)
    case $2 in
      disk25s1) exec cat <<'X'
   APFS Physical Store: disk25s2
   Volume Name: Macintosh HD
   Volume UUID: AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE
X
      ;;
      disk25s2) exec cat <<'X'
   APFS Physical Store: disk25s2
   Volume Name: Data
X
      ;;
      disk25s3) exec cat <<'X'
   APFS Physical Store: disk25s2
   Volume Name: Preboot
X
      ;;
    esac ;;
  mount)
    mp=""; dev=""; while [ $# -gt 0 ]; do
      case $1 in -mountPoint) mp="$2"; shift 2;; readOnly) shift;; *) dev="$1"; shift;; esac
    done
    case "$dev" in
      disk25s1) rmdir "$mp" 2>/dev/null || true; ln -s "$T/vols/sys" "$mp" ;;
      disk25s2) rmdir "$mp" 2>/dev/null || true; ln -s "$T/vols/data" "$mp" ;;
      disk25s3) rmdir "$mp" 2>/dev/null || true; ln -s "$T/vols/preboot" "$mp" ;;
    esac ;;
  unmount)
    [[ "diskutil $*" != ${RELEASE_FAILS:-} ]] || exit 1
    mp="${2:-}"; [ "$mp" = "force" ] && mp="${3:-}"
    if [ -L "$mp" ]; then rm -f "$mp"; mkdir -p "$mp"; fi ;;
  enableOwnership) exit 0 ;;
esac
EOF

: > "$T/calls"
OUT_STAGE="$T/stage-out"
mkdir -p "$T/work-prebuilt"
printf 'keep-w-conf\n' > "$T/work-prebuilt/mac.conf"
printf 'keep-w-tc\n' > "$T/work-prebuilt/trustcache.bin"
W="$T/work-prebuilt" SRC="$V/xnumac/disk.img" APPS="$T/fake-apps" PREBUILT=1 OUT_DIR="$OUT_STAGE" \
  XCODE_APP="$T/fake-xcode.app" CLT_PKG="$T/fake-clt.pkg" ZERO_FREE=1 MERGE_OS_CRYPTEX=0 \
  /bin/bash "$T/repo/scripts/mk-macvm-disk.sh" > "$T/prebuilt.out" 2>&1
rc=$?
check 'PREBUILT=1 OUT_DIR staging exits 0' [ "$rc" = 0 ]
check 'scripts/vm.sh not called when OUT_DIR is set' not called '^vm\.sh '
check 'staged mac.img, mac.conf, trustcache.bin exist and are non-empty (no leftover mount or .mk-macvm-disk.* dirs)' bash -c 'test -s "$1/mac.img" -a -s "$1/mac.conf" -a -s "$1/trustcache.bin" && [ "$(ls -A "$1" | sort | tr "\n" " ")" = "mac.conf mac.img trustcache.bin " ] && [ -z "$(ls -A "$(dirname "$1")" | grep "^\.mk-macvm-disk\.")" ]' _ "$OUT_STAGE"
check 'OUT_DIR mode did not overwrite existing W/mac.conf or W/trustcache.bin' bash -c '[ "$(cat "$1/mac.conf")" = "keep-w-conf" ] && [ "$(cat "$1/trustcache.bin")" = "keep-w-tc" ]' _ "$T/work-prebuilt"
check 'PREBUILT=1 removed xnulinux.shell.plist' test ! -e "$T/vols/data/Library/LaunchDaemons/xnulinux.shell.plist"
check 'PREBUILT=1 omitted /private/etc/kcpassword' test ! -e "$T/vols/data/private/etc/kcpassword"
check 'ZERO_FREE=1 cleaned caches/logs/dotfiles and removed zero-fill file' test ! -e "$T/vols/data/.fseventsd" -a ! -e "$T/vols/data/.Spotlight-V100" -a ! -e "$T/vols/data/private/var/folders/.hidden" -a ! -e "$T/vols/data/private/var/vm/sleepimage" -a ! -e "$T/vols/data/private/var/log/system.log" -a ! -e "$T/vols/data/Library/Caches/com.example" -a ! -e "$T/vols/data/.xnulinux-zero-free"
check 'ZERO_FREE=1 ran dd zero-fill and fsck_apfs -n on container' bash -c 'grep -q "^dd if=/dev/zero of=.*\.xnulinux-zero-free " "$1" && grep -q "^fsck_apfs -n /dev/disk25s2$" "$1"' _ "$T/calls"
check 'XCODE_APP installed over APPS/Xcode.app and /private/var/db/xcode_select_link wired' test -f "$T/vols/data/Applications/Xcode.app/Contents/marker" -a ! -e "$T/vols/data/Applications/Xcode.app/marker" -a "$(readlink "$T/vols/data/private/var/db/xcode_select_link")" = "/Applications/Xcode.app/Contents/Developer"
check 'CLT_PKG payload installed under CommandLineTools' test -f "$T/vols/data/Library/Developer/CommandLineTools/usr/bin/clang"
check 'PREBUILT plists (no ShadowHashData, disabled daemons, literal sRGB ByHost UUID, GM Xcode license) verified' python3 - "$T/vols/data" <<'EOF'
import plistlib, sys
D = sys.argv[1]
u = plistlib.load(open(f'{D}/private/var/db/dslocal/nodes/Default/users/xnu.plist', 'rb'))
assert 'ShadowHashData' not in u and u['passwd'] == ['*'], u
dis = plistlib.load(open(f'{D}/private/var/db/com.apple.xpc.launchd/disabled.plist', 'rb'))
for k in ('com.apple.WindowServer', 'com.apple.loginwindow', 'com.apple.softwareupdated', 'com.apple.metadata.mds', 'com.apple.watchdogd'):
    assert dis.get(k) is True, (k, dis)
xc = plistlib.load(open(f'{D}/Library/Preferences/com.apple.dt.Xcode.plist', 'rb'))
assert xc['IDELastGMLicenseAgreedTo'] == 'EA2002' and xc['IDEXcodeVersionForAgreedToGMLicense'] == '27.0', xc
assert 'IDELastPTRLicenseAgreedTo' not in xc and 'IDEXcodeVersionForAgreedToPTRLicense' not in xc, xc
gp = plistlib.load(open(f'{D}/Users/xnu/Library/Preferences/ByHost/.GlobalPreferences.9C32E161-193A-5085-ADB1-9AB8299D1FC0.plist', 'rb'))
dev = gp['com.apple.ColorSync.Devices']['Device.mntr.44726F69-6456-4D00-0000-000000000001']
assert dev['CustomProfiles']['1'] == '/System/Library/ColorSync/Profiles/sRGB Profile.icc', gp
EOF

# PREBUILT=1: the host's commands and the boot's session are on the disk, root's alone to write
mode() { python3 -c 'import os, stat, sys; print(oct(stat.S_IMODE(os.stat(sys.argv[1]).st_mode)))' "$1"; }
DV=$T/vols/data
check 'PREBUILT=1 built xnu-agentd and the workspace helper for the hosted system, and installed them' eval \
  'called "^make -s -C tools/agent hosted O=" && [ "$(cat "$DV/usr/local/libexec/xnu-agentd")" = built-agentd ] &&
   [ "$(cat "$DV/usr/local/libexec/xnu-mount-workspace")" = built-helper ] &&
   [ "$(mode "$DV/usr/local/libexec/xnu-agentd")$(mode "$DV/usr/local/libexec/xnu-mount-workspace")" = 0o7550o755 ]'
check '... with the session job, as the repository has it, and its launchd job' eval \
  'cmp -s "$REPO/tools/hosted/xnulinux-session" "$DV/usr/local/libexec/xnulinux-session" && [ "$(mode "$DV/usr/local/libexec/xnulinux-session")" = 0o755 ] &&
   cmp -s "$REPO/tools/hosted/launchd/org.xnulinux.session.plist" "$DV/Library/LaunchDaemons/org.xnulinux.session.plist"'
check "... the agent's job for a login session where launchd looks, the one for a boot without a display where it does not" eval \
  'cmp -s "$REPO/tools/hosted/launchd/org.xnulinux.agentd.gui.plist" "$DV/Library/LaunchAgents/org.xnulinux.agentd.gui.plist" &&
   cmp -s "$REPO/tools/hosted/launchd/org.xnulinux.agentd.tui.plist" "$DV/usr/local/share/xnulinux/org.xnulinux.agentd.tui.plist" &&
   [ -z "$(find "$DV/Library" -name "org.xnulinux.agentd.tui.plist")" ]'
check "... the sudoers rule for the helper, readable by root alone" eval \
  'cmp -s "$REPO/tools/agent/sudoers.d/xnulinux-workspace" "$DV/private/etc/sudoers.d/xnulinux-workspace" && [ "$(mode "$DV/private/etc/sudoers.d/xnulinux-workspace")" = 0o440 ]'
check '... /workspace among the names made in the root at boot, once' [ "$(cat "$DV/private/etc/synthetic.conf")" = workspace ]
ST="$T/\.mk-macvm-disk\.[A-Za-z0-9_]*"	# the run's staging directory, as a pattern: its volumes and its work are in it
check "... all of it root's, file by file: every install says so" eval \
  '[ "$(grep -c "^install " "$T/calls")" = 6 ] && [ "$(grep -c "^install .*-o root -g wheel " "$T/calls")" = 6 ]'
check "... and the directories that lead to the programs, each one itself" called \
  "^install -d -m 755 -o root -g wheel $ST/data/usr/local $ST/data/usr/local/libexec $ST/data/usr/local/share $ST/data/usr/local/share/xnulinux\$"
check '... with nothing given away below a directory that was there' not called '^chown -R [^ ]* .*/(usr/local|private/etc)'
check '... the two programs signed where they are installed' called \
  "^codesign -f -s - $ST/data/usr/local/libexec/xnu-agentd $ST/data/usr/local/libexec/xnu-mount-workspace\$"
check '... before the trust cache is taken' eval \
  '[ "$(grep -n -m1 "^codesign " "$T/calls" | cut -d: -f1)" -lt "$(grep -n -m1 "extract-trustcache.py" "$T/calls" | cut -d: -f1)" ]'
built_in() { sed -n 's/^make .* O=//p' "$T/calls"; }	# the directory make was told to build in
check '... built in a directory of its own, which is gone' eval \
  '[[ $(built_in) =~ ^/tmp/mk-macvm-agent\.[A-Za-z0-9]{6}$ ]] && [ ! -e "$(built_in)" ]'
check '... and every plist of it is one' python3 - "$DV" <<'EOF'
import plistlib, sys
D = sys.argv[1]
for p, label in (('Library/LaunchDaemons/org.xnulinux.session.plist', 'org.xnulinux.session'),
                 ('Library/LaunchAgents/org.xnulinux.agentd.gui.plist', 'org.xnulinux.agentd.gui'),
                 ('usr/local/share/xnulinux/org.xnulinux.agentd.tui.plist', 'org.xnulinux.agentd.tui')):
    assert plistlib.load(open(f'{D}/{p}', 'rb'))['Label'] == label, p
gui = plistlib.load(open(f'{D}/Library/LaunchAgents/org.xnulinux.agentd.gui.plist', 'rb'))
assert gui['LimitLoadToSessionType'] == 'Aqua' and gui['ProgramArguments'] == ['/usr/local/libexec/xnu-agentd', '--gui'], gui
EOF

# OUT_DIR as a relative path with a space in it (the script's directories are then such ones, from the repository):
# the agent is built where make can build and the script then takes it from, which is none of them
: > "$T/calls"; rm -f "$DV/usr/local/libexec/xnu-agentd"
SRC="$V/xnumac/disk.img" PREBUILT=1 OUT_DIR='Release Images/out' MERGE_OS_CRYPTEX=0 /bin/bash "$T/repo/scripts/mk-macvm-disk.sh" > "$T/relative.out" 2>&1
rc=$?
check 'PREBUILT=1 with a relative OUT_DIR that has a space in it exits 0, the disk staged there from the repository' eval \
  '[ "$rc" = 0 ] && [ "$(ls -A "$T/repo/Release Images/out" | sort | tr "\n" " ")" = "mac.conf mac.img trustcache.bin " ]'
check '... the agent built in a directory of its own again, installed from it, and the directory gone' eval \
  '[[ $(built_in) =~ ^/tmp/mk-macvm-agent\.[A-Za-z0-9]{6}$ ]] && [ "$(cat "$DV/usr/local/libexec/xnu-agentd")" = built-agentd ] && [ ! -e "$(built_in)" ]'
check '... and nothing but the disk left beside it' [ "$(ls -A "$T/repo/Release Images")" = out ]
# ... and a build that fails ends the run, with its directory gone as well
: > "$T/calls"
check 'PREBUILT=1 with a make that fails: the run fails' not env MAKE_FAILS=1 SRC="$V/xnumac/disk.img" PREBUILT=1 OUT_DIR="$T/stage-nomake" MERGE_OS_CRYPTEX=0 \
  /bin/bash "$T/repo/scripts/mk-macvm-disk.sh" > "$T/nomake.out" 2>&1
check '... and leaves neither its build directory nor a disk' eval '[ -n "$(built_in)" ] && [ ! -e "$(built_in)" ] && [ ! -e "$T/stage-nomake" ] && [ -z "$(ls -A "$T" | grep "^\.mk-macvm-disk\.")" ]'

# OUT_DIR=/ is an output directory that exists, not "no OUT_DIR": refused before any disk tool or the VM is reached
: > "$T/calls"
check 'OUT_DIR=/ is refused' not env SRC="$HOME/fresh.img" OUT_DIR=/ /bin/bash "$T/repo/scripts/mk-macvm-disk.sh" > "$T/root.out" 2>&1
check 'OUT_DIR=/ is reported as existing' grep -q '^OUT_DIR=/: already exists$' "$T/root.out"
check 'OUT_DIR=/ never calls hdiutil, diskutil or vm.sh' not called '^(hdiutil|diskutil|vm\.sh) '

# ZERO_FREE=1 must propagate non-ENOSPC dd errors instead of swallowing them
rm -rf "$T/work-dderr" "$T/stage-dderr"
: > "$T/calls"
check 'ZERO_FREE=1 propagates non-ENOSPC dd errors' not env DD_FAKE_ERR="dd: Permission denied" \
  W="$T/work-dderr" SRC="$V/xnumac/disk.img" PREBUILT=1 OUT_DIR="$T/stage-dderr" ZERO_FREE=1 MERGE_OS_CRYPTEX=0 \
  /bin/bash "$T/repo/scripts/mk-macvm-disk.sh" > "$T/dderr.out" 2>&1
# ... and the failed run takes down what it had mounted then (the cryptex images were detached already), last first
released() { grep -E '^(diskutil unmount force|hdiutil detach .* -force)' "$T/calls" | sed 's|/[^ ]*/\.mk-macvm-disk\.[^/]*/||' | paste -sd, -; }
staged() { ls -A "$T" | grep '^\.mk-macvm-disk\.'; }	# the staging directory of a run with OUT_DIR=$T/...
volumes='diskutil unmount force preboot,diskutil unmount force sys,diskutil unmount force data,hdiutil detach /dev/disk25 -force'
check 'a run failing with volumes mounted force-unmounts exactly those and detaches its image' [ "$(released)" = "$volumes" ]

# A run failing with a cryptex image attached detaches that first (an unmount would leave Preboot, which has the image's
# file, busy), then removes its staging directory. With something that cannot be released, the directory is kept.
cx_fails() {	# cx_fails [the release that fails too, as a pattern of its command line]
  : > "$T/calls"
  env DITTO_CX_FAILS=1 RELEASE_FAILS="${1:-}" SRC="$V/xnumac/disk.img" OUT_DIR="$T/stage-cx" MERGE_OS_CRYPTEX=0 \
    /bin/bash "$T/repo/scripts/mk-macvm-disk.sh" > "$T/cx.out" 2>&1
}
check 'a failing cryptex copy fails the run' not cx_fails
check '... which, not being PREBUILT=1, built no agent' not called '^make '
check '... which force-detaches the cryptex image before it unmounts Preboot' [ "$(released)" = "hdiutil detach cx -force,$volumes" ]
check '... and removes its staging directory' not staged
for held in 'diskutil unmount force */preboot' 'hdiutil detach */cx -force' 'hdiutil detach /dev/disk25 -force'; do
  check "with '$held' failing, the run fails" not cx_fails "$held"
  check '... releases the rest all the same' [ "$(released)" = "hdiutil detach cx -force,$volumes" ]
  check '... and keeps its staging directory, saying so' eval '[ -s "$T/$(staged)/mac.img" ] && grep -q "^cleanup: $T/$(staged) is kept" "$T/cx.out"'
  rm -rf "$T"/.mk-macvm-disk.*
done

# CLT_PKG must reject install-location containing ..
cat > "$T/fake-clt-src/CLTools_Executables.pkg/PackageInfo" <<'EOF'
<pkg-info install-location="/Library/../../etc"/>
EOF
rm -rf "$T/work-cltbad" "$T/stage-cltbad"
check 'CLT_PKG rejects install-location with ..' not env \
  W="$T/work-cltbad" SRC="$V/xnumac/disk.img" PREBUILT=1 OUT_DIR="$T/stage-cltbad" CLT_PKG="$T/fake-clt.pkg" MERGE_OS_CRYPTEX=0 \
  /bin/bash "$T/repo/scripts/mk-macvm-disk.sh" > "$T/cltbad.out" 2>&1

[ $FAILED = 0 ] || sed 's/^/    | /' "$T/out" "$T/link.out" "$T/prebuilt.out" "$T/relative.out" "$T/nomake.out" "$T/root.out" "$T/dderr.out" "$T/cx.out" "$T/calls"
finish
