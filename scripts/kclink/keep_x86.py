# SPDX-License-Identifier: GPL-2.0-only
"""Kexts kept from macOS's own x86_64 kernel collections (BootKernelExtensions.kc, and one linked against it such as
SystemKernelExtensions.kc), for kclink_x86.py.

A kext's executable is only in the collection, already linked: its pointers are chained fixups, and its calls into the
kernel and into other kexts are plain rel32 branches without relocations. The kexts stay at the addresses they have
there, so whatever goes from a kept kext to a kept kext is right as it is. What goes into Apple's kernel is redirected
to the hosted kernel's symbol of the same name:

  pointers    by the name of the symbol at the address they hold;
  branches    a call, jmp or jcc whose rel32 lands on a kernel symbol the kext imports (its symbol table still lists its
              imports). The kexts' only other references to the kernel go through pointers (their __got).

A pointer or an import with no counterpart is an error, not a guess.

The second collection (Second) is linked at 0 and may go anywhere as a whole: its kexts reach the first one and the kernel
by jumps through its __BRANCH_GOTS, and each kext has its own chained fixups, whose pointers say which collection they go
into. It is placed after the first one's kexts."""
import plistlib
import struct

from macho import (HEADER, LC_SEGMENT_64, LC_SYMTAB, LC_DYSYMTAB, LC_FUNCTION_STARTS, LC_DATA_IN_CODE,
                   LC_DYLD_CHAINED_FIXUPS, MH_FILESET, CPU_TYPE_X86_64, N_STAB, N_TYPE, N_EXT, N_SECT, N_UNDF,
                   PTR_X86_64_KERNEL_CACHE, Fixup, Image, Segment)

KERNEL_ID = 'com.apple.kernel'
SECT_CODE = 0x80000400          # S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS
# link-edit data that stays behind (0x1d: code signature)
DROPPED_CMDS = {LC_FUNCTION_STARTS, LC_DATA_IN_CODE, LC_DYLD_CHAINED_FIXUPS, 0x1d}
KMOD_INFO_ADDRESS = 156         # offsetof(kmod_info_t, address)
PRELINK_ADDRESSES = ('_PrelinkExecutableLoadAddr', '_PrelinkExecutableSourceAddr', '_PrelinkKmodInfo')


class KeepError(Exception):
    pass


def chained(buf, im):
    """{file offset: (level, target)} of every pointer in the chains of a macOS x86_64 collection, or of a kext of one.
    Level 0 is the boot collection, 1 the second; a target counts from its collection's lowest segment (the boot
    collection's is __HIB, below the __TEXT with the header)."""
    raw = im.cmd(LC_DYLD_CHAINED_FIXUPS)
    if raw is None:
        raise KeepError('no chained fixups')
    head = struct.unpack_from('<I', raw, 8)[0]
    starts = head + struct.unpack_from('<I', buf, head + 4)[0]
    out = {}
    for i in range(struct.unpack_from('<I', buf, starts)[0]):
        rel = struct.unpack_from('<I', buf, starts + 4 + 4 * i)[0]
        if not rel:
            continue
        _, page, fmt, _, _, count = struct.unpack_from('<IHHQIH', buf, starts + rel)
        if fmt != PTR_X86_64_KERNEL_CACHE:
            raise KeepError(f'chained pointer format {fmt}')
        for p, start in enumerate(struct.unpack_from(f'<{count}H', buf, starts + rel + 22)):
            if start == 0xffff:
                continue
            if start & 0x8000:
                raise KeepError('several chain starts in a page')
            loc = im.segments[i].fileoff + p * page + start
            while True:
                v = struct.unpack_from('<Q', buf, loc)[0]
                out[loc] = (v >> 30) & 3, v & 0x3fffffff
                step = (v >> 51) & 0xfff
                if not step:
                    break
                loc += step
    return out


def branches(buf, off, size, va):
    """(offset of the rel32, target) of every byte sequence in code that reads as a call, jmp or jcc with one."""
    code = memoryview(buf)[off:off + size]
    for i in range(size - 4):
        b = code[i]
        if b == 0xe8 or b == 0xe9 or (b & 0xf0 == 0x80 and i and code[i - 1] == 0x0f):
            yield i + 1, va + i + 5 + struct.unpack_from('<i', code, i + 1)[0]


class Kept:
    """The kexts `want` (bundle identifiers) of the collection `buf`, and every kext they depend on. `bias`: how far from
    their addresses in it they go."""
    bias = 0

    def __init__(self, buf, want, provided=()):
        self.buf = buf
        self.kc = Image(buf)
        if self.kc.filetype != MH_FILESET or self.kc.cputype != CPU_TYPE_X86_64:
            raise KeepError('not an x86_64 kernel collection')
        self.base = min(s.vmaddr for s in self.kc.segments)
        self.images = images = {n: Image(buf, off) for n, va, off in self.kc.entries}
        info = self.kc.segment('__PRELINK_INFO') or images[KERNEL_ID].segment('__PRELINK_INFO')
        plist = plistlib.loads(buf[info.fileoff:info.fileoff + info.filesize].rstrip(b'\0'))
        infos = {d['CFBundleIdentifier']: d for d in plist['_PrelinkInfoDictionary']}
        self.names, self.exports, self.imports = {}, {}, {}
        for n, im in images.items():
            self.imports[n], self.exports[n] = set(), {}
            for sym, typ, sect, desc, value in im.symbols():
                if typ & N_STAB:
                    continue
                if typ & N_TYPE == N_UNDF:
                    self.imports[n].add(sym)
                elif typ & N_TYPE == N_SECT and typ & N_EXT:
                    self.exports[n][sym] = value
        self.kernel_exports = self.exports.get(KERNEL_ID, {})
        for sym, value in self.kernel_exports.items():
            self.names.setdefault(value, []).append(sym)
        owner = {}
        for n in images:
            if n != KERNEL_ID:
                for sym in self.exports[n]:
                    owner.setdefault(sym, n)
        self.kexts, self.libraries, todo = {}, set(), list(want)
        while todo:
            n = todo.pop()
            if n in self.kexts or n in provided:
                continue
            if n not in infos:
                raise KeepError(f'{n}: not in this collection')
            libs = [k for k in infos[n].get('OSBundleLibraries', {}) if k in infos]
            self.libraries |= set(infos[n].get('OSBundleLibraries', {})) - set(infos)      # another collection's
            if n not in images:         # a codeless kext, or one of the kernel's pseudo-extensions (kclink_x86.py's)
                if not infos[n].get('OSKernelResource'):
                    self.kexts[n] = (infos[n], None)
                    todo += libs
                continue
            self.kexts[n] = (infos[n], images[n])
            todo += libs + [owner[s] for s in sorted(self.imports[n])
                            if s not in self.kernel_exports and s in owner]
        self.segments = [s for _, im in self.kexts.values() if im for s in im.segments
                         if s.name != '__LINKEDIT' and s.vmsize]
        if not self.segments:
            raise KeepError('no kext with code to keep')
        self.low = min(s.vmaddr for s in self.segments)
        self.high = max(s.vmaddr + s.vmsize for s in self.segments)

    def symbols(self):
        """{name: address} of what the kept kexts export."""
        return {s: v + self.bias for n, (_, im) in self.kexts.items() if im for s, v in self.exports[n].items()}

    def end(self):
        return self.high + self.bias

    def copy(self, out, hdr, segments):
        for s in segments:
            at = s.vmaddr + self.bias - hdr
            out[at:at + s.filesize] = self.buf[s.fileoff:s.fileoff + s.filesize]

    def holds(self, va):
        """Is this address of the collection's in a kept kext?"""
        return any(s.vmaddr <= va < s.vmaddr + s.vmsize for s in self.segments)

    def kernel_target(self, names, what):
        """The hosted kernel's address of a symbol of Apple's kernel with these names."""
        found = {self.resolve(s) for s in names} - {None}
        if len(found) != 1:
            raise KeepError(f'{what}: {"/".join(sorted(names))} is ' +
                            ('ambiguous in' if found else 'not in') + ' the hosted kernel')
        return found.pop()

    def target(self, va, what):
        """Where the first collection's address `va` is in the new one."""
        if va < self.code_low:
            if va not in self.kernel_at:
                if va not in self.names:
                    raise KeepError(f'{what} to {va:#x}, no symbol of Apple\'s kernel')
                self.kernel_at[va] = self.kernel_target(self.names[va], what)
            return self.kernel_at[va]
        if not self.holds(va):
            raise KeepError(f'{what} to {va:#x}, in a kext that is not kept')
        return va

    def code(self):
        """(kext, its image, file offset, section) of every section of code of the kept kexts."""
        for n, (_, im) in self.kexts.items():
            for sec in im.sections() if im else ():
                if sec.flags & SECT_CODE and sec.size:
                    yield n, im, im.va_to_off(sec.addr), sec

    def place(self, out, hdr, resolve):
        """Copies the kexts into `out` (the new collection's bytes, from its header at `hdr`), their branches
        redirected; returns {offset in out: Fixup} of their pointers. `resolve`: the hosted kernel's address of a name."""
        self.resolve, self.kernel_at, self.branch_count = resolve, {}, 0
        self.code_low = min(s.vmaddr for n, im in self.images.items() if n != KERNEL_ID
                            for s in im.segments if s.name != '__LINKEDIT')
        self.copy(out, hdr, self.segments)
        for n, im, off, sec in self.code():
            wanted = {self.kernel_exports[s]: s for s in self.imports[n] if s in self.kernel_exports}
            last = -4
            for at, target in branches(self.buf, off, sec.size, sec.addr):
                if target not in wanted:
                    continue
                if at < last + 4:
                    raise KeepError(f'{n}: overlapping branches at {sec.addr + at:#x}')
                last = at
                new = self.kernel_target([wanted[target]], f'{n}: branch at {sec.addr + at:#x}')
                struct.pack_into('<i', out, sec.addr - hdr + at, new - (sec.addr + at + 4))
                self.branch_count += 1
        # the pointers in what was copied
        ranges = sorted((s.fileoff, s.fileoff + s.filesize, s.vmaddr) for s in self.segments)
        fixups, ri = {}, 0
        for loc, (level, target) in sorted(chained(self.buf, self.kc).items()):
            while ri < len(ranges) and loc >= ranges[ri][1]:
                ri += 1
            if ri == len(ranges):
                break
            if loc < ranges[ri][0]:
                continue
            va = ranges[ri][2] + loc - ranges[ri][0]
            if level:
                raise KeepError(f'pointer at {va:#x} into another collection')
            fixups[va - hdr] = Fixup(self.target(self.base + target, f'pointer at {va:#x}'))
        return fixups

    def headers(self, out, hdr, linkedit):
        """The kexts' headers for the new collection: file offsets in it, and no symbols. `linkedit`: its (vmaddr,
        fileoff, size)."""
        for n, (_, im) in self.kexts.items():
            if im is None:
                continue
            cmds = []
            for cmd, raw in im.cmds:
                if cmd in DROPPED_CMDS:
                    continue
                if cmd == LC_SEGMENT_64:
                    seg = Segment(raw)
                    if seg.name == '__LINKEDIT':
                        seg.vmaddr, seg.fileoff, seg.vmsize = linkedit
                        seg.filesize = seg.vmsize
                    else:
                        seg.vmaddr += self.bias
                        seg.fileoff = seg.vmaddr - hdr
                        for sec in seg.sections:
                            sec.addr += self.bias
                            sec.offset = 0 if sec.zerofill else sec.addr - hdr
                    raw = seg.pack()
                elif cmd == LC_SYMTAB:
                    raw = struct.pack('<IIIIII', LC_SYMTAB, 24, linkedit[1], 0, linkedit[1], 0)
                elif cmd == LC_DYSYMTAB:
                    raw = struct.pack('<II', LC_DYSYMTAB, 80) + b'\0' * 72
                cmds.append(raw)
            body = b''.join(cmds)
            magic, cpu, sub, ft, _, old, flags, res = HEADER.unpack_from(self.buf, im.off)
            at = im.segment('__TEXT').vmaddr + self.bias - hdr
            out[at:at + HEADER.size + old] = \
                (HEADER.pack(magic, cpu, sub, ft, len(cmds), len(body), flags, res) + body).ljust(HEADER.size + old, b'\0')

    def entries(self):
        """[(bundle identifier, header address)] of the kexts with code."""
        return [(n, im.segment('__TEXT').vmaddr + self.bias) for n, (_, im) in self.kexts.items() if im]

    def plists(self):
        return [{k: v + self.bias if im and k in PRELINK_ADDRESSES else v for k, v in d.items()}
                for d, im in self.kexts.values()]


class Second(Kept):
    """Kexts kept from a collection linked against the boot collection; `libraries` are those it needs of that one."""

    def follow(self, first, bias):
        """Goes `bias` after its own addresses, next to the boot collection's kexts `first`."""
        self.first, self.bias = first, bias
        stubs = self.kc.segment('__BRANCH_STUBS')
        gots = self.kc.segment('__BRANCH_GOTS')
        if self.base or stubs is None or gots is None:
            raise KeepError('not a collection linked against another')
        self.stubs, self.gots = stubs, gots
        self.high = max(self.high, gots.vmaddr + gots.vmsize)

    def where(self, level, target, what):
        if level == 0:
            return self.first.target(self.first.base + target, what)
        if level != 1:
            raise KeepError(f'{what} into collection {level}')
        if not self.holds(target):
            raise KeepError(f'{what} to {target:#x}, in a kext that is not kept')
        return target + self.bias

    def place(self, out, hdr, resolve):
        self.copy(out, hdr, self.segments + [self.stubs])
        fixups, self.branch_count = {}, 0
        for n, (info, im) in self.kexts.items():
            if im:              # its kmod_info has the kext's address as a number, not as a pointer in the chains
                at = info['_PrelinkKmodInfo'] + self.bias - hdr + KMOD_INFO_ADDRESS
                va = im.segment('__TEXT').vmaddr
                if struct.unpack_from('<Q', out, at)[0] != va:
                    raise KeepError(f'{n}: its kmod_info does not have its address')
                struct.pack_into('<Q', out, at, va + self.bias)
            for loc, (level, target) in chained(self.buf, im).items() if im else ():
                seg = next(s for s in im.segments if s.fileoff <= loc < s.fileoff + s.filesize)
                va = seg.vmaddr + loc - seg.fileoff
                fixups[va + self.bias - hdr] = Fixup(self.where(level, target, f'{n}: pointer at {va:#x}'))
        # the stubs that kept code jumps to (jmp *slot(%rip)); the other slots stay 0
        slots = {self.kc.segment('__BRANCH_GOTS').vmaddr + loc - self.gots.fileoff: t
                 for loc, t in chained(self.buf, self.kc).items()}
        for n, im, off, sec in self.code():
            for at, target in branches(self.buf, off, sec.size, sec.addr):
                if not self.stubs.vmaddr <= target < self.stubs.vmaddr + self.stubs.vmsize:
                    continue
                o = self.stubs.fileoff + target - self.stubs.vmaddr
                if self.buf[o:o + 2] != b'\xff\x25':
                    continue            # bytes that only look like a branch
                slot = target + 6 + struct.unpack_from('<i', self.buf, o + 2)[0]
                if slot not in slots:
                    raise KeepError(f'{n}: branch at {sec.addr + at:#x} to a stub without a slot')
                level, to = slots[slot]
                fixups[slot + self.bias - hdr] = Fixup(self.where(level, to, f'{n}: branch at {sec.addr + at:#x}'))
                self.branch_count += 1
        return fixups
