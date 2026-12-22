#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# On the Asahi host itself, as root: end the hosted system run.sh started, unload both modules, and give the kernel's
# firmware path back.
set -uo pipefail
H=$(cd "$(dirname "$0")" && pwd)
[ "$(id -u)" = 0 ] || { echo "as root: sudo bash $0" >&2; exit 1; }
pkill -f 'xnu-vt --serve ' 2>/dev/null || true	# it holds pages of the hosted system's
if [ -d /sys/module/xnu ]; then
  # typed into the hosted console; a hosted kernel that no longer reads would keep the write waiting: 5 s
  printf 'sync\n' | timeout 5 tee -a /dev/xnu-chan0 > /dev/null 2>&1 && sleep 3
  echo 1 > /sys/module/xnu/parameters/stop_run
  for _ in $(seq 1 600); do pgrep -f "insmod .*/xnu.ko" > /dev/null || break; sleep 0.2; done
  rmmod xnu || { echo "xnu.ko is still loaded" >&2; exit 1; }
fi
pkill -x xnudrmd 2>/dev/null || true; sleep 1
if [ -d /sys/module/fki ]; then rmmod fki || { echo "fki.ko is still loaded" >&2; exit 1; }; fi
if [ -e "$H/run/firmware-path.was" ]; then
  tr -d '\n' < "$H/run/firmware-path.was" > /sys/module/firmware_class/parameters/path && rm -f "$H/run/firmware-path.was"
fi
echo "hosted system stopped, modules unloaded"
