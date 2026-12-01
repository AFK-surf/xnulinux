#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# test/test_caps_open.mm against the built bundle: test-caps-open.sh [arch] [backend] [bundle]
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SDK="$(xcrun --show-sdk-path)"
ARCH="${1:-arm64}"
BACKEND="${2:-lavapipe}"
BUNDLE="${3:-$ROOT/dist/XnuCpuMetal.bundle}"
mkdir -p "$ROOT/build"

/usr/bin/clang++ -arch "$ARCH" -O2 -fobjc-arc -isysroot "$SDK" -dynamiclib \
  "$ROOT/test/test_caps_open_hooks.mm" \
  -framework Foundation -framework IOKit \
  -install_name "@executable_path/test_caps_open_hooks_${ARCH}.dylib" \
  -o "$ROOT/build/test_caps_open_hooks_${ARCH}.dylib"
/usr/bin/clang++ -arch "$ARCH" -O2 -fobjc-arc -isysroot "$SDK" \
  "$ROOT/test/test_caps_open.mm" "$ROOT/build/test_caps_open_hooks_${ARCH}.dylib" \
  -framework Foundation -framework Metal -framework IOKit \
  -o "$ROOT/build/test_caps_open_${ARCH}"
/usr/bin/clang -arch "$ARCH" -dynamiclib -isysroot "$SDK" -Wl,-undefined,dynamic_lookup \
  "$ROOT/test/caps_first_use.c" -o "$ROOT/build/caps_first_use_${ARCH}.dylib"

"$ROOT/build/test_caps_open_${ARCH}" "$BUNDLE" "$BACKEND" "$ROOT/build/caps_first_use_${ARCH}.dylib"
