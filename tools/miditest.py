#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The MIDI interfaces on the board: src/tests/C64/midi/miditest.prg on each, over the SWD debug probe alone (OpenOCD), as
with MIDI on the serial port isn't the console's.

  miditest.py                                 6510 at 1MHz: the interfaces miditest.prg knows
  miditest.py passport:65816:20 maplin:6510:1 the given INTERFACE:CPU:SPEED (speed: 1 20 48 64)
  miditest.py passport:6510:1:usb             the same on the USB-C port, connected to this Mac: it sends all back
  miditest.py passport:6510:1:host            the board as the USB host, a Pico with src/tests/usbmidiecho on its USB-C port

For each: the interface goes into the saved settings (their flash sector, by SWD), a reset, READY, the program into the C64's
RAM, the UART's own loopback on (TX to RX inside the chip: nothing needs connecting, but the TX pin still sends), RUN.
The settings are put back at the end. The board must run the firmware in src/build.
"""
import os
import re
import struct
import sys
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import c64term  # noqa: E402
import subprocess  # noqa: E402

ELF = os.path.join(HERE, '../src/build/pico6510.elf')
PRG = os.path.join(HERE, '../src/tests/C64/midi/miditest.prg')
SETTINGS = 0x100FF000
CRC_AT, MIDI_AT, PORT_AT, TURBO_AT, COL80_AT = 68, 60, 61, 36, 38     # settings.h: ChimeraSettings
NAMES = ['off', 'sequential', 'passport', 'datel', 'namesoft', 'maplin', 'moog', 'kerberos', 'siddrums', 'swiftlink']
FOUND = {'sequential': 1, 'namesoft': 1, 'kerberos': 1, 'passport': 2, 'datel': 3, 'maplin': 4}
SPEEDS = {'1': 0, '20': 2, '48': 9, '64': 10}
UART_CR_SET = 0x40070000 + 0x2000 + 0x30   # the atomic set alias
TMP = os.environ.get('TMPDIR', '/tmp')


def ocd(cmd, t=20):
    out = c64term.openocd(cmd, t)
    if out is None:
        sys.exit('OpenOCD is not running')
    return out


def read(at, n):
    for _ in range(4):                     # (OpenOCD now and then drops a connection)
        out = ocd('echo "R [read_memory 0x%08x 8 %d]"' % (at, n))
        m = re.findall(r'^R ((?:0x[0-9a-f]+ ?)+)', out, re.M)
        if m and len(m[-1].split()) == n:
            return bytes(int(x, 16) for x in m[-1].split())
        time.sleep(0.3)
    sys.exit('SWD read failed: ' + out)


def write(at, data):
    f = os.path.join(TMP, 'miditest_%d.bin' % os.getpid())
    open(f, 'wb').write(data)
    for _ in range(4):
        out = ocd('load_image %s 0x%08x bin' % (f, at))
        if 'downloaded' in out or 'written' in out:
            break
        time.sleep(0.3)
    os.unlink(f)
    if 'downloaded' not in out and 'written' not in out:
        sys.exit('SWD write failed: ' + out)


def settings_write(s):
    f = os.path.join(TMP, 'midiset_%d.bin' % os.getpid())
    open(f, 'wb').write(s.ljust(256, b'\xff'))
    for _ in range(3):
        out = ocd('program %s verify reset 0x%08x' % (f, SETTINGS), 60)
        if 'Verified OK' in out:
            break
        time.sleep(1)
    os.unlink(f)
    if 'Verified OK' not in out:
        sys.exit('settings: ' + out)


def screen_ready(ram):
    s = read(ram + 0x400, 1000)
    return bytes([18, 5, 1, 4, 25, 46]) in s          # READY.


def run(ram, base, name, cpu, speed, port='serial'):
    s = bytearray(base)
    s[6], s[7] = {'6510': 2, '65816': 3}[cpu], SPEEDS[speed]
    s[MIDI_AT] = NAMES.index(name)
    s[PORT_AT] = {'serial': 1, 'usb': 2, 'host': 3}[port]
    s[TURBO_AT] = 0                                       # turbo control off: the speed set, always
    s[COL80_AT] = 0                                       # 40 columns: screen_ready() looks at $0400
    s[CRC_AT:CRC_AT + 4] = struct.pack('<I', zlib.crc32(bytes(s[:CRC_AT])))
    settings_write(bytes(s))
    end = time.time() + 40
    time.sleep(4)
    while not screen_ready(ram):
        if time.time() > end:
            return False, 'no READY'
        time.sleep(0.5)
    time.sleep(1.5)
    prg = open(PRG, 'rb').read()[2:]
    write(ram + 0x801, prg)
    if read(ram + 0x801, len(prg)) != prg:
        return False, 'the program did not get there'
    write(ram + 0x2D, struct.pack('<H', 0x801 + len(prg)))
    write(ram + 0xC0FF, b'\0')
    mac = None
    if port == 'usb':
        import usbmidi
        try:
            mac = usbmidi.Port(got=lambda data: mac.send(data))
        except OSError as e:
            return False, str(e)
    elif port == 'serial':
        ocd('mww 0x%08x 0x80' % UART_CR_SET)
    write(ram + 0x277, b'RUN\r')
    write(ram + 0xC6, b'\x04')
    end = time.time() + 15
    while read(ram + 0xC0FF, 1) != b'\xa5':
        if time.time() > end:
            if mac:
                mac.close()
            return False, 'no result'
        time.sleep(0.3)
    if mac:
        mac.close()
    r = read(ram + 0xC000, 11)
    info = 'found %d, TX %d cycles, IRQ %d NMI %d, received %d wrong %d, 6840 %d, failed $%02X' % (
        r[0], r[1] | r[2] << 8, r[3], r[4], r[5], r[6], r[7] | r[8] << 8 | r[9] << 16, r[10])
    nmi = name == 'namesoft'
    ok = r[0] == FOUND[name] and not r[10] and r[5] == 63 and not r[6] and r[3 if nmi else 4] == 0
    return ok, info


def run_nm():
    return subprocess.run(['arm-none-eabi-nm', ELF], capture_output=True, text=True, check=True).stdout


def main():
    tests = sys.argv[1:] or [n + ':6510:1' for n in FOUND]
    ram = int(re.search(r'^([0-9a-f]+) B ram$', run_nm(), re.M)[1], 16)
    base = read(SETTINGS, 72)
    if zlib.crc32(base[:CRC_AT]) != struct.unpack('<I', base[CRC_AT:])[0]:
        sys.exit('The saved settings: not as expected')
    bad = 0
    try:
        for t in tests:
            ok, info = run(ram, base, *t.split(':'))
            bad += not ok
            print('%s  %-22s %s' % ('PASS' if ok else 'FAIL', t, info), flush=True)
    finally:
        settings_write(base)
    sys.exit(bad and 1)


if __name__ == '__main__':
    main()
