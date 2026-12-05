#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Offline lifecycle of XnuEAN's existing little-endian store, not its blob semantics."""

import argparse
import os
from pathlib import Path
import stat
import struct
import sys
import tempfile

# kexts/XnuEAN/XnuEAN.cpp: kMagic = 'XEAN', kStoreMax, kMaxEntries, kMaxBlob.
MAGIC = 0x5845414E
STORE_SIZE = 1024 * 1024
MAX_ENTRIES = 16
MAX_BLOB = 64 * 1024


def validate(image: bytes) -> None:
    """Reject malformed framing; opaque blob contents have no checksum here."""
    if len(image) != STORE_SIZE:
        raise ValueError("expected a 1 MiB XnuEAN store")
    magic, count = struct.unpack_from("<II", image)
    if magic != MAGIC or count > MAX_ENTRIES:
        raise ValueError("invalid XnuEAN header (no automatic repair or migration)")
    at = 8
    keys: set[int] = set()
    for _ in range(count):
        if at + 8 > len(image):
            raise ValueError("truncated XnuEAN entry header")
        key, length = struct.unpack_from("<II", image, at)
        at += 8
        if key in keys or length > MAX_BLOB or at + length > len(image):
            raise ValueError("invalid XnuEAN entry length or duplicate key")
        keys.add(key)
        at += length
    # XnuEAN leaves padding and bytes from older, longer images after the entries.


def check_existing(path: Path, resume: bool) -> None:
    """Require a writable, unshared regular file, without following a final symlink."""
    fd = os.open(path, os.O_RDWR | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(fd, "rb") as store:
        info = os.fstat(store.fileno())
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
            raise ValueError("keystore must be a regular file with one hard link")
        if resume:
            validate(store.read(STORE_SIZE + 1))


def initialize(path: Path, reset: bool) -> None:
    """Publish a complete empty store; init never replaces an existing pathname."""
    if reset:
        check_existing(path, resume=False)
    fd, name = tempfile.mkstemp(prefix=".xnulinux-keystore-", dir=path.parent)
    temporary = Path(name)
    try:
        with os.fdopen(fd, "wb") as store:
            store.write(struct.pack("<II", MAGIC, 0) + bytes(STORE_SIZE - 8))
            store.flush()
            os.fsync(store.fileno())
        if reset:
            os.replace(temporary, path)
        else:
            # Unlike rename, link fails if another initializer created the destination.
            os.link(temporary, path)
            temporary.unlink()
        directory = os.open(path.parent, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(directory)
        finally:
            os.close(directory)
    finally:
        temporary.unlink(missing_ok=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("operation", choices=("init", "resume", "reset"))
    parser.add_argument("path", type=Path)
    args = parser.parse_args()
    try:
        if Path("/sys/module/xnu").exists():
            raise ValueError("stop the hosted system before accessing its keystore")
        if args.operation == "resume":
            check_existing(args.path, resume=True)
        else:
            initialize(args.path, reset=args.operation == "reset")
            print(f"keystore: {args.operation}: {args.path}")
    except (OSError, ValueError) as error:
        print(f"keystore: {args.operation}: {args.path}: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
