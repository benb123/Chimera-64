#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The SID Analyser's capture (src/sidCapture.cpp, !sid) against VICE: the same program on both, the same writes?

  sidcap.py [--cfg 6510:1 ...] [--frames N] [PRG | TUNE.sid[:SUBTUNE]] ...

Default: src/tests/C64/timing/sidwr.prg (every kind of write; build it as its header says), on the board as it is. A
.sid is wrapped in a program that plays N frames (default 1000), one a frame, and silences it. Each runs in VICE
(x64sc, -sounddev dump: its log of SID writes, repeats and both writes of a read-modify-write included) and on the
board; the count of writes, the hash of (register, value) in order and the time from the first to the last are compared.
$D419-$D41F are left out on both sides: no register to write.

At 1MHz the time must agree with VICE's to 0.2%; in turbo it's only printed. --cfg sets the CPU and speed (saved, with a
reset) and puts them back after. The 80 column mode must be off (!w80 boot off, save): there's no capture with it. Needs the REU on (sidwr.prg).
"""
import argparse
import concurrent.futures
import os
import re
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import c64term  # noqa: E402
import c64test  # noqa: E402

VICE = os.environ.get('X64SC', '/Applications/vice-arm64-gtk3-3.10/bin/x64sc')
PAL = 985248
DEFAULT = os.path.join(HERE, '../src/tests/C64/timing/sidwr.prg')


def wrap(path, sub, frames):
    """A PRG that plays a PSID: $0801 a stub, the tune where it loads."""
    d = open(path, 'rb').read()
    _, off, load, init, play, songs, start = struct.unpack('>7H', d[4:18])
    body = d[off:]
    if not load:
        load, body = body[0] | body[1] << 8, body[2:]
    if d[:4] != b'PSID' or not play:
        sys.exit('%s: needs a PSID with a play address' % path)
    song = (sub or start) - 1
    cia = struct.unpack('>I', d[18:22])[0] >> min(song, 31) & 1    # played by CIA 1's timer A, not once a frame
    lo, hi = lambda a: a & 0xFF, lambda a: a >> 8
    n = bytes([0x01, 0x08, 0x0B, 0x08, 0x0A, 0x00, 0x9E]) + b'2061' + bytes(3)
    c = [0x78, 0xA9, 0x36, 0x85, 0x01,                      # SEI; BASIC out (the KERNAL and I/O in)
         0xA9, lo(frames), 0x8D, 0x3C, 0x03, 0xA9, hi(frames) + 1, 0x8D, 0x3D, 0x03,
         0xA9, song, 0x20, lo(init), hi(init),
         *((0xAD, 0x0D, 0xDC, 0x29, 0x01, 0xF0, 0xF9) if cia else    # wait for the timer (the read clears it)
           (0xAD, 0x12, 0xD0, 0xC9, 0x80, 0xD0, 0xF9)),     # or for raster line $80
         0x20, lo(play), hi(play),
         *((0xEA,) * 7 if cia else
           (0xAD, 0x12, 0xD0, 0xC9, 0x80, 0xF0, 0xF9)),     # and past it
         0xCE, 0x3C, 0x03, 0xD0, 0xEA,                      # DEC lo, BNE wait
         0xCE, 0x3D, 0x03, 0xD0, 0xE5,                      # DEC hi, BNE wait
         0xA9, 0x00, 0xA2, 0x18, 0x9D, 0x00, 0xD4, 0xCA, 0x10, 0xFA,
         0xA2, 0x37, 0x86, 0x01, 0x8D, 0xFF, 0xD7, 0x58, 0x60]
    if not frames & 0xFF:
        c[11] = hi(frames)
    prg = n + bytes(c)
    if load < 0x801 + len(prg) - 2:
        sys.exit('%s loads at $%04X, over the stub' % (path, load))
    f = tempfile.NamedTemporaryFile(prefix=os.path.basename(path)[:-4] + '.', suffix='.prg', delete=False)
    f.write(prg + bytes(load - 0x801 - len(prg) + 2) + body)
    f.close()
    return f.name


def fnv(events):
    h = 0x811C9DC5
    for r, v in events:
        h = ((h ^ r) * 0x01000193) & 0xFFFFFFFF
        h = ((h ^ v) * 0x01000193) & 0xFFFFFFFF
    return h


def vice(prg, scpu=False):
    """(writes, hash, cycles from the first to the last), or an error string."""
    dump = os.path.join(tempfile.mkdtemp(), 'sid.dump')
    r = subprocess.run([os.path.join(os.path.dirname(VICE), 'xscpu64') if scpu else VICE, '-default', '-console', '-warp', '-reu', '-reusize', '512', '-sound', '-sounddev', 'dump',
                        '-soundarg', dump, '-debugcart', '-limitcycles', '200000000', '-autostartprgmode', '1',
                        '-autostart', prg], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=100)
    if r.returncode:
        return 'VICE: exit %d' % r.returncode
    ev, at = [], 0
    for line in open(dump):
        dt, reg, val = map(int, line.split()[:3])
        if dt > 1000000:                                  # the KERNAL's writes at power on, before the program
            ev = []
        at += dt
        if reg <= 0x18:
            ev.append((at, reg, val))
    return len(ev), fnv((r, v) for _, r, v in ev), ev[-1][0] - ev[0][0], ev


def board(con, prg, wait):
    c64term.option(con, 'sid on')
    if c64term.load_prg(con, prg, True, wait) != '00':
        return None
    r = c64term.option(con, 'sid')
    c64term.option(con, 'sid off')
    m = re.search(r'writes (\d+) lost (\d+) hash (\w+) us (\d+).* depth (\d+) late (\d+)', r)
    return (int(m[1]), int(m[2]), int(m[3], 16), int(m[4]), int(m[5]), int(m[6])) if m else None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('files', nargs='*', default=[DEFAULT])
    ap.add_argument('--cfg', nargs='+', default=[None], help='CPU:speed, e.g. 6510:1 65816:20')
    ap.add_argument('--frames', type=int, default=1000)
    ap.add_argument('--scpu', action='store_true', help='the reference from xscpu64 (sidwr816.prg: 65816 instructions)')
    args = ap.parse_args()

    prgs = []
    for f in args.files:
        m = re.match(r'(.*\.sid)(?::(\d+))?$', f)
        prgs.append((os.path.basename(f), wrap(m[1], int(m[2] or 0), args.frames) if m else os.path.abspath(f)))
    with concurrent.futures.ThreadPoolExecutor(4) as ex:   # VICE while the board is being set up
        refs = [ex.submit(vice, p, args.scpu) for _, p in prgs]
        con = c64term.Console(c64term.find_port())
        if 'READY.' not in c64term.screen(con):
            sys.exit('The C64 is not at READY: not starting (someone may be using it)')
        r = c64term.option(con, 'sid')
        if not r.startswith('OK'):
            sys.exit('The board can\'t capture now: ' + r.strip())
        old = c64test.show(con)
        now, failed = old, 0
        try:
            for cfg in args.cfg:
                if cfg:
                    want = tuple((cfg + ':1').split(':')[:2])
                    if want != now:
                        con = c64test.configure(con, *want)
                        now = want
                for (name, prg), ref in zip(prgs, refs):
                    v = ref.result()
                    if isinstance(v, str):
                        print('FAIL %s %s' % (name, v)); failed += 1; continue
                    b = board(con, prg, 20 + v[2] / PAL)
                    if not b:
                        print('FAIL %s:%s %s: no result' % (*now, name)); failed += 1; break
                    us = v[2] * 1e6 / PAL
                    ok = b[0] == v[0] and b[1] == 0 and b[2] == v[1]
                    if now[1] == '1' and not args.scpu:
                        ok = ok and abs(b[3] - us) < 0.002 * us
                    failed += not ok
                    print('%s %s:%-3s %-24s %d writes (VICE %d), %d lost, hash %08X (VICE %08X), %.4fs (VICE %.4fs), '
                          'queue at most %d, %dus' % ('PASS' if ok else 'FAIL', *now, name, b[0], v[0], b[1], b[2],
                                                      v[1], b[3] / 1e6, us / 1e6, b[4], b[5]), flush=True)
        finally:
            if now != old:
                c64test.configure(con, *old)
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
