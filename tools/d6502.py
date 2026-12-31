#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Disassemble 6502/6510 code in the C64's memory, or in a saved '!mem' dump. Active modes: the Pico's copy of
all of RAM. Passive mode: only what the C64's 6510 has written since boot (its copy of the writes it saw).

  d6502.py C000 C0FF            fetch $C000-$C0FF over the USB console (!mem) and disassemble it
  d6502.py C000 C0FF --file d   disassemble from a file of '!mem' lines (AAAA: BB BB ...)

Memory is the Pico's copy of the C64's RAM (RAM under ROM / I/O shows as RAM). The stable undocumented
opcodes are shown with a '*'. Fetches are made 256 bytes at a time (big console outputs are best avoided).
"""
import argparse
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import c64term  # noqa: E402

LINE = re.compile(r'([0-9A-F]{4}):((?: [0-9A-F]{2})+)')

OPS = ("00 BRK imp;01 ORA izx;05 ORA zp;06 ASL zp;08 PHP imp;09 ORA imm;0A ASL acc;0D ORA abs;0E ASL abs;10 BPL rel;"
       "11 ORA izy;15 ORA zpx;16 ASL zpx;18 CLC imp;19 ORA aby;1D ORA abx;1E ASL abx;20 JSR abs;21 AND izx;24 BIT zp;"
       "25 AND zp;26 ROL zp;28 PLP imp;29 AND imm;2A ROL acc;2C BIT abs;2D AND abs;2E ROL abs;30 BMI rel;31 AND izy;"
       "35 AND zpx;36 ROL zpx;38 SEC imp;39 AND aby;3D AND abx;3E ROL abx;40 RTI imp;41 EOR izx;45 EOR zp;46 LSR zp;"
       "48 PHA imp;49 EOR imm;4A LSR acc;4C JMP abs;4D EOR abs;4E LSR abs;50 BVC rel;51 EOR izy;55 EOR zpx;56 LSR zpx;"
       "58 CLI imp;59 EOR aby;5D EOR abx;5E LSR abx;60 RTS imp;61 ADC izx;65 ADC zp;66 ROR zp;68 PLA imp;69 ADC imm;"
       "6A ROR acc;6C JMP ind;6D ADC abs;6E ROR abs;70 BVS rel;71 ADC izy;75 ADC zpx;76 ROR zpx;78 SEI imp;79 ADC aby;"
       "7D ADC abx;7E ROR abx;81 STA izx;84 STY zp;85 STA zp;86 STX zp;88 DEY imp;8A TXA imp;8C STY abs;8D STA abs;"
       "8E STX abs;90 BCC rel;91 STA izy;94 STY zpx;95 STA zpx;96 STX zpy;98 TYA imp;99 STA aby;9A TXS imp;9D STA abx;"
       "A0 LDY imm;A1 LDA izx;A2 LDX imm;A4 LDY zp;A5 LDA zp;A6 LDX zp;A8 TAY imp;A9 LDA imm;AA TAX imp;AC LDY abs;"
       "AD LDA abs;AE LDX abs;B0 BCS rel;B1 LDA izy;B4 LDY zpx;B5 LDA zpx;B6 LDX zpy;B8 CLV imp;B9 LDA aby;BA TSX imp;"
       "BC LDY abx;BD LDA abx;BE LDX aby;C0 CPY imm;C1 CMP izx;C4 CPY zp;C5 CMP zp;C6 DEC zp;C8 INY imp;C9 CMP imm;"
       "CA DEX imp;CC CPY abs;CD CMP abs;CE DEC abs;D0 BNE rel;D1 CMP izy;D5 CMP zpx;D6 DEC zpx;D8 CLD imp;D9 CMP aby;"
       "DD CMP abx;DE DEC abx;E0 CPX imm;E1 SBC izx;E4 CPX zp;E5 SBC zp;E6 INC zp;E8 INX imp;E9 SBC imm;EA NOP imp;"
       "EC CPX abs;ED SBC abs;EE INC abs;F0 BEQ rel;F1 SBC izy;F5 SBC zpx;F6 INC zpx;F8 SED imp;F9 SBC aby;FD SBC abx;"
       "FE INC abx")
TABLE = {}
for e in OPS.split(';'):
    o, m, md = e.split()
    TABLE[int(o, 16)] = (m, md)
# Stable undocumented opcodes (the 6510 turbo runs these too): the read-modify-write + ALU group by base.
for base, m in ((0x00, 'SLO'), (0x20, 'RLA'), (0x40, 'SRE'), (0x60, 'RRA'), (0xC0, 'DCP'), (0xE0, 'ISC')):
    for off, md in ((0x07, 'zp'), (0x17, 'zpx'), (0x0F, 'abs'), (0x1F, 'abx'), (0x1B, 'aby'), (0x03, 'izx'),
                    (0x13, 'izy')):
        TABLE[base + off] = ('*' + m, md)
for o, m, md in ((0xA7, 'LAX', 'zp'), (0xB7, 'LAX', 'zpy'), (0xAF, 'LAX', 'abs'), (0xBF, 'LAX', 'aby'),
                 (0xA3, 'LAX', 'izx'), (0xB3, 'LAX', 'izy'), (0x87, 'SAX', 'zp'), (0x97, 'SAX', 'zpy'),
                 (0x8F, 'SAX', 'abs'), (0x83, 'SAX', 'izx'), (0x0B, 'ANC', 'imm'), (0x2B, 'ANC', 'imm'),
                 (0x4B, 'ALR', 'imm'), (0x6B, 'ARR', 'imm'), (0xCB, 'SBX', 'imm'), (0xEB, 'SBC', 'imm')):
    TABLE[o] = ('*' + m, md)
for o in (0x1A, 0x3A, 0x5A, 0x7A, 0xDA, 0xFA):
    TABLE[o] = ('*NOP', 'imp')
for o in (0x80, 0x82, 0x89, 0xC2, 0xE2):
    TABLE[o] = ('*NOP', 'imm')
for o in (0x04, 0x44, 0x64):
    TABLE[o] = ('*NOP', 'zp')
for o in (0x14, 0x34, 0x54, 0x74, 0xD4, 0xF4):
    TABLE[o] = ('*NOP', 'zpx')
TABLE[0x0C] = ('*NOP', 'abs')
for o in (0x1C, 0x3C, 0x5C, 0x7C, 0xDC, 0xFC):
    TABLE[o] = ('*NOP', 'abx')

LENGTH = {'imp': 1, 'acc': 1, 'imm': 2, 'zp': 2, 'zpx': 2, 'zpy': 2, 'izx': 2, 'izy': 2, 'rel': 2,
          'abs': 3, 'abx': 3, 'aby': 3, 'ind': 3}
FORMAT = {'zp': '$%02X', 'zpx': '$%02X,X', 'zpy': '$%02X,Y', 'izx': '($%02X,X)', 'izy': '($%02X),Y',
          'abs': '$%04X', 'abx': '$%04X,X', 'aby': '$%04X,Y', 'ind': '($%04X)'}


def parse(lines, mem):
    for line in lines:
        m = LINE.match(line.strip())
        if m:
            a = int(m.group(1), 16)
            for i, b in enumerate(m.group(2).split()):
                mem[(a + i) & 0xFFFF] = int(b, 16)


def fetch(start, end, mem):
    con = c64term.Console(c64term.find_port())
    con.read(0.2)
    for a in range(start, end + 1, 0x100):
        e = min(a + 0xFF, end)
        con.send('!mem %04X %04X\n' % (a, e))
        text = con.read(3.0, until='OK mem')
        if 'OK mem' not in text:
            sys.exit('No reply to !mem (is it in an active mode, 6510 or 65816?)\n' + text)
        parse(text.splitlines(), mem)


def disassemble(mem, pc, end):
    while pc <= end:
        o = mem[pc]
        if o not in TABLE:
            print('%04X: %02X        .byte $%02X' % (pc, o, o))
            pc += 1
            continue
        m, md = TABLE[o]
        n = LENGTH[md]
        b = [mem[(pc + i) & 0xFFFF] for i in range(n)]
        if md == 'acc':
            arg = 'A'
        elif md == 'imp':
            arg = ''
        elif md == 'imm':
            arg = '#$%02X' % b[1]
        elif md == 'rel':
            arg = '$%04X' % ((pc + 2 + ((b[1] ^ 0x80) - 0x80)) & 0xFFFF)
        elif n == 2:
            arg = FORMAT[md] % b[1]
        else:
            arg = FORMAT[md] % (b[1] | b[2] << 8)
        print('%04X: %-8s  %-4s %s' % (pc, ' '.join('%02X' % x for x in b), m, arg))
        pc += n


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('start', help='hex address')
    ap.add_argument('end', nargs='?', help='hex address (default: start + $3F)')
    ap.add_argument('--file', help="a file of '!mem' lines instead of the C64")
    args = ap.parse_args()
    start = int(args.start, 16)
    end = int(args.end, 16) if args.end else min(start + 0x3F, 0xFFFF)
    mem = bytearray(0x10000)
    if args.file:
        parse(open(args.file), mem)
    else:
        fetch(start, min(end + 2, 0xFFFF), mem)  # + the operands of the last instruction
    disassemble(mem, start, end)


if __name__ == '__main__':
    main()
