#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# The hosted macOS's screen, keyboard and pointer in a full-screen window at the panel's resolution
# (tools/hosted/xnu-view.py; --window: not full screen; --mode 1280x800: another resolution), on the run run.sh started,
# which has xnu-vt --serve give it the frames. No root.
H=$(cd "$(dirname "$0")" && pwd)	# the run's directory, where this script is linked (README.md, "The run's directory")
R=$(cd "$(dirname "$(readlink -f "$0")")/../../.." && pwd)	# this checkout
exec python3 "$R/tools/hosted/xnu-view.py" --frames "$H/run/frames" --input "$H/run/input" --mode native@2 "$@"
