#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Takes the two files a hosted x86_64 macOS Recovery starts from out of the user's own macOS installer package, without
# mounting anything and without unpacking the rest of its 18 GB:
#
#   installer.py InstallAssistant.pkg OUTDIR     writes OUTDIR/BaseSystem.dmg (the recovery system, an APFS image) and
#                                                OUTDIR/BootKernelExtensions.kc (Apple's Intel boot kernel collection)
#
# InstallAssistant.pkg is a xar archive with SharedSupport.dmg stored in it: a UDIF image of uncompressed chunks, whose HFS+
# volume has the full update as a zip file. BaseSystem.dmg is in there as a BXDIFF50 patch against nothing: the patch's extra
# data (pbzx: a sequence of xz blocks) is the whole file, and its header has the SHA-1 of the result, which is checked.
import bisect, hashlib, io, lzma, os, plistlib, shutil, struct, sys, zipfile, zlib
import xml.etree.ElementTree as ElementTree
from concurrent.futures import ThreadPoolExecutor

BASE_SYSTEM = 'x86_64BaseSystem.dmg'
BOOT_KC = 'KernelCollections/BootKernelExtensions.kc'


class View(io.RawIOBase):
    """A seekable file made of pieces (start, length, file or None for zeros, offset in that file)."""

    def __init__(self, pieces):
        self.pieces = sorted((p for p in pieces if p[1]), key=lambda p: p[0])
        self.starts = [p[0] for p in self.pieces]
        self.size = self.pieces[-1][0] + self.pieces[-1][1] if self.pieces else 0
        self.pos = 0

    def readable(self):
        return True

    def seekable(self):
        return True

    def tell(self):
        return self.pos

    def seek(self, off, whence=0):
        self.pos = off + (0, self.pos, self.size)[whence]
        return self.pos

    def pread(self, off, n):
        n = max(0, min(n, self.size - off))
        out = []
        while n:
            i = bisect.bisect_right(self.starts, off) - 1
            if i < 0 or off >= self.pieces[i][0] + self.pieces[i][1]:   # between two pieces: zeros
                end = self.starts[i + 1]
                m = min(n, end - off)
                out.append(bytes(m))
            else:
                start, length, f, foff = self.pieces[i]
                m = min(n, start + length - off)
                if f is None:
                    out.append(bytes(m))
                elif isinstance(f, View):
                    out.append(f.pread(foff + off - start, m))
                else:
                    f.seek(foff + off - start)
                    out.append(f.read(m))
                if len(out[-1]) != m:
                    raise SystemExit('installer.py: the package ends early: is the download complete?')
            off += m
            n -= m
        return b''.join(out)

    def readinto(self, b):
        d = self.pread(self.pos, len(b))
        b[:len(d)] = d
        self.pos += len(d)
        return len(d)


def xar_member(f, name):
    """A stored (uncompressed) member of a xar archive."""
    magic, header, _, toc_size = struct.unpack('>4sHHQ', f.read(16))
    if magic != b'xar!':
        raise SystemExit('installer.py: not a macOS installer package (xar)')
    f.seek(header)
    toc = ElementTree.fromstring(zlib.decompress(f.read(toc_size)))
    for x in toc.iter('file'):
        if x.findtext('name') == name:
            d = x.find('data')
            off, length, size = (int(d.findtext(k)) for k in ('offset', 'length', 'size'))
            if length != size:
                raise SystemExit(f'installer.py: {name} is compressed in this package: not a layout this script knows')
            return View([(0, size, f, header + toc_size + off)])
    raise SystemExit(f'installer.py: no {name} in this package: it is not a full installer (InstallAssistant.pkg)')


def udif(v):
    """The disk in a UDIF image of zero and raw chunks."""
    koly = v.pread(v.size - 512, 512)
    if koly[:4] != b'koly':
        raise SystemExit('installer.py: SharedSupport.dmg is not a UDIF image')
    off, size = struct.unpack('>QQ', koly[216:232])
    pieces = []
    for table in plistlib.loads(v.pread(off, size))['resource-fork']['blkx']:
        d = table['Data']
        first, = struct.unpack('>Q', d[8:16])
        for i in range(struct.unpack('>I', d[200:204])[0]):
            kind, _, sector, count, data, _ = struct.unpack('>IIQQQQ', d[204 + i * 40:244 + i * 40])
            if kind in (0, 2):
                pieces.append(((first + sector) * 512, count * 512, None, 0))
            elif kind == 1:
                pieces.append(((first + sector) * 512, count * 512, v, data))
            elif kind != 0xffffffff:
                raise SystemExit(f'installer.py: SharedSupport.dmg has a compressed chunk ({kind:#x})')
    return View(pieces)


def hfs_volume(disk):
    """The HFS+ partition of a GUID-partitioned disk."""
    header = disk.pread(512, 512)
    if header[:8] != b'EFI PART':
        raise SystemExit('installer.py: SharedSupport.dmg has no GUID partition table')
    lba, count, size = struct.unpack('<QII', header[72:88])
    table = disk.pread(lba * 512, count * size)
    for i in range(count):
        entry = table[i * size:(i + 1) * size]
        if any(entry[:16]):
            a, b = struct.unpack('<QQ', entry[32:48])
            part = View([(0, (b - a + 1) * 512, disk, a * 512)])
            if part.pread(1024, 2) in (b'H+', b'HX'):
                return Hfs(part)
    raise SystemExit('installer.py: SharedSupport.dmg has no HFS+ volume')


class Hfs:
    """Reads files of an HFS+ volume."""

    def __init__(self, v):
        self.v = v
        h = v.pread(1024, 512)
        self.block = struct.unpack('>I', h[40:44])[0]
        self.overflow = {}
        for key, d in self.leaves(self.fork(h[192:272])):
            kind, _, file_id, start = struct.unpack('>BBII', key[2:12])
            self.overflow.setdefault((file_id, kind), []).append((start, struct.unpack('>16I', d[:64])))
        self.children = {}
        for key, d in self.leaves(self.fork(h[272:352], 4)):
            parent, n = struct.unpack('>IH', key[2:8])
            kind, = struct.unpack('>H', d[:2])
            if kind in (1, 2):      # a directory, a file
                name = key[8:8 + n * 2].decode('utf-16be', 'surrogatepass')
                self.children.setdefault(parent, []).append((name, kind, struct.unpack('>I', d[8:12])[0], d))

    def fork(self, d, file_id=0):
        size = struct.unpack('>Q', d[:8])[0]
        extents = list(struct.unpack('>16I', d[16:80]))
        for _, more in sorted(self.overflow.get((file_id, 0), [])):
            extents += more
        pieces, off = [], 0
        for start, count in zip(extents[::2], extents[1::2]):
            if count and off < size:
                n = min(count * self.block, size - off)
                pieces.append((off, n, self.v, start * self.block))
                off += n
        if off != size:
            raise SystemExit(f'installer.py: file {file_id} of SharedSupport.dmg is not all there')
        return View(pieces)

    @staticmethod
    def leaves(tree):
        """The (key, data) records of a B-tree."""
        if not tree.size:
            return
        h = tree.pread(0, 512)
        node_size, = struct.unpack('>H', h[32:34])
        node, = struct.unpack('>I', h[24:28])
        while node:
            b = tree.pread(node * node_size, node_size)
            following, _, _, _, count = struct.unpack('>IIbBH', b[:12])
            offsets = struct.unpack(f'>{count + 1}H', b[node_size - 2 * (count + 1):])[::-1]
            for a, e in zip(offsets, offsets[1:]):
                key_end = a + 2 + struct.unpack('>H', b[a:a + 2])[0]
                yield b[a:key_end], b[key_end + (key_end & 1):e]
            node = following

    def files(self, directory=2, path=''):
        for name, kind, file_id, d in self.children.get(directory, []):
            if kind == 1:
                yield from self.files(file_id, path + name + '/')
            else:
                yield path + name, self.fork(d[88:168], file_id)


def unpack(b):
    """One block of a pbzx stream: xz, or stored when it does not shrink."""
    return lzma.decompress(b) if b[:6] == b'\xfd7zXZ\0' else b


def whole_file_patch(f, out):
    """Writes the file a BXDIFF50 patch against nothing makes."""
    h = f.read(60)
    size, control = struct.unpack('<2Q', h[16:32])
    if h[:8] != b'BXDIFF50' or control:
        raise SystemExit(f'installer.py: {BASE_SYSTEM} is not a whole-file patch')
    if f.read(12)[:4] != b'pbzx':
        raise SystemExit(f'installer.py: {BASE_SYSTEM} is not in pbzx')

    sha1, done = hashlib.sha1(), 0
    with ThreadPoolExecutor() as pool:
        more = True
        while more:
            blocks = []
            while len(blocks) < 16:
                b = f.read(16)
                if len(b) < 16:
                    more = False
                    break
                blocks.append(f.read(struct.unpack('>Q', b[8:])[0]))
            for b in pool.map(unpack, blocks):
                out.write(b)
                sha1.update(b)
                done += len(b)
    if done != size or sha1.digest() != h[40:60]:
        raise SystemExit(f'installer.py: {BASE_SYSTEM} does not have the SHA-1 its patch names: is the download complete?')


def update_archive(package):
    """The full update in the installer package, a zip file."""
    volume = hfs_volume(udif(xar_member(open(package, 'rb'), 'SharedSupport.dmg')))
    updates = [f for path, f in volume.files() if 'MacSoftwareUpdate/' in path and path.endswith('.zip')]
    if len(updates) != 1:
        raise SystemExit(f'installer.py: {len(updates)} update archives in the package, expected one')
    return zipfile.ZipFile(io.BufferedReader(updates[0], 1 << 20))


def member(archive, suffix):
    found = [m for m in archive.namelist() if m.endswith('/' + suffix)]
    if len(found) != 1:
        raise SystemExit(f'installer.py: {len(found)} files named {suffix} in the update, expected one (an installer with Intel support?)')
    return archive.open(found[0])


def main():
    if len(sys.argv) != 3:
        raise SystemExit('usage: installer.py InstallAssistant.pkg OUTDIR')
    package, outdir = sys.argv[1:]
    archive = update_archive(package)
    for name, suffix, write in (('BootKernelExtensions.kc', BOOT_KC, shutil.copyfileobj), ('BaseSystem.dmg', BASE_SYSTEM, whole_file_patch)):
        out = os.path.join(outdir, name)
        with member(archive, suffix) as f, open(out + '.part', 'wb') as o:
            write(f, o)
        os.rename(out + '.part', out)
        print(f'{out}: {os.path.getsize(out)} bytes')


if __name__ == '__main__':
    main()
