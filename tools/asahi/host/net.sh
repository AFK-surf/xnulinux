#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# On the Asahi host, as root: an address on the hosted system's link (xnu0), for this boot only, so that files can be
# handed to the hosted macOS. No routing, no NAT: the link reaches this machine only. NetworkManager is told to leave
# the interface alone (it removes the address otherwise), and the firewall to trust it, both until the next boot.
set -euo pipefail
[ "$(id -u)" = 0 ] || { echo "as root: sudo bash $0" >&2; exit 1; }
ip link show xnu0 > /dev/null || { echo "no xnu0: fki.ko is not loaded" >&2; exit 1; }
nmcli device set xnu0 managed no 2>/dev/null || true
ip addr replace 192.168.77.1/24 dev xnu0
ip link set xnu0 up
firewall-cmd -q --zone=trusted --change-interface=xnu0 2>/dev/null || true
ip -br addr show xnu0
