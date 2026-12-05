# SPDX-License-Identifier: GPL-3.0-or-later
"""Disassembler and census for the game's shader programs (PS4 GPU machine code, AMD GCN).

    python tools/gcndis.py local/captures/shaders/vs_47b0694b_6e382501.bin    one program, listed
    python tools/gcndis.py --census local/captures/shaders                    what all of them use

The files are written by ssn.exe --frame_census=N (src/libs/gnm_census.cpp): the code of one
program followed by its 28-byte description.

Instruction formats (32-bit words, little endian; fields as [high:low] bits). A source operand of
255 means "the next word is a 32-bit constant"; several formats have a second word.

  SOP2    10 op[29:23] sdst[22:16] ssrc1[15:8] ssrc0[7:0]
  SOPK    1011 op[27:23] sdst[22:16] imm16[15:0]
  SOP1    101111101 sdst[22:16] op[15:8] ssrc0[7:0]
  SOPC    101111110 ssrc1[15:8]... op[22:16] ssrc1[15:8] ssrc0[7:0]
  SOPP    101111111 op[22:16] imm16[15:0]
  SMRD    11000 op[26:22] sdst[21:15] sbase[14:9] imm[8] offset[7:0]
  VOP2    0 op[30:25] vdst[24:17] vsrc1[16:9] src0[8:0]
  VOP1    0111111 vdst[24:17] op[16:9] src0[8:0]
  VOPC    0111110 op[24:17] vsrc1[16:9] src0[8:0]
  VOP3    110100 op[25:17] clamp[11] abs[10:8] vdst[7:0]
          + neg[31:29] omod[28:27] src2[26:18] src1[17:9] src0[8:0]
  VINTRP  110010 vdst[25:18] op[17:16] attr[15:10] chan[9:8] vsrc[7:0]
  DS      110110 op[25:18] gds[17] offset1[15:8] offset0[7:0] + vdst data1 data0 addr
  MUBUF   111000 op[24:18] addr64[15] glc[14] idxen[13] offen[12] offset[11:0]
          + soffset[31:24] tfe[23] slc[22] srsrc[20:16] vdata[15:8] vaddr[7:0]
  MTBUF   111010 nfmt[25:23] dfmt[22:19] op[18:16] addr64 glc idxen offen offset[11:0] + as MUBUF
  MIMG    111100 slc[25] op[24:18] lod_clamp[17] tfe[16] r128[15] da[14] glc[13] unorm[12]
          dmask[11:8] + ssamp[25:21] srsrc[20:16] vdata[15:8] vaddr[7:0]
  EXP     111110 vm[12] done[11] compr[10] target[9:4] enable[3:0] + vsrc3 vsrc2 vsrc1 vsrc0
"""
import collections
import pathlib
import struct
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import gcn_tables as T  # noqa: E402  (next to this file)

USAGE = {
    0x00: 'resource', 0x01: 'sampler', 0x02: 'const buffer', 0x03: 'vertex buffer',
    0x04: 'rw resource', 0x05: 'float constants', 0x06: 'bool constants', 0x07: 'gds counter',
    0x08: 'gds memory', 0x09: 'gws base', 0x0A: 'shader resource table', 0x0D: 'lds es-gs size',
    0x12: 'fetch shader subroutine', 0x13: 'resource table ptr', 0x14: 'internal resource table ptr',
    0x15: 'sampler table ptr', 0x16: 'const buffer table ptr', 0x17: 'vertex buffer table ptr',
    0x18: 'stream-out table ptr', 0x19: 'rw resource table ptr', 0x1A: 'internal global table ptr',
    0x1B: 'extended user data ptr', 0x1C: 'indirect resource table ptr',
    0x1D: 'indirect internal resource table ptr', 0x1E: 'indirect rw resource table ptr',
}
SPECIAL = {106: 'vcc_lo', 107: 'vcc_hi', 124: 'm0', 126: 'exec_lo', 127: 'exec_hi', 128: '0',
           240: '0.5', 241: '-0.5', 242: '1.0', 243: '-1.0', 244: '2.0', 245: '-2.0', 246: '4.0',
           247: '-4.0', 251: 'vccz', 252: 'execz', 253: 'scc'}
EXPORT = {**{i: f'mrt{i}' for i in range(8)}, 8: 'mrtz', 9: 'null',
          **{12 + i: f'pos{i}' for i in range(4)}, **{32 + i: f'param{i}' for i in range(32)}}


def operand(value, literal):
    if value == 255:
        return f'#0x{literal:08x}' if literal is not None else '#?'
    if value < 104:
        return f's{value}'
    if 129 <= value <= 192:
        return str(value - 128)
    if 193 <= value <= 208:
        return str(192 - value)
    if value >= 256:
        return f'v{value - 256}'
    return SPECIAL.get(value, f'?{value}')


SDWA_SEL = ('byte0', 'byte1', 'byte2', 'byte3', 'word0', 'word1', 'dword', 'sel7')


def sdwa(word, s1, kind):
    """Operand 249 of VOP1/VOP2/VOPC: the next word holds the real first source and how the
    sources (and the result) are cut down to a byte or a half (fields as in the later GCN
    generations' SDWA word, with the S0/S1 bits that let a source be a scalar or a constant)."""
    s0 = (word & 0xFF) | (0 if (word >> 23) & 1 else 256)
    src1 = s1 if (word >> 31) & 1 else s1 + 256
    sel0, sel1 = SDWA_SEL[(word >> 16) & 7], SDWA_SEL[(word >> 24) & 7]
    mods = [f'src0_sel:{sel0}'] + (['sext0'] if (word >> 19) & 1 else []) + (['neg0'] if (word >> 20) & 1 else []) + \
           (['abs0'] if (word >> 21) & 1 else [])
    if kind != 'vop1':
        mods += [f'src1_sel:{sel1}'] + (['sext1'] if (word >> 27) & 1 else []) + \
                (['neg1'] if (word >> 28) & 1 else []) + (['abs1'] if (word >> 29) & 1 else [])
    if kind == 'vopc':
        sdst = f's{(word >> 8) & 0x7F}' if (word >> 15) & 1 else 'vcc'
    else:
        sdst = None
        mods += [f'dst_sel:{SDWA_SEL[(word >> 8) & 7]}', f'dst_unused:{("pad", "sext", "preserve", "3")[(word >> 11) & 3]}'] + \
                (['clamp'] if (word >> 13) & 1 else []) + ([f'omod{(word >> 14) & 3}'] if (word >> 14) & 3 else [])
    return operand(s0, None), operand(src1, None), sdst, ' [sdwa ' + ' '.join(mods) + ']'


def decode(words, i):
    """One instruction at words[i]: (mnemonic, text of the operands, length in words)."""
    w = words[i]
    nxt = words[i + 1] if i + 1 < len(words) else None
    top6 = w >> 26
    def lit(*fields):
        return nxt if 255 in fields else None
    if w >> 23 == 0b101111111:
        op = (w >> 16) & 0x7F
        return T.SOPP.get(op, f'sopp_{op}'), f'{w & 0xFFFF}', 1
    if w >> 23 == 0b101111110:
        op, s1, s0 = (w >> 16) & 0x7F, (w >> 8) & 0xFF, w & 0xFF
        l = lit(s0, s1)
        return T.SOPC.get(op, f'sopc_{op}'), f'{operand(s0, l)}, {operand(s1, l)}', 2 if l is not None else 1
    if w >> 23 == 0b101111101:
        d, op, s0 = (w >> 16) & 0x7F, (w >> 8) & 0xFF, w & 0xFF
        l = lit(s0)
        return T.SOP1.get(op, f'sop1_{op}'), f'{operand(d, None)}, {operand(s0, l)}', 2 if l is not None else 1
    if w >> 28 == 0b1011:
        op, d = (w >> 23) & 0x1F, (w >> 16) & 0x7F
        return T.SOPK.get(op, f'sopk_{op}'), f'{operand(d, None)}, {w & 0xFFFF}', 1
    if w >> 30 == 0b10:
        op, d, s1, s0 = (w >> 23) & 0x7F, (w >> 16) & 0x7F, (w >> 8) & 0xFF, w & 0xFF
        l = lit(s0, s1)
        return (T.SOP2.get(op, f'sop2_{op}'), f'{operand(d, None)}, {operand(s0, l)}, {operand(s1, l)}',
                2 if l is not None else 1)
    if w >> 27 == 0b11000:
        op, d, base, imm, off = (w >> 22) & 0x1F, (w >> 15) & 0x7F, (w >> 9) & 0x3F, (w >> 8) & 1, w & 0xFF
        if not imm and off == 255:  # a 32-bit literal follows: the offset in words
            return (T.SMRD.get(op, f'smrd_{op}'), f's{d}, s[{base * 2}:{base * 2 + 1}], 0x{nxt:x} (literal)',
                    2)
        source = f'0x{off:x}' if imm else operand(off, None)
        return T.SMRD.get(op, f'smrd_{op}'), f's{d}, s[{base * 2}:{base * 2 + 1}], {source}', 1
    if top6 == 0b110100:
        op, d = (w >> 17) & 0x1FF, w & 0xFF
        s0, s1, s2 = nxt & 0x1FF, (nxt >> 9) & 0x1FF, (nxt >> 18) & 0x1FF
        if op < 256:
            name = T.VOPC.get(op, f'vopc_{op}')
        elif op < 320:
            name = T.VOP2.get(op - 256, f'vop2_{op - 256}')
        elif op < 384:
            name = T.VOP3.get(op, f'vop3_{op}')
        else:
            name = T.VOP1.get(op - 384, f'vop1_{op - 384}')
        l = words[i + 2] if 255 in (s0, s1, s2) and i + 2 < len(words) else None
        flags = ''.join(x for x, on in (('neg', nxt >> 29), ('abs', (w >> 8) & 7), ('clamp', (w >> 11) & 1)) if on)
        destination = operand(d, None) if op < 256 else f'v{d}'  # a comparison writes a pair of scalars
        text = f'{destination}, {operand(s0, l)}, {operand(s1, l)}, {operand(s2, l)}' + (f' [{flags}]' if flags else '')
        return name + '(3)', text, 3 if l is not None else 2
    if top6 == 0b110010:
        d, op, attr, chan, s = (w >> 18) & 0xFF, (w >> 16) & 3, (w >> 10) & 0x3F, (w >> 8) & 3, w & 0xFF
        return T.VINTRP.get(op, f'vintrp_{op}'), f'v{d}, v{s}, attr{attr}.{"xyzw"[chan]}', 1
    if top6 == 0b110110:
        op = (w >> 18) & 0xFF
        return T.DS.get(op, f'ds_{op}'), f'v{nxt >> 24}, v{nxt & 0xFF}', 2
    if top6 == 0b111000:
        op = (w >> 18) & 0x7F
        return (T.MUBUF.get(op, f'mubuf_{op}'),
                f'v{(nxt >> 8) & 0xFF}, v{nxt & 0xFF}, s[{((nxt >> 16) & 0x1F) * 4}:+3], offset {w & 0xFFF}'
                f'{" idxen" if (w >> 13) & 1 else ""}{" offen" if (w >> 12) & 1 else ""}', 2)
    if top6 == 0b111010:
        op = (w >> 16) & 7
        return (T.MTBUF.get(op, f'mtbuf_{op}'),
                f'v{(nxt >> 8) & 0xFF}, v{nxt & 0xFF}, s[{((nxt >> 16) & 0x1F) * 4}:+3], offset {w & 0xFFF}, '
                f'dfmt {(w >> 19) & 0xF} nfmt {(w >> 23) & 7}{" idxen" if (w >> 13) & 1 else ""}', 2)
    if top6 == 0b111100:
        op = (w >> 18) & 0x7F
        return (T.MIMG.get(op, f'mimg_{op}'),
                f'v{(nxt >> 8) & 0xFF}, v{nxt & 0xFF}, dmask 0x{(w >> 8) & 0xF:x}, '
                f's[{((nxt >> 16) & 0x1F) * 4}:+7], s[{((nxt >> 21) & 0x1F) * 4}:+3]', 2)
    if top6 == 0b111110:
        target = (w >> 4) & 0x3F
        regs = ', '.join(f'v{(nxt >> (8 * k)) & 0xFF}' for k in range(4))
        return 'exp', f'{EXPORT.get(target, target)}, en 0x{w & 0xF:x}, {regs}{" compr" if (w >> 10) & 1 else ""}{" done" if (w >> 11) & 1 else ""}', 2
    if w >> 25 == 0b0111111:
        d, op, s0 = (w >> 17) & 0xFF, (w >> 9) & 0xFF, w & 0x1FF
        if s0 == 249 and nxt is not None:
            a, _, _, mods = sdwa(nxt, 0, 'vop1')
            return T.VOP1.get(op, f'vop1_{op}'), f'v{d}, {a}{mods}', 2
        l = lit(s0)
        return T.VOP1.get(op, f'vop1_{op}'), f'v{d}, {operand(s0, l)}', 2 if l is not None else 1
    if w >> 25 == 0b0111110:
        op, s1, s0 = (w >> 17) & 0xFF, (w >> 9) & 0xFF, w & 0x1FF
        if s0 == 249 and nxt is not None:
            a, b, sdst, mods = sdwa(nxt, s1, 'vopc')
            return T.VOPC.get(op, f'vopc_{op}'), f'{sdst}, {a}, {b}{mods}', 2
        l = lit(s0)
        return T.VOPC.get(op, f'vopc_{op}'), f'{operand(s0, l)}, v{s1}', 2 if l is not None else 1
    if w >> 31 == 0:
        op, d, s1, s0 = (w >> 25) & 0x3F, (w >> 17) & 0xFF, (w >> 9) & 0xFF, w & 0x1FF
        if op in (32, 33):  # v_madmk_f32, v_madak_f32: the constant K always follows
            k = f'#0x{nxt:08x}' if nxt is not None else '#?'
            return T.VOP2.get(op, f'vop2_{op}'), f'v{d}, {operand(s0, None)}, v{s1}, K {k}', 2
        if s0 == 249 and nxt is not None:
            a, b, _, mods = sdwa(nxt, s1, 'vop2')
            return T.VOP2.get(op, f'vop2_{op}'), f'v{d}, {a}, {b}{mods}', 2
        l = lit(s0)
        return T.VOP2.get(op, f'vop2_{op}'), f'v{d}, {operand(s0, l)}, v{s1}', 2 if l is not None else 1
    return f'unknown_{w:08x}', '', 1


class Program:
    def __init__(self, path):
        data = pathlib.Path(path).read_bytes()
        self.path = pathlib.Path(path)
        words = struct.unpack(f'<{len(data) // 4}I', data[:len(data) // 4 * 4])
        self.info_at = (words[1] + 1) * 2  # word index of the description
        info = data[self.info_at * 4:self.info_at * 4 + 28]
        assert info[:7] == b'OrbShdr', path
        self.length = struct.unpack_from('<I', info, 8)[0] >> 8
        usage_base, slots = info[12], info[13]
        self.usage = []
        # The 4-byte slots sit before a block of `usage_base` words that ends at the description.
        at = self.info_at * 4 - usage_base * 4 - slots * 4
        for k in range(slots):
            kind, api_slot, start, count = data[at + 4 * k:at + 4 * k + 4]
            self.usage.append((kind, api_slot, start, count))
        self.code = words[:self.length // 4]

    def instructions(self):
        i = 0
        while i < len(self.code):
            name, text, size = decode(self.code, i)
            yield i, name, text, size
            i += size


def listing(path):
    program = Program(path)
    print(f'{program.path.name}: {program.length} bytes of code, {len(program.usage)} usage slots')
    for kind, api_slot, start, count in program.usage:
        print(f'  uses {USAGE.get(kind, hex(kind)):36} slot {api_slot:2}  register s{start}  ({count})')
    for i, name, text, size in program.instructions():
        raw = ' '.join(f'{w:08x}' for w in program.code[i:i + size])
        print(f'  {i * 4:5x}:  {raw:26}  {name} {text}')


def census(folder):
    per_stage = collections.defaultdict(collections.Counter)
    usage = collections.defaultdict(collections.Counter)
    sizes = collections.defaultdict(list)
    for path in sorted(pathlib.Path(folder).glob('*.bin')):
        stage = path.name.split('_')[0]
        program = Program(path)
        sizes[stage].append(program.length)
        seen = set()
        for _, name, _, _ in program.instructions():
            per_stage[stage][name] += 1
            seen.add(name)
        for kind, *_ in program.usage:
            usage[stage][USAGE.get(kind, hex(kind))] += 1
    total = collections.Counter()
    for stage, counter in per_stage.items():
        total.update(counter)
    print(f'{sum(len(v) for v in sizes.values())} programs: ' +
          ', '.join(f'{len(v)} {stage} ({sum(v)} bytes)' for stage, v in sorted(sizes.items())))
    print(f'{sum(total.values())} instructions, {len(total)} distinct')
    stages = sorted(per_stage)
    print(f'\n{"instruction":30}' + ''.join(f'{s:>8}' for s in stages) + f'{"total":>8}')
    for name, count in sorted(total.items(), key=lambda item: -item[1]):
        print(f'{name:30}' + ''.join(f'{per_stage[s][name]:8}' for s in stages) + f'{count:8}')
    print('\nResource usage slots (number of slots over all programs):')
    for stage in stages:
        for kind, count in usage[stage].most_common():
            print(f'  {stage}  {kind:38} {count}')


if __name__ == '__main__':
    if len(sys.argv) == 3 and sys.argv[1] == '--census':
        census(sys.argv[2])
    elif len(sys.argv) == 2:
        listing(sys.argv[1])
    else:
        print(__doc__)
