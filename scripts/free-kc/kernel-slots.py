#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""The kernel's segment slots inside the kernel collection, from numbers alone (layout.json): macOS-DroidVM's
k27/segaddrs.sh, the -segaddr list the kernel is linked with, for a host that has no Apple kernelcache.

    kernel-slots.py LAYOUT.json KERNEL.macho [--write k27/segaddrs.sh] [--kernelcache KERNELCACHE]

The slots follow the kernel's size: scripts/vm-xnu-rebuild.sh links each kernel first without slots (an empty
segaddrs.sh, __TEXT,__cstring still in __TEXT), has this script measure it, and links it again at the slots written,
never at fixed ones a grown kernel no longer fits. (macOS-DroidVM's
k27/kc27-layout.py, which did this from the kernelcache itself, puts the kernel's __TEXT at the fixed offset 0x4000: it
refuses a kernelcache whose first segment is larger, as 27.3's is.)

--kernelcache KERNELCACHE says whether layout.json is of that kernelcache (every number in it read back from it) and
stops when it is not: the numbers are one macOS build's, and a kernel laid out by another build's would link without a
word and not boot.

The placement is kc27-layout.py's, but for the __TEXT: __TEXT_EXEC ends where __KLD starts, __KLDDATA, __DATA and __BOOTDATA end where the
kernelcache's __BOOTDATA ends, and a segment that grows has MARGIN of room. What it takes from the kernelcache is four
offsets (layout.json's kernel_slots) and the top-level segments mk-template.py builds its collection from. The file
written is the one kc27-layout.py wrote for the same kernelcache, byte for byte (its comment line aside). Nothing is
written, and the exit status is 1, for a kernel that does not fit.
"""
import json, struct, sys
from pathlib import Path

PAGE, MARGIN = 0x4000, 0x10000
GROWS = ('__TEXT', '__DATA_CONST', '__TEXT_EXEC', '__DATA', '__BOOTDATA')   # segments given MARGIN of room to grow
MOVE = '-Wl,-rename_section,__TEXT,__cstring,__TEXT_EXEC,__cstring'   # the kernel's strings are linked into __TEXT_EXEC
EMPTY = ['__PRELINK_DATA', '__PRELINK_INFO', '__PLK_TEXT_EXEC', '__PLK_DATA_CONST', '__PLK_LLVM_COV', '__PLK_LINKEDIT']
ORDER = ('__TEXT', '__DATA_CONST', '__LASTDATA_CONST', '__TEXT_EXEC', '__KLD', '__LAST', '__KLDDATA', '__DATA', '__BOOTDATA')

import argparse


class Once(argparse.Action):
    """An option given once: a repeated one is an error, not the last one's."""
    def __call__(self, parser, namespace, value, option_string=None):
        if getattr(namespace, self.dest) is not None:
            parser.error(f'{option_string} given twice')
        setattr(namespace, self.dest, Path(value))


parser = argparse.ArgumentParser(usage='kernel-slots.py LAYOUT.json KERNEL.macho [--write k27/segaddrs.sh] [--kernelcache KERNELCACHE] [--link-address ADDRESS]')
parser.add_argument('layout', type=Path)
parser.add_argument('kernel', type=Path)
parser.add_argument('--write', action=Once)
parser.add_argument('--kernelcache', action=Once)
# the collection's first byte, where the kernel is linked (mk-template.py's BASE): 64 GiB lower for a host with 16 KiB
# pages (xnu-patches/16k/0001)
parser.add_argument('--link-address', type=lambda s: int(s, 16), default=0xfffffff007004000)
opts = parser.parse_args()
write, kernelcache, KB = opts.write, opts.kernelcache, opts.link_address
layout, kernel = json.loads(opts.layout.read_text()), opts.kernel.read_bytes()
num = lambda s: int(s, 16)   # noqa: E731
up = lambda v: -(-v // PAGE) * PAGE   # noqa: E731
top = {name: (num(off), num(off) + num(size)) for name, off, size, _, _ in layout['segments']}
slot = {name: num(off) for name, off in layout['kernel_slots'].items()}
# layout.json says what it says: the segments the collection has, in their order, and the kernel's __LINKEDIT after the
# collection's own header-sized part of it (the skeleton's __LINKEDIT holds the kernel's alone)
if [n for n, *_ in layout['segments']] != ['__TEXT', '__PRELINK_TEXT', '__DATA_CONST', '__TEXT_EXEC', '__PRELINK_INFO', '__DATA', '__LINKEDIT']:
    sys.exit(f'{opts.layout}: the segments are not the collection\'s (__TEXT, __PRELINK_TEXT, __DATA_CONST, __TEXT_EXEC, __PRELINK_INFO, __DATA, __LINKEDIT)')
if set(layout['kernel_slots']) != {'__LASTDATA_CONST', '__KLD', '__LAST', '__BOOTDATA_END'}:
    sys.exit(f'{opts.layout}: kernel_slots has {sorted(layout["kernel_slots"])}')
linkedit_at, linkedit_size = next((num(o), num(z)) for n, o, z, _, _ in layout['segments'] if n == '__LINKEDIT')
if num(layout['kernel_linkedit']) - linkedit_at != linkedit_size:
    sys.exit(f'{opts.layout}: kernel_linkedit is not where the skeleton\'s __LINKEDIT ends ({linkedit_at + linkedit_size:#x})')

if kernelcache:
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'kclink'))
    from macho import Image
    buf = kernelcache.read_bytes()
    kc = Image(buf)
    base = kc.segments[0].vmaddr
    entry = {n: off for n, _, off in kc.entries}['com.apple.kernel']
    inner = {s.name: s for s in Image(buf, entry).segments}
    seen = {'segments': [(s.name, s.vmaddr - base, s.vmsize, s.initprot) for s in kc.segments if s.name != '__LINKEDIT']
            + [('__LINKEDIT', next(s.vmaddr - base for s in kc.segments if s.name == '__LINKEDIT'), linkedit_size, 1)],
            'kernel_header': inner['__TEXT'].vmaddr - base,
            'kernel_slots': {'__LASTDATA_CONST': inner['__LASTDATA_CONST'].vmaddr - base, '__KLD': inner['__KLD'].vmaddr - base,
                             '__LAST': inner['__LAST'].vmaddr - base,
                             '__BOOTDATA_END': inner['__BOOTDATA'].vmaddr - base + inner['__BOOTDATA'].vmsize},
            'kernel_linkinfo': (inner['__LINKINFO'].vmaddr - base, inner['__LINKINFO'].vmsize),
            'kernel_linkedit': inner['__LINKEDIT'].vmaddr - base}
    want = {'segments': [(n, num(o), num(z), p) for n, o, z, p, _ in layout['segments']],
            'kernel_header': num(layout['kernel_header']), 'kernel_slots': {n: num(v) for n, v in layout['kernel_slots'].items()},
            'kernel_linkinfo': tuple(map(num, layout['kernel_linkinfo'])), 'kernel_linkedit': num(layout['kernel_linkedit'])}
    hexed = lambda v: ({k: hexed(x) for k, x in v.items()} if isinstance(v, dict) else [hexed(x) for x in v] if isinstance(v, (list, tuple))
                       else hex(v) if isinstance(v, int) else v)   # noqa: E731
    wrong = [f'{k}: layout.json {hexed(want[k])}, kernelcache {hexed(seen[k])}' for k in want if want[k] != seen[k]]
    if wrong:
        sys.exit(f'{kernelcache}: layout.json is of another kernelcache:\n  ' + '\n  '.join(wrong))

# the kernel's segment sizes, with __TEXT,__cstring counted where MOVE puts it (a kernel linked without it has it in __TEXT)
ours, off, cstring = {}, 32, 0
for _ in range(struct.unpack_from('<I', kernel, 16)[0]):
    cmd, size = struct.unpack_from('<II', kernel, off)
    if cmd == 0x19:   # LC_SEGMENT_64
        name = kernel[off + 8:off + 24].rstrip(b'\0').decode()
        ours[name] = struct.unpack_from('<Q', kernel, off + 32)[0]
        for s in range(struct.unpack_from('<I', kernel, off + 64)[0]):
            if name == '__TEXT' and kernel[off + 72 + 80 * s:off + 88 + 80 * s].rstrip(b'\0') == b'__cstring':
                cstring = struct.unpack_from('<Q', kernel, off + 72 + 80 * s + 40)[0]
    off += size
if cstring:
    ours['__TEXT'], ours['__TEXT_EXEC'] = up(ours['__TEXT'] - cstring), up(ours['__TEXT_EXEC'] + cstring)
need = {name: up(size + (MARGIN if name in GROWS else 0)) for name, size in ours.items()}

place = {'__TEXT': num(layout['kernel_header']), '__DATA_CONST': top['__DATA_CONST'][0], '__LASTDATA_CONST': slot['__LASTDATA_CONST'],
         '__TEXT_EXEC': slot['__KLD'] - need['__TEXT_EXEC'], '__KLD': slot['__KLD'], '__LAST': slot['__LAST']}
place['__KLDDATA'] = slot['__BOOTDATA_END'] - need['__KLDDATA'] - need['__DATA'] - need['__BOOTDATA']
place['__DATA'] = place['__KLDDATA'] + need['__KLDDATA']
place['__BOOTDATA'] = place['__DATA'] + need['__DATA']
place['__PRELINK_TEXT'] = top['__PRELINK_INFO'][0]
linkinfo, linkinfo_size = map(num, layout['kernel_linkinfo'])

# each segment inside the collection's segment it belongs to (the data ones may start in the tail of __PRELINK_INFO, which
# the free collection leaves empty), and none over the next
data = (top['__PRELINK_INFO'][0], top['__DATA'][1])
inside = {'__TEXT': top['__PRELINK_TEXT'], '__DATA_CONST': top['__DATA_CONST'], '__LASTDATA_CONST': top['__DATA_CONST'],
          '__TEXT_EXEC': top['__TEXT_EXEC'], '__KLD': top['__TEXT_EXEC'], '__LAST': top['__TEXT_EXEC'], '__KLDDATA': data,
          '__DATA': data, '__BOOTDATA': top['__DATA']}
bad, end = [], 0
for name in ORDER:
    s, e = place[name], place[name] + need[name]
    ok = inside[name][0] <= s and e <= inside[name][1] and end <= s
    print(f'{name:18} {s:#10x}-{e:#10x} ours {ours[name]:#9x} {"ok" if ok else "DOES NOT FIT"}')
    if not ok: bad.append(name)
    end = e
if ours.get('__LINKINFO', 0) > linkinfo_size: bad.append('__LINKINFO')
if place['__KLDDATA'] < top['__PRELINK_INFO'][0] + 0x100000: bad.append('the prelink info (less than 1 MiB left)')
if bad:
    sys.exit(f'{str(opts.kernel)}: no room in the collection for {", ".join(bad)}')
if write:
    o = up(place['__BOOTDATA'] + need['__BOOTDATA'])
    write.write_text('\n'.join([
        '# -segaddr list for linking the kernel into the kc27 fileset KC (generated by scripts/free-kc/kernel-slots.py; offsets from the KC header page)',
        f'KB={KB:#x}', f'echo -n "{MOVE} "', 'a() { printf -- "-Wl,-segaddr,%s,0x%x " "$1" $((KB + $2)); }', '{',
        ' '.join(f'a {name} {place[name]:#x};' for name in ORDER + ('__PRELINK_TEXT',)),
        f'o={o:#x}; for n in {" ".join(EMPTY)}; do a $n $o; o=$((o+{PAGE:#x})); done', f'a __LINKINFO {linkinfo:#x}',
        "} | sed 's/ $//'"]) + '\n')
    write.with_suffix('.json').write_text(json.dumps({'DATA_CONST_START': top['__DATA_CONST'][0], 'DATA_START': place['__KLDDATA']}) + '\n')
    print('wrote', write)
