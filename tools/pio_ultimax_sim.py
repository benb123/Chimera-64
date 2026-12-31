#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""
pio_ultimax_sim.py - cycle by cycle simulation of the passive mode's ROM replacement (pio_sniff_rom in
src/pio_sniff_bus.pio): the C64's own 6510 runs; for its reads in a replaced bank the board pulls _GAME LOW in
the CPU's half (Ultimax: the PLA deselects the KERNAL / BASIC chip) and drives the byte.

Runs the instruction words pioasm produced (--header, default the firmware build's src/build/pio_sniff_bus.pio.h)
with tools/pio_feed_sim.py's PIO model: pio1 SM0 ba_monitor (src/build/pio_ba_monitor.pio.h: its IRQ_RW_BEGIN
read by pio2 through 'irq prev'), pio2 SM0 pio_sniff_rom (GPIO base 16; a read waits on BA itself), 12.5ns PIO
cycles. Against them:
  - the 6510: one access a cycle (reads, writes; a read is held, and repeated, while RDY (BA) is LOW 190ns into
    PHI2 HIGH, as pio_rd_wr_byte.pio has it; the CPU's half stolen after 3 cycles of BA LOW), R/W and the address
    valid from --rw-valid / --addr-valid ns into the CPU's half (AEC: before that R/W floats, read HIGH, and the
    address is the VIC's); BA from pio_feed_sim's model (badlines, --sprites, --late-ba);
  - the C64's ROM in a replaced bank: selected --pla ns after the address (or _GAME HIGH), driving --rom-on ns
    after that, until --pla + --rom-off ns after _GAME goes LOW (contention with the board's byte is reported);
  - core 1: answers a read --core1 LO-HI ns after the sniffer's push (only while the SM hasn't reached the PULL;
    default 60-120: ROM_PULL_WAIT 5 / ROM_STALL_SETTLE 3 need ~120 at most, and 160 breaks D3 / G1),
    and rewrites the bank table after a write to $01 (the shadow 6510 knows its value), --core1 after the write's
    second sample. Every --mapevery cycles a write to $01 swaps which of $A000 / $E000 is replaced.

Rules, every PIO cycle:
  G1 _GAME LOW only in the CPU's half of a read in a replaced bank, or up to --game-tail ns into the next VIC half
  G2 every read in a replaced bank has _GAME LOW from the time reported on
  D1 the board's data pins out only with the data transceiver outward (IOD_DIR LOW), and vice versa
  D2 the board drives data only in the CPU's half of an answered read (or up to --game-tail ns after)
  A1 every access's first sample (core 1's) has the 6510's address and R/W
  D3 the byte is right from 100ns before PHI2 falls (the 6510's set-up) to 10ns after (hold)

  pio_ultimax_sim.py                          the defaults: 20000 cycles, no rule broken expected
  pio_ultimax_sim.py --sprites --late-ba      with sprite DMA, sprite 0's BA late (no rule broken since the sniffer
                                              waits on BA: on IRQ_VIC_3CYCLE it pulled _GAME for the stalled read, G1)
"""
import argparse
import os
import random
import sys
from collections import Counter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pio_feed_sim as pf

NS, SYNC, PHI2_NS = pf.NS, pf.SYNC, pf.PHI2_NS
HALF = PHI2_NS / 2
PHI2, BA, BUS_EN, RD, IOD_DIR, GAME, DATA_LSB, ADDR_LSB = 16, 17, 18, 19, 20, 23, 24, 32
SET_GAME = 0xF081          # set pindirs, 1  side 1


class Sim(pf.Sim):
    def __init__(self, args):
        self.args = args
        self.rng = random.Random(args.seed)
        self.cycle = 0
        self.out_val, self.out_oe = [0] * 48, [0] * 48
        self.owner, self.hist = {}, []
        self.errors, self.first_error = {}, {}
        self.dma = []
        progs = pf.load_programs(args.header)
        rom = dict(progs['pio_sniff_rom'])
        rom['code'] = list(rom['code'])
        self.rom_prog = rom
        self.defs = rom['defines']
        bam = pf.load_programs(os.path.join(pf.BUILD, 'pio_ba_monitor.pio.h'))['ba_monitor']
        p0, p1, p2 = pf.PioBlock(0, 16), pf.PioBlock(1, 0), pf.PioBlock(2, 16)
        self.blocks = [p0, p1, p2]
        b = pf.SM(p1, 0, bam, 0)
        b.jmp_pin = BA
        p1.sms.append(b)
        s = pf.SM(p2, 0, rom, 0)
        s.pc = self.defs['offset_rom_start']
        s.out_base, s.out_count = GAME, 9
        s.set_base, s.set_count = GAME, 1
        s.side_base = IOD_DIR
        s.in_base = RD
        s.jmp_pin = RD
        s.autopush, s.push_thresh = True, 29
        s.out_shift_right = True
        p2.sms.append(s)
        self.sm = s
        for g in [BUS_EN, IOD_DIR, GAME] + list(range(DATA_LSB, DATA_LSB + 8)):
            self.owner[g] = p2
        self.out_oe[BUS_EN] = self.out_oe[IOD_DIR] = 1
        self.out_val[BUS_EN], self.out_val[IOD_DIR] = 0, 1     # transceivers on; data inward
        self.window = set(range(self.defs['offset_rom_read_window'], self.defs['offset_rom_read_window'] + 4)) | \
            set(range(0, self.defs['offset_rom_decided'] + 2))   # (in rom_decided's delay the PC shows the PULL's)
        self.rom = [self.rng.randrange(256) for _ in range(65536)]
        self.replaced = {7}                                    # banks (A13-A15)
        self.set_table()
        self.on_push = self.core1_push
        self.core1_due = []                                    # (time, kind, payload)
        self.expect_second = False
        self.st = Counter()
        self.game_on, self.game_off, self.drive_on, self.valid_from, self.overlap = [], [], [], [], []
        self.cur = None
        self.ops = {}
        self.sample_at = []

    def set_table(self):
        for bank in range(8):
            self.rom_prog['code'][bank] = SET_GAME if bank in self.replaced else \
                0x1000 | self.defs['offset_rom_decided']

    # ---- the 6510's access in C64 cycle n ----
    def rdy_low(self, n):
        """RDY (BA) LOW for the 6510's read in cycle n: as pio_rd_wr_byte.pio has it, the 6510 samples it ~190ns
        into PHI2 HIGH (sprite 0's BA, falling only in PHI2 of cycle 55 with --late-ba, still stalls the read);
        BA is LOW then whenever it was early in PHI1."""
        return self.ba_level(n, 200) == 0 or self.ba_level(n, HALF + 190) == 0

    def access(self, n):
        if n not in self.ops:
            r = self.rng.random()
            prev = self.ops.get(n - 1)
            if prev and prev[0] == 'r' and (self.stolen(n - 1) or self.rdy_low(n - 1)):
                self.ops[n] = prev                         # a read held by RDY: the same read again
                return prev
            if self.args.mapevery and n % self.args.mapevery == 0:
                op = ('w', 0x0001, 0)                      # STA $01: swaps the replaced bank
            elif r < 0.3:
                op = ('w', self.rng.randrange(0x10000), self.rng.randrange(256))
            elif r < 0.65:
                op = ('r', 0xE000 + self.rng.randrange(0x2000), 0)
            elif r < 0.8:
                op = ('r', 0xA000 + self.rng.randrange(0x2000), 0)
            elif r < 0.83:
                op = ('r', 0xDF00 + self.rng.randrange(16), 0)   # the REU's registers (core 1 answers)
            else:
                op = ('r', self.rng.randrange(0x10000), 0)
            self.ops[n] = op
            self.ops.pop(n - 8, None)
        return self.ops[n]

    def cpu_active(self, n):
        """('r'|'w', addr, data) if the 6510's access completes in cycle n, else None (held or stolen)."""
        if self.stolen(n):
            return None
        op = self.access(n)
        if op[0] == 'r' and self.rdy_low(n):
            return None                                    # RDY LOW: the read is held (repeated next cycle)
        return op

    def pad(self, g):
        if g in self.owner and self.out_oe[g]:
            return self.out_val[g]
        return self.ext.get(g, 1)

    # ---- core 1 ----
    def core1_push(self, s, word):
        t = self.t_ns()
        rd, addr = word & 1, (word >> 13) & 0xFFFF
        self.st['pushes'] += 1
        if self.expect_second:
            self.expect_second = False
            if self.pending_write01:
                self.pending_write01 = False
                lo, hi = self.args.core1
                self.core1_due.append((t + self.rng.uniform(lo, hi), 'map', None))
            return
        n, ph, high = self.c64(t)
        op = self.cpu_active(n) if high else None
        if not op or op[1] != addr or (op[0] == 'r') != bool(rd):
            self.err('A1', 'the sniffer pushed %s %04X, the 6510 does %s' % ('read' if rd else 'write', addr, op))
        else:
            self.sample_at.append(ph - HALF)
        if not rd:
            self.expect_second = True
            self.pending_write01 = addr == 0x0001
            return
        bank = addr >> 13
        ours = bank in self.replaced or 0xDF00 <= addr <= 0xDF0F
        if not ours:
            self.expect_second = True
            return
        lo, hi = self.args.core1
        self.core1_due.append((t + self.rng.uniform(lo, hi), 'answer', addr))

    def core1_step(self):
        t = self.t_ns()
        for item in list(self.core1_due):
            due, kind, addr = item
            if t < due:
                continue
            self.core1_due.remove(item)
            if kind == 'map':
                self.replaced = {5} if 7 in self.replaced else {7}
                self.set_table()
                self.st['map changes'] += 1
                continue
            if self.sm.pc in self.window and not self.sm.tx.q:
                rom_byte = 0xDF if addr >= 0xDF00 and addr < 0xE000 else self.rom[addr]
                dirs = 0x1FE if 0xDF00 <= addr <= 0xDF0F else 0x1FF
                self.sm.tx.q.append((rom_byte << 1) | (dirs << 9))
                self.st['answered'] += 1
                if self.cur is not None:
                    self.cur['answered'] = True
            else:
                self.st['too late'] += 1
                self.expect_second = True

    # ---- the run ----
    def run(self):
        total = int(self.args.cycles * PHI2_NS / NS)
        self.ext = {}
        self.pending_write01 = False
        last_half = None
        for self.cycle in range(total):
            t = self.t_ns()
            n, ph, high = self.c64(t)
            half = (n, high)
            if half != last_half:
                if last_half is not None and last_half[1]:
                    self.end_cpu_half(last_half[0])
                last_half = half
                if high:
                    op = self.cpu_active(n)
                    self.cur = None
                    if op and op[0] == 'r':
                        bank = op[1] >> 13
                        self.cur = dict(n=n, addr=op[1], replaced=bank in self.replaced,
                                        reu=0xDF00 <= op[1] <= 0xDF0F, game_at=None, drive_at=None,
                                        valid_at=None, answered=False, bad=False)
            op = self.access(n)
            cph = ph - HALF
            # R/W: the 6510's AEC floats it (and the address) in the VIC's half: the C64's pull-up reads HIGH
            cpu_drives = high and not self.stolen(n)
            self.ext[PHI2] = 1 if high else 0
            self.ext[BA] = self.ba_level(n, ph)
            self.ext[RD] = 0 if cpu_drives and cph >= self.args.rw_valid and op[0] == 'w' else 1
            if high and not self.stolen(n) and cph >= self.args.addr_valid:
                a = op[1]
            else:
                a = self.rng.randrange(0x10000)
            for i in range(16):
                self.ext[ADDR_LSB + i] = (a >> i) & 1
            for i in range(8):
                self.ext[DATA_LSB + i] = self.rng.randrange(2)
            self.core1_step()
            levels = [self.pad(g) for g in range(48)]
            self.hist.append(levels)
            if len(self.hist) > 8:
                self.hist.pop(0)
            self.check(n, ph, high, cph, levels)
            self.step()

    def check(self, n, ph, high, cph, lv):
        game_low = self.out_oe[GAME] == 1 and self.out_val[GAME] == 0
        data_oe = [self.out_oe[DATA_LSB + i] for i in range(8)]
        iod_out = lv[IOD_DIR] == 0
        if any(data_oe) != iod_out or (any(data_oe) and not all(data_oe)):
            self.err('D1', 'data pins %s, IOD_DIR %d' % (data_oe, lv[IOD_DIR]))
        c = self.cur
        tail = not high and ph <= self.args.game_tail
        if game_low:
            if high and c and c['replaced']:
                if c['game_at'] is None:
                    c['game_at'] = cph
            elif tail and self.prev and self.prev['replaced']:
                self.prev['game_off'] = ph
            else:
                self.err('G1', '_GAME LOW (%s, cycle %s)' % ('CPU half' if high else 'VIC half', c))
        elif high and c and c['replaced'] and c['game_at'] is not None:
            self.err('G1', '_GAME let go during the replaced read')
        if any(data_oe):
            if high and c and (c['replaced'] or c['reu']):
                if c['drive_at'] is None:
                    c['drive_at'] = cph
                byte = sum(self.out_val[DATA_LSB + i] << i for i in range(8))
                want = 0xDF if c['reu'] else self.rom[c['addr']]
                if byte == want:
                    if c['valid_at'] is None:
                        c['valid_at'] = cph
                else:
                    c['valid_at'] = None
                    if cph >= HALF - 100:
                        c['bad'] = True
            elif tail and self.prev and (self.prev['replaced'] or self.prev['reu']):
                self.prev['drive_off'] = ph
            else:
                self.err('D2', 'data driven (%s, cycle %s)' % ('CPU half' if high else 'VIC half', c))

    def end_cpu_half(self, n):
        c = self.cur
        self.prev = c
        if not c:
            return
        if c['replaced']:
            self.st['replaced reads'] += 1
            if c['game_at'] is None:
                self.err('G2', 'no _GAME for the read of %04X' % c['addr'])
            else:
                self.game_on.append(c['game_at'])
            if c['drive_at'] is None or c['valid_at'] is None or c['valid_at'] > HALF - 100 or c['bad']:
                self.err('D3', 'byte for %04X: drive %s valid %s bad %s' % (c['addr'], c['drive_at'], c['valid_at'], c['bad']))
            else:
                self.drive_on.append(c['drive_at'])
                self.valid_from.append(c['valid_at'])
                if c['game_at'] is not None:
                    a = self.args
                    rom_off = c['game_at'] + a.pla + a.rom_off
                    rom_on = a.addr_valid + a.pla + a.rom_on
                    self.overlap.append(max(0.0, rom_off - max(c['drive_at'], rom_on)) if rom_on < rom_off else 0.0)
        elif c['reu']:
            self.st['REU reads'] += 1
            if c['drive_at'] is None:
                self.st['REU reads not answered'] += 1
        # the tail checks for the VIC half come later: record via self.prev

    def err(self, key, msg):
        self.errors[key] = self.errors.get(key, 0) + 1
        if key not in self.first_error:
            n, ph, _ = self.c64(self.t_ns())
            self.first_error[key] = '%s at c64 cycle %d, %.1fns: %s' % (key, n, ph, msg)


def rng_pair(v):
    lo, hi = (float(x) for x in (v.split('-') * 2)[:2])
    return lo, hi


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--cycles', type=int, default=20000, help='C64 cycles (default 20000)')
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--header', default=os.path.join(pf.BUILD, 'pio_sniff_bus.pio.h'))
    ap.add_argument('--addr-valid', type=float, default=40, help="ns into PHI2 HIGH the 6510's address is valid (40)")
    ap.add_argument('--rw-valid', type=float, default=40, help='ns into PHI2 HIGH R/W is valid (40)')
    ap.add_argument('--core1', type=rng_pair, default=(60, 120),
                    help="core 1's answer latency, ns (60-120: the design limit, ~120; 160 breaks D3/G1)")
    ap.add_argument('--pla', type=float, default=40, help='PLA delay, ns (40)')
    ap.add_argument('--rom-on', type=float, default=20, help='ROM chip select to driving, ns (20)')
    ap.add_argument('--rom-off', type=float, default=100, help='ROM deselected to let go, ns (100)')
    ap.add_argument('--game-tail', type=float, default=60, help='_GAME / data allowed into the VIC half, ns (60)')
    ap.add_argument('--mapevery', type=int, default=97, help='a write to $01 every N cycles (0: never)')
    ap.add_argument('--sprites', action='store_true', help='sprites 0-3 on the lines without a badline (as pio_feed_sim)')
    ap.add_argument('--late-ba', action='store_true', help="sprite 0's BA only falls in cycle 55's PHI2 (with --sprites)")
    args = ap.parse_args()
    sim = Sim(args)
    sim.prev = None
    sim.run()
    st = sim.st
    print('C64 cycles %d: sniffer pushes %d; replaced reads %d, REU reads %d (not answered %d); map changes %d' % (
        args.cycles, st['pushes'], st['replaced reads'], st['REU reads'], st['REU reads not answered'], st['map changes']))
    print('core 1 answers %d, too late %d (latency %.0f-%.0fns)' % (st['answered'], st['too late'], *args.core1))

    def rng_of(v, what):
        if v:
            print('%s: %.0f-%.0f' % (what, min(v), max(v)))
    rng_of(sim.sample_at, 'address sampled for core 1 (ns into PHI2 HIGH)')
    rng_of(sim.game_on, '_GAME LOW from (ns into PHI2 HIGH)')
    rng_of(sim.drive_on, 'byte driven from (ns into PHI2 HIGH)')
    rng_of(sim.valid_from, 'byte right from (ns into PHI2 HIGH; needed by %.0f)' % (HALF - 100))
    rng_of(sim.overlap, "the C64's ROM still driving when the board starts (ns, PLA %g + ROM off %g)" % (args.pla, args.rom_off))
    if sim.errors:
        print('RULES BROKEN:')
        for k in sorted(sim.errors):
            print('  %s x%d, first: %s' % (k, sim.errors[k], sim.first_error[k]))
        sys.exit(1)
    print('No rule broken.')


if __name__ == '__main__':
    main()
