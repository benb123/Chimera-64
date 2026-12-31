#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The C64's drums in GarageBand, live: the SID writes the board captures, matched here, out of a virtual MIDI port.

  tools/c64midi.py play Commando.sid[:SUBTUNE]    put the tune on the C64, start it, and follow it
  tools/c64midi.py follow                         follow whatever runs on the C64: it finds the tune by itself, and the next
                                                  one when you load another game (those in tools/sidmaps only)
  tools/c64midi.py follow Commando                the same, but always with this tune's drum map
  tools/c64midi.py test                           a drum pattern from here, to check GarageBand (no C64 needed)

Start this first, then GarageBand: File > New > Empty Project, a Software Instrument track, and choose a drum kit. The
track that is selected plays (GarageBand doesn't go by the MIDI channel). Press R to record. Ctrl-C ends it.

The board (src/sidCapture.cpp, !sid stream) sends every SID write over the debug probe's serial port; a tune's drum map
(tools/sidmaps/TUNE.map.json, from tools/sidmap.py) says which new notes are drums. The C64 plays them too. The board
runs in the 6510 or 65816 mode, at any speed, with the 80 column mode off (c64term.py opt w80 boot off, then save). Nothing else can use the console meanwhile. (SID_ANALYSER.md has the
design: the matching is to move to the board.)

  --channel N   the MIDI channel (10)          --secs N    end after N seconds
  --baud N      the serial port's speed while it runs (460800: Arkanoid's sampled drums are ~7000 writes a second)
  --events F    write what was played to F: seconds, MIDI note (to compare with sidmap.py's)
"""
import argparse
import ctypes
import json
import os
import re
import struct
import sys
import termios
import time
import select

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import c64term  # noqa: E402
import sidcap  # noqa: E402
import sidtune  # noqa: E402

NAMES = {36: 'kick', 37: 'side stick', 38: 'snare', 41: 'floor tom', 42: 'hi-hat', 45: 'low tom', 47: 'mid tom', 50: 'high tom',
         76: 'high wood block', 77: 'low wood block'}
UNIT = 32e-6                   # an event's time unit
SETTLE = 0.002                 # sidmap.py's: the signature is taken this long after the gate opens
IDLE = 0.004                   # nothing came for this long: the update has ended
BURST_GAP, BURST_MIN = 1000 / 985248, 20
NOTE_LEN = 0.05


class MidiPort:
    """A virtual CoreMIDI source: every program sees it as a MIDI input."""
    def __init__(self, name):
        cf = ctypes.CDLL('/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation')
        self.cm = cm = ctypes.CDLL('/System/Library/Frameworks/CoreMIDI.framework/CoreMIDI')
        cf.CFStringCreateWithCString.restype = ctypes.c_void_p
        cf.CFStringCreateWithCString.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_uint32]
        cm.MIDIClientCreate.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p]
        cm.MIDISourceCreate.argtypes = [ctypes.c_uint32, ctypes.c_void_p, ctypes.c_void_p]
        cm.MIDIReceived.argtypes = [ctypes.c_uint32, ctypes.c_char_p]
        cm.MIDIObjectSetIntegerProperty.argtypes = [ctypes.c_uint32, ctypes.c_void_p, ctypes.c_int32]
        s = cf.CFStringCreateWithCString(None, name.encode(), 0x08000100)
        client, self.src = ctypes.c_uint32(), ctypes.c_uint32()
        for err in (cm.MIDIClientCreate(s, None, None, ctypes.byref(client)),
                    cm.MIDISourceCreate(client, s, ctypes.byref(self.src))):
            if err:
                sys.exit('CoreMIDI: error %d' % err)
        # The same ID every time: GarageBand knows it again
        cm.MIDIObjectSetIntegerProperty(self.src, ctypes.c_void_p.in_dll(cm, 'kMIDIPropertyUniqueID'), 0x43363431)

    def send(self, *msg):
        # MIDIPacketList: one packet, time 0 = now
        self.cm.MIDIReceived(self.src, struct.pack('<IQH', 1, 0, len(msg)) + bytes(msg) + bytes(4))


class Drums:
    """Note on now, off after NOTE_LEN or at the same drum's next hit."""
    def __init__(self, port, channel, log):
        self.port, self.ch, self.log, self.off, self.count = port, channel - 1, log, {}, {}
        self.t0 = None

    def hit(self, note, t=0.0):
        if note in self.off:
            self.port.send(0x80 | self.ch, note, 0)
        self.port.send(0x90 | self.ch, note, 100)
        self.off[note] = time.monotonic() + NOTE_LEN
        self.count[note] = self.count.get(note, 0) + 1
        if self.log:
            self.log.write('%.5f %d\n' % (t, note))

    def tick(self, everything=False):
        now = time.monotonic()
        for n in [n for n, at in self.off.items() if everything or now >= at]:
            self.port.send(0x80 | self.ch, n, 0)
            del self.off[n]


class Matcher:
    """sidmap.py's parse() and replay(), an event at a time."""
    def __init__(self, m, drums):
        self.use(m)
        self.drums = drums
        self.r = [0] * 32
        self.wait = [None] * 3                 # voices whose gate has just opened: when
        self.begin = [0] * 3                   # ...and the pitch then
        self.beat = -1e9
        self.last, self.n, self.v0, self.step, self.gap = -1e9, 0, 0, 0, 0
        self.start = 0

    def use(self, m):
        """Another tune's map (None: no tune, no drums)."""
        self.look = {d['signature']: d for d in m['drums']} if m else {}
        self.vol = (m['volume'] if m else None) or {}

    def settle(self, t):
        for i, at in enumerate(self.wait):
            if at is not None and at + SETTLE < t:
                self.wait[i] = None
                b = i * 7
                d = self.look.get('%02X/%02X%02X' % (self.r[b + 4] & 0xFE, self.r[b + 5], self.r[b + 6]))
                if d and (d['check'] is None or (self.r[b + 1] if d['check'] == 'fhi' else i + 1) in d['values']):
                    if not d.get('with_beat'):
                        self.beat = at
                    elif at - self.beat > 4:   # sidmap.py's beats()
                        continue
                    note = (d['by_pitch'] or {}).get(str(self.r[b + 1]), d['note'])
                    self.drums.hit((d.get('by_start') or {}).get('%04X' % self.begin[i], note), at)

    def event(self, t, g, v):
        self.settle(t)
        if g == 24 and self.vol:
            if t - self.last > BURST_GAP:
                self.n, self.v0, self.start = 0, v & 15, t
            elif self.n == 1:
                self.step, self.gap = (v & 15) - self.v0 & 15, t - self.last
            self.n += 1
            self.last = t
            if self.n == BURST_MIN:            # a drum, not the music's volume
                k = '%d/%d' % (self.step, round(self.gap * 985248, -1))
                note = self.vol.get(k, self.vol.get(str(self.step)))
                if note:
                    self.drums.hit(note, self.start)
        elif g < 21 and g % 7 == 4 and v & 1 and not self.r[g] & 1:
            self.wait[g // 7] = t
            self.begin[g // 7] = self.r[g - 4] | self.r[g - 3] << 8
        self.r[g] = v


class Finder:
    """Which tune is it? Asks the board for its RAM's hashes (!sid scan, 8KB at a time: the capture goes on between them)
    when the SID gets busy after a silence, and now and then while no drum has been matched for a while."""
    QUIET = 1.0                            # s without a write: a silence
    AGAIN, NO_DRUMS = 2.0, 6.0             # s between scans with no tune found; with one, but no drum for this long
    REPLY = 2.0                            # s without an answer: the board has been reset

    def __init__(self, maps, matcher, drums, say=print):
        self.maps, self.matcher, self.drums, self.say = maps, matcher, drums, say
        self.name, self.part, self.found, self.asked = None, None, set(), 0.0
        self.last, self.busy, self.done, self.told, self.hits, self.hit_at = 0.0, False, 0.0, False, 0, 0.0

    def writes(self, now):
        if now - self.last > self.QUIET:
            self.busy, self.done = True, 0.0   # it starts: look at once
        self.last = now

    def ask(self, con, now):
        con.send('!sid scan %04X\n' % (self.part * 0x2000))
        self.asked = now

    def tick(self, con, now):
        """False: the board doesn't answer."""
        if self.part is not None:
            return now - self.asked < self.REPLY
        n = sum(self.drums.count.values())
        if n != self.hits:
            self.hits, self.hit_at = n, now
        if self.busy and now - self.last > self.QUIET:
            self.busy = False
        since = now - self.done
        if (self.busy and (since > self.AGAIN if not self.name else since > self.NO_DRUMS and now - self.hit_at > self.NO_DRUMS)) \
                or since > 10.0 and not self.busy:     # (silent: only to see that the board is still there)
            self.part, self.found = 0, set()
            self.ask(con, now)
        return True

    def text(self, con, text, now):
        """The console's replies, whole lines (taken out of TEXT)."""
        while b'\n' in text:
            line = bytes(text[:text.index(b'\n')]).decode().strip()
            del text[:text.index(b'\n') + 1]
            if self.part is None:
                continue
            if re.match(r'H [0-9A-F]+$', line):
                self.found.update(int(line[i:i + 8], 16) for i in range(2, len(line), 8))
            elif line.startswith('ERR'):
                sys.exit('The board can\'t find the tune: ' + line)
            elif line.startswith('OK sid scan %04X ' % (self.part * 0x2000)):
                self.part += 1
                if self.part < 8 and not (self.busy and sidtune.find(self.maps, self.found)[0]):   # (clear already?)
                    self.ask(con, now)
                else:
                    self.part_of = self.part < 8
                    self.part, self.done = None, now
                    if self.busy:
                        self.decide()

    def decide(self):
        name, n = sidtune.find(self.maps, self.found)
        if name and name != self.name:
            self.say('Found %s (%d of its %d fingerprints%s; the next is %s, %d)' % (
                name, n[0][0], n[0][1], ' so far' if self.part_of else '', n[1][2], n[1][0]))
        elif not name and self.name:
            self.say('%s is not in memory any more' % self.name)
        elif not name and not self.told:
            self.say('Music, but no tune I have a map for (nearest: %s, %d of %d). I\'ll keep looking' % (n[0][2], n[0][0], n[0][1]))
            self.told = True
        if name != self.name:
            self.name, self.told = name, name is None
            self.matcher.use(self.maps[name] if name else None)
            self.drums.tick(True)


def set_baud(con, baud):
    a = termios.tcgetattr(con.fd)
    a[4] = a[5] = baud
    termios.tcsetattr(con.fd, termios.TCSADRAIN, a)


def follow(con, matcher, drums, secs, baud, start=None, finder=None):
    """The board's stream until Ctrl-C (or SECS). Returns (writes, hash) and the last console text."""
    def stream():
        # The board may still stream at BAUD (an answer was only missed, or this program was killed): end that first
        set_baud(con, baud)
        con.send('\n!sid off\n')
        time.sleep(0.15)
        set_baud(con, 115200)
        con.send('\n')                              # (what it made of that at the other speed: a line of its own)
        con.read(0.3)
        con.send('!sid stream %d\n' % baud)
        r = con.read(2.0, until=' baud\r\n')
        if 'OK sid stream' not in r:
            return r.strip() or 'no reply to !sid (older firmware?)'
        time.sleep(0.005)
        set_baud(con, baud)

    if finder:
        finder.part = None
    r = stream()
    if r:
        sys.exit('The board can\'t capture now: ' + r)
    if start:
        con.send('>' + start + '\n')            # (what the C64 types on the screen isn't sent here)
    n, h, now, last, frame, need, bad, seen = 0, 0x811C9DC5, 0.0, None, 0, 0, 0, time.monotonic()
    text = bytearray()

    def take(data, play=True):
        nonlocal n, h, now, last, frame, need, bad, seen
        for c in data:
            if c >= 0xC0:
                bad += need > 0
                frame, need = c & 0x3F, 3
            elif c < 0x80:
                text.append(c)                        # the console's
            elif need:
                frame, need = frame << 6 | c & 0x3F, need - 1
                if need == 0:
                    t, g, v = frame >> 13, frame >> 8 & 0x1F, frame & 0xFF
                    at = time.monotonic()
                    if last is None or at - seen > 0.05:      # (the time wraps every 65ms: after a longer rest, this clock's)
                        now += 0.0 if last is None else at - seen
                    else:
                        now += (t - last & 0x7FF) * UNIT
                    last, seen, n = t, at, n + 1
                    if finder:
                        finder.writes(at)
                    h = ((h ^ g) * 0x01000193 & 0xFFFFFFFF ^ v) * 0x01000193 & 0xFFFFFFFF
                    if play:
                        matcher.event(now, g, v)
            else:
                bad += 1

    end = time.monotonic() + secs if secs else 1e18
    try:
        while time.monotonic() < end:
            ready, _, _ = select.select([con.fd], [], [], 0.002)
            data = os.read(con.fd, 4096) if ready else b''
            take(data)
            if not data and time.monotonic() - seen > IDLE:
                matcher.settle(1e18)
            drums.tick()
            if finder:
                finder.text(con, text, time.monotonic())
                if not finder.tick(con, time.monotonic()):
                    finder.say('The board has stopped answering (a reset?): waiting for it')
                    set_baud(con, 115200)
                    while stream():
                        time.sleep(1.0)
                    finder.say('It\'s back')
                    n, h, last, need = 0, 0x811C9DC5, None, 0
                    finder.part = None
            else:
                text.clear()
    except KeyboardInterrupt:
        pass
    drums.tick(True)
    # The board's own count and hash, against what came (the events before its reply are the ones it counts)
    text.clear()
    con.send('!sid\n')
    at, m = time.monotonic(), None
    while not m and time.monotonic() - at < 1.0:
        ready, _, _ = select.select([con.fd], [], [], 0.1)
        for c in os.read(con.fd, 4096) if ready else b'':
            take(bytes([c]), False)
            m = m or re.search(rb'writes (\d+) lost (\d+) hash (\w+)[^\n]*\n', text)
            if m:
                break
    con.send('!sid off\n')
    time.sleep(0.2)
    set_baud(con, 115200)
    con.read(0.3)
    ok = m and n == int(m[1]) and h == int(m[3], 16) and not int(m[2])
    print('%d SID writes received, %s' % (n, 'all of them, in order' if ok else 'not checked: no reply' if not m else
          'of %s (%s lost on the board, %d broken on the way)' % (m[1].decode(), m[2].decode(), bad)))
    return n, h, m


def load_map(name):
    p = os.path.join(HERE, 'sidmaps', name + '.map.json')
    if not os.path.exists(p):
        sys.exit('No drum map for %s: there are %s' % (name, ', '.join(sorted(
            f[:-9] for f in os.listdir(os.path.join(HERE, 'sidmaps')) if f.endswith('.map.json')))))
    return json.load(open(p))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('what', choices=['play', 'follow', 'test'])
    ap.add_argument('tune', nargs='?')
    ap.add_argument('--channel', type=int, default=10)
    ap.add_argument('--secs', type=float, default=0)
    ap.add_argument('--baud', type=int, default=460800)
    ap.add_argument('--events')
    args = ap.parse_args()
    if args.what == 'play' and not args.tune:
        ap.error('which tune?')
    port = MidiPort('Chimera-64')
    drums = Drums(port, args.channel, open(args.events, 'w') if args.events else None)
    if args.what == 'test':
        print('MIDI port "Chimera-64": kick, hi-hat, snare, hi-hat... Ctrl-C ends it')
        end, i = time.monotonic() + (args.secs or 1e9), 0
        try:
            while time.monotonic() < end:
                drums.hit((36, 42, 38, 42)[i % 4])
                i += 1
                for _ in range(25):
                    time.sleep(0.01)
                    drums.tick()
        except KeyboardInterrupt:
            pass
        drums.tick(True)
        return
    finder = None
    if args.tune:
        m = re.match(r'(.*?)(?:\.sid)?(?::(\d+))?$', args.tune)
        path, sub, name = m[1] + '.sid', int(m[2] or 0), os.path.basename(m[1])
        matcher = Matcher(load_map(name), drums)
    else:
        name = 'the C64'
        matcher = Matcher(None, drums)
        finder = Finder(sidtune.load_maps(), matcher, drums, lambda t: print(time.strftime('%H:%M:%S'), t, flush=True))
    probe = sorted(c64term.probe_ports())          # the stream comes out there only, not on the board's own USB-C port
    if not probe:
        sys.exit('No debug probe on this Mac: the SID writes come over its serial port (not over the USB-C port)')
    c64term.find_port = lambda: probe[0]           # (also for the port opened again after a reset)
    c64term.console_ports = lambda: probe[:1]
    con = c64term.Console(probe[0])
    start = None
    if args.what == 'play':
        if 'READY.' not in c64term.screen(con):
            sys.exit('The C64 is not at READY: not starting (someone may be using it)')
        r = c64term.option(con, 'sid')           # before loading: is it possible in this mode?
        if not r.startswith('OK'):
            sys.exit('The board can\'t capture now: ' + (r.strip() or 'no reply to !sid'))
        c64term.load_prg(con, sidcap.wrap(path, sub, 0xFEFF))   # (about 20 minutes)
        start = 'RUN'
    print('MIDI port "Chimera-64", channel %d: following %s. Ctrl-C ends it' % (args.channel, name), flush=True)
    follow(con, matcher, drums, args.secs, args.baud, start, finder)
    print('Played:', ', '.join('%s %d' % (NAMES.get(k, k), v) for k, v in sorted(drums.count.items())) or 'nothing')
    if args.events:
        drums.log.close()
    if args.what == 'play':
        c64term.option(con, 'reset')
        print('The C64 is being reset (the tune would play on)')


if __name__ == '__main__':
    main()
