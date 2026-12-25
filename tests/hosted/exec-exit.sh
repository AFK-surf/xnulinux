#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Processes that start and exit at the same time, each with its own executable: with soft_pac=1 every executable's text has a
# pager, and trimming the unused ones deadlocked exiting processes (xnu-patches/0028). In the hosted macOS:
#
#   sh exec-exit.sh [SECONDS (20)]
#
# Exit status 1: a process hung.
set -eu
dir=$(mktemp -d /tmp/exec-exit.XXXXXX)
trap 'rm -rf "$dir"' EXIT
i=0
while [ $i -lt 64 ]; do cp /usr/bin/true "$dir/t$i"; i=$((i + 1)); done
end=$(($(date +%s) + ${1:-20}))
pids=
for w in 1 2 3 4 5 6 7 8; do
	(
		n=0
		while [ "$(date +%s)" -lt $end ]; do
			i=$w
			while [ $i -lt 64 ]; do "$dir/t$i"; i=$((i + 7)); n=$((n + 1)); done
		done
		echo $n > "$dir/count$w"
	) &
	pids="$pids $!"
done
sleep "$((${1:-20} + 10))"
hung=0
for p in $pids; do
	if kill -0 "$p" 2>/dev/null; then hung=$((hung + 1)); fi
done
echo "$(cat "$dir"/count* 2>/dev/null | awk '{ n += $1 } END { print n + 0 }') processes, $hung of 8 loops hung"
[ $hung -eq 0 ]
