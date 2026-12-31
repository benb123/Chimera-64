#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""ESC T on the board: Chimera-VT in place of BASIC and back, from the 80 and the 40 columns, the width changed there or not.

  esctest.py [PORT]        the C64 at READY, the 80 columns on and showing; PORT the console (default: c64term's)

Each time: the RAM as it was (the cursor's cell may differ), the jiffy clock runs, BASIC takes a line. terminal/build.sh first,
as in the firmware on the board: its labels are used. It types by the KERNAL's keyboard buffer, and in Chimera-VT over its KEYS.
"""
import os, re, sys, time
H = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, H)
import c64term, c64test  # noqa: E402
VT = os.path.join(H, "../terminal/")
lab = {p[2][1:]: int(p[1], 16) for p in (line.split() for line in open(VT + "chimera-vt.lbl"))}
ESCW = int(re.search(r"K_ESCW\s*=\s*\$(\w+)", open(VT + "chimera-vt.inc").read())[1], 16)
con = c64term.Console(sys.argv[1] if len(sys.argv) > 1 else c64term.find_port())
bad = 0


def mem(a, e):
    if e - a >= 0x800:
        return mem(a, a + 0x7FF) + mem(a + 0x800, e)
    out, b, t = {}, "", time.time()
    con.read(0.05)
    con.send("!mem %04X %04X\n" % (a, e))
    while time.time() - t < 4:
        b += con.read(0.12)
        for m in re.finditer(r"^\W*([0-9A-F]{4}):?((?: +[0-9A-F]{2})+)", b, re.M):
            for i, x in enumerate(m[2].split()):
                out[int(m[1], 16) + i] = int(x, 16)
        if all(i in out for i in range(a, e + 1)):
            return bytes(out[i] for i in range(a, e + 1))
    sys.exit("!mem: " + repr(b[:200]))


def poke(a, b):
    # One character at a time: the console drops some while the board prints, and a mangled address writes anywhere in the RAM.
    con.read(0.05)
    for ch in "!load %04X %s\n" % (a, bytes(b).hex()):
        con.send(ch)
        time.sleep(0.003)
    time.sleep(0.03)


def typed(b):
    poke(0x277, b)
    poke(0xC6, [len(b)])


def vtkeys(*ks):                                # (KEYS becomes LDA $FF: LDX #0: STX $FF: RTS)
    poke(lab["keys"], [0xA5, 0xFF, 0xA2, 0, 0x86, 0xFF, 0x60])
    for k in ks:
        poke(0xFF, [k])
        time.sleep(0.7)


def screen(w80):
    if not w80:
        return [bytes(x & 127 if x & 127 > 31 else (x & 127) + 64 for x in mem(0x400 + 40 * r, 0x427 + 40 * r)).decode().rstrip()
                for r in range(25)]
    con.read(0.05)
    con.send("!w80 screen\n")
    return [s[3:].rstrip() for s in con.read(3, until="OK w80 screen").splitlines() if re.match(r"^[ \d]\d\|", s)]


def check(what, ok):
    global bad
    bad += not ok
    print("PASS" if ok else "FAIL", what, flush=True)


RAM = [(0x200, 0x276), (0x300, 0x3FF), (0x400, 0x7E7), (0x800, 0x1FFF), (0x8000, 0x9FFF), (0xC000, 0xCFFF)]
for name, w80, turn in (("80 columns", 1, 0), ("80, Chimera-VT to 40", 1, 1), ("40 columns", 0, 0), ("40, Chimera-VT to 80 or 40", 0, 1)):
    if not w80 and not turn:
        typed(b"\x1bX")
        time.sleep(1)
    was = [mem(a, e) for a, e in RAM]
    before = c64test.w80_counts(con)
    typed(b"\x1bT")
    time.sleep(2.5)
    check(name + ": Chimera-VT", mem(lab["swapped"], lab["swapped"])[0] == 1)
    if w80:
        print("     line jobs meanwhile:", c64test.w80_check(before, c64test.w80_counts(con))[1].split("(")[0])
    if turn:
        vtkeys(ESCW, ord("x"))
        time.sleep(1)
    vtkeys(ESCW, ord("t"))
    time.sleep(2)
    now = [mem(a, e) for a, e in RAM]
    diff = [hex(r[0] + i) for r, x, y in zip(RAM, was, now) for i in range(len(x)) if x[i] != y[i]]
    check(f"{name}: the RAM as it was {diff[:8]}", len(diff) < 3)
    t = mem(0xA0, 0xA2)
    time.sleep(0.4)
    check(name + ": the jiffy clock runs", mem(0xA0, 0xA2) != t)
    c64term.type_lines(con, ["PRINT 6*7"], 0.4)
    check(name + ": BASIC takes a line", " 42" in screen(w80))
typed(b"\x1bX")
sys.exit(bad and f"{bad} failed")
