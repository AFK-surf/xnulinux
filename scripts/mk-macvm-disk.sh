#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# On the macOS host: the hosted system's disk from a macOS VM disk installed by Apple's own installer, then sent to
# the xnupoc VM as /var/tmp/mac.img (xnu.ko disk=, kexts/XnuDisk; boot-arg rd=<its system volume>).
#
# `tart create xnumac --from-ipsw latest` installs macOS with Virtualization.framework, as Apple's own VMs are installed: the
# whole Apple Silicon layout (iBootSystemContainer with xART and Hardware, the main container with the System and Data
# volume group and Preboot with the cryptexes, the Recovery container). The sealed System volume stays as installed; what the
# hosted system needs is added to the Data volume only:
#  - the local user, automatic login, Setup Assistant done (tools/hosted/gui-user.py)
#  - the CPU Metal plugin in /Library/GPUBundles (the GPU line's dist/XnuCpuMetal.bundle), if it was built: without
#    it the hosted system has no Metal device at all (the bundle is the metal2vulkan/lavapipe CPU rendering path)
#  - a root shell on /dev/console (xnulinux.shell), the hosted system's console
#  - launchd's disabled list for daemons of hardware the hosted system has not (watchdog, audio, ...) and Rosetta's
# and the static trust cache of that macOS build, for xnu.ko trustcache=. Apple's files stay on this host and in the VM.
# SRC: the installed disk (default ~/.tart/vms/xnumac/disk.img: a VM of another NAME needs SRC=~/.tart/vms/NAME/disk.img).
# Optional offline prebuilt factory knobs (defaults preserve the local dev-VM flow):
#  - OUT_DIR=<dir>              : stage mac.img, mac.conf and trustcache.bin locally (skip scripts/vm.sh)
#  - PREBUILT=1                 : golden-disk mode (gui-user.py --no-password, no xnulinux.shell; disables WindowServer
#                                 and loginwindow by default for zero-overhead headless boots, while pre-writing the ByHost
#                                 sRGB profile for the hosted unique-chip-id so on-demand GUI sessions get sRGB immediately).
#                                 The disk runs the host's commands and serves boots with and without a display:
#                                 xnu-agentd, the workspace's helper with its sudoers rule and mount point (tools/agent),
#                                 and the job that makes each boot's session (tools/hosted/xnulinux-session)
#  - XCODE_APP=<path/Xcode.app> : copy Xcode.app into /Applications, link xcode-select, write license acceptance keys
#  - CLT_PKG=<path/CLT.pkg>     : expand Command Line Tools package into /Library/Developer/CommandLineTools
#  - ZERO_FREE=1                : purge caches/logs, zero free space on Data before unmount, verify with fsck_apfs -n
set -euo pipefail
cd "$(dirname "$0")/.."
V="bash scripts/vm.sh"
SRC=${SRC:-$HOME/.tart/vms/xnumac/disk.img}; W=${W:-$PWD/../macvm}; IMG=$W/mac.img
APPS_DIR=${APPS:-$W/../apps}
PREBUILT=${PREBUILT:-0}
OUT_DIR=${OUT_DIR:-}
# "/" keeps its slash: stripped to nothing it would read as "no OUT_DIR" and the run would send to the VM instead of
# refusing an output directory that exists.
[ "$OUT_DIR" = / ] || OUT_DIR=${OUT_DIR%/}
XCODE_APP=${XCODE_APP:-}
CLT_PKG=${CLT_PKG:-}
ZERO_FREE=${ZERO_FREE:-0}
CLT_TMP=""
AGENT_TMP=""
STAGE_DIR=""
IMG_TMP=""
DEV=""
# The mount points this run has mounted and not unmounted yet, in the order it mounted them, each with what is mounted
# there: a volume of $DEV, or a disk image attached on it (a cryptex). They and $DEV are all that cleanup takes down:
# $W is a shared work directory, and a run that fails before its own attach must leave what another run has mounted
# there alone.
MOUNTED=()
mounted() { MOUNTED+=("volume $1"); }
attached() { MOUNTED+=("image $1"); }
unmounted() {
  local m keep=()
  for m in ${MOUNTED[@]+"${MOUNTED[@]}"}; do [ "${m#* }" = "$1" ] || keep+=("$m"); done
  MOUNTED=(${keep[@]+"${keep[@]}"})
}
# Validate inputs before any hdiutil call or file mutation so a bad invocation never removes an existing $W/mac.img.
if [ ! -f "$SRC" ] || [ ! -r "$SRC" ]; then echo "SRC=$SRC: not a readable file" >&2; exit 1; fi
# GPU is this host's own setting: an explicitly given path that does not hold a bundle is a mistake, not "build
# without one" (that is what leaving GPU unset is for).
if [ -n "${GPU-}" ] && [ ! -d "$GPU" ]; then echo "GPU=$GPU: no such bundle" >&2; exit 1; fi
if [ -n "$XCODE_APP" ] && [ ! -d "$XCODE_APP" ]; then echo "XCODE_APP=$XCODE_APP: no such app bundle" >&2; exit 1; fi
if [ -n "$CLT_PKG" ] && [ ! -f "$CLT_PKG" ]; then echo "CLT_PKG=$CLT_PKG: no such package" >&2; exit 1; fi
if [ -n "$OUT_DIR" ] && [ -e "$OUT_DIR" ]; then echo "OUT_DIR=$OUT_DIR: already exists" >&2; exit 1; fi
# Refuse to overwrite SRC with any artifact path in $W or $OUT_DIR.
python3 - "$SRC" \
  "$W/mac.img" "$W/mac.conf" "$W/trustcache.bin" \
  "${OUT_DIR:+$OUT_DIR/mac.img}" "${OUT_DIR:+$OUT_DIR/mac.conf}" "${OUT_DIR:+$OUT_DIR/trustcache.bin}" <<'PY'
import os, sys

src = sys.argv[1]
src_real = os.path.realpath(src)
for dst in sys.argv[2:]:
    if not dst:
        continue
    if os.path.realpath(dst) == src_real or (os.path.exists(dst) and os.path.samefile(src, dst)):
        sys.exit(f"refusing to overwrite SRC ({src}) with output path {dst}")
PY
GPU=${GPU:-$PWD/gpu/xnu-cpu-metal/dist/XnuCpuMetal.bundle}
# bluetoothd: no Bluetooth controller; it fails to boot the chip and exits, and launchd starts it again every few seconds
DISABLE_BASE="com.apple.watchdogd com.apple.iomfb_bics_daemon com.apple.audiomxd com.apple.audio.coreaudiod com.apple.PerfPowerServices
 com.apple.PerfPowerServicesExtended com.apple.oahd com.apple.oahd-root-helper com.apple.bluetoothd"
if [ "$PREBUILT" = 1 ]; then
  DISABLE_BASE="$DISABLE_BASE com.apple.WindowServer com.apple.loginwindow com.apple.softwareupdated com.apple.metadata.mds"
fi
DISABLE="$DISABLE_BASE ${DISABLE:-}"
# Runs only when the run has failed (a run that succeeds takes the trap off first), so the exit status is not 0 already.
cleanup() {
  local i m held=0
  for ((i = ${#MOUNTED[@]} - 1; i >= 0; i--)); do	# last mounted first: the cryptex image is a file on Preboot
    m=${MOUNTED[i]#* }
    case ${MOUNTED[i]%% *} in
      # detached, not unmounted: an unmount leaves the image's device attached, and Preboot, which has its file, busy
      image) hdiutil detach "$m" -force >/dev/null 2>&1;;
      volume) diskutil unmount force "$m" >/dev/null 2>&1;;
    esac || { echo "cleanup: $m is still mounted" >&2; held=1; }
  done
  if [ -n "${DEV:-}" ]; then
    hdiutil detach "$DEV" -force >/dev/null 2>&1 || { echo "cleanup: $DEV is still attached" >&2; held=1; }
  fi
  if [ -n "${IMG_TMP:-}" ]; then
    rm -f "$IMG_TMP" || true
  fi
  if [ -n "${CLT_TMP:-}" ]; then
    rm -rf "$CLT_TMP" || true
  fi
  if [ -n "${AGENT_TMP:-}" ]; then
    rm -rf "$AGENT_TMP" || true
  fi
  if [ -n "${STAGE_DIR:-}" ]; then
    if [ $held = 0 ]; then
      rm -rf "$STAGE_DIR" || true
    else	# rm -rf would go into the volumes still mounted in it, and take the file of an image still attached
      echo "cleanup: $STAGE_DIR is kept: remove it once the above is released" >&2
    fi
  fi
}
trap cleanup EXIT
if [ -n "$OUT_DIR" ]; then
  mkdir -p "$(dirname "$OUT_DIR")"
  STAGE_DIR=$(mktemp -d "$(dirname "$OUT_DIR")/.mk-macvm-disk.XXXXXX")
  W="$STAGE_DIR"
  IMG="$W/mac.img"
fi
# Check currently attached images (capturing hdiutil info and python3 exit codes independently):
# refuse to run if SRC is attached, under this name or another of the same file (never force-detach the caller's input
# disk), and in non-staged mode detach only a previously attached copy of this exact $IMG path (without -force, so a
# busy image fails loudly).
info_plist=$(hdiutil info -plist)
DETACH_IMG=""
if [ -z "$STAGE_DIR" ]; then DETACH_IMG="$IMG"; fi
devs=$(printf '%s' "$info_plist" | python3 -c 'import plistlib, sys, os
src = sys.argv[1]
img_real = os.path.realpath(sys.argv[2]) if sys.argv[2] else None
for i in plistlib.loads(sys.stdin.buffer.read()).get("images", []):
    p = i.get("image-path", "")
    if not p:
        continue
    if os.path.exists(p) and os.path.samefile(p, src):
        sys.exit(f"SRC={src} is currently attached; detach it before running mk-macvm-disk.sh")
    if img_real is not None and os.path.realpath(p) == img_real:
        print(*[e["dev-entry"] for e in i.get("system-entities", []) if e.get("content-hint") == "GUID_partition_scheme"])' \
  "$SRC" "$DETACH_IMG")
for d in $devs; do
  hdiutil detach "$d" >/dev/null
done
mkdir -p "$W"
if [ -n "$STAGE_DIR" ]; then
  cp -c "$SRC" "$IMG"	# an APFS clone of the installed disk: the installed one stays pristine
else
  IMG_TMP="$IMG.tmp.$$"
  cp -c "$SRC" "$IMG_TMP"
  mv -f "$IMG_TMP" "$IMG"
  IMG_TMP=""
fi
DEV=$(hdiutil attach -imagekey diskimage-class=CRawDiskImage -nomount "$IMG" 2>/dev/null | awk '/GUID_partition_scheme/{print $1}')
sleep 3	# the containers' synthesized disks appear after the attach returns
vol() {	# the APFS volume named $1 in the main container of this image (the names the installer gives)
  for v in $(diskutil list | awk '/APFS Volume/ {print $NF}'); do
    diskutil info "$v" | grep -q "APFS Physical Store: *$(basename "$DEV")s2$" || continue
    diskutil info "$v" | grep -q "Volume Name: *$1$" && { echo "$v"; return; }
  done
}
DATA=$(vol Data); SYS=$(vol "Macintosh HD"); PRE=$(vol Preboot)
echo "image on $DEV: system $SYS, data $DATA, preboot $PRE"
mkdir -p "$W/data" "$W/sys" "$W/preboot"
diskutil mount -mountPoint "$W/data" "$DATA" >/dev/null; mounted "$W/data"; sudo -n diskutil enableOwnership "$W/data" >/dev/null
diskutil mount readOnly -mountPoint "$W/sys" "$SYS" >/dev/null; mounted "$W/sys"
diskutil mount -mountPoint "$W/preboot" "$PRE" >/dev/null; mounted "$W/preboot"; sudo -n diskutil enableOwnership "$W/preboot" >/dev/null
D=$W/data
# The system keybag the installer and the first boot made is sealed to the keys of the VM it ran in (Apple's virtual
# platform keystore, xART in that VM's auxiliary storage); the hosted keystore (kexts/XnuEAN) has its own, so
# applekeystored would wait on a bag it cannot open. Without one it makes a new bag on first boot, as after a restore.
echo "keybags: $(sudo -n ls "$D/private/var/keybags" 2>/dev/null | tr '\n' ' ')"
sudo -n rm -f "$D"/private/var/keybags/*
if [ "$PREBUILT" = 1 ]; then
  sudo -n python3 tools/hosted/gui-user.py --no-password "$D" "$W/sys/System/Library/User Template"
else
  sudo -n python3 tools/hosted/gui-user.py "$D" "$W/sys/System/Library/User Template"
fi
sudo -n mkdir -p "$D/Library/GPUBundles" "$D/Library/LaunchDaemons" "$D/private/var/db/com.apple.xpc.launchd"
# The disk is a clone of a configurable SRC, which may already carry a bundle: clear it either way, so the disk has
# exactly the bundle this run was told about.
sudo -n rm -rf "$D/Library/GPUBundles/XnuCpuMetal.bundle"
if [ -d "$GPU" ]; then
  sudo -n ditto "$GPU" "$D/Library/GPUBundles/XnuCpuMetal.bundle"
  sudo -n chown -R root:wheel "$D/Library/GPUBundles"
else
  echo "no GPU bundle at $GPU: the hosted system runs without a Metal device"
fi
# PREBUILT=1: the host's commands and the boot's session. xnu-agentd and the workspace's helper are built here, for
# this Mac's architecture, which is the hosted system's. Everything is root's and nobody else's to write: the helper is
# what the user may run as root, and the session job runs as root at every boot. So are the directories that lead to
# them (each one itself: what else is in them is not this script's). The two programs are signed where they are
# installed (ad hoc, over the linker's own signature), before the trust cache is taken further down.
if [ "$PREBUILT" = 1 ]; then
  # (not in $W, which is the caller's: make reads O= from tools/agent, and as targets, which a name with a space in it
  # is not)
  AGENT_TMP=$(mktemp -d /tmp/mk-macvm-agent.XXXXXX)
  make -s -C tools/agent hosted O="$AGENT_TMP"
  L=$D/usr/local
  sudo -n install -d -m 755 -o root -g wheel "$L" "$L/libexec" "$L/share" "$L/share/xnulinux"
  sudo -n mkdir -p "$D/Library/LaunchAgents" "$D/private/etc/sudoers.d"
  sudo -n install -m 755 -o root -g wheel "$AGENT_TMP/xnu-agentd" "$AGENT_TMP/xnu-mount-workspace" tools/hosted/xnulinux-session "$L/libexec/"
  sudo -n codesign -f -s - "$L/libexec/xnu-agentd" "$L/libexec/xnu-mount-workspace"
  sudo -n install -m 644 -o root -g wheel tools/hosted/launchd/org.xnulinux.session.plist "$D/Library/LaunchDaemons/"
  sudo -n install -m 644 -o root -g wheel tools/hosted/launchd/org.xnulinux.agentd.gui.plist "$D/Library/LaunchAgents/"
  # (not where launchd looks by itself: the session job loads it, in a boot without a display)
  sudo -n install -m 644 -o root -g wheel tools/hosted/launchd/org.xnulinux.agentd.tui.plist "$L/share/xnulinux/"
  sudo -n install -m 440 -o root -g wheel tools/agent/sudoers.d/xnulinux-workspace "$D/private/etc/sudoers.d/"
  # /workspace, where the helper mounts: the system volume's root is read-only, and synthetic.conf's names are made
  # in it at each boot
  sudo -n grep -qx workspace "$D/private/etc/synthetic.conf" 2>/dev/null ||
    echo workspace | sudo -n tee -a "$D/private/etc/synthetic.conf" >/dev/null
  rm -rf "$AGENT_TMP"
  AGENT_TMP=""
  echo "agent: xnu-agentd, xnu-mount-workspace, the session job"
fi
# Third-party applications for the hosted system (e.g. Google Chrome, fetched from its vendor on this host; never in the
# repo): every *.app in $APPS goes to /Applications on the Data volume.
for a in "$APPS_DIR"/*.app; do
  [ -d "$a" ] || continue
  app_name=$(basename "$a")
  if [ -n "$XCODE_APP" ] && [ "$app_name" = "Xcode.app" ]; then continue; fi
  sudo -n rm -rf "$D/Applications/$app_name"; sudo -n ditto "$a" "$D/Applications/$app_name"
  sudo -n chown -R root:admin "$D/Applications/$app_name"; echo "app: $app_name"
done
# Optional offline Xcode.app injection (after $APPS so an explicit XCODE_APP is never overwritten):
# copy bundle, wire /private/var/db/xcode_select_link (macOS 27 xcode-select path), record license acceptance keys.
if [ -n "$XCODE_APP" ]; then
  sudo -n rm -rf "$D/Applications/Xcode.app"
  sudo -n ditto "$XCODE_APP" "$D/Applications/Xcode.app"
  sudo -n chown -R root:wheel "$D/Applications/Xcode.app"
  sudo -n mkdir -p "$D/private/var/db" "$D/Library/Preferences"
  sudo -n ln -sfn /Applications/Xcode.app/Contents/Developer "$D/private/var/db/xcode_select_link"
  sudo -n D="$D" XCODE_APP="$XCODE_APP" python3 - <<'PY'
import os, plistlib

D, app = os.environ["D"], os.environ["XCODE_APP"]
with open(os.path.join(app, "Contents", "Resources", "LicenseInfo.plist"), "rb") as f:
    lic = plistlib.load(f)
lic_id, lic_type = lic["licenseID"], lic.get("licenseType", "GM")
with open(os.path.join(app, "Contents", "Info.plist"), "rb") as f:
    ver = plistlib.load(f)["CFBundleShortVersionString"]
p = os.path.join(D, "Library", "Preferences", "com.apple.dt.Xcode.plist")
if os.path.exists(p):
    with open(p, "rb") as f:
        prefs = plistlib.load(f)
else:
    prefs = {}
if lic_type == "GM":
    prefs["IDELastGMLicenseAgreedTo"] = lic_id
    prefs["IDEXcodeVersionForAgreedToGMLicense"] = ver
else:
    prefs["IDELastPTRLicenseAgreedTo"] = lic_id
    prefs["IDEXcodeVersionForAgreedToPTRLicense"] = ver
with open(p, "wb") as f:
    plistlib.dump(prefs, f, fmt=plistlib.FMT_BINARY)
os.chown(p, 0, 0)
os.chmod(p, 0o644)
print(f"xcode: {ver} ({lic_type} license {lic_id})")
PY
fi
# Optional offline Command Line Tools package injection.
if [ -n "$CLT_PKG" ]; then
  CLT_TMP=$(mktemp -d "$W/clt.XXXXXX")
  pkgutil --expand-full "$CLT_PKG" "$CLT_TMP/exp"
  sudo -n D="$D" CLT_DIR="$CLT_TMP/exp" python3 - <<'PY'
import os, subprocess, sys, xml.etree.ElementTree as ET

D, clt_dir = os.environ["D"], os.environ["CLT_DIR"]
d_real = os.path.realpath(D)
payloads = []
for root, dirs, _ in os.walk(clt_dir):
    if "Payload" in dirs:
        payloads.append(root)
        dirs.remove("Payload")
if not payloads:
    sys.exit(f"{clt_dir}: no Payload directory found in CLT_PKG")
for pkg_root in sorted(payloads):
    loc = "/"
    pi = os.path.join(pkg_root, "PackageInfo")
    if os.path.isfile(pi):
        loc = ET.parse(pi).getroot().attrib.get("install-location", "/")
    parts = [part for part in loc.split("/") if part]
    if any(part == ".." for part in parts):
        sys.exit(f"{pi}: unsafe install-location {loc!r}")
    target = os.path.realpath(os.path.join(d_real, *parts)) if parts else d_real
    if target != d_real and not target.startswith(d_real + os.sep):
        sys.exit(f"{pi}: install-location {loc!r} escapes target volume")
    os.makedirs(target, exist_ok=True)
    subprocess.run(["ditto", os.path.join(pkg_root, "Payload"), target], check=True)
clt_dst = os.path.join(D, "Library", "Developer", "CommandLineTools")
clang = os.path.join(clt_dst, "usr", "bin", "clang")
if not os.path.exists(clang):
    sys.exit(f"{clt_dir}: CLT_PKG did not install {clang}")
subprocess.run(["chown", "-R", "root:wheel", clt_dst], check=True)
print(f"clt: installed {len(payloads)} payload(s)")
PY
  rm -rf "$CLT_TMP"
  CLT_TMP=""
fi
sudo -n D="$D" DISABLE="$DISABLE" PREBUILT="$PREBUILT" python3 - <<'PY'
import hashlib, os, plistlib, struct, uuid
D = os.environ["D"]
prebuilt = os.environ.get("PREBUILT") == "1"
shell_plist = D + "/Library/LaunchDaemons/xnulinux.shell.plist"
if prebuilt:
    if os.path.lexists(shell_plist):
        os.unlink(shell_plist)
else:
    shell = {"Label": "xnulinux.shell", "ProgramArguments": ["/bin/bash", "-i"], "RunAtLoad": True,
             "StandardInPath": "/dev/console", "StandardOutPath": "/dev/console", "StandardErrorPath": "/dev/console",
             "EnvironmentVariables": {"HOME": "/var/root", "LOGNAME": "root", "USER": "root", "SHELL": "/bin/bash", "TERM": "dumb",
                                      "PATH": "/bin:/usr/bin:/sbin:/usr/sbin", "PS1": "xnulinux# "}}
    with open(shell_plist, "wb") as f:
        plistlib.dump(shell, f)
    os.chown(shell_plist, 0, 0); os.chmod(shell_plist, 0o644)
# No display or system sleep: a hosted display has no one to wake it, and its sleep locks the screen after ten idle
# minutes (loginwindow's lock-screen request, reason 5), taking the session to the lock screen.
awake = {"Label": "xnulinux.awake", "RunAtLoad": True,
         "ProgramArguments": ["/usr/bin/pmset", "-a", "displaysleep", "0", "sleep", "0", "disksleep", "0"]}
p = D + "/Library/LaunchDaemons/xnulinux.awake.plist"
with open(p, "wb") as f:
    plistlib.dump(awake, f)
os.chown(p, 0, 0); os.chmod(p, 0o644)
# Preboot read-write, as apfs_boot_util mounts it on a Mac: the kernel mounts it before launchd (for the cryptexes'
# contents) and APFS gives the kernel's mount read-only; apfs_boot_util then finds it mounted and leaves it. cryptexd
# keeps its state there and aborts on a read-only one, every twenty minutes.
preboot = {"Label": "xnulinux.preboot", "RunAtLoad": True,
           "ProgramArguments": ["/sbin/mount", "-u", "-o", "rw,nobrowse", "/System/Volumes/Preboot"]}
p = D + "/Library/LaunchDaemons/xnulinux.preboot.plist"
with open(p, "wb") as f:
    plistlib.dump(preboot, f)
os.chown(p, 0, 0); os.chmod(p, 0o644)
# No screen saver either: after its idle time (no keyboard or pointer input: a hosted system with no one at it) it plays
# the aerial wallpaper's video, which without the GPU bridge decodes in software and takes both of a two-CPU system's
# CPUs, then locks the session. The setting is the user's, per host (ByHost, by IOPlatformUUID), so it is made at login.
nosaver = {"Label": "xnulinux.nosaver", "RunAtLoad": True, "LimitLoadToSessionType": "Aqua",
           "ProgramArguments": ["/usr/bin/defaults", "-currentHost", "write", "com.apple.screensaver", "idleTime", "-int", "0"]}
os.makedirs(D + "/Library/LaunchAgents", exist_ok=True)
p = D + "/Library/LaunchAgents/xnulinux.nosaver.plist"
with open(p, "wb") as f:
    plistlib.dump(nosaver, f)
os.chown(p, 0, 0); os.chmod(p, 0o644)
p = D + "/private/var/db/com.apple.xpc.launchd/disabled.plist"
if os.path.exists(p):
    with open(p, "rb") as f:
        disabled = plistlib.load(f)
else:
    disabled = {}
disabled.update({label: True for label in os.environ["DISABLE"].split()})
with open(p, "wb") as f:
    plistlib.dump(disabled, f)
os.chown(p, 0, 0); os.chmod(p, 0o644)
# The hosted keyboard's type (ANSI), as Keyboard Setup Assistant records it for a keyboard it cannot identify by itself
# (xnulinux Keyboard, vendor 0x1209, product 0x5801: "<product>-<vendor>-0"); without it the assistant opens at each login.
p = D + "/Library/Preferences/com.apple.keyboardtype.plist"
os.makedirs(os.path.dirname(p), exist_ok=True)
with open(p, "wb") as f:
    plistlib.dump({"keyboardtype": {"22529-4617-0": 40}}, f)
os.chown(p, 0, 0); os.chmod(p, 0o644)
# Offline ColorSync sRGB binding for the hosted display (tools/hosted/display-srgb.sh), keyed by the IOPlatformUUID
# XNU's IOPlatformExpertDevice::generatePlatformUUID derives from xnu_main.c's fixed chip-id (0xfe00) and unique-chip-id.
# PREBUILT=1 disables WindowServer/loginwindow by default for zero-overhead headless boots, while pre-writing this ByHost
# sRGB binding so graphical sessions that enable WindowServer on demand get sRGB immediately.
if prebuilt:
    space = bytes.fromhex("A6DD4CCBB5E84AF5ACDDB6DC6A0542B8")
    digest = bytearray(hashlib.sha1(space + struct.pack("<QI", 0x0000584e554c4e58, 0xfe00)).digest()[:16])
    digest[6] = (digest[6] & 0x0F) | 0x50
    digest[8] = (digest[8] & 0x3F) | 0x80
    host_uuid = str(uuid.UUID(bytes=bytes(digest))).upper()
    byhost = D + "/Users/xnu/Library/Preferences/ByHost"
    os.makedirs(byhost, exist_ok=True)
    os.chown(byhost, 501, 20); os.chmod(byhost, 0o700)
    gp_path = f"{byhost}/.GlobalPreferences.{host_uuid}.plist"
    if os.path.exists(gp_path):
        with open(gp_path, "rb") as f:
            gp = plistlib.load(f)
    else:
        gp = {}
    devs = dict(gp.get("com.apple.ColorSync.Devices", {}))
    devs["Device.mntr.44726F69-6456-4D00-0000-000000000001"] = {
        "CustomProfiles": {"1": "/System/Library/ColorSync/Profiles/sRGB Profile.icc"}
    }
    gp["com.apple.ColorSync.Devices"] = devs
    with open(gp_path, "wb") as f:
        plistlib.dump(gp, f, fmt=plistlib.FMT_BINARY)
    os.chown(gp_path, 501, 20); os.chmod(gp_path, 0o600)
# Per-process memory limits (jetsam high-water marks) off: the CPU Metal device does a GPU's work in the process that asks
# for it (WebKit's GPU process, WindowServer), over the limits set for a real GPU's clients. launchd applies sysctl.conf.
p = D + "/private/etc/sysctl.conf"
os.makedirs(os.path.dirname(p), exist_ok=True)
with open(p, "w") as f:
    f.write("kern.memorystatus_highwater_enabled=0\n")
os.chown(p, 0, 0); os.chmod(p, 0o644)
summary = "prebuilt (no console shell, sRGB ByHost)" if prebuilt else "console shell job"
print("%s, no screen saver, %d daemons disabled, keyboard type, sysctl.conf" % (summary, len(disabled)))
PY
# The boot cryptexes' contents where dyld finds them without a graft: on a Mac, dyld in launchd grafts the OS and App
# cryptexes (Preboot/<group>/cryptex1/current/{os,app}.dmg) onto Preboot/Cryptexes/{OS,App} from the ignition blob
# AppleImage4 makes out of iBoot's boot object manifests; a hosted boot has neither, so the images' trees are copied in.
CX=$(ls -d "$W"/preboot/*/cryptex1/current | head -1)
for c in OS:os App:app; do
  mkdir -p "$W/cx"; hdiutil attach -readonly -nobrowse -mountpoint "$W/cx" "$CX/${c#*:}.dmg" >/dev/null; attached "$W/cx"
  sudo -n rm -rf "$W/preboot/Cryptexes/${c%%:*}"; sudo -n mkdir -p "$W/preboot/Cryptexes/${c%%:*}"
  sudo -n ditto "$W/cx" "$W/preboot/Cryptexes/${c%%:*}"
  hdiutil detach "$W/cx" >/dev/null; unmounted "$W/cx"
  echo "cryptex ${c%%:*}: $(sudo -n du -sh "$W/preboot/Cryptexes/${c%%:*}" | cut -f1)"
done
# ... and on the system volume too: dyld looks for a library outside the shared cache at its install name (e.g.
# /usr/lib/libLaunchServicesSupport.dylib, which loginwindow and the Dock link) and adds the OS cryptex's prefix only
# when the cryptex is grafted. The cryptex's files are merged into the system volume (nothing of the system's own is
# replaced), as the libraries sat before macOS moved them into the cryptex. This unseals the system volume; the hosted
# kernel mounts an unsealed root when SIP allows it (lp-sip0 0x800).
if [ "${MERGE_OS_CRYPTEX:-1}" = 1 ]; then
  diskutil unmount "$W/sys" >/dev/null; unmounted "$W/sys"
  mkdir -p "$W/sysrw" "$W/cx"
  if sudo -n mount -t apfs -o rw,nobrowse "/dev/$SYS" "$W/sysrw"; then
    mounted "$W/sysrw"
    hdiutil attach -readonly -nobrowse -mountpoint "$W/cx" "$CX/os.dmg" >/dev/null; attached "$W/cx"
    for d in usr/lib usr/libexec usr/bin usr/sbin usr/share System/iOSSupport; do
      [ -d "$W/cx/$d" ] && sudo -n mkdir -p "$W/sysrw/$d" && sudo -n cp -Rpn "$W/cx/$d/." "$W/sysrw/$d/" 2>/dev/null || true	# cp -n exits 1 when it skips files
    done
    for e in "$W"/cx/System/Library/*; do
      n=$(basename "$e"); [ "$n" = dyld ] && continue
      if [ -d "$e" ]; then
        sudo -n mkdir -p "$W/sysrw/System/Library/$n"; sudo -n cp -Rpn "$e/." "$W/sysrw/System/Library/$n/" 2>/dev/null || true
      else
        sudo -n cp -pn "$e" "$W/sysrw/System/Library/" 2>/dev/null || true
      fi
    done
    hdiutil detach "$W/cx" >/dev/null; unmounted "$W/cx"
    echo "OS cryptex merged into the system volume: $(ls "$W/sysrw/usr/lib/libLaunchServicesSupport.dylib" 2>&1)"
    sync; sudo -n umount "$W/sysrw"; unmounted "$W/sysrw"
  else
    echo "cannot mount the system volume read-write"
  fi
  diskutil mount readOnly -mountPoint "$W/sys" "$SYS" >/dev/null; mounted "$W/sys"
fi
sudo -n python3 scripts/extract-trustcache.py "$W/trustcache.bin" "$W/preboot"
# what the boot needs to know of this disk (scripts/xnulinux-boot.sh): the system volume's APFS UUID (/chosen
# root-matching) and its volume group's (boot-uuid; Preboot/<group> holds the boot files)
{ echo "ROOT_UUID=$(diskutil info "$SYS" | awk -F': *' '/Volume UUID/{print $2; exit}')"
  echo "BOOT_UUID=$(basename "$(dirname "$(dirname "$CX")")")"
  grep -h -A1 ProductVersion "$W/sys/System/Library/CoreServices/SystemVersion.plist" | tr -d '\t\n' | sed 's/.*<string>\(.*\)<\/string>.*/MACOS=\1\n/'
} > "$W/mac.conf"; cat "$W/mac.conf"
grep -h -A1 ProductVersion "$W/sys/System/Library/CoreServices/SystemVersion.plist" | tr -d '\t\n'; echo
if [ "$ZERO_FREE" = 1 ]; then
  sudo -n rm -rf "$D/.fseventsd" "$D/.Spotlight-V100"
  for d in "$D/private/var/folders" "$D/private/var/vm" "$D/private/var/log" "$D/Library/Caches"; do
    [ -d "$d" ] && sudo -n find "$d" -mindepth 1 -maxdepth 1 -exec rm -rf -- {} +
  done
  dd_err=$(mktemp)
  dd_rc=0
  sudo -n dd if=/dev/zero of="$D/.xnulinux-zero-free" bs=1048576 2>"$dd_err" || dd_rc=$?
  if [ "$dd_rc" != 0 ] && ! grep -qi 'No space left on device' "$dd_err"; then
    cat "$dd_err" >&2
    rm -f "$dd_err"
    sudo -n rm -f "$D/.xnulinux-zero-free" || true
    exit "$dd_rc"
  fi
  rm -f "$dd_err"
  sudo -n rm -f "$D/.xnulinux-zero-free"
  sync
fi
diskutil unmount "$W/data" >/dev/null; unmounted "$W/data"
diskutil unmount "$W/sys" >/dev/null; unmounted "$W/sys"
diskutil unmount "$W/preboot" >/dev/null; unmounted "$W/preboot"
if [ "$ZERO_FREE" = 1 ]; then
  sudo -n fsck_apfs -n "${DEV}s2"
fi
hdiutil detach "$DEV" >/dev/null
DEV=""
if [ -n "$OUT_DIR" ]; then
  for m in "$STAGE_DIR/cx" "$STAGE_DIR/sysrw" "$STAGE_DIR/data" "$STAGE_DIR/sys" "$STAGE_DIR/preboot"; do
    if [ -d "$m" ]; then rmdir "$m"; fi
  done
  for f in mac.img mac.conf trustcache.bin; do
    [ -s "$STAGE_DIR/$f" ] || { echo "missing or empty staged artifact: $STAGE_DIR/$f" >&2; exit 1; }
  done
  python3 -c 'import os, sys; os.rename(sys.argv[1], sys.argv[2])' "$STAGE_DIR" "$OUT_DIR"
  STAGE_DIR=""
  trap - EXIT
  echo "staged in $OUT_DIR"
  exit 0
fi
trap - EXIT
t0=$(date +%s)
$V "rm -f /var/tmp/apfs.img /var/tmp/apfs.cow"
tar -C "$W" -cSf - mac.img | $V "rm -f /var/tmp/mac.img; tar -C /var/tmp -xSf -; ls -ls /var/tmp/mac.img; df -h /var/tmp | tail -1"
$V -put "$W/mac.conf" /var/tmp/mac.conf
$V -put "$W/trustcache.bin" /var/tmp/trustcache-mac.bin; $V "sudo mv /var/tmp/trustcache-mac.bin /lib/firmware/xnu/trustcache-mac.bin; ls -la /lib/firmware/xnu/trustcache-mac.bin"
echo "sent in $(( $(date +%s) - t0 ))s"
