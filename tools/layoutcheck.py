#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""layoutcheck.py - check the firmware's frozen SRAM layout after a build.

  python3 tools/layoutcheck.py [src/build/pico6510.elf]

The 6510's 1MHz timing depends on where code sits in SRAM (core 0 runs with interrupts off and its I/O paths are
cycle counted), so the layout is frozen: .text pinned, .data the same size, .bss short of .late_aligned, and three
marker symbols at fixed addresses. Prints PASS or FAIL lines; exits 1 on any FAIL.

The expected values are the layout as of 1e6c107 (2026-12-14). Only a deliberate, hardware-checked layout change
(6510:1 still 678 jiffies: python3 tools/c64test.py --no-disk 6510:1) may update them.
"""
import subprocess
import sys

ELF = sys.argv[1] if len(sys.argv) > 1 else 'src/build/pico6510.elf'

# section: (size or None for any, address)
SECTIONS = {
    '.text': (0x11e04, 0x20000110),
    '.data': (0x394c, 0x20036f18),
    '.late_aligned': (0x1000, 0x2007e000),
    '.heap': (0x800, 0x2007f000),
}
BSS_START = 0x2003a868
BSS_LIMIT = 0x2007e000          # .bss must end at or before .late_aligned
SYMBOLS = {                     # demangled name: address
    'copperOn': 0x2007d9c1,
    'doResetSwitchProcess()': 0x2000738c,
    'initIRQs()': 0x20007420,
    'cartSram': 0x20044be0,     # the 80 columns' DMA rings are in it (4KB and 8 byte aligned): e0b360f moved it by 4
}


def sections(elf):
    out = subprocess.run(['arm-none-eabi-objdump', '-h', elf], capture_output=True, text=True, check=True).stdout
    r = {}
    for line in out.splitlines():
        p = line.split()
        if len(p) >= 6 and p[0].isdigit():
            r[p[1]] = (int(p[2], 16), int(p[3], 16))
    return r


def symbols(elf):
    out = subprocess.run(['arm-none-eabi-nm', '-C', elf], capture_output=True, text=True, check=True).stdout
    r = {}
    for line in out.splitlines():
        p = line.split(None, 2)
        if len(p) == 3:
            r[p[2]] = int(p[0], 16)
    return r


def main():
    fails = 0
    sec = sections(ELF)
    for name, (size, addr) in SECTIONS.items():
        if name not in sec:
            print('FAIL %s: missing' % name); fails += 1; continue
        s, a = sec[name]
        ok = a == addr and (size is None or s == size)
        print('%s %-13s size %x at %x (want %x at %x)' % ('PASS' if ok else 'FAIL', name, s, a, size, addr))
        fails += not ok
    if '.bss' in sec:
        s, a = sec['.bss']
        end = a + s
        ok = a == BSS_START and end <= BSS_LIMIT
        print('%s .bss          %x-%x (must start at %x, end by %x; %d bytes free)' %
              ('PASS' if ok else 'FAIL', a, end, BSS_START, BSS_LIMIT, BSS_LIMIT - end))
        fails += not ok
    else:
        print('FAIL .bss: missing'); fails += 1
    sym = symbols(ELF)
    for name, addr in SYMBOLS.items():
        got = sym.get(name)
        ok = got == addr
        print('%s %-24s %s (want %x)' % ('PASS' if ok else 'FAIL', name, '%x' % got if got is not None else 'missing', addr))
        fails += not ok
    print('LAYOUT OK' if not fails else 'LAYOUT BROKEN: %d check(s) failed' % fails)
    sys.exit(1 if fails else 0)


if __name__ == '__main__':
    main()
