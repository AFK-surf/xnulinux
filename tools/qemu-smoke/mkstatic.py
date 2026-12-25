#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Turns ld64.lld's dynamic arm64 executable (pure PC-relative code, no fixups) into a static one XNU can exec without dyld:
# LC_LOAD_DYLINKER, LC_MAIN and LC_DYLD_INFO_ONLY become one LC_UNIXTHREAD, then the ad-hoc signature's page hashes are redone.
import struct, sys, hashlib
src, dst = sys.argv[1], sys.argv[2]
b = bytearray(open(src, 'rb').read())
magic, cpu, sub, ftype, ncmds, sizeofcmds, flags, _ = struct.unpack_from('<IiiIIIII', b, 0)
assert magic == 0xfeedfacf
off, cmds, text_vm, entryoff, sig = 32, [], None, None, None
for _ in range(ncmds):
    cmd, sz = struct.unpack_from('<II', b, off)
    body = bytes(b[off:off + sz])
    if cmd == 0x19 and body[8:24].rstrip(b'\0') == b'__TEXT':
        text_vm = struct.unpack_from('<Q', body, 24)[0]
    if cmd == 0x80000028:					# LC_MAIN
        entryoff = struct.unpack_from('<Q', body, 8)[0]
    if cmd == 0x1d:						# LC_CODE_SIGNATURE
        sig = struct.unpack_from('<II', body, 8)
    if cmd not in (0xe, 0x80000028, 0x80000022):		# drop LC_LOAD_DYLINKER, LC_MAIN, LC_DYLD_INFO_ONLY
        cmds.append(body)
    off += sz
state = bytearray(68 * 4)					# arm_thread_state64: x0-x28, fp, lr, sp, pc, cpsr, flags
struct.pack_into('<Q', state, 32 * 8, text_vm + entryoff)	# pc
cmds.insert(0, struct.pack('<IIII', 0x5, 16 + len(state), 6, 68) + bytes(state))	# LC_UNIXTHREAD, ARM_THREAD_STATE64
new = b''.join(cmds)
first_sect = min(struct.unpack_from('<I', c, 72 + 48)[0] for c in cmds if struct.unpack_from('<I', c)[0] == 0x19 and struct.unpack_from('<I', c, 64)[0] > 0 and c[8:24].rstrip(b'\0') == b'__TEXT')
assert 32 + len(new) <= first_sect, 'no room for the load commands: link with -headerpad'
b[32:32 + sizeofcmds] = b'\0' * sizeofcmds
b[32:32 + len(new)] = new
struct.pack_into('<II', b, 16, len(cmds), len(new))
struct.pack_into('<I', b, 24, flags & ~0x4)			# clear MH_DYLDLINK
assert sig, 'no LC_CODE_SIGNATURE: ld64.lld signs arm64 output ad hoc'
dataoff, datasize = sig						# the SuperBlob (big-endian)
rehashed = False
smagic, slen, count = struct.unpack_from('>III', b, dataoff)
assert smagic == 0xfade0cc0
for i in range(count):
    typ, boff = struct.unpack_from('>II', b, dataoff + 12 + 8 * i)
    cd = dataoff + boff
    if struct.unpack_from('>I', b, cd)[0] != 0xfade0c02:
        continue
    hashOffset, identOffset, nSpecial, nCode, codeLimit = struct.unpack_from('>IIIII', b, cd + 16)
    hashSize, hashType, platform, pageSize = struct.unpack_from('>BBBB', b, cd + 36)
    assert hashType == 2 and hashSize == 32
    ps = 1 << pageSize
    for k in range(nCode):
        page = bytes(b[k * ps:min((k + 1) * ps, codeLimit)])
        b[cd + hashOffset + 32 * k:cd + hashOffset + 32 * (k + 1)] = hashlib.sha256(page).digest()
    rehashed = True
assert rehashed, 'no CodeDirectory in the signature'
open(dst, 'wb').write(b)
