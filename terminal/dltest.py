#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests the downloads (download.s) in VICE: this is the modem, an ESP-HushWiFi to look at, and drive 8 has a disk image.

  python3 dltest.py [--reu 512] [--ntsc] [--vdc] [--forty] [--only NAME] [--shot DIR]

It runs at the C64's own speed, so that XOFF is as late as from a real modem. The files on the disk are compared at the end.
"""
import argparse
import os
import random
import re
import select
import struct
import subprocess
import sys
import tempfile
import threading
import time

from test import Term, C, E

SIZE = 1920                                             # bytes a second
RNG = random.Random(5)
noise = lambda n: bytes(RNG.randrange(256) for _ in range(n))


class Modem(threading.Thread):
    "ESP-HushWiFi's side: commands, AT$GET, +++ and Control-S and Q"

    def __init__(self, s, files):
        super().__init__(daemon=True)
        self.s, self.files = s, files
        self.flow = self.paused = self.online = self.end = False
        self.hush = self.alive = self.pauses = True
        self.line, self.out, self.typed = b"", b"", 0
        self.fetching = False
        self.log, self.stops, self.late = [], 0, 0
        self.lock = threading.Lock()

    def say(self, b):
        self.out += b

    def run(self):
        at, plus = time.time(), 0
        while not self.end:
            r, _, _ = select.select([self.s], [], [], 0.005)
            now = time.time()
            if r:
                try:
                    d = self.s.recv(256)
                except OSError:
                    return
                if not d:
                    return
                for c in d:
                    self.byte(c, now)
            if self.typed == 3 and now - self.last > 1 and self.online:
                self.typed, self.online = 0, False
                self.held = True
                self.say(b"\r\nOK\r\n")
            n = int((now - at) * SIZE)
            if n:
                at += n / SIZE
                if self.out and not self.paused:
                    self.s.sendall(self.out[:n])
                    self.out = self.out[n:]
                    if not self.out:
                        self.fetching = False

    last, held = 0, False

    def byte(self, c, now):
        if self.flow and c in (17, 19):
            if c == 19 and self.pauses:
                self.stops += not self.paused
                if self.out and not self.paused:        # what was on its way
                    self.s.sendall(self.out[:16])
                    self.out = self.out[16:]
                    self.fetching = self.fetching and bool(self.out)
                self.paused = True
            elif c == 17:
                self.paused = False
            return
        if not self.alive:
            return
        if self.online:
            quiet = now - self.last > 1
            self.last = now
            self.typed = self.typed + 1 if c == 43 and (self.typed or quiet) else 0
            return
        if self.fetching:
            if c == 3:
                self.out, self.fetching = b"\r\nNO CARRIER\r\n", False
                self.log.append("^C")
            return
        if c == 13:
            line, self.line = self.line.decode("latin1"), b""
            self.say(b"\r")
            self.log.append(line)
            self.command(line)
        elif c >= 32:
            self.line += bytes([c])
            self.say(bytes([c]))

    def command(self, line):
        up = line.upper()
        if up == "ATO" and self.held:
            self.say(b"\r\nCONNECT 19200\r\n")
            self.online = True
        elif self.hush and up.startswith("AT$FLOW="):
            self.flow = up[-1] == "1"
            self.say(b"\r\nOK\r\n")
        elif self.hush and up.startswith("AT$GET="):
            self.say(self.files.get(line[7:], b"\r\nHTTP 404\r\n\r\nERROR\r\n"))
            self.fetching = True
        elif up == "AT":
            self.say(b"\r\nOK\r\n")
        elif up:
            self.say(b"\r\nERROR\r\n")


def web(data, sized=True, cut=None):
    "What AT$GET answers"
    head = f"\r\nHTTP 200, {len(data)} bytes" if sized else "\r\nHTTP 200"
    return head.encode() + b"\r\n\r\nCONNECT 19200\r\n" + (data if cut is None else data[:cut]) + \
        (b"\r\nOK\r\n" if cut is None else b"\r\nNO CARRIER\r\n")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--reu", type=int, default=0)
    p.add_argument("--ntsc", action="store_true")
    p.add_argument("--vdc", action="store_true")
    p.add_argument("--forty", action="store_true", help="in 40 columns")
    p.add_argument("--only")
    p.add_argument("--set", default="files", help="files, odd or full")
    p.add_argument("--debug", action="store_true")
    p.add_argument("--part", help="1/2: the first half of the set")
    p.add_argument("--shot")
    a = p.parse_args()
    tmp = tempfile.mkdtemp()
    d64 = os.path.join(tmp, "t.d64")
    import glob
    import shutil
    c1541 = shutil.which("c1541") or next(iter(glob.glob("/Applications/vice*/bin/c1541")), "c1541")
    disk = lambda *x: subprocess.run([c1541, *x], capture_output=True, text=True, cwd=tmp)
    disk("-format", "test,01", "d64", d64)
    open(tmp + "/old", "wb").write(noise(300))
    disk("-attach", d64, "-write", "old", "old")
    if a.set == "full":
        open(tmp + "/big", "wb").write(noise(254 * 645))
        disk("-attach", d64, "-write", "big", "big")

    marks = noise(500) + b"\r\nOK\r\n" + noise(300) + b"\r\nNO CARRIER\r\n" + noise(100)
    text = b"".join(b"line %d of a text file\r\n" % i for i in range(60))
    # name, the address, what the modem answers, the file's name typed (None: as offered), drive, the message, and what is on the disk
    H = "https://example.com/"
    sets = {
        "files": [
            ("small", H + "small.txt", web(text), None, None, "Saved", ("small.txt", text)),
            ("3 blocks", H + "a/b.bin?x=/1", web(d := noise(762)), None, None, "Saved", ("b.bin", d)),
            ("chunks", H + "chunks", web(d := noise(8000)), "big one", None, "Saved", ("big one", d)),
            ("no size", H + "nosize", web(d := noise(3100), False), None, None, "Saved", ("nosize", d)),
            ("marks inside", H + "marks", web(marks), None, None, "Saved", ("marks", marks)),
            ("no name", H, web(text), None, None, "Saved", ("index.html", text)),
            ("sequential", H + "s", web(text), "notes,s", None, "Saved", ("notes,s", text)),
            ("empty", H + "empty", web(b""), None, None, "Saved", ("empty", b"")),
            ("XOFF at the end", H + "edge", web(d := noise(3072 + 8)), None, None, "Saved", ("edge", d)),
        ],
        "odd": [
            ("cut off", H + "cut", web(noise(9000), cut=4000), None, None, "Cut off", ("cut", None)),
            ("404", H + "none", None, None, None, "Not fetched:|HTTP 404", ("none", None)),
            ("exists", H + "old", web(text), None, None, "The drive says:|63, FILE EXISTS", ("old", open(tmp + "/old", "rb").read())),
            ("no drive", H + "x", web(text), None, "9", "The drive says:|(no answer)", ("x", None)),
            ("stopped", H + "stop", web(noise(9000)), None, None, "Stopped", ("stop", None)),
            ("stopped early", H + "x", web(text), None, None, "Stopped", ("x", None)),
            ("connection open", H + "x", web(text), None, None, "First hang up", ("x", None)),
            ("another modem", H + "x", web(text), None, None, "This needs an ESP-HushWiFi", ("x", None)),
            ("no answer", H + "x", web(text), None, None, "The modem does not answer", ("x", None)),
            ("then a good one", H + "good", web(d := noise(1000)), None, None, "Saved", ("good", d)),
        ],
        "full": [("disk full", H + "full", web(noise(9000)), None, None, "The drive says:|72, DISK FULL", ("full", None))],
    }
    cases = [c for c in sets[a.set] if not a.only or a.only in c[0]]
    if a.part:
        part, parts = map(int, a.part.split("/"))
        cases = cases[part - 1::parts]
    files = {c[1]: c[2] for c in cases if c[2] is not None}
    t = Term(a.reu, warp=False, ntsc=a.ntsc, vdc=a.vdc, more=["-8", d64], limit=300)
    bad = 0

    def poke(at, b):
        t.m.command(2, struct.pack("<BHHBH", 0, at, at + len(b) - 1, 0, 0) + b)

    def text_():
        d = t.m.memory(t.lab["lb"], t.lab["lb"] + 79)
        t.m.go()
        return d.split(b"\0")[0].decode("latin1")

    def box():
        "The box's rows, from their records"
        s = t.m.memory(t.lab["slotmap"], t.lab["slotmap"] + 24)
        r = t.m.memory(0x8000, 0x8EFF)
        wide = t.m.memory(t.lab["wide"], t.lab["wide"])[0]
        t.m.go()
        rows = [r[k * 128:k * 128 + 80] for k in s[9:14]]
        return [(x[::2] if wide else x).decode("cp437").strip(" ═") for x in rows]

    modem = None
    try:
        t.send(E + "c" + C + "3J")
        for i in range(120):
            t.s.sendall(f"\x1b[3{i % 7 + 1}mold {i}\r\n".encode())
            if i % 30 == 29:
                t.sync()
        t.sync()
        if a.forty:
            t.key(0x9C)
            t.key(ord("x"))
            t.sync()
        for n, (name, url, _, typed, drive, want, _) in enumerate(cases):
            before = t.screen()
            cur = t.sync()
            hist = t.var("hcount", 2)
            modem = Modem(t.s, files)
            modem.online = name == "connection open"
            modem.hush = name != "another modem"
            modem.alive = name != "no answer"
            modem.flow = False
            modem.start()
            began = time.time()
            t.key(0x98)
            t.key(ord("g"))
            for _ in range(3):
                if t.var("menuon") == 2:
                    break
                time.sleep(0.1)
            assert t.var("menuon") == 2, "no box"
            if n == 0:                                  # typed, with a slip
                t.key(0x9B)
                for k in url[:12] + "zz":
                    t.key(ord(k))
                t.key(0x7F)
                t.key(0x7F)
                got = t.var("flen")
                assert got == 12, f"{got} characters typed"
            poke(t.lab["url"], url.encode())
            poke(t.lab["flen"], bytes([len(url)]))
            poke(t.lab["named"], b"\0")
            t.m.go()
            t.key(13)
            if typed:
                t.key(0x9B)
                for k in typed:
                    t.key(ord(k))
            if a.shot and n == 0:
                t.picture(f"{a.shot}/dl-box.png")
            t.key(13)
            t.key(0x9B)
            for k in drive or "8":
                t.key(ord(k))
            t.key(13)
            shot = False
            if name == "stopped early":
                time.sleep(1)
                t.key(9)
            while time.time() - began < 110:
                time.sleep(0.1)
                f = t.var("fld")
                if t.var("menuon") == 3 and f == 3 or a.debug and time.time() - began > 25:
                    break
                got = t.var("got", 3)
                if got and name == "stopped":
                    time.sleep(0.5)
                    for _ in range(8):                  # (not read while it writes)
                        try:
                            t.key(9)
                            break
                        except AssertionError:
                            pass
                    name = "stopped."
                if a.shot and got and not shot:
                    shot = True
                    t.picture(f"{a.shot}/dl-{name.replace(' ', '-')}.png")
            if a.debug:
                print({k: t.var(k, n) for k, n in dict(left=3, got=3, sized=1, av=2, fn=2, quiet=2, tmr=2, rxr=2).items()})
                w = t.var("irxw", 3) >> 8
                r = t.var("rxr", 2)
                print(hex(r), hex(w), t.m.memory(0xE000, 0xE040), t.m.memory(max(0xE000, w - 32), w), t.var("reason", 30).to_bytes(30, "little"))
                t.m.go()
            time.sleep(0.5)
            took = time.time() - began
            b = box()
            if a.shot:
                t.picture(f"{a.shot}/dl-{name.replace(' ', '-').strip('.')}-end.png")
            ok = all(w in b[1 + i] for i, w in enumerate(want.split("|")))
            left = t.var("menuon"), t.var("flow"), t.var("xoff"), t.var("isopen"), t.var("pshows")
            t.key(13)
            time.sleep(0.3)
            modem.end = True
            modem.join()
            t.s.settimeout(6)
            why = [] if ok else [f"{b}, not {want!r}"]
            if left != (3, 0, 0, 0, 0):
                why.append(f"menuon, flow, xoff, isopen, plain are {left}")
            if modem.flow:
                why.append("the modem was left with flow control")
            if modem.paused and modem.pauses:
                why.append("the modem was left waiting")
            if name == "connection open" and not modem.online:
                why.append("not back in the connection")
            try:                                        # what the commands left on the screen comes on the old text
                t.screen()
                t.sync()
            except AssertionError as e:
                why.append(f"the screen: {e}")
            except OSError:
                why.append("Chimera-VT doesn't answer any more")
            print(f"{'FAIL' if why else 'ok  '} {name}: {b[1]} {b[2]} ({took:.0f}s, {modem.stops} pauses) {'; '.join(why)}", flush=True)
            if why:
                print("    ", modem.log)
            bad += bool(why)
        if not a.reu:                                   # the scrollback is still there
            back = 40
            head = t.var("hhead", 2)
            most = 80 if a.vdc else 96
            assert t.var("hmax", 2) == most
            for back in range(1, most):
                at = (0x9800 if a.vdc else 0x9000) + (head - back) % most * 128
                g = t.m.memory(at, at + 79).decode("cp437").rstrip()
                if back == 1:
                    lines = []
                lines.append(g)
            t.m.go()
            olds = [int(m[1]) for g in lines for m in [re.match(r"old (\d+)$", g)] if m]
            if olds != list(range(olds[0], olds[0] - len(olds), -1)) if olds else True:
                bad += 1
                print("FAIL the scrollback:", lines)
    finally:
        t.close()
    for name, *_, (file, data) in cases:
        out = os.path.join(tmp, "out")
        if os.path.exists(out):
            os.remove(out)
        disk("-attach", d64, "-read", file, "out")
        got = open(out, "rb").read() if os.path.exists(out) else None
        if got != data and not (data == b"" and got == b"\r"):    # (an empty file has one byte, from the drive)
            bad += 1
            print(f"FAIL {name}: on the disk {None if got is None else len(got)} bytes, not {None if data is None else len(data)}")
    print("\n".join(disk("-attach", d64, "-list").stdout.splitlines()[-14:]))
    v = [l for l in disk("-attach", d64, "-validate", "-list").stdout.splitlines() if "free" in l]
    print("after validating:", *v)
    print(f"{a.set}: {'all right' if not bad else str(bad) + ' wrong'}")
    sys.exit(bad > 0)


if __name__ == "__main__":
    main()
