#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""mkcrt.py - eftest.crt from ld65's bank 0 chips (eftest_roml0.bin, eftest_romh0.bin) and banks 1-7 of a pattern
eftest.s checks byte by byte: (lo * 7 + page * 13 + bank * 31 + chip * 101) & 255 (page 0-31 in the 8KB chip,
chip 0 ROML, 1 ROMH).

CRT: hardware type 32 (EasyFlash), EXROM 1 GAME 0 (it boots in Ultimax), a CHIP packet per chip (type 2, flash),
ROML at $8000 and ROMH at $A000 as EasyFlash CRTs have them.
"""
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
BANKS = 8
CHIP = 8192


def pattern(bank, chip):
    return bytes(((o & 255) * 7 + (o >> 8) * 13 + bank * 31 + chip * 101) & 255 for o in range(CHIP))


def chip_packet(bank, addr, data):
    assert len(data) == CHIP
    return b'CHIP' + struct.pack('>IHHHH', 16 + CHIP, 2, bank, addr, CHIP) + data


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, 'eftest.crt')
    roml0 = open(os.path.join(HERE, 'eftest_roml0.bin'), 'rb').read()
    romh0 = open(os.path.join(HERE, 'eftest_romh0.bin'), 'rb').read()
    name = b'EF 80COL COPPER TEST'
    head = b'C64 CARTRIDGE   ' + struct.pack('>IHHBB', 0x40, 0x0100, 32, 1, 0) + b'\0' * 6
    head += name.ljust(32, b'\0')
    assert len(head) == 64
    crt = bytearray(head)
    for b in range(BANKS):
        lo = roml0 if b == 0 else pattern(b, 0)
        hi = romh0 if b == 0 else pattern(b, 1)
        crt += chip_packet(b, 0x8000, lo)
        crt += chip_packet(b, 0xA000, hi)
    open(out, 'wb').write(crt)
    print('%s: %d banks, %d bytes' % (out, BANKS, len(crt)))


if __name__ == '__main__':
    main()
