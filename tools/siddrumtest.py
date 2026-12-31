#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The SID drums on the board (!midi siddrums, port usb): the right notes, at the right time?

  siddrumtest.py [--secs N] [--log] [--serial] [--unknown] TUNE.sid[:SUBTUNE] ...

Plays each tune on the C64 for N seconds (default 20) and listens to the USB-C MIDI port (tools/usbmidi.py). The notes
that come must be those the reviewed map (tools/sidmaps) gives for the same program's SID writes in VICE, in order. The
times are compared too: the spread of (heard - VICE's first write of the drum); the Mac's and USB's delays are in it. Then
silence: no note may be left on. --serial: the port is serial (!midi port serial), heard by the debug probe on TX. --unknown: tunes with no map,
learned while they play (!midi unknown on): the notes must be those the same code gives on this computer for VICE's writes
(src/tests/test_siddrums.cpp, "learn"), but for 1 in 50: the search for the tune ends at another moment.
Sampled drums (the volume register): 1 in 100 may differ. A tune with no drums passes with none. At 1MHz; needs a Mac.
"""
import argparse
import fcntl
import os
import re
import select
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time
import tty

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import c64term  # noqa: E402
import sidcap  # noqa: E402
import sidlisten  # noqa: E402
import sidmap  # noqa: E402
import sidtune  # noqa: E402
import usbmidi  # noqa: E402


def sampled(m, events):
    """[(seconds, note)]: the sampled drums, by their 12 values, when the last comes."""
    vol = [(at, v & 15) for at, g, v in events if g == 24]
    text = ''.join('%X' % v for _, v in vol)
    return [(vol[k.end(1) - 1][0] / sidcap.PAL, x['note']) for x in m.get('samples') or []
            for k in re.finditer('(?=(%s))' % x['window'], text)]


def together(notes):
    """The same drum on two voices at once is one hit (sidDrums.h: sidHit())."""
    return [(t / sidcap.PAL, n) for t, n, _ in sidmap.together([(t * sidcap.PAL, n) for t, n in notes])]


def expected(m, events):
    """[(seconds, note)]: the map's drums in VICE's writes."""
    d = tempfile.mktemp(suffix='.dump')
    with open(d, 'w') as f:
        last = events[0][0]
        for at, g, v in events:
            f.write('%d %d %d\n' % (at - last, g, v))
            last = at
    notes, bursts, _ = sidmap.parse(d)
    os.unlink(d)
    look, vol, out = {x['signature']: x for x in m['drums']}, m['volume'] or {}, []
    for n in notes:
        x = look.get('%02X/%02X%02X' % n['sig'])
        if x and (x['check'] is None or (n['fhi'] if x['check'] == 'fhi' else n['voice']) in x['values']):
            out.append((n, x))
    out = together((n['t'] / sidcap.PAL, sidmap.note_of(x, n)) for n, x in sidmap.beats(out)) + sampled(m, events)
    out += [(b['t'] / sidcap.PAL, sidmap.burst_note(b, vol)) for b in bursts if vol and sidmap.burst_note(b, vol)]
    return sorted(out)


def learned(events):
    """[(seconds, note)]: the drums learned from VICE's writes, by the board's code on this computer."""
    with tempfile.TemporaryDirectory() as d:
        subprocess.run(['c++', '-std=c++17', '-O2', '-o', d + '/t', os.path.join(HERE, '../src/tests/test_siddrums.cpp')], check=True)
        with open(d + '/w', 'w') as f:
            f.writelines('%d %d %d\n' % (at / sidcap.PAL * 1e6, g, v) for at, g, v in events)
        out = subprocess.run([d + '/t', 'learn', d + '/w'], check=True, capture_output=True, text=True).stdout
    return together((int(x[3]) / 1e6, int(x[2])) for x in map(str.split, out.splitlines()))


def wrap_rsid(path, sub):
    """PRGs that start a tune with its own interrupt, or main program (Arkanoid: its start never returns). A reset ends it."""
    d = open(path, 'rb').read()
    off, load, init, play, songs, start = struct.unpack('>6H', d[6:18])
    body = d[off:]
    if not load:
        load, body = body[0] | body[1] << 8, body[2:]
    low = load < 0x0818                              # the stub then at $0334, in its own file (Turbo Outrun loads at $0810)
    at = 0x0334 if low else 0x080D
    stub = bytes([0x78, 0xA9, (sub or start) - 1, 0x20, init & 0xFF, init >> 8, 0x58,        # SEI; init; CLI; wait for ever
                  0x4C, (at + 7) & 0xFF, (at + 7) >> 8])
    basic = bytes([0x0B, 0x08, 0x0A, 0x00, 0x9E]) + (b'%d' % at) + bytes(3)
    prg = bytes([0x01, 0x08]) + basic + (b'' if low else stub)
    f = tempfile.NamedTemporaryFile(prefix=os.path.basename(path)[:-4] + '.', suffix='.prg', delete=False)
    f.write(prg + bytes(load - 0x801 - len(prg) + 2) + body)
    f.close()
    if not low:
        return [f.name]
    g = tempfile.NamedTemporaryFile(prefix='stub.', suffix='.prg', delete=False)
    g.write(bytes([0x34, 0x03]) + stub)
    g.close()
    return [g.name, f.name]


def vsid_rsid(path, sub, secs):
    """As vice_rsid(), by VICE's SID player: for the tunes that need two files."""
    dump = tempfile.mktemp(suffix='.dump')
    sidlisten.run(sidlisten.find_vsid(), path, sub or struct.unpack('>H', open(path, 'rb').read()[16:18])[0], secs + 1,
                  '-warp', '-sounddev', 'dump', '-soundarg', dump)
    return dumped(dump, secs)


def vice_rsid(prg, secs):
    """[(cycle, register, value)] of the first SECS seconds."""
    dump = tempfile.mktemp(suffix='.dump')
    subprocess.run([sidcap.VICE, '-default', '-console', '-warp', '-sound', '-sounddev', 'dump', '-soundarg', dump, '-limitcycles',
                    str(int((secs + 12) * sidcap.PAL)), '-autostartprgmode', '1', '-autostart', prg],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=100)
    return dumped(dump, secs)


def dumped(dump, secs):
    ev, at = [], 0
    for line in open(dump):
        dt, g, v = map(int, line.split()[:3])
        if dt > 1000000:                               # the KERNAL's at power on
            ev = []
        at += dt
        if g <= 0x18:
            ev.append((at, g, v))
    return [e for e in ev if e[0] - ev[0][0] < secs * sidcap.PAL]


class SerialPort:
    """The board's serial MIDI (31250 baud), at the debug probe's serial port. As usbmidi.Port: got(bytes), whole messages."""
    def __init__(self, got):
        self.fd = os.open(sorted(c64term.probe_ports())[0], os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        tty.setraw(self.fd)
        fcntl.ioctl(self.fd, 0x80085402, struct.pack('<Q', 31250))      # IOSSIOSPEED: any speed
        termios.tcflush(self.fd, termios.TCIOFLUSH)
        self.on, self.got = True, got
        self.thread = threading.Thread(target=self.run)
        self.thread.start()

    def run(self):
        held = b''
        while self.on:
            if select.select([self.fd], [], [], 0.1)[0]:
                held += os.read(self.fd, 256)
                n = len(held) // 3 * 3
                if n:
                    self.got(held[:n])
                    held = held[n:]

    def close(self):
        self.on = False
        self.thread.join()
        os.close(self.fd)


def match(want, got):
    """One to one, by note and time (two drums started together may come in either order): the clocks' difference, the pairs'
    (heard - wanted) times, and what is left of each."""
    d = sorted(g - w for (w, _), (g, _) in zip(want, got))[len(got) // 2] if got and want else 0.0
    left, spread, missing = list(got), [], []
    for t, n in want:
        k = next((x for x in left if x[1] == n and abs(x[0] - d - t) < 0.015), None)
        if k:
            left.remove(k)
            spread.append(k[0] - d - t)
        else:
            missing.append((t, n))
    return d, spread, missing, [(g - d, n) for g, n in left]


def writes(con):
    """The SID writes the board has captured."""
    m = re.search(r'writes (\d+) lost (\d+)', status(con))
    return (int(m[1]), int(m[2])) if m else (0, 0)


def status(con):
    con.read(0.1)
    con.send('!midi\n')
    return con.read(1.0)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('tunes', nargs='+')
    ap.add_argument('--secs', type=float, default=20)
    ap.add_argument('--log', action='store_true', help='print every note')
    ap.add_argument('--serial', action='store_true', help='listen at the debug probe, not on USB-C')
    ap.add_argument('--unknown', action='store_true', help='tunes with no map')
    args = ap.parse_args()
    maps, con, bad = sidtune.load_maps(), c64term.Console(c64term.find_port()), 0
    if 'READY.' not in c64term.screen(con):
        sys.exit('The C64 is not at READY: not starting (someone may be using it)')
    if 'SID drums:' not in status(con):
        sys.exit('The SID drums are not on (!midi siddrums, !midi port usb, !save)')
    if args.unknown and 'Unknown tunes: on' not in status(con):
        sys.exit('Not with unknown tunes (!midi unknown on, !save)')
    for tune in args.tunes:
        path, sub = re.match(r'(.*?)(?::(\d+))?$', tune).groups()
        name = os.path.basename(path)[:-4]
        endless = open(path, 'rb').read(4) == b'RSID'
        if endless:
            files = wrap_rsid(path, int(sub or 0))
            events = vice_rsid(files[0], args.secs) if len(files) == 1 else vsid_rsid(path, int(sub or 0), args.secs)
        else:
            files = [sidcap.wrap(path, int(sub or 0), int(args.secs * 50))]
            v = sidcap.vice(files[0])
            if isinstance(v, str):
                sys.exit(v)
            events = v[3]
        want = learned(events) if args.unknown else expected(maps[name], events)
        c64term.option(con, 'reset')                 # (a player may leave BASIC's zero page unusable: Wizball)
        time.sleep(7)
        con = c64term.wait_ready(45.0)[0]
        heard, before = [], writes(con)
        port = (SerialPort if args.serial else usbmidi.Port)(got=lambda b: heard.append((time.monotonic(), bytes(b))))
        for file in files:
            c64term.load_prg(con, file)
        c64term.option(con, 'exit clear')
        c64term.type_lines(con, ['RUN'], 0.3)
        end = time.time() + args.secs * 1.3 + 5
        while time.time() < end:
            usbmidi.wait(0.2)
        port.close()
        after = writes(con)
        played, lost = after[0] - before[0], after[1] - before[1]
        on, got, fault, hard = set(), [], '', 0
        for at, b in heard:
            for i in range(0, len(b) - 2, 3):
                st, n, vel = b[i:i + 3]
                if st == 0x99:
                    hard += vel > 100
                    fault = fault or ('note %d on twice' % n if n in on else '')
                    on.add(n)
                    got.append((at, n))
                elif st == 0x89:
                    fault = fault or ('' if n in on else 'note %d off, not on' % n)
                    on.discard(n)
                else:
                    fault = fault or 'status %02X' % st
        if on and not endless:
            fault = fault or 'left on: %s' % sorted(on)
        # The search for the tune takes a moment: the first drums may be missing, the rest must match one to one
        if endless:                                  # it went on after VICE's end: only the notes both have
            skip = next((k for k in range(40) if want[k:k + 60] and [n for _, n in want[k:k + 60]] == [n for _, n in got[:60]]), 0)
            got = got[:len(want) - skip]
        skip = max(0, len(want) - len(got))
        _, spread, missing, extra = match(want[skip:], got)
        # Sampled drums (Arkanoid) are told apart by a silence of 1000 cycles; it has some of 999 and 1005: 1 in 100 may differ
        same = len(missing) + len(extra) <= (len(want) // 50 if args.unknown else len(want) // 100 if maps[name]['volume'] else 0)
        early = want[skip][0] if same and skip and skip < len(want) else 0.0
        if not len(events) <= played <= (len(events) * 3 if endless else len(events) + 200):         # (a stray write or two is the KERNAL's)
            fault = fault or '%d SID writes, VICE %d: did it play?' % (played, len(events))
        if lost:
            fault = fault or '%d writes lost' % lost
        ok = same and not fault and (not want or len(got) > 0) and early < 1.0
        ms = sorted((x - min(spread)) * 1000 for x in spread)
        print('%s %-20s VICE %d drums, heard %d%s%s%s' % (
            'PASS' if ok else 'FAIL', name + (':' + sub if sub else ''), len(want), len(got),
            (' (%d harder)' % hard if hard else '') + (' (all from %.2fs on)' % early if same and skip else ''),
            ', time spread: median %.1f, 95%% %.1f, most %.1f ms' % (ms[len(ms) // 2], ms[int(len(ms) * .95)], ms[-1]) if ms else '',
            ', ' + fault if fault else ''), flush=True)
        print('     ' + ' '.join(re.findall(r'SID drums:[^\n]*', status(con))).strip(), flush=True)
        if missing or extra:
            print('     missing:', ' '.join('%.3f/%d' % x for x in missing[:12]), '  extra:', ' '.join('%.3f/%d' % x for x in extra[:12]))
        if args.log:
            t0 = got[0][0] if got else 0
            print('     VICE :', ' '.join('%.3f/%d' % x for x in want[:24]))
            print('     heard:', ' '.join('%.3f/%d' % (a - t0, n) for a, n in got[:24]))
        bad += not ok
    c64term.option(con, 'reset')
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
