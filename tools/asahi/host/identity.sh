#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# This Mac as macOS names it, from the device tree Asahi's boot loader gives Linux: three lines for run.sh, the model
# identifier (Mac14,9), the chip (Apple M2 Pro) and the marketing name (MacBook Pro (14-inch, M2 Pro, 2023)).
# The device tree has the board (apple,j414s) and not the identifier: the table is Asahi's list of devices
# (https://asahilinux.org/docs/hw/devices/device-list/), the M1 and M2 Macs. Another board stops with a message
# (run.sh's MODEL=, SOC_NAME= and PRODUCT_NAME= do not need this).
set -euo pipefail
DT=${DT:-/proc/device-tree}
BOARD=$(tr '\0' '\n' < "$DT/compatible" | head -1); BOARD=${BOARD#apple,}
NAME=$(tr -d '\0' < "$DT/model"); NAME=${NAME#Apple }
case $BOARD in
  j274) MODEL=Macmini9,1 ;;       j293) MODEL=MacBookPro17,1 ;;   j313) MODEL=MacBookAir10,1 ;;
  j456) MODEL=iMac21,1 ;;         j457) MODEL=iMac21,2 ;;
  j316s) MODEL=MacBookPro18,1 ;;  j316c) MODEL=MacBookPro18,2 ;;  j314s) MODEL=MacBookPro18,3 ;;
  j314c) MODEL=MacBookPro18,4 ;;  j375c) MODEL=Mac13,1 ;;         j375d) MODEL=Mac13,2 ;;
  j413) MODEL=Mac14,2 ;;          j473) MODEL=Mac14,3 ;;          j493) MODEL=Mac14,7 ;;    j415) MODEL=Mac14,15 ;;
  j414c) MODEL=Mac14,5 ;;         j416c) MODEL=Mac14,6 ;;         j414s) MODEL=Mac14,9 ;;   j416s) MODEL=Mac14,10 ;;
  j474s) MODEL=Mac14,12 ;;        j475c) MODEL=Mac14,13 ;;        j475d) MODEL=Mac14,14 ;;  j180d) MODEL=Mac14,8 ;;
  *) echo "$DT/compatible: no Mac model known for the board '$BOARD'" >&2; exit 1 ;;
esac
SOC=$(grep -oE 'M[0-9]+( Pro| Max| Ultra)?' <<< "$NAME" | head -1) || { echo "$DT/model: no chip in '$NAME'" >&2; exit 1; }
printf '%s\n' "$MODEL" "Apple $SOC" "$NAME"
