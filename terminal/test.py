#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests Chimera-VT in VICE: sends it sequences over its serial port, and reads its screen back from its memory.

  python3 test.py [--reu 512] [--only NAME] [--shot DIR]

Each case is followed by ESC [ 6 n: the answer says it has all been done, and where the cursor is.
VICE's x64sc: on the PATH, or $X64SC.
"""
import argparse
import glob
import os
import random
import re
import shutil
import socket
import struct
import subprocess
import sys
import threading
import time
import traceback
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
E = "\x1b"
C = E + "["


class Monitor:
    "VICE's binary monitor"

    def __init__(self, port):
        self.s = socket.create_connection(("127.0.0.1", port), 5)
        self.s.settimeout(10)
        self.id = 0

    def read(self, n):
        b = b""
        while len(b) < n:
            d = self.s.recv(n - len(b))
            if not d:
                raise EOFError("VICE has gone")
            b += d
        return b

    def command(self, kind, body=b""):
        self.id += 1
        self.s.sendall(struct.pack("<BBIIB", 2, 2, len(body), self.id, kind) + body)
        while True:
            _, _, n, rtype, err, rid = struct.unpack("<BBIBBI", self.read(12))
            data = self.read(n)
            if rid == self.id:
                if err:
                    raise RuntimeError(f"monitor command {kind:02x}: error {err:02x}")
                return data

    def memory(self, start, end, bank=0):
        return self.command(1, struct.pack("<BHHBH", 0, start, end, 0, bank))[2:]

    def go(self):
        self.command(0xAA)

    def quit(self):
        try:
            self.command(0xBB)
        except (EOFError, OSError):
            pass


def labels(name):
    out = {}
    for line in open(os.path.join(HERE, name + ".lbl")):
        _, addr, name = line.split()
        out[name[1:]] = int(addr, 16)
    return out


def freeport():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class Term:
    def __init__(self, reu=0, warp=True, ntsc=False, vdc=False, more=(), limit=100):
        self.vdc = vdc
        name = "chimera-vt-test" if vdc else "chimera-vt"
        self.lab = labels(name)
        server = socket.create_server(("127.0.0.1", 0))
        mport = freeport()
        x64 = os.environ.get("X64SC") or shutil.which("x64sc") or \
            next(iter(glob.glob("/Applications/vice*/bin/x64sc")), "x64sc")
        if vdc:
            x64 = os.path.join(os.path.dirname(os.path.realpath(x64)), "x128")
        args = [x64, "-default", "-ntsc" if ntsc else "-pal", "+sound", "-minimized", "-autostartprgmode", "1", "-binarymonitor",
                "-binarymonitoraddress", f"ip4://127.0.0.1:{mport}", "-acia1", "-acia1base", "0xDE00", "-acia1mode", "1",
                "-acia1irq", "0", "-myaciadev", "0", "-rsdev1", f"127.0.0.1:{server.getsockname()[1]}",
                "-rsdev1baud", "19200", "-limitcycles", "3000000000" if vdc else "600000000"]
        args += ["-warp"] if warp else []
        args += ["-go64"] if vdc else []
        args += ["-reu", "-reusize", str(reu)] if reu else []
        args += more
        self.p = subprocess.Popen(args + ["-autostart", os.path.join(HERE, name + ".prg")], stdin=subprocess.DEVNULL,
                                  stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.stop = threading.Timer(limit, self.p.kill)      # whatever happens, it ends
        self.stop.daemon = True
        self.stop.start()
        server.settimeout(30)
        self.s, _ = server.accept()
        for _ in range(100):
            try:
                self.m = Monitor(mport)
                break
            except OSError:
                time.sleep(0.1)
        server.settimeout(0.5)                          # VICE hangs up and connects again as DTR changes: the last one
        for _ in range(40):
            self.s.settimeout(0.5)
            try:
                self.sync()
                break
            except OSError:
                try:
                    new, _ = server.accept()
                    self.s.close()
                    self.s = new
                except OSError:
                    pass
        else:
            raise SystemExit("Chimera-VT doesn't answer")
        time.sleep(0.3)
        self.s.setblocking(False)
        try:
            self.s.recv(4096)
        except BlockingIOError:
            pass
        self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.s.settimeout(6)

    def reply(self, end):
        b = b""
        while not b.endswith(end):
            d = self.s.recv(1)
            if not d:
                raise ConnectionError("VICE hung up")
            b += d
        return b

    def sync(self):
        self.s.sendall((C + "6n").encode())
        r = self.reply(b"R")
        return tuple(int(n) for n in re.search(rb"\[(\d+);(\d+)R", r).groups())

    def send(self, text, chunk=1024):
        b = text if isinstance(text, bytes) else text.encode()
        for i in range(0, len(b), chunk):               # (no flow control in VICE: no more at once than its buffer takes)
            self.s.sendall(b[i:i + chunk])
            if i + chunk < len(b):
                self.sync()

    def screen(self):
        "Its rows' text and cells; checks what the VIC shows against them"
        lab = self.lab
        slots = self.m.memory(lab["slotmap"], lab["slotmap"] + 29)
        recs = self.m.memory(0x8000, 0x8EFF)
        shown = self.m.memory(lab["d018t"], lab["d018t"] + 24)
        sets = self.m.memory(0x4000, 0x67FF)
        cram = self.m.memory(0xD800, 0xD800 + 999)
        sd018 = self.m.memory(lab["sd018"], lab["sd018"] + 29)
        font = self.m.memory(0x3000, 0x3FFF)
        wide = self.m.memory(lab["wide"], lab["wide"])[0]
        how = self.m.memory(lab["how"], lab["how"])[0]
        if how == 0x80:
            return self.screen_vdc(slots, recs)
        self.m.go()
        assert sorted(slots) == list(range(30)), "slotmap isn't a permutation"
        text, cells = [], []
        for row in range(24):
            s = slots[row]
            r = recs[s * 128:s * 128 + 120]
            assert shown[row] == sd018[s], f"row {row}: $D018"
            text.append(r[:80].decode("cp437"))
            if wide:                                    # a character is both halves of its cell
                assert r[:80:2] == r[1:80:2], f"row {row}: halves"
                assert all((a & 0x50) == (a >> 1 & 0x50) for a in r[80:]), f"row {row}: halves' attributes"
                text[-1] = text[-1][::2]
            cells.append(r[80:])
            image = sets[s // 6 * 2048 + s % 6 * 320:][:320]
            for c in range(40):
                a, b, f = r[c * 2], r[c * 2 + 1], r[80 + c]
                want = [font[y * 256 + a] | font[2048 + y * 256 + b] for y in range(8)]
                inv = (0xF0 if f & 0x10 else 0) | (0x0F if f & 0x20 else 0)
                want = [w ^ inv for w in want]
                ul = (0xF0 if f & 0x40 else 0) | (0x0F if f & 0x80 else 0)
                want[7] = want[7] & ~ul | ul & ~inv
                assert list(image[c * 8:c * 8 + 8]) == want, f"row {row} cell {c}: pixels {a:02x} {b:02x} {f:02x}"
                if any(image[c * 8:c * 8 + 8]):
                    assert cram[row * 40 + c] & 15 == f & 15, f"row {row} cell {c}: colour RAM"
        return text, cells

    def screen_vdc(self, slots, recs):
        "The same with the VDC showing: its characters and attributes against the records"
        code = self.m.memory(self.lab["vcode"], self.lab["vcode"] + 255)
        extra = self.m.memory(self.lab["vattr"], self.lab["vattr"] + 255)
        ram = self.m.memory(0, 0xFFF, self.bank("vdc"))
        self.m.go()
        assert sorted(slots) == list(range(30)), "slotmap isn't a permutation"
        text, cells = [], []
        for row in range(24):
            r = recs[slots[row] * 128:][:120]
            text.append(r[:80].decode("cp437"))
            cells.append(r[80:])
            for c in range(80):
                f = r[80 + c // 2]
                f = f & 15 | (0x40 if f & (0x20 if c & 1 else 0x10) else 0) | (0x20 if f & (0x80 if c & 1 else 0x40) else 0)
                sc, at = ram[row * 80 + c], ram[0x800 + row * 80 + c]
                assert sc == code[r[c]], f"row {row} column {c}: character {sc:02x}, not {code[r[c]]:02x} ({chr(r[c])!r})"
                at ^= extra[r[c]]
                assert at & 0xF0 == f & 0xF0, f"row {row} column {c}: attribute {at:02x}, not {f:02x}"
                both = ram[0x800 + row * 80 + (c & 126):][:2]        # (a record has one colour for two characters: the last)
                blank = r[c & 126] == r[c | 1] == 32 and not r[80 + c // 2] & 0x30
                assert blank or f & 15 in (both[0] & 15, both[1] & 15), f"row {row} column {c}: colours {both.hex()}, not {f:02x}"
        return text, cells

    def bank(self, name):
        d = self.m.command(0x82)
        n, at = struct.unpack("<H", d[:2])[0], 2
        for _ in range(n):
            size, num, ln = d[at], struct.unpack("<H", d[at + 1:at + 3])[0], d[at + 3]
            if d[at + 4:at + 4 + ln].decode() == name:
                return num
            at += size + 1
        raise AssertionError("no bank " + name)

    def var(self, name, n=1):
        b = self.m.memory(self.lab[name], self.lab[name] + n - 1)
        self.m.go()
        return int.from_bytes(b, "little")

    def key(self, code):
        "A key's code (chimera-vt.inc's K_, or ASCII), as if keys() had found it: from here on that's all keys() does"
        k = self.lab["keys"]
        self.m.command(2, struct.pack("<BHHBH", 0, k, k + 7, 0, 0) + bytes([0xA5, 0xFF, 0xA2, 0, 0x86, 0xFF, 0x60, 0]))
        self.m.command(2, struct.pack("<BHHBH", 0, 0xFF, 0xFF, 0, 0) + bytes([code]))
        self.m.go()
        for _ in range(100):
            time.sleep(0.02)
            b = self.m.memory(0xFF, 0xFF)[0]
            self.m.go()
            if not b:
                time.sleep(0.1)
                return
        raise AssertionError("the key wasn't read")

    def pixels(self):
        "The VIC's picture, colour numbers: width, height, the lines"
        d = self.m.command(0x84, b"\1\0")
        self.m.go()
        n = struct.unpack("<I", d[:4])[0]
        w, _, x, y, iw, ih, _ = struct.unpack("<HHHHHHB", d[4:17])
        px = d[4 + n + 4:]
        return iw, ih, [px[(y + r) * w + x:(y + r) * w + x + iw] for r in range(ih)]

    def picture(self, path):
        "The same, as a PNG"
        iw, ih, rows = self.pixels()
        pal = self.m.command(0x91, b"\1")
        self.m.go()
        col = [pal[2 + i * 4 + 1:2 + i * 4 + 4] for i in range(16)]
        raw = b"".join(b"\0" + b"".join(col[c & 15] * 2 for c in r) for r in rows for _ in range(2))
        part = lambda k, b: struct.pack(">I", len(b)) + k + b + struct.pack(">I", zlib.crc32(k + b))
        with open(path, "wb") as f:
            f.write(b"\x89PNG\r\n\x1a\n" + part(b"IHDR", struct.pack(">IIBBBBB", iw * 2, ih * 2, 8, 2, 0, 0, 0)) +
                    part(b"IDAT", zlib.compress(raw)) + part(b"IEND", b""))

    def close(self):
        self.stop.cancel()
        self.m.quit()
        try:
            self.p.wait(5)
        except subprocess.TimeoutExpired:
            self.p.kill()


NUM = "".join(f"line {i}\r\n" for i in range(1, 24)) + "line 24"
LINES = [f"line {i}" for i in range(1, 25)]


def moved(top, bot, new, src=LINES):
    return src[:top] + new + src[bot:]


# name, what's sent, the rows expected from row 0 on (the rest blank; None: don't look), the cursor (from 1) or None
CASES = [
    ("text", "hello", ["hello"], (1, 6)),
    ("crlf", "one\r\ntwo\nthree", ["one", "two", "   three"], (3, 9)),
    ("backspace", "abc\b\bX", ["aXc"], (1, 3)),
    ("wrap", "x" * 80 + "y", ["x" * 80, "y"], (2, 2)),
    ("wrap waits", "x" * 80, ["x" * 80], (1, 80)),
    ("wrap, then CR", "x" * 80 + "\ry", ["y" + "x" * 79], (1, 2)),
    ("no wrap", C + "?7l" + "x" * 85 + "y", ["x" * 79 + "y"], (1, 80)),
    ("wrap at the bottom", NUM + C + "24;80Hab", moved(0, 1, [], LINES[:23] + ["line 24".ljust(79) + "a"]) + ["b"],
     (24, 2)),
    ("tab", "a\tb\tc", ["a       b       c"], (1, 18)),
    ("tab stops", C + "3g" + C + "1;5H" + E + "H" + C + "1;12H" + E + "H\r\tx\ty\tz",
     ["    x      y" + " " * 67 + "z"], None),
    ("one tab cleared", C + "1;9H" + C + "g\r\tx", [" " * 16 + "x"], (1, 18)),
    ("back tab", C + "1;20H" + C + "2Zx", ["        x"], (1, 10)),
    ("CUP", C + "3;5Hx" + C + "Hy" + C + "99;99Hz", ["y", "", "    x"] + [""] * 20 + [" " * 79 + "z"], None),
    ("HVP, defaults", C + ";5fx" + C + "2fy", ["    x", "y"], (2, 2)),
    ("moves", C + "10;10H" + C + "2A" + C + "3C" + C + "B" + C + "4D", [], (9, 9)),
    ("moves stop at the edges", C + "99A" + C + "99D" + C + "0C" + C + "0B", [], (2, 2)),
    ("CNL CPL", C + "5;5H" + C + "2E" + C + "F", [], (6, 1)),
    ("CHA VPA HPR VPR", C + "5G" + C + "7d" + C + "2a" + C + "3e", [], (10, 7)),
    ("ED below", NUM + C + "3;3H" + C + "J", ["line 1", "line 2", "li"], (3, 3)),
    ("ED above", NUM + C + "3;3H" + C + "1J", moved(0, 3, ["", "", "   e 3"]), (3, 3)),
    ("ED all", NUM + C + "2J", [], (24, 8)),
    ("ED home", NUM + C + "H" + C + "J", [], (1, 1)),
    ("EL right", "abcdef" + C + "1;4H" + C + "K", ["abc"], (1, 4)),
    ("EL right, odd", "abcdef" + C + "1;3H" + C + "K", ["ab"], (1, 3)),
    ("EL left", "abcdef" + C + "1;3H" + C + "1K", ["   def"], (1, 3)),
    ("EL left, even", "abcdef" + C + "1;4H" + C + "1K", ["    ef"], (1, 4)),
    ("EL all", "abcdef" + C + "2K", [], (1, 7)),
    ("ECH", "abcdef" + C + "1;2H" + C + "3X", ["a   ef"], (1, 2)),
    ("ICH", "abcdef" + C + "1;3H" + C + "3@", ["ab   cdef"], (1, 3)),
    ("ICH to the end", "a" * 78 + "bc" + C + "1;80H" + C + "9@", ["a" * 78 + "b"], (1, 80)),
    ("DCH", "abcdef" + C + "1;2H" + C + "2P", ["adef"], (1, 2)),
    ("DCH many", "abcdef" + C + "1;3H" + C + "99P", ["ab"], (1, 3)),
    ("insert mode", "abc" + C + "1;2H" + C + "4hXY" + C + "4lZ", ["aXYZc"], (1, 5)),
    ("IL", NUM + C + "3;4H" + C + "2L", moved(2, 24, ["", ""] + LINES[2:22]), (3, 1)),
    ("DL", NUM + C + "3;4H" + C + "2M", moved(2, 24, LINES[4:]), (3, 1)),
    ("scroll", NUM + "\r\nmore", LINES[1:] + ["more"], (24, 5)),
    ("region", NUM + C + "5;10r" + C + "10;1H\r\nnew", moved(4, 10, LINES[5:10] + ["new"]), (10, 4)),
    ("region, reverse index", NUM + C + "5;10r" + C + "5;1H" + E + "Mnew", moved(4, 10, ["new"] + LINES[4:9]), (5, 4)),
    ("region: IL inside", NUM + C + "5;10r" + C + "7;1H" + C + "L", moved(6, 10, [""] + LINES[6:9]), (7, 1)),
    ("region: IL outside", NUM + C + "5;10r" + C + "12;1H" + C + "L", LINES, (12, 1)),
    ("region: below it", NUM + C + "5;10r" + C + "24;1H\nx", LINES[:23] + ["xine 24"], (24, 2)),
    ("region: moves stop", C + "5;10r" + C + "7;1H" + C + "9A", [], (5, 1)),
    ("region homes", C + "5;5H" + C + "5;10r", [], (1, 1)),
    ("region refused", C + "5;5H" + C + "10;5r", [], (5, 5)),
    ("SU SD", NUM + C + "2S" + C + "T", [""] + LINES[2:] + [""], (24, 8)),
    ("origin", C + "5;10r" + C + "?6hx" + C + "99;1Hy", [""] * 4 + ["x"] + [""] * 4 + ["y"], (6, 2)),
    ("save, restore", C + "3;4H" + E + "7" + C + "Hx" + E + "8y", ["x", "", "   y"], (3, 5)),
    ("IND NEL", "a" + E + "Db" + E + "Ec", ["a", " b", "c"], (3, 2)),
    ("REP", "ab" + C + "4b", ["abbbbb"], (1, 7)),
    ("line drawing", E + "(0lqk" + E + "(Bq", ["┌─┐q"], (1, 5)),
    ("line drawing, G1", E + ")0a\x0ex\x0fx", ["a│x"], (1, 4)),
    ("DECALN", E + "#8", ["E" * 80] * 24, (1, 1)),
    ("controls in a sequence", C + "5\r;5Hx" + C + "2\bCy", [""] * 4 + ["    x y"], (5, 8)),
    ("CAN", C + "5\x18Hx", ["Hx"], (1, 3)),
    ("ESC in a sequence", C + "5" + C + "3Cx", ["   x"], (1, 5)),
    ("OSC", E + "]0;a title\x07x" + E + "]2;b" + E + "\\y", ["xy"], (1, 3)),
    ("unknown", C + ">c" + C + "?2004h" + C + "5 qx" + E + "=" + E + ">y", ["xy"], (1, 3)),
    ("LNM", C + "20ha\nb" + C + "20l", ["a", "b"], (2, 2)),
    ("alternate screen", NUM + C + "?1049h" + C + "Hvi" + C + "?1049l", LINES, (24, 8)),
    ("alternate screen, in it", NUM + C + "?1049h" + C + "Hvi", ["vi"], (1, 3)),
    ("not the alternate screen", "a" + C + "?2004h" + C + "?1000;1006hb" + C + "?1004h", ["ab"], (1, 3)),
    ("alternate screen, 47 and 1047", NUM + C + "?47hx" + C + "?47l" + C + "?1047hy" + C + "?1047l", LINES, (24, 8)),
    ("alternate screen with others", NUM + C + "?1;1049;2004h" + C + "Hvi" + C + "?1;1049l", LINES, (24, 8)),
    ("UTF-8", "é─│┌█…’→ñ√", ["é─│┌█·'"], None),
    ("UTF-8, wide", "a😀b漢c", ["a■■b■■c"], (1, 8)),
    ("UTF-8, no width", "a\u0301b\u200dc\ufe0f", ["abc"], (1, 4)),
    ("UTF-8, broken", b"a\xe2\x94b\xffc", ["ab■c"], None),
    ("no UTF-8 across ESC", b"\xc3" + (C + "3Cx").encode(), ["   x"], None),
    ("reverse screen", "abc" + C + "?5h", ["abc"], (1, 4)),
    ("styles", "a" + C + "1mb" + C + "4mc" + C + "7mdefg" + C + "0mh" + C + "44;33mi j " + C + "mk",
     ["abcdefghi j k"], None),
    ("styles moved", C + "4;31mabc" + C + "0;42mdef" + C + "mghi" + C + "1;2H" + C + "@" + C + "1;6H" + C + "2P",
     ["a bcdghi"], None),
    ("erase in a colour", C + "44m" + C + "2J" + C + "3;4H" + C + "41m" + C + "K" + C + "m" + C + "5;2H" + C + "3X",
     [], (5, 2)),
    ("256 colours", C + "38;5;196mr" + C + "38;5;46mg" + C + "38;2;0;0;255mb" + C + "48;5;240mx" + C + "0;7my",
     ["rgbxy"], None),
    ("DECSTR", C + "5;10r" + C + "4;7m" + C + "!p" + C + "20;1H\n\n\n\n\n\nx", None, (24, 2)),
]


def noise(rng, n):
    "Any sequences, to look for pixels that don't match and hangs"
    out = []
    for _ in range(n):
        k = rng.random()
        p = lambda m: str(rng.randint(0, m))
        if k < 0.45:
            out.append("".join(chr(rng.randint(32, 126)) for _ in range(rng.randint(1, 30))))
        elif k < 0.6:
            out.append(C + p(25) + ";" + p(82) + "H")
        elif k < 0.75:
            out.append(C + ";".join(rng.choice("0 1 4 7 24 27 31 32 36 41 44 47 91 97 39 49".split())
                                    for _ in range(rng.randint(1, 4))) + "m")
        elif k < 0.95:
            out.append(C + p(6) + rng.choice("ABCDEFGIJKLMPSTXZ@`ade"))
        elif k < 0.97:
            out.append(C + p(20) + ";" + p(25) + "r")
        else:
            out.append(rng.choice([E + "M", E + "D", E + "7", E + "8", "\r\n", "\t", C + "?5h", C + "?5l", C + "?6h",
                                   C + "?6l", C + "4h", C + "4l", C + "?1049h", C + "?1049l"]))
    return "".join(out)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--reu", type=int, default=0, help="KB")
    p.add_argument("--ntsc", action="store_true")
    p.add_argument("--vdc", action="store_true", help="the Chimera-64's 80 columns, on a C128 (VDCTEST=\"-D VDCTEST\" ./build.sh)")
    p.add_argument("--only")
    p.add_argument("--part", help="1/3: the first third of the cases, to run the parts at the same time")
    p.add_argument("--shot", help="a folder for pictures")
    p.add_argument("--seed", type=int, default=1)
    a = p.parse_args()
    t = Term(a.reu, ntsc=a.ntsc, vdc=a.vdc)
    bad = 0

    def check(name, f):
        nonlocal bad
        try:
            f()
        except AssertionError as e:
            bad += 1
            print(f"FAIL {name}: {e}")
        except OSError as e:
            traceback.print_exc()
            print(f"HUNG {name}: {e}")
            m = t.m.memory(0, 0x3FF)
            regs = t.m.command(0x31, b"\0")
            t.m.go()
            print("registers", regs.hex(), "zero page", m[:64].hex())
            raise SystemExit(1)

    def case(text, rows, cur):
        t.send(E + "c" + E + "[H")
        t.send(text)
        at = t.sync()
        got, _ = t.screen()
        on = [m for m in re.findall(r"\x1b\[\?([\d;]*)([hl])", text if isinstance(text, str) else "")
              if set(m[0].split(";")) & {"47", "1047", "1049"}]
        assert t.var("alt") == (bool(on) and on[-1][1] == "h"), "the alternate screen"
        if rows is not None:
            for i in range(24):
                want = (rows[i] if i < len(rows) else "")
                if i < len(rows) and want.endswith("'"):    # (UTF-8's row: the start of it)
                    assert got[i].startswith(want), f"row {i}: {got[i].rstrip()!r}"
                else:
                    assert got[i].rstrip() == want.rstrip(), f"row {i}: {got[i].rstrip()!r}, not {want!r}"
        assert cur is None or at == cur, f"cursor {at}, not {cur}"

    def answers():
        for ask, want in ((C + "c", E + "[?1;2c"), (E + "Z", E + "[?1;2c"), (C + "5n", E + "[0n"), ("\x05", "Chimera-VT")):
            t.send(ask)
            got = t.reply(want[-1].encode()) if want != "Chimera-VT" else t.reply(b"T")
            assert got.decode() == want, f"{ask!r}: {got!r}"

    def scrollback():
        t.send(E + "c" + C + "3J")
        t.send("".join(f"scroll {i}\r\n" for i in range(200)))
        t.sync()
        n, head = t.var("hcount", 2), t.var("hhead", 2)
        assert t.var("hmax", 2) == ((80 if a.vdc else 96) if not a.reu else (min(a.reu // 64, 64) - 1) * 512), "HMAX"
        assert n == min(177, t.var("hmax", 2)), f"HCOUNT {n}"
        if not a.reu:
            for back in (1, 60, 80 if a.vdc else 96):
                at = (0x9800 if a.vdc else 0x9000) + (head - back) % (80 if a.vdc else 96) * 128
                got = t.m.memory(at, at + 79).decode("cp437").rstrip()
                t.m.go()
                assert got == f"scroll {177 - back}", f"{back} back: {got!r}"

    def random_():
        rng = random.Random(a.seed)
        t.send(E + "c")
        for i in range(25):
            t.send(noise(rng, 60), 600)
            t.sync()
            try:
                t.screen()
            except AssertionError as e:
                raise AssertionError(f"seed {a.seed}, part {i}: {e}")

    def shot(name):
        if a.shot:
            t.picture(os.path.join(a.shot, f"{name}{'-reu' if a.reu else ''}.png"))

    def stream(colour):
        "As fast as the line goes, no pauses: nothing lost, and how full the receive buffer gets"
        words = "the quick brown fox jumps over the lazy dog and then some more of it".split()
        rng = random.Random(5)
        lines, sent = [], []
        for i in range(150):
            w = [str(i)] + [rng.choice(words) for _ in range(rng.randint(3, 11))]
            lines.append(" ".join(w))
            sent.append(" ".join(C + f"{31 + rng.randrange(7)}m" + x for x in w) if colour else lines[-1])
        t.send(E + "c")
        t.sync()
        data = ("\r\n".join(sent)).encode()
        t.s.sendall(data + (C + "6n").encode())
        most, start = 0, time.time()
        t.s.settimeout(0.02)
        b = b""
        while not b.endswith(b"R") and time.time() - start < 30:
            try:
                b += t.s.recv(16)
            except (TimeoutError, socket.timeout):
                pass
            lab = t.lab
            w = t.m.memory(lab["irxw"] + 1, lab["irxw"] + 2)
            r = t.m.memory(lab["rxr"], lab["rxr"] + 1)
            t.m.go()
            most = max(most, (int.from_bytes(w, "little") - int.from_bytes(r, "little")) & 4095)
        t.s.settimeout(6)
        assert b.endswith(b"R"), "no answer"
        got, _ = t.screen()
        got = [g.rstrip() for g in got]
        print(f"  {len(data)} bytes{' in colour' if colour else ''}: at most {most} waiting in the buffer")
        assert got == lines[-24:], "\n".join(f"{g!r} {w!r}" for g, w in zip(got, lines[-24:]) if g != w)
        if not a.reu:
            head = t.var("hhead", 2)
            for back in range(1, 79 if a.vdc else 95):
                at = (0x9800 if a.vdc else 0x9000) + (head - back) % (80 if a.vdc else 96) * 128
                g = t.m.memory(at, at + 79).decode("cp437").rstrip()
                assert g == lines[-24 - back], f"scrollback {back}: {g!r}, not {lines[-24 - back]!r}"
            t.m.go()

    def steady():
        """The rows' $D018 on time whatever else goes on: rows 1 to 12 and the status line stay the same in every
        picture, while the rest scrolls, in colour, at full speed"""
        t.send(E + "c" + C + "?25l" + "".join(f"still {i} " * 8 + "\r\n" for i in range(12)) + C + "13;24r" + C + "24;1H")
        t.sync()
        time.sleep(0.1)
        w, h, was = t.pixels()
        top = next(r for r in range(h) if len(set(was[r])) > 1)     # the first text
        rng = random.Random(3)
        data = "".join("\r\n" + C + f"{31 + i % 7}m" + "x" * rng.randint(0, 70) for i in range(250))
        t.s.sendall((data + C + "6n").encode())
        t.s.setblocking(False)
        seen, b, start = 0, b"", time.time()
        while not b.endswith(b"R") and time.time() - start < 30:
            try:
                b += t.s.recv(64)
            except BlockingIOError:
                pass
            _, _, now = t.pixels()
            seen += 1
            for r in list(range(top, top + 95)) + list(range(top + 192, top + 199)):
                assert now[r] == was[r], f"picture {seen}, line {r - top}"
        t.s.settimeout(6)
        assert b.endswith(b"R") and seen > 20, f"{seen} pictures, {b!r}"
        print(f"  steady in {seen} pictures")

    def glyphs(rows):
        "The rows' text from their pixels (what is shown may not be the records)"
        lab = t.lab
        if t.var("how") == 0x80:
            code = t.m.memory(lab["vcode"], lab["vcode"] + 255)
            ram = t.m.memory(0, 0xFFF, t.bank("vdc"))
            t.m.go()
            back = {code[c]: chr(c) for c in range(126, 31, -1)}
            return ["".join(back.get(x, "?") for x in ram[r * 80:r * 80 + 80]).rstrip() for r in rows]
        shown = t.m.memory(lab["d018t"], lab["d018t"] + 24)
        sets = t.m.memory(0x4000, 0x67FF)
        font = t.m.memory(0x3000, 0x37FF)
        t.m.go()
        seen = {}
        for c in range(126, 31, -1):
            seen[tuple(font[y * 256 + c] >> 4 for y in range(8))] = chr(c)
        out = []
        for r in rows:
            d = shown[r]
            g = sets[(d >> 1 & 7) * 2048 + ((d >> 4) - 10) * 320:][:320]
            out.append("".join(seen.get(tuple(g[c // 2 * 8 + y] >> (0 if c & 1 else 4) & 15 for y in range(8)), "?")
                               for c in range(80)).rstrip())
        return out

    def viewing():
        t.send(E + "c" + C + "3J" + "".join(f"scroll {i}\r\n" for i in range(100)) + "end")
        t.sync()
        all_ = [f"scroll {i}" for i in range(100)] + ["end"]
        for presses, first in ((1, 65), (1, 53), (9, 0)):
            for _ in range(presses):
                t.key(0x99)
            got = glyphs(range(24))
            assert got == all_[first:first + 24], f"from {first}: {got}"
        shot("scrollback")
        t.key(0x9A)
        got = glyphs(range(24))
        assert got == all_[12:36], f"forward: {got}"
        t.key(ord("k"))                                 # any key goes back, and is sent
        assert t.reply(b"k") == b"k"
        got = glyphs(range(24))
        assert got == all_[-24:], f"back: {got}"
        t.screen()

    def settings():
        t.send(E + "c" + NUM)
        t.sync()
        t.key(0x98)
        t.key(ord("c"))
        shot("menu")
        assert t.var("utf8") == 0
        got = glyphs(range(9, 14))
        assert all(x in got[y] for y, x in ((0, "Chimera-VT settings"), (1, "Baud rate 19200"), (1, "CP437"), (1, "delete (7F)"),
                   (2, "echo off"), (2, "Test page"), (2, "Quit"), (3, "Flow control RTS"), (3, "Columns 80"), (3, "Get a web file"), (4, "RETURN"))), got
        t.key(ord("c"))
        assert t.var("utf8") == 1
        t.key(13)
        got, _ = t.screen()
        assert [g.rstrip() for g in got] == LINES, "the rows under the menu"
        assert glyphs(range(24)) == LINES, "the rows under the menu, on the screen"
        t.key(0x98)
        t.key(ord("t"))
        t.sync()
        t.screen()
        shot("testpage")

    def sending():
        for code, want in ((0x80, E + "[A"), (0x83, E + "[D"), (0x84, E + "[H"), (0x86, E + "OP"), (0x8D, E + "[19~"),
                           (0x8E, E + "[Z"), (0x90, E + "[5~"), (13, "\r"), (0x7F, "\x7f"), (3, "\x03")):
            t.key(code)
            got = t.reply(want[-1].encode()).decode()
            assert got == want, f"key {code:02x}: {got!r}"
        t.send(C + "?1h")
        t.sync()
        t.key(0x80)
        assert t.reply(b"A") == b"\x1bOA"
        t.key(0x84)
        assert t.reply(b"H") == b"\x1bOH"
        t.key(0x90)
        assert t.reply(b"~") == b"\x1b[5~"
        t.send(C + "?1l")
        t.sync()

    def flow():
        """A modem that sends until it is told to stop, and then up to 100 bytes more. Reading stops while the scrollback
        is looked at, so the buffer fills; both ways of asking for a pause, and nothing lost."""
        lab = t.lab
        got = b""

        def heard():
            nonlocal got
            t.s.settimeout(0.01)
            try:
                got += t.s.recv(4096)
            except (TimeoutError, socket.timeout):
                pass
            t.s.settimeout(6)
            return got

        def written():
            b = t.m.memory(lab["irxw"] + 1, lab["irxw"] + 2)
            t.m.go()
            return int.from_bytes(b, "little") & 4095

        def until(f, what):
            end = time.time() + 8
            while not f():
                assert time.time() < end, what
                time.sleep(0.01)

        def pause(asked, late=True, key=0x99):
            """The scrollback in view, lines until ASKED() and then 100 bytes more: the lines. (LATE false: with RTS off
            VICE itself receives no more, and the rest comes later)"""
            nonlocal got
            t.send(E + "c" + "".join(f"before {i}\r\n" for i in range(40)))
            t.sync()
            t.key(key)
            got = b""
            data = "".join(f"line {i} of what comes in while nobody reads\r\n" for i in range(200)).encode()
            at, start = 0, written()
            while not asked():
                assert at < 3900, "no pause asked for"
                t.s.sendall(data[at:at + 32])
                at += 32
                until(lambda: (written() - start) & 4095 == at or not late and asked(),
                      f"{(written() - start) & 4095} of {at} bytes received")
            assert at > 2500, f"a pause after {at} bytes"
            t.s.sendall(data[at:at + 100])
            at += 100
            until(lambda: (written() - start) & 4095 == at or not late, "the last bytes not received")
            return data[:at].decode().split("\r\n"), at

        def check_screen(lines):
            t.sync()
            rows, _ = t.screen()
            assert [r.rstrip() for r in rows] == lines[-24:], "lost bytes"

        command = lambda: t.m.memory(0xDE02, 0xDE02)[0]

        def rts():
            c = command()
            t.m.go()
            return c & 0x0C
        assert t.var("flow") == 0 and rts(), "RTS at the start"
        lines, _ = pause(lambda: not rts(), False)
        t.key(0x9A)
        t.key(0x9A)                                     # back to the end: it reads again
        until(rts, "RTS stays off")
        assert not heard(), f"sent with RTS: {got!r}"
        check_screen(lines)

        t.key(0x98)
        t.key(ord("f"))
        shot("menu-flow")
        t.key(13)
        assert t.var("flow") == 1
        lines, n = pause(lambda: b"\x13" in heard())
        assert rts(), "RTS off as well: a 6551 then can't send"
        t.key(0x9A)
        t.key(0x9A)
        until(lambda: heard().endswith(b"\x11"), f"no XON: {got!r}")
        assert set(got[:-1]) == {0x13}, f"{got!r}"
        check_screen(lines)
        print(f"  XOFF with {n - 100} bytes waiting, or a little less")

        lines, _ = pause(lambda: b"\x13" in heard(), key=0x98)      # the setting changed while it waits, in the menu
        got = b""
        t.key(ord("f"))
        until(lambda: heard() == b"\x11", f"no XON as the setting changes: {got!r}")
        assert t.var("flow") == 0
        t.key(13)
        check_screen(lines)

    def quits():
        "Leaving with the modem waiting: it is told to go on"
        t.key(0x98)
        t.m.command(2, struct.pack("<BHHBH", 0, t.lab["xoff"], t.lab["xoff"], 0, 0) + b"\1")
        irxr = t.m.memory(t.lab["irxw"] + 2, t.lab["irxw"] + 2)[0]
        t.m.command(2, struct.pack("<BHHBH", 0, t.lab["rxr"] + 1, t.lab["rxr"] + 1, 0, 0) +
                    bytes([0xE0 | (irxr - 8) & 15]))     # (as if there were 2KB: or it would go on by itself)
        t.m.go()
        t.s.settimeout(0.2)
        try:
            early = t.s.recv(16)
        except (TimeoutError, socket.timeout):
            early = b""
        t.s.settimeout(6)
        assert not early, f"{early!r}"
        t.m.command(2, struct.pack("<BHHBH", 0, 0xFF, 0xFF, 0, 0) + b"q")
        t.m.go()
        assert t.s.recv(16) == b"\x11"

    def forty():
        "40 columns: the cases that make sense there, at that width; and the switch, with text, scrollback and alternate screen"
        t.send(E + "c" + C + "3J" + "".join(f"old {i} " + "." * 60 + "|\r\n" for i in range(40)) + C + "31mred" + C + "7m rev " +
               C + "0;4mul" + C + "m x")
        t.sync()
        before = [g.rstrip() for g in t.screen()[0]]
        lab = t.lab
        t.key(0x9C)
        t.key(ord("x"))
        assert t.var("wide") == 1 and t.var("lastcol") == 39
        assert t.var("how") == 1
        now, cells = t.screen()
        assert [g.rstrip() for g in now] == [b[:40].rstrip() for b in before], "the text after the switch"
        assert [c & 0xF0 for c in cells[23][:12]] == [0] * 3 + [0x30] * 5 + [0xC0] * 2 + [0] * 2, "its attributes"
        assert t.sync() == (24, 13)
        shot("forty")
        t.key(0x99)                                     # lines of 80 columns, looked at in 40
        shot("forty-scrollback")
        t.key(0x9A)
        t.key(0x98)
        shot("forty-menu")
        s, r = t.m.memory(lab["slotmap"], lab["slotmap"] + 24), t.m.memory(0x8000, 0x8EFF)
        sets, font = t.m.memory(0x4000, 0x67FF), t.m.memory(0x3000, 0x3FFF)
        t.m.go()
        got = [r[k * 128:k * 128 + 80:2].decode("cp437") for k in s[9:14]]
        assert all(x in got[y] for y, x in ((0, "Baud rate 19200"), (0, "UTF-8"), (1, "DEL sends DEL"), (1, "echo off"),
                   (2, "Flow RTS"), (2, "Columns 40"), (3, "Quit"), (3, "Get file"), (4, "RETURN"))), got
        for k, line in zip(s[9:14], got):               # and in pixels (reversed)
            for x, ch in enumerate(line.encode("cp437")):
                g = sets[k // 6 * 2048 + k % 6 * 320 + x * 8:][:8]
                assert all(g[y] ^ 255 == font[y * 256 + ch] | font[2048 + y * 256 + ch] for y in range(8)), f"menu: {line!r}"
        t.key(13)
        t.screen()
        t.send(C + "999C")
        assert t.sync() == (24, 40)
        for name, text, rows, cur in (
                ("wrap", "x" * 40 + "y", ["x" * 40, "y"], (2, 2)),
                ("wrap waits", "x" * 40, ["x" * 40], (1, 40)),
                ("no wrap", C + "?7l" + "x" * 45 + "y", ["x" * 39 + "y"], (1, 40)),
                ("tab", "a\tb\t\t\t\t\tc", ["a       b" + " " * 30 + "c"], (1, 40)),
                ("CUP", C + "3;99Hz" + C + "Hy", ["y", "", " " * 39 + "z"], None),
                ("moves", C + "99G" + C + "2D" + C + "5C" + C + "D", [], (1, 39)),
                ("EL right", "abcdef" + C + "1;4H" + C + "K", ["abc"], (1, 4)),
                ("EL left", "abcdef" + C + "1;3H" + C + "1K", ["   def"], (1, 3)),
                ("ECH", "abcdef" + C + "1;2H" + C + "3X", ["a   ef"], (1, 2)),
                ("ECH to the end", "a" * 40 + C + "1;30H" + C + "99X", ["a" * 29], (1, 30)),
                ("ICH", "abcdef" + C + "1;3H" + C + "3@", ["ab   cdef"], (1, 3)),
                ("ICH many", "abcdef" + C + "1;3H" + C + "250@", ["ab"], (1, 3)),
                ("DCH", "abcdef" + C + "1;2H" + C + "2P", ["adef"], (1, 2)),
                ("insert mode", "abc" + C + "1;2H" + C + "4hXY" + C + "4lZ", ["aXYZc"], (1, 5)),
                ("scroll", NUM + "\r\nmore", LINES[1:] + ["more"], (24, 5)),
                ("region", NUM + C + "5;10r" + C + "10;1H\r\nnew", moved(4, 10, LINES[5:10] + ["new"]), (10, 4)),
                ("DECALN", E + "#8", ["E" * 40] * 24, (1, 1)),
                ("line drawing", E + "(0lqk" + E + "(Bq", ["┌─┐q"], (1, 5)),
                ("UTF-8, wide", "a😀b", ["a■■b"], (1, 5)),
                ("reverse screen", "abc" + C + "?5h", ["abc"], (1, 4)),
                ("styles", "a" + C + "1mb" + C + "4mc" + C + "7mdefg" + C + "0mh" + C + "44;33mi j " + C + "mk", ["abcdefghi j k"], None),
                ("erase in a colour", C + "44m" + C + "2J" + C + "3;4H" + C + "41m" + C + "K" + C + "m", [], (3, 4))):
            try:
                case(text, rows, cur)
            except AssertionError as e:
                raise AssertionError(f"{name}: {e}")
        rng = random.Random(a.seed + 1)
        t.send(E + "c")
        for i in range(8):
            t.send(noise(rng, 60), 600)
            t.sync()
            t.screen()
        t.send(E + "c" + C + "3J" + "".join(f"wide {i}\r\n" for i in range(60)) + C + "32mmain" + C + "?1049h" + C + "Halternate")
        t.sync()
        t.key(0x9C)
        t.key(ord("X"))                                 # back to 80, with the main screen put away
        assert t.var("wide") == 0 and t.var("lastcol") == 79
        assert t.var("how") == (0x80 if a.vdc else 0)
        assert t.screen()[0][0].rstrip() == "alternate"
        t.send(C + "?1049l")
        assert t.sync() == (24, 5)
        assert [g.rstrip() for g in t.screen()[0]] == [f"wide {i}" for i in range(37, 60)] + ["main"]
        t.key(0x99)                                     # and lines of 40, looked at in 80
        assert glyphs(range(24)) == [f"wide {i}" for i in range(25, 49)]
        t.key(0x9A)
        for keys, want in ((b"\x9ck", b"\x1bk"), (b"\x9c\x0d", b"\x1b\r")):      # CTRL + <- and another key: ESC and that
            for k in keys:
                t.key(k)
            assert t.reply(want[-1:]) == want

    def scan():
        """The keyboard itself: VICE's simulated device in port 1 is on the same lines (0: pressed). It only has five of
        the eight, so the others are held down meanwhile: SHIFT and C= too, and Q first."""
        t.send(E + "c")
        t.sync()

        def press(low):
            t.m.command(0xA2, struct.pack("<HH", 0, 0xFF ^ low))
            t.m.go()
            b, end = b"", time.time() + 0.1
            while time.time() < end:
                try:
                    b += t.s.recv(65536)
                except OSError:
                    pass
            return b

        name = b"JoyPort1Device"
        device = lambda n: t.m.command(0x52, bytes([1, len(name)]) + name + b"\4" + struct.pack("<I", n))
        device(37)
        t.s.settimeout(0.02)
        try:
            press(0)
            for low, want in ((1, b"1"), (2, E.encode()), (16, b" ")):
                got = press(low)
                assert got[-1:] == want and len(got) > 3, f"line {low}, and repeating: {got[:20]!r}"
                press(0)
                assert not press(0), f"line {low}: still repeating"
            assert not press(2 | 4), "CTRL + <-: sent"          # (it waits for the next key)
            press(0)
            assert press(1)[:2] == b"\x1b1", "CTRL + <-, then 1"
            press(0)
        finally:
            device(0)
            t.m.go()
            t.s.settimeout(6)

    cases = [(n, lambda s=s, r=r, c=c: case(s, r, c)) for n, s, r, c in CASES]
    cases += [("answers", answers), ("scrollback", scrollback), ("random", random_),
              ("stream", lambda: stream(False)), ("stream in colour", lambda: stream(True)), ("steady", steady), ("scan", scan),
              ("viewing", viewing), ("settings", settings), ("sending", sending), ("40 columns", forty), ("flow control", flow),
              ("quit", quits)]
    if a.vdc:                                           # (the C64 screen's timing)
        cases = [c for c in cases if c[0] != "steady"]
    cases = [c for c in cases if not a.only or a.only in c[0]]
    if a.part:
        part, parts = map(int, a.part.split("/"))
        head = len(CASES) if not a.only else 0          # the short ones shared out, the long ones too
        cases = cases[:head][part - 1::parts] + cases[head:][part - 1::parts]
    try:
        for name, f in cases:
            check(name, f)
    finally:
        t.close()
    print(f"{len(cases) - bad} of {len(cases)} right (REU {a.reu}KB)")
    sys.exit(bad > 0)


if __name__ == "__main__":
    main()
