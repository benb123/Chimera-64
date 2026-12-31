#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""midicheck.py - check the MIDI code that is copied to SRAM (src/midi/midi.cpp, .midihot and .slhot) after a build.

  python3 tools/midicheck.py [src/build/pico6510.elf]

midiBoot() copies it from flash to cartSram and runs it there, so it must be position independent and call nothing
outside itself. Checks: it fits, no branch leaves it, and no constant in it is an address in flash (a call through a
pointer, a table, or itself where it was linked). And the SID drums' maps in the ELF: where the board looks for them, and
whole. Prints PASS or FAIL lines; exits 1 on any FAIL.
"""
import re
import struct
import subprocess
import sys
import zlib

ELF = sys.argv[1] if len(sys.argv) > 1 else 'src/build/pico6510.elf'
ROOM = 0x3620                   # SID_DRUMS_OFFSET (midi/midi.cpp)


def run(*cmd):
    return subprocess.run(cmd, capture_output=True, text=True, check=True).stdout


def main():
    sym = {}
    for line in run('arm-none-eabi-nm', ELF).splitlines():
        p = line.split()
        if len(p) == 3:
            sym[p[2]] = int(p[0], 16)
    fails = 0

    def check(ok, text):
        nonlocal fails
        print(('PASS ' if ok else 'FAIL ') + text)
        fails += not ok

    for name in ('midi', 'sl'):                 # the interfaces', the SwiftLink's
        lo, hi = sym['__%s_hot_start__' % name], sym['__%s_hot_end__' % name]
        check(0 < hi - lo <= ROOM, '%s size: %d bytes of %d' % (name, hi - lo, ROOM))
        check(sym['cartSram'] % 8 == 0 and lo % 8 == 0, 'alignment: %x copied to %x' % (lo, sym['cartSram']))
        if name == 'midi':
            mute = int(re.search(r'#define SID_MUTE_ASK\s+(0x[0-9A-Fa-f]+)', open('src/midi/midi.h').read()).group(1), 16)
            check((sym['cartSram'] + mute) % 0x100 == 0, 'SID_MUTE_ASK: at %x, for hotSidMute()' % (sym['cartSram'] + mute))
        dis = run('arm-none-eabi-objdump', '-d', '--start-address=%d' % lo, '--stop-address=%d' % hi, ELF)
        branches, out, words, indirect = 0, [], [], []
        for line in dis.splitlines():
            m = re.match(r'\s*([0-9a-f]+):\t[0-9a-f ]+\t(\S+)\s*(.*)', line)
            if not m:
                continue
            op, arg = m.group(2), m.group(3)
            if op == '.word':
                words.append(int(arg.split()[0], 16))
            elif re.match(r'(b|bl|blx|cbn?z|b[a-z]{2})(\.[nw])?$', op) and op not in ('bic', 'bfi'):
                t = re.search(r'\b([0-9a-f]{8}) <', arg)
                if t:
                    branches += 1
                    if not lo <= int(t.group(1), 16) < hi:
                        out.append(line.strip())
                elif op.startswith('blx'):
                    indirect.append(line.strip())
        check(branches > 10 and not out, 'branches: %d, %d leave it %s' % (branches, len(out), out[:3]))
        check(not indirect, 'calls through a register: %d %s' % (len(indirect), indirect[:3]))
        bad = [w for w in words if 0x10000000 <= w < 0x14000000]
        check(len(words) > 0 and not bad, 'constants: %d, in flash: %s' % (len(words), ['%x' % w for w in bad]))
    # sidFlash(), copied to SRAM too: it writes the flash, so it and all it calls must be there
    d = run('arm-none-eabi-nm', '-S', ELF)
    at, size = (int(x, 16) for x in re.search(r'^(\w+) (\w+) \w _ZL8sidFlash\w+$', d, re.M).groups())
    dis = run('arm-none-eabi-objdump', '-d', '--start-address=%d' % at, '--stop-address=%d' % (at + size), ELF)
    leave = [x for x in re.findall(r'\tb[a-z.]*\t([0-9a-f]{8}) <', dis) if not at <= int(x, 16) < at + size]
    flash = [x for x in re.findall(r'\.word\t0x(\w+)', dis) if 0x10000000 <= int(x, 16) < 0x20000000]
    check(size <= 0x140 and at % 8 == 0 and not leave and not flash, 'sidFlash(): %d bytes of 320, leaves it %s, in flash %s' % (size, leave, flash))
    check(all(0x20000000 <= sym[n] < 0x20082000 for n in ('flash_range_erase', 'flash_range_program', '_Z18romFlashSafeTimingv')),
          'sidFlash() calls only SRAM')
    # What midiUsb.cpp changes in the SDK's code at boot: its functions must be what it expects.
    def code(name):
        d = run('arm-none-eabi-objdump', '-d', '--start-address=%d' % sym[name], '--stop-address=%d' % (sym[name] + 12), ELF)
        return re.findall(r'^\s*[0-9a-f]+:\t([0-9a-f]{4}(?: [0-9a-f]{4})?|[0-9a-f]{8}) ', d, re.M)

    for name, want in (('tud_descriptor_device_cb', ['4800', '4770']),
                       ('tud_descriptor_configuration_cb', ['4800', '4770']),
                       ('usbd_app_driver_get_cb', ['4603', '2201', '4801', '701a', '4770'])):
        got = code(name)[:len(want)]
        check(got == want and sym[name] >= 0x20000000 and sym[name] % 4 == 0, 'USB: %s is %s' % (name, ' '.join(got)))
    check(0x20000000 <= sym['dcd_event_handler'] < 0x20080000, 'USB: dcd_event_handler() in SRAM')
    # The SID drums' maps (sidMapsData.S)
    import romupload
    m = re.search(r' \.sidmaps\s+PROGBITS\s+([0-9a-f]+) ([0-9a-f]+) ([0-9a-f]+)', run('arm-none-eabi-readelf', '-SW', ELF))
    at, off, size = (int(x, 16) for x in m.groups()) if m else (0, 0, 0)
    check(at == romupload.SIDMAPS_BASE, 'SID drum maps at %x, want %x' % (at, romupload.SIDMAPS_BASE))
    maps = open(ELF, 'rb').read()[off:off + size]
    ok = size > 32 and maps[:4] == b'C64D' and struct.unpack('<II', maps[8:16]) == (size - 32, zlib.crc32(maps[32:]))
    check(ok, 'SID drum maps: %d bytes, %d tunes' % (size, struct.unpack('<H', maps[16:18])[0] if ok else 0))
    print('MIDI CODE OK' if not fails else 'MIDI CODE BROKEN: %d check(s) failed' % fails)
    sys.exit(1 if fails else 0)


if __name__ == '__main__':
    main()
