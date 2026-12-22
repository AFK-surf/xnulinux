#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# On the Asahi host itself, as root, from the run's directory (README.md, "The run's directory": this script is linked
# there beside fki.ko, xnu.ko, fw/ and drm/): load the two modules and start the hosted macOS on ../mac.img (its
# volumes' UUIDs in ../mac.conf). Nothing is installed and nothing outlives a reboot: the modules are loaded from that
# directory, the collection is read from its fw/ through the kernel's firmware path (given back by stop.sh), and the
# run's files are in its run/.
#   CPU_LIST (every CPU, the fastest first: XNU boots on the first), CPUS (CPU_LIST's count), RAM_MB, BOOTARGS.
#   XNU's CPU gives its Linux CPU back while it is idle, or preempted in user code, and at least every 2 ms in its
#   kernel (docs/smp.md), so the host keeps what the hosted system does not use. CPU_LIST=6,7 CPUS=2: two cores only
#   RESERVE_MB (on a cma= boot, the area less 256 MiB: 5888 of cma=6G; 0: none)
#   DISK (../mac.img): the disk elsewhere, e.g. on a drive whose filesystem cannot hold this directory's links
#   GPU (auto where drm/xnudrmd and a render node are there; off: the hosted system renders on its CPUs) the GPU
#              bridge: drm/xnudrmd on the host's render node
#   MODEL, SOC_NAME, PRODUCT_NAME (this Mac's, identity.sh) what the hosted system takes itself for.
#              MODEL=VirtualMac2,1 SOC_NAME="Apple Virtual" PRODUCT_NAME=xnulinux NOTCH=0: a virtual Mac
#   NOTCH (identity.sh: the panel's mode, 3024x1964, where Linux shows it with its notch, else 0) the hosted system's
#              screen is that panel, from its boot on and at twice the density; 0: a plain rectangle of any mode
#   FB_MS (33) how often the screen is written to /dev/shm/xnu-fb.raw, for fb2png.py and xnu-stream.py
#   FB_MAX (3840x2400) the largest display mode xnu-vt --mode or fb_mode may ask for (a MacBook's panel: native@2)
# The hosted system's memory, by what this boot's command line has (boot-once.sh):
#   cma=6G@0x10180000000  fki.ko takes RESERVE_MB (5888) of that area when it loads; the Mac's GPU driver stays up.
#                         Any size does (cma=16G@...: 16128): Linux uses what the hosted system does not, for pages it can move
#   mem=6G                the stretch of RAM Linux left out, as fki's carve-out; the Mac's GPU driver does not come up
#   neither               2 GiB asked of Linux in one piece, which a desktop that has run for a while does not have
set -euo pipefail
H=$(cd "$(dirname "$0")" && pwd); V=$(dirname "$H")
R=$(cd "$(dirname "$(readlink -f "$0")")/../../.." && pwd)	# this checkout
[ "$(id -u)" = 0 ] || { echo "as root: sudo bash $0" >&2; exit 1; }
[ ! -d /sys/module/xnu ] || { echo "xnu.ko is loaded: a hosted system is running (sudo bash $H/stop.sh)" >&2; exit 1; }
if [ -e "$V/qemu.pid" ] && kill -0 "$(cat "$V/qemu.pid")" 2>/dev/null; then
  echo "the guest is running and has mac.img: stop it first" >&2; exit 1
fi
for m in fki xnu; do
  [ "$(modinfo -F vermagic "$H/$m.ko" | cut -d' ' -f1)" = "$(uname -r)" ] || { echo "$m.ko is not built for $(uname -r)" >&2; exit 1; }
done
. "$V/mac.conf"
DISK=${DISK:-$V/mac.img}; [ -f "$DISK" ] || { echo "no disk at $DISK (DISK=)" >&2; exit 1; }
if [ -z "${MODEL:-}" ] || [ -z "${SOC_NAME:-}" ] || [ -z "${PRODUCT_NAME:-}" ] || [ -z "${NOTCH:-}" ]; then
  IDENTITY=$(bash "$(dirname "$(readlink -f "$0")")/identity.sh")	# beside this script itself, linked here or not
  { read -r M; read -r S; read -r P; read -r N; } <<< "$IDENTITY"
  MODEL=${MODEL:-$M}; SOC_NAME=${SOC_NAME:-$S}; PRODUCT_NAME=${PRODUCT_NAME:-$P}; NOTCH=${NOTCH:-$N}
fi
# a panel with its notch is the built-in display, whose mode macOS takes at its boot and never again
case $NOTCH in
  0) SCREEN=(notched_panel=0) ;;
  [1-9]*x[1-9]*) SCREEN=(notched_panel="${NOTCH#*x}" fb_width="${NOTCH%x*}" fb_height="${NOTCH#*x}" fb_density=2) ;;
  *) echo "NOTCH=$NOTCH: 0 or the panel's mode, WIDTHxHEIGHT" >&2; exit 1 ;;
esac
echo "the hosted system's machine: $MODEL, $SOC_NAME, $PRODUCT_NAME, notch: $NOTCH"
if [ -z "${CPU_LIST:-}" ]; then
  CPU_LIST=$(for d in /sys/devices/system/cpu/cpu[0-9]*; do
      [ "$(cat "$d/online" 2>/dev/null || echo 1)" = 1 ] && echo "$(cat "$d/cpu_capacity" 2>/dev/null || echo 0) ${d##*cpu}"
    done | sort -k1,1nr -k2,2n | awk '{ printf "%s%s", s, $2; s = "," }')
fi
CPUS=${CPUS:-$(echo "$CPU_LIST" | tr ',' '\n' | wc -l)}
# XNU's efficiency cores (xnu.ko's ecpus: bit n for the n-th CPU of CPU_LIST), so its AMP scheduler keeps foreground
# threads off them: the CPUs below the host's largest capacity (a MacBook's Blizzard cores)
ECPUS=0; MAXCAP=$(cat /sys/devices/system/cpu/cpu*/cpu_capacity 2>/dev/null | sort -n | tail -1); n=0
for c in ${CPU_LIST//,/ }; do
  [ $n -lt "$CPUS" ] || break
  cap=$(cat /sys/devices/system/cpu/cpu$c/cpu_capacity 2>/dev/null || echo "$MAXCAP")
  [ "$cap" = "$MAXCAP" ] || ECPUS=$((ECPUS | 1 << n))
  n=$((n + 1))
done
# a disk older than the collection's macOS 27 (mac.conf's MACOS: 15.6.1 here before) takes four more ("A macOS 15 disk on
# the 27.2 collection" in README.md): on a disk of its own macOS, linux64_uc_pad=1 pads the user-client structures that
# its frameworks pass in the size they already have
# A macOS 27.3 disk on a 16K host: watchdogd stops itself on a trap a few seconds in, and launchd started it to panic the
# system when it exits; panic_on_crash_disabled=1 (XNU's own boot-arg: launchd's exit still panics) keeps the system up
case ${MACOS:-} in
  27*) OLD_MACOS="panic_on_crash_disabled=1" ;;
  [0-9]*) OLD_MACOS="linux64_sandbox_lax=1 iomfb_set_block_debug=1 linux64_uc_pad=1 xnuinput_fixed_axes=1" ;;
  *) echo "$V/mac.conf has no MACOS= (mk-macvm-disk.sh writes it): BOOTARGS= for this disk" >&2; [ -n "${BOOTARGS:-}" ] || exit 1 ;;
esac
BOOTARGS=${BOOTARGS:-amfi_get_out_of_my_way=1 lp-sip0=2050 bt-transport-override=10${OLD_MACOS:+ $OLD_MACOS}}
# the screen: written FB_MS milliseconds apart (33), in memory (/dev/shm), while no window and no xnu-vt shows it
FB=/dev/shm/xnu-fb.raw; FB_MS=${FB_MS:-33}
FB_MAX=${FB_MAX:-3840x2400}
FB_MB=$(( (${FB_MAX%x*} * ${FB_MAX#*x} * 4 + 1048575) >> 20 ))	# the room for that mode, in the boot data beside the RAM
[ "$NOTCH" = 0 ] || [ $(( ${NOTCH%x*} <= ${FB_MAX%x*} && ${NOTCH#*x} <= ${FB_MAX#*x} )) = 1 ] || { echo "NOTCH=$NOTCH is larger than FB_MAX=$FB_MAX" >&2; exit 1; }
mkdir -p "$H/run"; : > "$H/run/input"; rm -f "$H/run/fb.raw" "$FB"; : > "$FB"; ln -s "$FB" "$H/run/fb.raw"	# (removed first: in /dev/shm root may not open another user's file to create it)
chown "${SUDO_UID:-0}:${SUDO_GID:-0}" "$FB"; chmod 644 "$FB"
rm -f "$H/run/keystore.bin"; truncate -s 1M "$H/run/keystore.bin"
chown -R "${SUDO_UID:-0}:${SUDO_GID:-0}" "$H/run"

CARVE=
CMA_MB=$(( $(awk '/^CmaTotal:/ {print $2}' /proc/meminfo) / 1024 ))
if grep -qE '(^| )cma=' /proc/cmdline && [ "$CMA_MB" -ge 2048 ] && [ "${RESERVE_MB:-}" != 0 ]; then
  # fki.ko takes the area when it loads: all of it but 256 MiB, which stays the drivers' (DMA). RESERVE_MB=0: no
  # reservation, XNU's DRAM asked of Linux in one piece when xnu.ko loads (RAM_MB, as on a boot without cma=)
  RESERVE_MB=${RESERVE_MB:-$(( (CMA_MB - 256) / 2 * 2 ))}
  RAM_MB=${RAM_MB:-$((RESERVE_MB - 32 - 132 - FB_MB))}	# up to 32 MiB to the first block boundary, then the image, the boot data and the screen
  CARVE="reserve_mb=$RESERVE_MB"
elif grep -qw 'mem=6G' /proc/cmdline; then
  # where this boot has things, for the record and for the checks below
  { echo "== cmdline"; cat /proc/cmdline; echo "== iomem"; grep -E 'System RAM|Kernel|reserved' /proc/iomem
    echo "== memblock reserved"; cat /sys/kernel/debug/memblock/reserved; } > "$H/run/hostinfo-mem.txt" 2>&1
  # the carve-out: from the first 32 MiB boundary above Linux's 6 GiB up to 128 MiB below Linux's kernel image, which
  # the boot loader puts high in the first stretch with the initrd and the device tree right below it (55 MiB at the
  # boot these numbers are from): those three must stay out of it, and the device tree is no longer Linux's memory
  set -- $(python3 - <<'PY'
import re, sys
t = open('/proc/iomem').read()
ram = [(int(a, 16), int(b, 16)) for a, b in re.findall(r'^([0-9a-f]+)-([0-9a-f]+) : System RAM', t, re.M)]
k = re.search(r'^\s+([0-9a-f]+)-[0-9a-f]+ : Kernel code', t, re.M)
if not k: sys.exit('no kernel image in /proc/iomem')
kern = int(k.group(1), 16); step = 32 << 20
low = [b for a, b in ram if b < kern - (1 << 30)]
if not low: sys.exit('no memory of Linux below its kernel image')
base = (max(low) + step) // step * step
end = (kern - (128 << 20)) // step * step
if any(a < end and b >= base for a, b in ram): sys.exit('Linux has memory between %#x and %#x' % (base, end))
print('%#x %d' % (base, (end - base) >> 20))
PY
)
  CARVE_BASE=${CARVE_BASE:-$1}; CARVE_MB=${CARVE_MB:-$2}
  [ "${CARVE_MB:-0}" -ge 2048 ] || { echo "the stretch Linux leaves is ${CARVE_MB:-0} MiB: $H/run/hostinfo-mem.txt" >&2; exit 1; }
  RAM_MB=${RAM_MB:-$((CARVE_MB - 132 - FB_MB))}	# the image, the boot data, the screen and the block below the image take the rest
  CARVE="carve_base=$CARVE_BASE carve_mb=$CARVE_MB"
  echo "carve-out: $CARVE_MB MiB at $CARVE_BASE, RAM_MB=$RAM_MB"
else
  RESERVE_MB=
  RAM_MB=${RAM_MB:-1900}	# with the image under 2 GiB, the block asked of Linux in one piece
fi

# the collection and the trust cache: ./fw/xnu, where the kernel's firmware loader looks for this run
[ -e "$H/run/firmware-path.was" ] || cat /sys/module/firmware_class/parameters/path > "$H/run/firmware-path.was"
printf %s "$H/fw" > /sys/module/firmware_class/parameters/path

# xnu0, the hosted system's link, is no network of the host's: NetworkManager takes every new Ethernet device as soon as
# it appears, asks it for DHCP and reports a failed connection. Told before fki.ko makes it, until the next boot
# (/etc/NetworkManager/conf.d with the same line: for good)
if command -v nmcli > /dev/null && [ -d /run/NetworkManager ]; then
  mkdir -p /run/NetworkManager/conf.d
  printf '[keyfile]\nunmanaged-devices=interface-name:xnu0\n' > /run/NetworkManager/conf.d/xnulinux.conf
  nmcli general reload conf || echo "NetworkManager did not reload its configuration: it may take xnu0" >&2
fi
if [ -d /sys/module/fki ] && [ -n "$CARVE" ] && [ "$(cat /sys/module/fki/parameters/carve_mb)$(cat /sys/module/fki/parameters/reserve_mb)" = 00 ]; then rmmod fki; fi
if [ -n "${RESERVE_MB:-}" ] && [ ! -d /sys/module/fki ]; then
  # the area holds Linux's movable pages until fki.ko takes it: the page cache out first, and again when a page in it
  # could not be moved at that moment
  for try in 1 2 3 4 5; do
    sync; echo 3 > /proc/sys/vm/drop_caches; echo 1 > /proc/sys/vm/compact_memory
    T0=$(date +%s); insmod "$H/fki.ko" cpu_list="$CPU_LIST" $CARVE
    journalctl -k -b -q --no-pager -o cat --since "@$T0" | grep -q "fki: $RESERVE_MB MiB for the foreign kernel's DRAM reserved" && break
    rmmod fki; echo "try $try: fki.ko did not get its $RESERVE_MB MiB from the area ($(grep CmaFree /proc/meminfo | tr -s ' '))"
    [ $try != 5 ] || { echo "pages in the area that cannot be moved: sooner after the boot, or a smaller RESERVE_MB" >&2; exit 1; }
    sleep 3
  done
fi
[ -d /sys/module/fki ] || insmod "$H/fki.ko" cpu_list="$CPU_LIST" $CARVE
journalctl -k -b -q --no-pager -o cat --since "-10s" | grep '^fki:' || true

# GPU=auto: the bridge's Linux end (./drm/xnudrmd, with virglrenderer on the host's render node) before xnu.ko, off
# XNU's CPUs (every CPU but CPU_LIST's), and never restarted while XNU runs
if [ -z "${GPU:-}" ]; then
  GPU=off; [ -x "$H/drm/xnudrmd" ] && ls /dev/dri/renderD* > /dev/null 2>&1 && GPU=auto
  echo "GPU=$GPU"
fi
case $GPU in auto|off) ;; *) echo "GPU=$GPU: auto or off" >&2; exit 1 ;; esac
if [ "$GPU" = auto ]; then
  pkill -x xnudrmd 2>/dev/null || true
  : > "$H/run/xnudrmd.log"
  HOSTCPUS=$(for c in $(seq 0 $(($(nproc --all) - 1))); do case ",$CPU_LIST," in *",$c,"*) ;; *) printf '%s,' "$c";; esac; done)
  PIN=(); [ -z "$HOSTCPUS" ] || PIN=(taskset -c "${HOSTCPUS%,}")	# XNU on every CPU: xnudrmd shares them
  # Honeykrisp built with gpu/honeykrisp's patches, where gpu/honeykrisp/build.sh put it: for xnudrmd alone
  # (HK_TILE_INPUTS and HK_TILE_INPUTS_LOG, the patch's switches for bisecting, pass through: sudo VAR=... bash run.sh)
  ICD=(); for j in "$H"/mesa/share/vulkan/icd.d/asahi_icd.*.json; do [ -e "$j" ] && ICD=(env VK_DRIVER_FILES="$j"); done
  [ ${#ICD[@]} = 0 ] || echo "xnudrmd on ${ICD[1]#VK_DRIVER_FILES=}"
  # real-time: each host call holds a hosted CPU until xnudrmd has run, and among the render servers and the desktop on the
  # host's CPUs it waited up to 9 ms to be scheduled (fki's hc_stats), under 1 ms so; it sleeps between calls, and the
  # render servers it starts do not inherit it (--reset-on-fork)
  setsid nohup "${ICD[@]}" "${PIN[@]}" chrt --reset-on-fork -f 10 "$H/drm/xnudrmd" -v > "$H/run/xnudrmd.log" 2>&1 < /dev/null &
  for _ in $(seq 1 100); do grep -q "xnudrmd: serving" "$H/run/xnudrmd.log" && break; sleep 0.1; done
  grep -q "xnudrmd: serving" "$H/run/xnudrmd.log" || { echo "xnudrmd did not start: $(tail -3 "$H/run/xnudrmd.log")" >&2; exit 1; }
  grep -E "xnudrmd: serving" "$H/run/xnudrmd.log" | tail -1
  chown "${SUDO_UID:-0}" "$H/run/xnudrmd.log"
fi
ID=$(printf %s "$BOOT_UUID" | sha256sum | tr a-f A-F)
for try in 1 2 3; do
  if [ -z "$CARVE" ]; then	# one physically contiguous block from Linux: free the page cache and compact first
    sync; echo 3 > /proc/sys/vm/drop_caches; echo 1 > /proc/sys/vm/compact_memory
  fi
  T0=$(date +%s)
  setsid nohup insmod "$H/xnu.ko" mode=3 cpus="$CPUS" ram_mb="$RAM_MB" image=xnu/kc.bin trustcache=xnu/trustcache-mac.bin \
    disk="$DISK" root_uuid="$ROOT_UUID" boot_uuid="$BOOT_UUID" preboot_uuid="$BOOT_UUID" \
    input_in="$H/run/input" fb_dump="$FB" fb_dump_ms="$FB_MS" fb_max_width="${FB_MAX%x*}" fb_max_height="${FB_MAX#*x}" keystore="$H/run/keystore.bin" bootargs="\"$BOOTARGS\"" \
    serial="XN${ID:0:10}" ecid="0x${ID:10:12}" ecpus="$ECPUS" \
    model="$MODEL" soc_name="\"$SOC_NAME\"" product_name="\"$PRODUCT_NAME\"" "${SCREEN[@]}" > "$H/run/insmod.log" 2>&1 < /dev/null &
  sleep 6
  LOG=$(journalctl -k -b -q --no-pager -o cat --since "@$T0")
  echo "$LOG" | grep -q "contiguous allocation failed" || break
  echo "try $try: no contiguous memory for XNU's DRAM ($(grep MemAvailable /proc/meminfo | tr -s ' '))"
  [ $try != 3 ] && [ -z "$CARVE" ] || { echo "$LOG" | grep -E '^fki:' | tail -5 >&2; echo "it needs a boot with mem= and a carve-out (boot-once.sh)" >&2; exit 1; }
  sleep 5
done
echo "$LOG" | grep -E '^fki: (xnu|carve|[0-9])' | tail -25 | cut -c1-160
# the hosted console and the screen, for the user who started this
[ ! -e /dev/xnu-chan0 ] || chown "${SUDO_UID:-0}" /dev/xnu-chan0
chmod a+r "$FB" 2>/dev/null || true
[ -d /sys/module/xnu ] || { echo "xnu.ko is not loaded: $(cat "$H/run/insmod.log")" >&2; exit 1; }
# the frames for view.sh: it runs as the user, and they are in the hosted system's memory, which is root's
if [ -x "$R/tools/hosted/xnu-vt/xnu-vt" ]; then
  setsid nohup "$R/tools/hosted/xnu-vt/xnu-vt" --serve "$H/run/frames" > "$H/run/frames.log" 2>&1 < /dev/null &
else echo "no frames for view.sh: make -C $R/tools/hosted/xnu-vt, then sudo $R/tools/hosted/xnu-vt/xnu-vt --serve $H/run/frames" >&2; fi
# No sleep while it runs: neither module takes the CPUs XNU is on through a suspend (README.md, "Start, look, stop"), and
# the machine froze on resume. A block on logind's sleep (the lid and the menu's Suspend included) for as long as xnu.ko
# is loaded; without logind the run goes on with a warning.
if command -v systemd-inhibit > /dev/null; then
  setsid nohup systemd-inhibit --what=sleep --mode=block --who=xnulinux --why="a hosted macOS is running" \
    bash -c 'while [ -d /sys/module/xnu ]; do sleep 5; done' > /dev/null 2>&1 < /dev/null &
  echo "sleep blocked while the hosted system runs (stop.sh first, then suspend)"
else echo "no systemd-inhibit: do not suspend while the hosted system runs (the machine freezes on resume)" >&2; fi
echo "started: kernel log with journalctl -k -f, stop with sudo bash $H/stop.sh"
