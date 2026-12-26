#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Print the boot-arg linux64_pac_keep= for a dyld shared cache (docs/software-pac.md).

    pac-keep.py [PREBOOT]

Run in the hosted macOS or on the Mac whose OS its system disk was made from, or give the mounted Preboot volume of that
disk. The boot-arg names the unslid addresses of the text of each libcorecrypto in the arm64e shared cache.
"""
import glob
import os
import struct
import sys

LC_SEGMENT_64 = 0x19
CACHE = "Cryptexes/OS/System/Library/dyld/dyld_shared_cache_arm64e"


def read(path: str, offset: int, size: int) -> bytes:
    with open(path, "rb") as f:
        f.seek(offset)
        data = f.read(size)
    if len(data) != size:
        sys.exit(f"{path}: ends before {offset + size:#x}")
    return data


def keep_ranges(cache: str) -> list[tuple[int, int]]:
    """The __TEXT address ranges of the libcorecrypto images in the cache whose first file is `cache`."""
    mappings = []  # (address, size, file offset, file)
    for path in sorted(glob.glob(glob.escape(cache) + "*")):
        with open(path, "rb") as f:
            header = f.read(24)
        if not header.startswith(b"dyld_v1") or len(header) < 24:
            continue  # .map, .atlas
        offset, count = struct.unpack_from("<II", header, 16)
        for i in range(count):
            address, size, file_offset = struct.unpack("<QQQ", read(path, offset + 32 * i, 24))
            mappings.append((address, size, file_offset, path))

    def at(address: int, size: int) -> bytes:
        for start, length, file_offset, path in mappings:
            if start <= address and address + size <= start + length:
                return read(path, file_offset + address - start, size)
        sys.exit(f"{cache}: no file maps {address:#x}")

    if not mappings:
        sys.exit(f"{cache}: not a dyld shared cache")
    ranges = []
    offset, count = struct.unpack("<II", read(cache, 0x1C0, 8))
    images = list(struct.iter_unpack("<QQQII", read(cache, offset, 32 * count)))
    first = min(image[3] for image in images)
    names = read(cache, first, max(image[3] for image in images) - first + 1024)
    for address, _, _, name, _ in images:
        path = names[name - first :].split(b"\0", 1)[0]
        if not os.path.basename(path).startswith(b"libcorecrypto"):
            continue
        commands, size = struct.unpack("<II", at(address + 16, 8))
        data, p = at(address + 32, size), 0
        for _ in range(commands):
            command, length = struct.unpack_from("<II", data, p)
            if command == LC_SEGMENT_64 and data[p + 8 : p + 24].rstrip(b"\0") == b"__TEXT":
                start, bytes_ = struct.unpack_from("<QQ", data, p + 24)
                ranges.append((start, start + bytes_))
            p += length
    if not ranges:
        sys.exit(f"{cache}: no libcorecrypto")
    return sorted(ranges)


def main() -> None:
    preboot = sys.argv[1] if len(sys.argv) > 1 else "/System/Volumes/Preboot"
    caches = glob.glob(os.path.join(glob.escape(preboot), CACHE)) or glob.glob(os.path.join(glob.escape(preboot), "*", CACHE))
    if len(caches) != 1:
        sys.exit(f"{preboot}: expected one arm64e shared cache, found {caches}")
    print("linux64_pac_keep=" + ",".join(f"{lo:#x}-{hi:#x}" for lo, hi in keep_ranges(caches[0])))


if __name__ == "__main__":
    main()
