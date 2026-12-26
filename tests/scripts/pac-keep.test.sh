#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# scripts/pac-keep.py on a shared cache of two files made here: libcorecrypto's text is in the second one.
. "$(dirname "$0")/lib.sh"
sandbox_repo
C=$T/preboot/UUID/Cryptexes/OS/System/Library/dyld; mkdir -p "$C"
python3 - "$C/dyld_shared_cache_arm64e" <<'EOF'
import struct, sys
def segment(name, address, size): return struct.pack("<II16sQQQQIIII", 0x19, 72, name, address, size, 0, size, 5, 5, 0, 0)
def image(*segments): return struct.pack("<8I", 0xFEEDFACF, 0x0100000C, 2, 6, len(segments), 72 * len(segments), 0, 0) + b"".join(segments)
def cache(address, body, images=()):
    names = [n for n, _ in images]
    table = 0x1000; strings = table + 32 * len(images); d = bytearray(0x4000)
    struct.pack_into("<16sII", d, 0, b"dyld_v1  arm64e\0", 0x200, 1)
    struct.pack_into("<QQQII", d, 0x200, address, 0x4000, 0, 5, 5)
    struct.pack_into("<II", d, 0x1C0, table, len(images))
    for i, (name, a) in enumerate(images):
        struct.pack_into("<QQQII", d, table + 32 * i, a, 0, 0, strings, 0)
        d[strings : strings + len(name) + 1] = name + b"\0"; strings += len(name) + 1
    d[0x2000 : 0x2000 + len(body)] = body
    return d
libc = image(segment(b"__TEXT", 0x180002000, 0x1000))
crypto = image(segment(b"__DATA", 0x1C0000000, 0x40), segment(b"__TEXT", 0x180012000, 0x16B8))
images = [(b"/usr/lib/libSystem.B.dylib", 0x180002000), (b"/usr/lib/system/libcorecrypto.dylib", 0x180012000)]
open(sys.argv[1], "wb").write(cache(0x180000000, libc, images))
open(sys.argv[1] + ".01", "wb").write(cache(0x180010000, crypto))
open(sys.argv[1] + ".map", "w").write("not a cache file\n")
EOF
keep() { python3 "$T/repo/scripts/pac-keep.py" "$@" > "$T/out" 2>&1; }
check 'the boot-arg of a mounted Preboot volume' keep "$T/preboot"
check 'names the text of libcorecrypto alone' grep -qx 'linux64_pac_keep=0x180012000-0x1800136b8' "$T/out"
check 'no shared cache: refused' not keep "$T"
check '... and said' grep -q 'expected one arm64e shared cache' "$T/out"
rm "$C/dyld_shared_cache_arm64e.01"
check 'a file of the cache is missing: refused' not keep "$T/preboot"
check '... and said' grep -q 'no file maps 0x180012010' "$T/out"
finish
