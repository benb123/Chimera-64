#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""usbmiditest.py - the Chimera-64's USB MIDI port against this Mac: every kind of message out, and a burst in.

The board: MIDI port USB-C and Sequential's cartridge (!midi sequential, !midi port usb, !save), at READY in 40 columns, its
USB cable in this Mac, OpenOCD running. Ends with MIDI traffic stopped; the C64 needs a reset after it.
"""
import os
import re
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import miditest as mt  # noqa: E402
import usbmidi  # noqa: E402

# what the C64 sends (the board takes a line at a time), what the Mac must get
OUT = [('notes', '90 3C 40 80 3C 00', '90 3c 40 80 3c 00'),
       ('running status', '90 3C 40 3E 41 40 42', '90 3c 40 90 3e 41 90 40 42'),
       ('two byte messages', 'C5 07 08 D3 44', 'c5 07 c5 08 d3 44'),
       ('controller, bend', 'B0 07 64 E1 00 40', 'b0 07 64 e1 00 40'),
       ('song position, song', 'F2 01 02 F3 05', 'f2 01 02 f3 05'),
       ('tune request', 'F6', 'f6'),
       ('data without a status', '11 22 90 01 02', '90 01 02'),      # (the tune request ended the running status)
       ('clock in a message', '90 3C F8 40', 'f8 90 3c 40')]
OUT += [('SysEx, %d bytes' % n, ' '.join(['F0'] + ['%02X' % (i + 1) for i in range(n)] + ['F7']),
         ' '.join(['f0'] + ['%02x' % (i + 1) for i in range(n)] + ['f7'])) for n in range(0, 8)]


def main():
    got = bytearray()
    mac = usbmidi.Port(got=got.extend)
    bad = 0

    def check(ok, text):
        nonlocal bad
        bad += not ok
        print(('PASS  ' if ok else 'FAIL  ') + text, flush=True)

    for name, out, want in OUT:
        got.clear()
        subprocess.run([sys.executable, HERE + '/c64term.py', 'opt', 'midi out ' + out], capture_output=True)
        time.sleep(0.1)
        check(got.hex(' ') == want, '%-24s %s' % (name, got.hex(' ')))

    # midibg.prg checks what comes in (its own notes go out meanwhile: they are not looked at but for their order)
    ram = int(re.search(r'^([0-9a-f]+) B ram$', mt.run_nm(), re.M)[1], 16)
    mt.write(ram + 0x9000, open(HERE + '/../src/tests/C64/midi/midibg.prg', 'rb').read()[2:])
    got.clear()
    mt.write(ram + 0x277, b'SYS36864\r')
    mt.write(ram + 0xC6, bytes([9]))
    time.sleep(0.5)
    v, data = 0, bytearray()
    for _ in range(4000):
        data += bytes([0x90, (v + 1) & 127, (v + 2) & 127])
        v += 2
    t0 = time.time()
    mac.send(bytes(data))
    n = -1
    while time.time() - t0 < 12:
        r = mt.read(ram + 0x9FF0, 5)
        n = r[0] | r[1] << 8 | r[2] << 16
        if n >= len(data):
            break
        time.sleep(0.1)
    took = time.time() - t0
    check(n == len(data) and not r[3] and not r[4], 'burst of %d bytes in: %d received, %d wrong, %.1fs (%d bytes/s)' % (
        len(data), n, r[3] | r[4] << 8, took, n / took))
    out = bytes(got)
    mac.close()
    want, v = bytearray(), 0
    while len(want) < len(out):
        want += bytes([0x90, (v + 1) & 127, (v + 2) & 127])
        v += 2
    check(len(out) > 3000 and out == bytes(want[:len(out)]), 'meanwhile out: %d bytes in order' % len(out))
    sys.exit(bad and 1)


if __name__ == '__main__':
    main()
