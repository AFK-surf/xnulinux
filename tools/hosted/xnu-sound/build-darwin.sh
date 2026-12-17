#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# In the hosted system: build XnuAudio.driver, the hosted system's sound device (docs/sound.md), next to this script.
set -euo pipefail
cd "$(dirname "$0")"
rm -rf XnuAudio.driver
mkdir -p XnuAudio.driver/Contents/MacOS
cp Info.plist XnuAudio.driver/Contents/
xcrun clang -arch arm64e -bundle -O2 -Wall -Wextra -Werror -Wno-unused-parameter \
	-framework CoreAudio -framework CoreFoundation -framework IOKit \
	-o XnuAudio.driver/Contents/MacOS/XnuAudio XnuAudio.c
codesign --force --sign - XnuAudio.driver
echo "built $(pwd)/XnuAudio.driver"
