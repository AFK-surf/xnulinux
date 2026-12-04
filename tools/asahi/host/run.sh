#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# On the Asahi host itself, as root, from the run's directory (README.md, "The run's directory": this script is linked
# there beside fki.ko, xnu.ko, fw/ and drm/): load the two modules and start the hosted macOS on ../mac.img (its
# volumes' UUIDs in ../mac.conf). Nothing is installed and nothing outlives a reboot: the modules are loaded from that
# directory, the collection is read from its fw/ through the kernel's firmware path (given back by stop.sh), and the
# run's files are in its run/.
#   CPUS (2), CPU_LIST (6,7: two Firestorm cores), RAM_MB, BOOTARGS
#   GPU=auto   the GPU bridge: drm/xnudrmd on the host's render node (off: the hosted system renders on its CPUs)
#   FB_MS (33) how often the screen is written to /dev/shm/xnu-fb.raw, for view.sh
# The hosted system's memory, by what this boot's command line has (boot-once.sh):
#   cma=6G@0x10180000000  fki.ko takes RESERVE_MB (5888) of that area when it loads; the Mac's GPU driver stays up
#   mem=6G                the stretch of RAM Linux left out, as fki's carve-out; the Mac's GPU driver does not come up
#   neither               2 GiB asked of Linux in one piece, which a desktop that has run for a while does not have
set -euo pipefail
H=$(cd "$(dirname "$0")" && pwd); V=$(dirname "$H")
[ "$(id -u)" = 0 ] || { echo "as root: sudo bash $0" >&2; exit 1; }
[ ! -d /sys/module/xnu ] || { echo "xnu.ko is loaded: a hosted system is running (sudo bash $H/stop.sh)" >&2; exit 1; }
if [ -e "$V/qemu.pid" ] && kill -0 "$(cat "$V/qemu.pid")" 2>/dev/null; then
  echo "the guest is running and has mac.img: stop it first" >&2; exit 1
fi
for m in fki xnu; do
  [ "$(modinfo -F vermagic "$H/$m.ko" | cut -d' ' -f1)" = "$(uname -r)" ] || { echo "$m.ko is not built for $(uname -r)" >&2; exit 1; }
done
. "$V/mac.conf"
CPUS=${CPUS:-2}; CPU_LIST=${CPU_LIST:-6,7}
BOOTARGS=${BOOTARGS:-amfi_get_out_of_my_way=1 lp-sip0=2050 bt-transport-override=10 linux64_sandbox_lax=1 iomfb_set_block_debug=1 linux64_uc_pad=1 xnuinput_fixed_axes=1}
# the screen: written FB_MS milliseconds apart (33), in memory (/dev/shm), where tools/hosted/xnu-view.py reads it
FB=/dev/shm/xnu-fb.raw; FB_MS=${FB_MS:-33}
mkdir -p "$H/run"; : > "$H/run/input"; rm -f "$H/run/fb.raw" "$FB"; : > "$FB"; ln -s "$FB" "$H/run/fb.raw"	# (removed first: in /dev/shm root may not open another user's file to create it)
chown "${SUDO_UID:-0}:${SUDO_GID:-0}" "$FB"; chmod 644 "$FB"
rm -f "$H/run/keystore.bin"; truncate -s 1M "$H/run/keystore.bin"
chown -R "${SUDO_UID:-0}:${SUDO_GID:-0}" "$H/run"

CARVE=
if grep -q 'cma=6G@0x10180000000' /proc/cmdline; then
  # fki.ko takes the area when it loads: 5888 of its 6144 MiB, the rest stays the drivers' (DMA)
  RESERVE_MB=${RESERVE_MB:-5888}
  RAM_MB=${RAM_MB:-$((RESERVE_MB - 32 - 132))}	# up to 32 MiB to the first block boundary, then the image and the boot data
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
  RAM_MB=${RAM_MB:-$((CARVE_MB - 132))}	# the image, the boot data and the block below the image take the rest
  CARVE="carve_base=$CARVE_BASE carve_mb=$CARVE_MB"
  echo "carve-out: $CARVE_MB MiB at $CARVE_BASE, RAM_MB=$RAM_MB"
else
  RAM_MB=${RAM_MB:-1900}	# with the image under 2 GiB, the block asked of Linux in one piece
fi

# the collection and the trust cache: ./fw/xnu, where the kernel's firmware loader looks for this run
[ -e "$H/run/firmware-path.was" ] || cat /sys/module/firmware_class/parameters/path > "$H/run/firmware-path.was"
printf %s "$H/fw" > /sys/module/firmware_class/parameters/path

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
# XNU's CPUs, and never restarted while XNU runs
if [ "${GPU:-off}" = auto ]; then
  pkill -x xnudrmd 2>/dev/null || true
  : > "$H/run/xnudrmd.log"
  setsid nohup taskset -c 0-5 "$H/drm/xnudrmd" -v > "$H/run/xnudrmd.log" 2>&1 < /dev/null &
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
    disk="$V/mac.img" root_uuid="$ROOT_UUID" boot_uuid="$BOOT_UUID" preboot_uuid="$BOOT_UUID" \
    input_in="$H/run/input" fb_dump="$FB" fb_dump_ms="$FB_MS" keystore="$H/run/keystore.bin" bootargs="\"$BOOTARGS\"" \
    serial="XN${ID:0:10}" ecid="0x${ID:10:12}" > "$H/run/insmod.log" 2>&1 < /dev/null &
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
if [ -d /sys/module/xnu ]; then echo "started: kernel log with journalctl -k -f, stop with sudo bash $H/stop.sh"
else echo "xnu.ko is not loaded: $(cat "$H/run/insmod.log")" >&2; exit 1; fi
