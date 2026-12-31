#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""
pio_feed_sim.py - cycle by cycle simulation of the Ultimax feed (src/pio_vic_feed.pio) with the bus program,
checking the bus rules on every PIO cycle.

It runs the instruction words pioasm produced (the generated headers), not the source: pio0 SM0
rd_wr_byte_async + SM1 vic_feed (GPIO base 16), pio1 SM0 ba_monitor_feed + SM1 addr_dir (base 0), all at
12.5ns (480MHz / 6), against a model of the C64: PHI2 (PAL, 1015ns), BA (badlines, --sprites), the PLA's /ROMH on
_ROMS_SEL in the VIC's half when _GAME is LOW, and the CPU's accesses queued at random times.

Usage:
  pio_feed_sim.py [--feed table|const] [--dma LO-HI] [--addr-valid NS] [--cycles N] [--seed S] [--romh P]
                  [--sprites [--late-ba]] [--trace C64CYCLE]
    --feed        vic_feed_table (the byte from a table, by the VIC's address; default) or vic_feed (--byte)
    --dma LO-HI   the table program's DMA look-up: PIO cycles from the push to the word in the TX FIFO
                  (each look-up picks one at random in the range; default 4-6; !feedlat measured 3.5-4.5)
    --addr-valid  ns into PHI2 LOW from which the VIC's A0-A11 are valid on the bus (default 230, from the board: 150-200 gave
                  wrong lines, 238-288 was solid; before that
                  the address pins read garbage)
    --romh P      share of the VIC's fetches in the ROMH window (default 0.5)
    --sprites     sprites 0-3 on every line without a badline (BA LOW from line cycle 55, the CPU's half stolen
                  from 58: the stolen halves' feed)
    --late-ba     with --sprites: sprite 0's BA only falls in PHI2 of cycle 55 (a guess from the VICE irqdma
                  tests). Gives E1/E3/E4 at cycle 58 (the BA monitor would count the notice cycles from 56), but
                  the hardware doesn't do this: src/tests/C64/timing/brkdma.s shows the board, the real 6510 and
                  VICE all count 55-57 on sprite 0's first DMA line (spr0first.s: its first fetch is clean)
    --trace C     print every PIO cycle of C64 cycle C

Build first (the headers come from the firmware build: src/build/pio_*.pio.h).
PIO model: the RP2350 PIO, the subset these programs use. Side-set is driven on every cycle its
instruction is current (stalled or in its delay too), pin writes land at the end of the cycle (higher SM wins within a PIO), inputs are seen 2 cycles late
(the input synchronisers), IRQ flags change at the end of the cycle (also those of the other PIO block).
The transceivers take one PIO cycle: the VIC's address reaches the Pico's (input) address pins a cycle after
_BUS_EN is LOW with ADDR_DIR HIGH. The DMA chain is modelled as one delay, push to TX FIFO.
"""
import argparse
import os
import random
import re
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src')
BUILD = os.path.join(ROOT, 'build')

NS = 12.5              # PIO cycle
TABLE_BASE = 0x20070000   # the table program's 4KB table (any 4KB-aligned SRAM address)
PHI2_NS = 1014.97      # PAL C64 cycle
SYNC = 2               # input synchroniser cycles

# GPIOs
ADDR_DIR, ROMS_SEL, PHI2, BA, BUS_EN, RD, IOD_DIR, IRQ_, NMI_, GAME = 1, 5, 16, 17, 18, 19, 20, 21, 22, 23
DATA_LSB, ADDR_LSB = 24, 32
DATA_MASK = 0xFF << DATA_LSB
ADDR_MASK = 0xFFFF << ADDR_LSB


def load_programs(path):
    """{name: dict(code=[...], wrap_target, wrap, side_bits, side_opt, defines)} from a pioasm C header."""
    text = open(path).read()
    progs = {}
    for m in re.finditer(r'static (?:__pio_const )?(?:const )?uint16_t (\w+)_program_instructions\[\] = \{(.*?)\};',
                         text, re.S):
        name = m.group(1)
        code = [int(x, 16) for x in re.findall(r'0x([0-9a-f]{4}),', m.group(2))]
        wt = int(re.search(r'#define %s_wrap_target (\d+)' % name, text).group(1))
        wr = int(re.search(r'#define %s_wrap (\d+)' % name, text).group(1))
        cfg = re.search(r'%s_program_get_default_config\(uint offset\) \{(.*?)\n\}' % name, text, re.S).group(1)
        ss = re.search(r'sm_config_set_sideset\(&c, (\d+), (true|false)', cfg)
        side_bits, side_opt = (int(ss.group(1)), ss.group(2) == 'true') if ss else (0, False)
        defs = {k: int(v) for k, v in re.findall(r'#define %s_(\w+) (\d+)' % name, text)}
        defs.update({k: int(v) for k, v in re.findall(r'#define ([A-Z_]+) (\d+)\n', text)})
        progs[name] = dict(code=code, wrap_target=wt, wrap=wr, side_bits=side_bits, side_opt=side_opt, defines=defs)
    return progs


class Fifo:
    def __init__(self, depth=4):
        self.q, self.depth = [], depth

    def full(self):
        return len(self.q) >= self.depth


class SM:
    def __init__(self, block, idx, prog, offset):
        self.block, self.idx, self.prog, self.off = block, idx, prog, offset
        self.pc = prog['wrap_target']
        self.x = self.y = self.isr = self.osr = 0
        self.isr_cnt = 0
        self.osr_cnt = 32            # empty
        self.delay = 0
        self.issued = False
        self.cur_side = None          # (count, value) the current instruction drives on its side-set pins
        self.tx, self.rx = Fifo(), Fifo()
        # config
        self.out_base = self.out_count = 0
        self.set_base = self.set_count = 0
        self.side_base = 0
        self.in_base = 0
        self.jmp_pin = 0
        self.in_shift_right = False
        self.autopush, self.push_thresh = False, 32
        self.out_shift_right = True
        self.autopull, self.pull_thresh = False, 32
        self.to_dma = False          # autopush feeds the DMA look-up (else the CPU drains it)
        self.status_irq = None       # (block offset: 0 this, -1 prev, +1 next, index)
        self.enabled = True
        self.stalls = 0


class PioBlock:
    def __init__(self, num, base):
        self.num, self.base = num, base
        self.sms = []
        self.irq = 0


class Sim:
    def __init__(self, args):
        self.args = args
        self.rng = random.Random(args.seed)
        self.cycle = 0
        self.out_val = [0] * 48       # PIO output levels (per pin) as latched
        self.out_oe = [0] * 48
        self.owner = {}               # gpio -> PioBlock for output
        self.hist = []                # pad levels by cycle (for the synchronisers)
        self.errors = {}
        self.first_error = {}
        self.stats = dict(romh2=0, fed2=0, romh=0, fed=0, fed_ok=0, cpu_ops=0, cpu_done=0, cut=0, missed=0)
        self.feed_end = []            # ns before PHI2 rises that the drive ended
        self.feed_start = []
        self.feed_len = []
        self.early_overlap = 0
        self.existing_write_turn_on = 0
        p0 = PioBlock(0, 16)
        p1 = PioBlock(1, 0)
        self.blocks = [p0, p1]
        bus = load_programs(os.path.join(BUILD, 'pio_rd_wr_byte.pio.h'))['rd_wr_byte_async']
        feed = load_programs(os.path.join(BUILD, 'pio_vic_feed.pio.h'))
        # pio0 SM0: rd_wr_byte_async (as rd_wr_byte_async_program_init())
        s = SM(p0, 0, bus, 0)
        s.out_base, s.out_count = GAME, 25
        s.set_base, s.set_count = RD, 2
        s.side_base = BUS_EN
        s.in_base = IRQ_
        s.jmp_pin = BA
        s.autopush, s.push_thresh = True, 11
        s.pc = bus['defines']['offset_set_y_start']
        self.read_pindirs = (0xFFFF << (ADDR_LSB - GAME)) | 1
        s.y = self.read_pindirs
        self.rw_wait_pc = bus['defines']['offset_wait_rw_begin']
        p0.sms.append(s)
        # pio0 SM1: vic_feed
        self.table = [self.rng.randrange(256) for _ in range(4096)]
        if args.feed == 'table':
            f = SM(p0, 1, feed['vic_feed_table'], 0)
            f.in_base = ADDR_LSB
            f.autopush, f.push_thresh, f.to_dma = True, 32, True
            f.autopull, f.pull_thresh = True, 8
            f.osr, f.osr_cnt = 0xFF, 8            # empty (as vicFeed.cpp leaves it): the first OUT pulls
            f.y = TABLE_BASE >> 12
            f.isr, f.isr_cnt = f.y & 0xFFFFF, 20  # 'in y, 20' executed at init
        else:
            f = SM(p0, 1, feed['vic_feed'], 0)
            f.osr, f.osr_cnt = 0x00FFFF00, 0
            f.y = args.byte
        f.out_base, f.out_count = DATA_LSB, 24
        f.set_base, f.set_count = IOD_DIR, 4
        f.side_base = BUS_EN
        f.status_irq = (0, feed['vic_feed']['defines']['ROMH_IRQ'])
        p0.sms.append(f)
        self.dma = []                 # (cycle the word is in the TX FIFO, pushed word)
        self.vic_addr = 0
        self.dstats = dict(pushes=0, bad_base=0, addr_ok=0, addr_bad=0, late=0)
        self.valid_from = []
        self.push_ph = []
        self.push_ph2 = []
        self.romh_irq = feed['vic_feed']['defines']['ROMH_IRQ']
        # pio1 SM0: ba_monitor_feed, SM1: addr_dir
        b = SM(p1, 0, feed['ba_monitor_feed'], 0)
        b.jmp_pin = BA
        p1.sms.append(b)
        a = SM(p1, 1, feed['addr_dir'], 0)
        a.side_base = ADDR_DIR
        a.jmp_pin = ROMS_SEL
        a.status_irq = (0, feed['addr_dir']['defines'].get('STALL', 0))
        p1.sms.append(a)
        # pins: pio0 owns the bus pins, pio1 ADDR_DIR
        for g in [BUS_EN, RD, IOD_DIR, GAME] + list(range(DATA_LSB, 48)):
            self.owner[g] = p0
        self.owner[ADDR_DIR] = p1
        for g in [BUS_EN, RD, IOD_DIR, GAME] + list(range(ADDR_LSB, 48)):
            self.out_oe[g] = 1
        self.out_val[BUS_EN] = self.out_val[IOD_DIR] = self.out_val[GAME] = self.out_val[RD] = 1
        self.out_oe[ADDR_DIR] = 1
        self.out_val[ADDR_DIR] = 0
        # C64 model state
        self.romh_fetch = False
        self.badline_start = None
        self.ops_due = []

    # ---- the C64 ----
    def t_ns(self, cyc=None):
        return (self.cycle if cyc is None else cyc) * NS

    def c64(self, t):
        n = int(t // PHI2_NS)
        ph = t - n * PHI2_NS
        return n, ph, ph >= PHI2_NS / 2      # c64 cycle, ns into it, PHI2 HIGH

    def sprite_line(self, n):
        # --sprites: sprites 0-3 on every line that isn't a badline (BA LOW from cycle 55 to 2 of the next line)
        return self.args.sprites and (n // 63) % 8 != 3

    def ba_level(self, n, ph):
        # A badline every 8th line (63 cycles): BA LOW ~100ns into PHI1 of cycle 12, for 43 cycles.
        # Sprites 0-3 (--sprites): line cycles 55-63 and 1-2 here are n % 63 = 54-62 and 0-1 (of the next line).
        c = n % 63
        if self.args.sprites and self.args.late_ba and c == 54 and self.sprite_line(n):
            return 0 if ph >= PHI2_NS / 2 else 1      # sprite 0's BA only in PHI2 HIGH of cycle 55
        if ph < 100:      # BA changes ~100ns into PHI1: before that, the previous cycle's level
            n -= 1
        line_cycle = n % 63
        line = n // 63
        if line % 8 == 3 and 12 <= line_cycle < 55:
            return 0
        if self.sprite_line(n) and line_cycle >= 54:
            return 0
        if line_cycle <= 1 and self.sprite_line(n - 63):
            return 0
        return 1

    def stolen(self, n):
        # AEC LOW in the CPU's half (the VIC fetches then)
        c = n % 63
        if self.sprite_line(n) and c >= 57:            # sprite 0's first data byte in cycle 58's PHI2 on
            return True
        if c <= 1 and self.sprite_line(n - 63):
            return True
        return (n // 63) % 8 == 3 and 15 <= c <= 54    # badline c-accesses (BA LOW 3 cycles before)

    def pad(self, g):
        if g in self.owner:
            if self.out_oe[g]:
                return self.out_val[g]
            if ADDR_LSB <= g < ADDR_LSB + 12 and self.hist and self.hist[-1][BUS_EN] == 0 and \
                    self.hist[-1][ADDR_DIR] == 1 and self.vic_half:
                return (self.addr_now >> (g - ADDR_LSB)) & 1    # the VIC's address, through the transceivers
            return 1                                             # undriven: pull-up
        return self.ext.get(g, 1)

    def expected(self):
        return self.table[self.vic_addr] if self.args.feed == 'table' else self.args.byte

    # ---- PIO ----
    def rd_input(self, g):
        h = self.hist[-SYNC] if len(self.hist) >= SYNC else self.hist[0]
        return h[g]

    def run(self):
        total = int(self.args.cycles * PHI2_NS / NS)
        self.ext = {}
        self.vic_half = False
        last_half = None
        for self.cycle in range(total):
            t = self.t_ns()
            n, ph, high = self.c64(t)
            # external inputs
            self.ext[PHI2] = 1 if high else 0
            self.ext[BA] = self.ba_level(n, ph)
            half = (n, high)
            hp = ph - PHI2_NS / 2 if high else ph          # ns into this half
            if half != last_half:
                if last_half is not None and self.vic_half:
                    self.finish_vic_half(n, last_half[1])
                last_half = half
                self.vic_half = (not high) or self.stolen(n)
                if self.vic_half:
                    self.romh_fetch = self.rng.random() < self.args.romh
                    self.vic_addr = self.rng.randrange(4096)
                    self.half_drive = None
                    self.cut_this = False
                if not high:
                    # the CPU queues its next access somewhere in this VIC half (sometimes late, sometimes none)
                    if self.rng.random() < 0.9:
                        self.ops_due.append(t + self.rng.uniform(0, 470))
            # _ROMS_SEL: ROMH for the VIC's fetch, if _GAME was LOW 50ns ago and the address is out (~120ns)
            game_then = self.hist[-4][GAME] if len(self.hist) >= 4 else 1
            sel = 1
            if self.vic_half and hp >= 120 and game_then == 0 and self.romh_fetch:
                sel = 0
            self.ext[ROMS_SEL] = sel
            # A0-A11: the VIC's from --addr-valid into its half, garbage before
            self.addr_now = self.vic_addr if hp >= self.args.addr_valid else self.rng.randrange(4096)
            # the DMA look-up: the word lands in vic_feed's TX FIFO
            for due, word in list(self.dma):
                if self.cycle >= due:
                    self.dma.remove((due, word))
                    if word >> 12 != TABLE_BASE >> 12:
                        self.dstats['bad_base'] += 1
                    self.blocks[0].sms[1].tx.q.append(0xFF00 | self.table[word & 0xFFF])
            # CPU pushes ops
            for due in list(self.ops_due):
                if t >= due:
                    s0 = self.blocks[0].sms[0]
                    if not s0.tx.full():
                        rw = 1 if self.rng.random() < 0.3 else 0
                        addr = self.rng.randrange(0x10000)
                        op = rw | (1 << 1) | (self.rng.randrange(256) << 2) | (addr << 10)
                        s0.tx.q.append(op)
                        self.stats['cpu_ops'] += 1
                    self.ops_due.remove(due)
            levels = [self.pad(g) for g in range(48)]
            self.hist.append(levels)
            if len(self.hist) > 8:
                self.hist.pop(0)
            self.check(n, ph, high, levels)
            if self.args.trace is not None and n == self.args.trace:
                self.trace_line(n, ph, high, levels)
            self.step()

    def finish_vic_half(self, n, stolen_half):
        if self.romh_fetch:
            self.stats['romh'] += 1
            if stolen_half:
                self.stats['romh2'] += 1
            if self.half_drive:
                self.stats['fed'] += 1
                if stolen_half:
                    self.stats['fed2'] += 1
                st, en, ok, vf = self.half_drive
                self.feed_start.append(st)
                self.feed_end.append(PHI2_NS / 2 - en)
                self.feed_len.append(en - st)
                if ok:
                    self.stats['fed_ok'] += 1
                    self.valid_from.append(vf)
            else:
                self.stats['missed'] += 1
            if self.cut_this:
                self.stats['cut'] += 1

    def err(self, key, msg):
        self.errors[key] = self.errors.get(key, 0) + 1
        if key not in self.first_error:
            self.first_error[key] = '%s at c64 cycle %d, %.1fns: %s' % (key, *self.c64(self.t_ns())[:2], msg)

    def check(self, n, ph, high, lv):
        bus_on = lv[BUS_EN] == 0
        adir_in = lv[ADDR_DIR] == 1
        iod_in = lv[IOD_DIR] == 1
        p0 = self.blocks[0]
        addr_oe = any(self.out_oe[g] for g in range(ADDR_LSB, 48))
        data_oe = any(self.out_oe[g] for g in range(DATA_LSB, DATA_LSB + 8))
        vic_owns = self.vic_half
        hp = ph - PHI2_NS / 2 if high else ph
        if bus_on and not adir_in and vic_owns:
            if not high and ph < 75:
                self.early_overlap = max(self.early_overlap, ph)   # SM0's write hold (as before the feed)
            else:
                self.err('E1', 'board drives the address while the VIC has the bus')
        if bus_on and adir_in and addr_oe:
            self.err('E2', 'Pico address pins out against the inward address transceivers')
        if bus_on and iod_in and data_oe:
            if high and not vic_owns:      # rd_wr_byte_async's write: pindirs out (side 0) one cycle before IOD_DIR LOW
                self.existing_write_turn_on += 1
            else:
                self.err('E3', 'Pico data pins out against the inward data transceiver')
        if bus_on and not iod_in and vic_owns and lv[ROMS_SEL] == 1 and hp >= 75:
            self.err('E4', 'data driven in the VIC half without ROMH')
        if len(self.hist) >= 2:
            prev = self.hist[-2]
            if prev[ADDR_DIR] != lv[ADDR_DIR] and (prev[BUS_EN] == 0 or bus_on):
                self.err('E5', 'ADDR_DIR changed with the transceivers on')
        if high and not self.stolen(n) and bus_on and (adir_in or not all(self.out_oe[g] for g in range(ADDR_LSB, 48))):
            self.err('E6', 'CPU access without the address driven')
        sm0 = self.blocks[0].sms[0]
        if high and not self.stolen(n) and sm0.cur_side == (1, 0) and not bus_on:
            self.err('E7', "SM0's access with _BUS_EN HIGH (another SM's side-set wins)")
        # feed bookkeeping
        # The feed: the byte right when the drive ends (the bus holds it to the VIC's latch); when it was first right.
        if vic_owns and bus_on and not iod_in and hp >= 75:
            ok = all(self.out_oe[g] for g in range(DATA_LSB, DATA_LSB + 8)) and \
                 sum(lv[DATA_LSB + i] << i for i in range(8)) == self.expected()
            if self.half_drive is None:
                self.half_drive = [hp, hp, ok, hp if ok else None]
            else:
                self.half_drive[1] = hp
                self.half_drive[2] = ok
                if ok and self.half_drive[3] is None:
                    self.half_drive[3] = hp
                if not ok:
                    self.half_drive[3] = None

    def trace_line(self, n, ph, high, lv):
        pcs = ' '.join('p%ds%d:%2d' % (s.block.num, s.idx, s.pc) for b in self.blocks for s in b.sms)
        print('%6.1f %s BA%d EN%d AD%d IOD%d GAME%d SEL%d dOE%d aOE%d  %s  irq0=%02x' % (
            ph, 'H' if high else 'L', lv[BA], lv[BUS_EN], lv[ADDR_DIR], lv[IOD_DIR], lv[GAME], lv[ROMS_SEL],
            self.out_oe[DATA_LSB], self.out_oe[ADDR_LSB], pcs, self.blocks[0].irq))

    # ---- one PIO cycle for all SMs ----
    def step(self):
        writes = []          # (prio, gpio, kind, value): kind 'v' value / 'd' dir
        irq_ops = []         # (block, set?, index)
        for b in self.blocks:
            for s in b.sms:
                self.step_sm(s, writes, irq_ops)
        # irq flags: clears from wait (recorded as set=False), sets
        for blk, setv, idx in irq_ops:
            if setv:
                blk.irq |= 1 << idx
            else:
                blk.irq &= ~(1 << idx)
        for (bnum, sidx), g, kind, v in sorted(writes, key=lambda w: w[0]):
            if self.owner.get(g) is not self.blocks[bnum]:
                continue
            if kind == 'v':
                self.out_val[g] = v
            else:
                self.out_oe[g] = v

    def pin_write(self, s, writes, base, count, value, kind):
        for i in range(count):
            g = base + i
            writes.append(((s.block.num, s.idx), g, kind, (value >> i) & 1))

    def block_at(self, s, mode):
        # mode 0 this, 1 prev, 3 next
        i = s.block.num + {0: 0, 1: -1, 3: 1}[mode]
        return self.blocks[i] if 0 <= i < len(self.blocks) else None

    def step_sm(self, s, writes, irq_ops):
        # Side-set is driven on every cycle its instruction is current: stalled and in its delay too (seen on the
        # board: vic_feed stalled at 'wait ... side 1' held _BUS_EN HIGH against SM0 for good). With .side_set opt,
        # an instruction without one drives nothing.
        if s.delay > 0:
            s.delay -= 1
            if s.cur_side:
                self.pin_write(s, writes, s.side_base, s.cur_side[0], s.cur_side[1], 'v')
            return
        ins = s.prog['code'][s.pc]
        op = ins >> 13
        dsf = (ins >> 8) & 0x1F
        sb, opt = s.prog['side_bits'], s.prog['side_opt']
        delay_bits = 5 - sb
        delay = dsf & ((1 << delay_bits) - 1)
        s.cur_side = None
        if sb:
            side_field = dsf >> delay_bits
            nb = sb - (1 if opt else 0)
            if not opt:
                s.cur_side = (nb, side_field)
            elif side_field >> nb & 1:
                s.cur_side = (nb, side_field & ((1 << nb) - 1))
            if s.cur_side:
                self.pin_write(s, writes, s.side_base, s.cur_side[0], s.cur_side[1], 'v')
        s.issued = True
        arg1 = (ins >> 5) & 7
        arg2 = ins & 0x1F
        done = True
        jump = None

        def src(code):
            if code == 0:
                return self.read_pins(s)
            if code == 1:
                return s.x
            if code == 2:
                return s.y
            if code == 3:
                return 0
            if code == 5:
                blk, idx = s.status_irq
                return 0xFFFFFFFF if (self.blocks[blk + s.block.num].irq >> idx) & 1 else 0
            if code == 6:
                return s.isr
            if code == 7:
                return s.osr
            raise ValueError('mov src %d' % code)

        if op == 0:      # JMP
            c = arg1
            take = {0: True, 1: s.x == 0, 2: s.x != 0, 3: s.y == 0, 4: s.y != 0, 5: s.x != s.y,
                    6: self.rd_input(s.jmp_pin) == 1, 7: s.osr_cnt < 32}[c]
            if c == 2:
                s.x = (s.x - 1) & 0xFFFFFFFF
            if c == 4:
                s.y = (s.y - 1) & 0xFFFFFFFF
            if take:
                jump = arg2
        elif op == 1:    # WAIT
            pol = (ins >> 7) & 1
            source = (ins >> 5) & 3
            if source == 0:      # GPIO (absolute in the source; the SDK relocates by the base)
                done = self.rd_input(arg2) == pol
            elif source == 2:    # IRQ
                mode = (arg2 >> 3) & 3
                blk = self.block_at(s, mode)
                idx = arg2 & 7
                flag = (blk.irq >> idx) & 1
                done = flag == pol
                if done and pol:
                    irq_ops.append((blk, False, idx))
            else:
                raise ValueError('wait source %d' % source)
        elif op == 2:    # IN
            cnt = arg2 or 32
            v = src(arg1) & ((1 << cnt) - 1) if cnt < 32 else src(arg1)
            if s.in_shift_right:
                s.isr = ((s.isr >> cnt) | (v << (32 - cnt))) & 0xFFFFFFFF
            else:
                s.isr = ((s.isr << cnt) | v) & 0xFFFFFFFF
            s.isr_cnt = min(32, s.isr_cnt + cnt)
            if s.autopush and s.isr_cnt >= s.push_thresh:
                if s.to_dma:
                    lo, hi = self.args.dma
                    self.dma.append((self.cycle + self.rng.randint(lo, hi), s.isr))
                    self.dstats['pushes'] += 1
                    self.dstats['addr_ok' if s.isr & 0xFFF == self.vic_addr else 'addr_bad'] += 1
                    n_, ph_, hi_ = self.c64(self.t_ns() - NS * SYNC)   # when the pins were sampled
                    (self.push_ph2 if hi_ else self.push_ph).append(ph_ - (PHI2_NS / 2 if hi_ else 0))   # when the pins were sampled
                if getattr(self, 'on_push', None):
                    self.on_push(s, s.isr)
                s.isr, s.isr_cnt = 0, 0     # the CPU (or the DMA) drains the RX FIFO at once
                if s.block.num == 0 and s.idx == 0:
                    self.stats['cpu_done'] += 1
        elif op == 3 and s.autopull and s.osr_cnt >= s.pull_thresh and not s.tx.q:
            done = False     # OUT with autopull: waits for the TX FIFO
            if s.to_dma:
                self.dstats['late'] += 1
        elif op == 3:    # OUT
            if s.autopull and s.osr_cnt >= s.pull_thresh:
                s.osr, s.osr_cnt = s.tx.q.pop(0), 0
            cnt = arg2 or 32
            v = s.osr & ((1 << cnt) - 1)
            s.osr = (s.osr >> cnt) if s.out_shift_right else (s.osr << cnt) & 0xFFFFFFFF
            s.osr_cnt = min(32, s.osr_cnt + cnt)
            d = arg1
            if d == 0:
                self.pin_write(s, writes, s.out_base, cnt, v, 'v')
            elif d == 1:
                s.x = v
            elif d == 2:
                s.y = v
            elif d == 3:
                pass
            elif d == 4:
                self.pin_write(s, writes, s.out_base, cnt, v, 'd')
            elif d == 5:     # PC: an absolute jump
                jump = v
            else:
                raise ValueError('out dest %d' % d)
        elif op == 4:    # PUSH / PULL
            if ins & 0x80:   # PULL
                block = (ins >> 5) & 1
                if s.tx.q:
                    s.osr, s.osr_cnt = s.tx.q.pop(0), 0
                elif block:
                    done = False
                else:
                    s.osr, s.osr_cnt = s.x, 0
            else:
                s.isr, s.isr_cnt = 0, 0
        elif op == 5:    # MOV
            dest, mop, sc = arg1, (arg2 >> 3) & 3, arg2 & 7
            v = src(sc)
            if mop == 1:
                v = ~v & 0xFFFFFFFF
            elif mop == 2:
                v = int('{:032b}'.format(v)[::-1], 2)
            if dest == 0:
                self.pin_write(s, writes, s.out_base, s.out_count, v, 'v')
            elif dest == 1:
                s.x = v
            elif dest == 2:
                s.y = v
            elif dest == 3:
                self.pin_write(s, writes, s.out_base, s.out_count, v, 'd')
            elif dest == 6:
                s.isr, s.isr_cnt = v, 0
            elif dest == 7:
                s.osr, s.osr_cnt = v, 0
            else:
                raise ValueError('mov dest %d' % dest)
        elif op == 6:    # IRQ
            clr = (ins >> 6) & 1
            wait = (ins >> 5) & 1
            mode = (arg2 >> 3) & 3
            if wait:
                raise ValueError('irq wait')
            blk = self.block_at(s, mode)
            irq_ops.append((blk, not clr, arg2 & 7))
        elif op == 7:    # SET
            if arg1 == 0:
                self.pin_write(s, writes, s.set_base, s.set_count, arg2, 'v')
            elif arg1 == 1:
                s.x = arg2
            elif arg1 == 2:
                s.y = arg2
            elif arg1 == 4:
                self.pin_write(s, writes, s.set_base, s.set_count, arg2, 'd')
        if not done:
            s.stalls += 1
            return
        s.issued = False
        s.delay = delay
        if jump is not None:
            s.pc = jump
        elif s.pc == s.prog['wrap']:
            s.pc = s.prog['wrap_target']
        else:
            s.pc += 1

    def read_pins(self, s):
        h = self.hist[-SYNC] if len(self.hist) >= SYNC else self.hist[0]
        return sum(h[(s.in_base + i) % 48] << i for i in range(32)) & 0xFFFFFFFF


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--cycles', type=int, default=20000, help='C64 cycles (default 20000)')
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--romh', type=float, default=0.5)
    ap.add_argument('--byte', type=lambda v: int(v, 0), default=0xA5)
    ap.add_argument('--trace', type=int)
    ap.add_argument('--feed', choices=['table', 'const'], default='table')
    ap.add_argument('--dma', default='4-6', type=lambda v: tuple(int(x) for x in (v.split('-') * 2)[:2]))
    ap.add_argument('--addr-valid', type=float, default=230)
    ap.add_argument('--sprites', action='store_true', help='sprites 0-3 on the lines without a badline')
    ap.add_argument('--late-ba', action='store_true', help="sprite 0's BA only falls in cycle 55's PHI2")
    args = ap.parse_args()
    sim = Sim(args)
    sim.run()
    st = sim.stats
    print('C64 cycles %d: CPU accesses queued %d (30%% writes), reads done %d' % (args.cycles, st['cpu_ops'], st['cpu_done']))
    print('ROMH fetches %d: fed %d, the byte right at the end of the drive %d, not fed %d' % (
        st['romh'], st['fed'], st['fed_ok'], st['missed']))
    if args.feed == 'table':
        d = sim.dstats
        print('look-ups %d (DMA %d-%d PIO cycles): address read right %d, wrong %d; base wrong %d; OUT stalled %d cycles' % (
            d['pushes'], args.dma[0], args.dma[1], d['addr_ok'], d['addr_bad'], d['bad_base'], d['late']))
    print('  of them in the CPU half (stolen by the VIC): %d, fed %d' % (st['romh2'], st['fed2']))
    if sim.push_ph:
        print('address sampled (ns into PHI2 LOW): %.0f-%.0f' % (min(sim.push_ph), max(sim.push_ph)))
    if sim.push_ph2:
        print('address sampled (ns into PHI2 HIGH, stolen halves): %.0f-%.0f' % (min(sim.push_ph2), max(sim.push_ph2)))
    if sim.valid_from:
        print('byte right from (ns into PHI2 LOW): %.0f-%.0f' % (min(sim.valid_from), max(sim.valid_from)))
    if sim.feed_start:
        from collections import Counter
        print('drive starts (ns into PHI2 LOW): %.0f-%.0f' % (min(sim.feed_start), max(sim.feed_start)))
        print('drive ends (ns before PHI2 rises): %.0f-%.0f' % (min(sim.feed_end), max(sim.feed_end)))
        print('drive lengths (PIO cycles):', sorted(Counter(round(v / NS) + 1 for v in sim.feed_len).items()))
    print("Existing (not the feed): SM0's write hold into the VIC's half up to %.1fns; its write turn-on with"
          " IOD_DIR still inward %d PIO cycles" % (sim.early_overlap, sim.existing_write_turn_on))
    if sim.errors:
        print('RULES BROKEN:')
        for k in sorted(sim.errors):
            print('  %s x%d, first: %s' % (k, sim.errors[k], sim.first_error[k]))
        sys.exit(1)
    print('No rule broken.')


if __name__ == '__main__':
    main()
