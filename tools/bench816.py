#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The 65816's true speed in turbo, by code pattern: 16 bit arithmetic, register loops, branches in and across pages,
bank 0 and SuperRAM, MVN/MVP, REP/SEP.

  tools/bench816.py --check                          no C64: build the program, run it on the full core on this computer
  tools/bench816.py ELF [--speeds 20,max] [--runs 5] [--w80 keep|on|off] [--names]

ELF is the firmware on the board (its symbols). The C64 must be at BASIC's READY. with the virtual 65816; needs OpenOCD
on the debug probe. It saves the speed option and reboots the C64 for each speed: set it back after.

The speed is passes * cycles a pass / time: the passes counted by the program (16 bit, at $02A8), the cycles from the
full core on this computer, the time from the Pico's us timer. Not the speed meter: that counts the SuperCPU's waits for
its bus as cycles, so it reads high for code that writes. Nothing on the screen changes while it runs.

Stores: by default a SuperCPU copies those to RAM ($0200-$FFFF) to the C64, at the bus's speed (~1 a us), so the
program selects BASIC optimisation ($D076: only $0400-$07FF are copied) but for the patterns marked 'copied to the C64'.
"""
import argparse, os, re, statistics, subprocess, sys, tempfile, time
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
SEL, COUNT, BASE, START, EXIT, LOOPS = 0x02A7, 0x02A8, 0x0A00, 0x0840, 0xFF, 0x9100   # LOOPS: counts a pattern's body
DP, DATA, OUT = 0x9200, 0x9300, 0x9400                                              # bank 0, off the screen
lo = lambda v: v & 255
hi = lambda v: v >> 8 & 255
w = lambda v: [lo(v), hi(v)]
def lda(v): return [0xA9] + w(v)
def ldx(v): return [0xA2] + w(v)
def ldy(v): return [0xA0] + w(v)
def dbr(b): return [0xF4, b, b, 0xAB, 0xAB]                    # PEA, PLB PLB
def ptr(at, v24): return lda(v24 & 0xFFFF) + [0x85, at] + lda(v24 >> 16) + [0x85, at + 2]   # a long pointer in the DP
def mvn(src, sb, dst, db, n, op=0x54): return lda(n - 1) + ldx(src) + ldy(dst) + [op, db, sb]
def crosspage(at):   # DEX in a page's last byte, BNE to it from the next page
    x = ldx(200) + [0x4C, 0, 0]
    pad = (0xFF - lo(at + len(x))) % 256
    d = at + len(x) + pad
    return x[:-2] + w(d) + [0xEA] * pad + [0xCA, 0xD0, 0xFD]
def sub(far):        # 40 JSRs to an RTS in this page's rest, or that many pages on
    def f(at):
        r = (at + 123 + 0x100 * far) & 0xFF00 if far else at + 123
        return [0x20, lo(r), hi(r)] * 40 + ([0x4C] + w(r + 1)) + [0xEA] * (r - at - 123) + [0x60]
    return f
LOOPCODE = ldx(40) + [0x69, 0x34, 0x12] * 30 + [0xCA, 0xD0, 0xA3] + [0x6B]          # LDX #; ADC # * 30, DEX, BNE; RTL
M8, M16, X8, X16 = [0xE2, 0x20], [0xC2, 0x20], [0xE2, 0x10], [0xC2, 0x10]
# (group, name, before, body (bytes, or f(its address)), after, the body's cycles about, flags) A X Y 16 bit at each end.
P = [
 ('arithmetic', 'ADC #',                    [], [0x69, 0x34, 0x12] * 60, [], 180, ''),
 ('arithmetic', 'LDA CMP AND ORA #',        [], [0xA9, 1, 2, 0xC9, 3, 4, 0x29, 5, 6, 0x09, 7, 8] * 15, [], 180, ''),
 ('arithmetic', 'ADC #, 8 bit A',           [], M8 + [0x69, 0x35] * 80 + M16, [], 166, ''),
 ('arithmetic', 'INC ASL ROR A',            [], [0x1A, 0x0A, 0x6A] * 40, [], 240, ''),
 ('registers', 'INX TAY CLC XBA',           [], [0xE8, 0xA8, 0x18, 0xEB] * 25, [], 225, ''),
 ('registers', 'LDX #, DEX BNE',            [], ldx(200) + [0xCA, 0xD0, 0xFD], [], 1000, ''),
 ('branches', 'BRA to the next',            [], [0x80, 0x00] * 50, [], 150, ''),
 ('branches', 'DEX BNE across pages',       [], crosspage, [], 1100, ''),
 ('branches', 'JSR RTS in the page',        [], sub(0), [], 480, 'page'),
 ('branches', 'JSR RTS to the next page',   [], sub(1), [], 490, ''),
 ('branches', 'JSR RTS to two pages on',    [], sub(2), [], 490, ''),
 ('bank 0', 'LDA dp, ADC dp',               [], [0xA5, 0x40, 0x65, 0x42] * 30, [], 240, ''),
 ('bank 0', 'LDA abs, ADC abs',             [], ([0xAD] + w(DATA) + [0x6D] + w(DATA + 2)) * 25, [], 250, ''),
 ('bank 0', 'LDA abs,X (dp),Y [dp],Y',      ptr(0x10, DATA) + ldx(4) + ldy(6), ([0xBD] + w(DATA) + [0xB1, 0x10, 0xB7, 0x10]) * 15, [], 300, ''),
 ('bank 0', 'LDA abs, STA abs',             [], ([0xAD] + w(DATA) + [0x8D] + w(OUT)) * 25, [], 250, ''),
 ('bank 0', 'the same, 8 bit A',            [], M8 + ([0xAD] + w(DATA) + [0x8D] + w(OUT)) * 25 + M16, [], 206, ''),
 ('bank 0', 'INC dp, INC abs',              [], ([0xE6, 0x44, 0xEE] + w(OUT)) * 25, [], 375, ''),
 ('bank 0', 'PHA PLA',                      [], [0x48, 0x68] * 50, [], 450, ''),
 ('bank 0', 'copy: LDA,X STA,X INX INX CPX BCC', [], ldx(0) + [0xBD] + w(DATA) + [0x9D] + w(OUT) + [0xE8, 0xE8, 0xE0, 200, 0, 0x90, 0xF3], [], 2200, ''),
 ('bank 0', 'STA abs, copied to the C64',   [], ([0xAD] + w(DATA) + [0x8D] + w(OUT)) * 10, [], 100, 'mirror'),
 ('SuperRAM', 'LDA abs, ADC abs (DBR 2)',   dbr(2), ([0xAD] + w(DATA) + [0x6D] + w(DATA + 2)) * 25, dbr(0), 250, ''),
 ('SuperRAM', 'LDA abs, STA abs (DBR 2)',   dbr(2), ([0xAD] + w(DATA) + [0x8D] + w(OUT)) * 25, dbr(0), 250, ''),
 ('SuperRAM', 'LDA long, STA long',         [], ([0xAF] + w(DATA) + [2, 0x8F] + w(OUT) + [2]) * 20, [], 240, ''),
 ('SuperRAM', 'LDA [dp],Y through 32KB',    ptr(0x10, 0x020000) + ldy(0), [0xB7, 0x10, 0xC8, 0xC8] * 30 + [0x98, 0x29, 0xFF, 0x7F, 0xA8], [], 330, ''),
 ('SuperRAM', 'code in it: ADC #, DEX BNE', mvn(0, 0, 0x1000, 2, len(LOOPCODE)) + dbr(0), [0x22, 0x00, 0x10, 0x02], [], 3800, 'loopcode'),
 ('SuperRAM', 'JSL to it and RTL',          mvn(0, 0, 0x1000, 2, len(LOOPCODE)) + dbr(0), [0x22, 0x60, 0x10, 0x02] * 20, [], 280, 'loopcode'),
 ('block moves', 'MVN bank 0',              [], mvn(DATA, 0, OUT, 0, 200), [], 1410, ''),
 ('block moves', 'MVP bank 0',              [], mvn(DATA + 199, 0, OUT + 199, 0, 200, 0x44), [], 1410, ''),
 ('block moves', 'MVN SuperRAM to SuperRAM', [], mvn(0x1000, 2, 0x4000, 3, 1000) + dbr(0), [], 7022, ''),
 ('block moves', 'MVN bank 0 to SuperRAM',  [], mvn(DATA, 0, 0x4000, 3, 200) + dbr(0), [], 1422, ''),   # (MVN leaves DBR 3)
 ('mixed widths', 'SEP LDA # REP LDA #',    [], (M8 + [0xA9, 1] + M16 + lda(0x1234)) * 20, [], 220, ''),
 ('mixed widths', 'byte to word: LDA ,X AND STA', ldx(3), (M8 + [0xBD] + w(DATA) + M16 + [0x29, 0xFF, 0x00, 0x0A, 0x85, 0x46]) * 12, [], 250, ''),
 ('mixed widths', 'SEP #$30 LDX LDY REP #$30', [], ([0xE2, 0x30, 0xA2, 1, 0xA0, 2, 0xC2, 0x30] + lda(9)) * 20, [], 260, ''),
]
NAMES = ['%s: %s' % (g, n) for g, n, *_ in P]

def program():
    """The bytes from $0801 on, and the end address."""
    m = bytearray(BASE - 0x0801)
    def at(a, b): m[a - 0x0801:a - 0x0801 + len(b)] = bytes(b)
    at(0x0801, [0x0B, 0x08, 0x0A, 0, 0x9E] + list(b'2112') + [0, 0, 0])                       # 10 SYS2112
    mirror = lambda reg: [0x8D, 0x7E, 0xD0, 0x8D] + w(reg) + [0x8D, 0x7F, 0xD0]               # $D07E/F: registers on, off
    disp = START + 9                                                                         # the dispatcher
    tab = 0x0900
    leave = 0x08C0
    at(START, mirror(0xD076))
    at(disp, [0xAD] + w(SEL) + [0xC9, EXIT, 0xD0, 3, 0x4C] + w(leave) + [0x0A, 0xAA, 0xBD] + w(tab) + [0x85, 0xFC, 0xBD] + w(tab + 1) + [0x85, 0xFD, 0x6C, 0xFC, 0x00])
    at(leave, mirror(0xD077) + [0x60])
    out = bytearray()
    for i, (g, n, pre, body, post, cyc, fl) in enumerate(P):
        while (BASE + len(out)) & 255: out.append(0xEA)
        a = BASE + len(out)
        at(tab + 2 * i, w(a))
        b = [0x78, 0x18, 0xFB, 0xC2, 0x30] + lda(DP) + [0x5B]                                 # SEI, native, 16 bit, TCD
        if fl == 'loopcode': pre = pre[:4] + w(0) + pre[6:]
        if fl == 'mirror': b += M8 + mirror(0xD077) + M16
        fix = len(b)
        b += pre
        b += lda(max(1, round(7000 / cyc))) + [0x8D] + w(LOOPS)
        if fl == 'page': b += [0x4C] + w((a + len(b) + 3 + 255) & 0xFF00); b += [0xEA] * (-(a + len(b)) & 255)
        top = a + len(b)
        b += body(top) if callable(body) else body
        # (DBR 2: the count is in SuperRAM too)
        b += [0xCE] + w(LOOPS) + [0xF0, 3, 0x4C] + w(top)
        b += post
        if fl == 'mirror': b += M8 + mirror(0xD076) + M16
        b += lda(0) + [0x5B, 0xEE] + w(COUNT) + [0xE2, 0x30, 0x38, 0xFB, 0x58, 0x4C] + w(disp)
        if fl == 'loopcode':
            src = a + len(b); k = fix + 3
            assert b[k] == 0xA2; b[k + 1:k + 3] = w(src); b += LOOPCODE
        out += bytes(b)
    end = BASE + len(out)
    assert end < 0x8000, hex(end)
    return bytes(m) + bytes(out), end, disp

def check(prog):
    """Cycles a pass of each pattern, from the full core on this computer."""
    d = tempfile.mkdtemp()
    open(d + '/prog', 'wb').write(prog)
    subprocess.run(['cc', '-O2', '-w', '-o', d + '/host', HERE + '/bench816_host.c'], check=True)
    r = subprocess.run([d + '/host', d + '/prog', '0x801', hex(START), hex(SEL), hex(COUNT), str(len(P))], capture_output=True, text=True)
    L = [x.split() for x in r.stdout.splitlines()]
    if r.returncode or len(L) != len(P): sys.exit('the program is wrong: ' + r.stdout[-300:] + r.stderr)
    return [int(x[1]) for x in L], [int(x[2]) for x in L]

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('elf', nargs='?')
    ap.add_argument('--check', action='store_true')
    ap.add_argument('--speeds', default='20,max')
    ap.add_argument('--runs', type=int, default=5)
    ap.add_argument('--w80', choices=['keep', 'on', 'off'], default='keep')
    ap.add_argument('--port', help="the console's serial port (default: the debug probe's)")
    ap.add_argument('--out', help='append the results to this file (tab separated)')
    a = ap.parse_args()
    prog, end, disp = program()
    cyc, native = check(prog)
    if a.check or not a.elf:
        for n, c, k in zip(NAMES, cyc, native): print('%-50s %6d cycles a pass, %5.1f%% native' % (n, c, 100 * k / c))
        print('ends at $%04X' % end)
        return
    import c64term as c
    sy = {l.split()[-1]: int(l.split()[0], 16) for l in subprocess.run(['arm-none-eabi-nm', a.elf], capture_output=True, text=True).stdout.splitlines() if len(l.split()) == 3}
    ram, TIMER = sy['ram'], 0x400b0028
    def ocd(cmd, t=30):   # the probe's telnet port now and then refuses a new connection: again
        for _ in range(5):
            r = c.openocd(cmd, t)
            if r and 'Connection' not in str(r): return str(r)
            time.sleep(.5)
        sys.exit('OpenOCD: ' + str(r))
    def sel(v): ocd('mwb 0x%x %d' % (ram + SEL, v))
    def runs(k, ms=150):
        """k periods: (passes, us) each, and the 80 column lines skipped or late in all."""
        word = (ram + COUNT) & ~3
        A = [word, TIMER, sy['_ZL7w80Late'], sy['w80TooLate']]
        f = 'foreach x {%s} {lappend r [read_memory $x 32 1]}; ' % ' '.join('0x%x' % x for x in A)
        o = ocd('set r {}; ' + ('sleep %d; ' % ms).join([f] * (k + 1)) + 'join $r " "')
        v = [int(x, 0) for x in re.findall(r'0x[0-9a-fA-F]+|\b\d+\b', o.split('join')[-1].split('\n')[1])]
        assert len(v) == 4 * (k + 1), o[-300:]
        s = 8 * ((ram + COUNT) & 3)
        assert s <= 16
        q = [v[i * 4:i * 4 + 4] for i in range(k + 1)]
        per = [(((y[0] >> s) - (x[0] >> s)) & 0xFFFF, (y[1] - x[1]) & 0xFFFFFFFF) for x, y in zip(q, q[1:])]
        return per, sum((q[-1][j] - q[0][j]) & 0xFFFFFFFF for j in (2, 3))
    a.port = a.port or next(iter(sorted(c.probe_ports())), None) or sys.exit('No debug probe serial port: give --port')
    c.console_ports = lambda: [a.port]
    con = c.Console(c.find_port())
    if a.w80 != 'keep': c.option(con, 'w80 ' + a.w80)
    f = tempfile.mkdtemp() + '/bench.bin'
    open(f, 'wb').write(prog)
    for sp in a.speeds.split(','):
        for o in ('boot 65816', 'speed ' + sp, 'turbo off'): c.option(con, o)
        c.option(con, 'save'); time.sleep(4.5)
        con = c.wait_ready(30.0)[0]
        w80 = int(ocd('mdw 0x%x' % sy['w80TurboRate']).split(': ')[1].split()[0], 16)
        sel(0); ocd('load_image %s 0x%x bin' % (f, ram + 0x801))
        c.type_lines(con, ['SYS%d' % START], 0.3); c.os.close(con.fd); time.sleep(.6)
        print('--- speed %s, %s columns: true MHz, median (lowest-highest) of %d; needs 20' % (sp, 80 if w80 else 40, a.runs))
        for i, n in enumerate(NAMES):
            sel(i); time.sleep(.1)
            per, late = runs(a.runs)
            if not all(p for p, _ in per): sel(EXIT); sys.exit('NOT RUNNING at ' + n)
            m = sorted(p * cyc[i] / us for p, us in per)
            med = statistics.median(m)
            print('%-50s %6.2f (%.2f-%.2f)%s%s' % (n, med, m[0], m[-1], '' if med >= 19.8 or 'C64' in n else '   BELOW 20', '   %d lines late' % late if late else ''), flush=True)
            if a.out: open(a.out, 'a').write('\t'.join([sp, '80' if w80 else '40', n] + ['%.3f' % x for x in m] + [str(late)]) + '\n')
        sel(EXIT); time.sleep(.4)
        con = c.Console(c.find_port())
    c.os.close(con.fd)
if __name__ == '__main__': main()
