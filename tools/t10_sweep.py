#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""T10 diagnostic sweep: EasyFlash cached bank switch rate (banks 1-3) vs !w80 too_late / lines_skipped.

Loads src/tests/C64/copper/t10_ef_switch_rate.prg once, then sweeps N (target cycles between switches)
from 100 to 5000, running ~10s (500 PAL frames) per point with 80 columns on.
This is a measurement tool (always exits 0 if measurements complete cleanly).

Board prerequisites: 6510:1 (1MHz), 80 columns ON (!w80 boot on), EasyFlash cart installed (e.g. slot 23
eftest.crt after it has finished to READY), at READY.

Usage:
  python3 tools/t10_sweep.py
  python3 tools/t10_sweep.py --values 100,250,500,1000,2000,5000
"""
import argparse
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import c64term  # noqa: E402

PRG = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src', 'tests', 'C64', 'copper',
                   't10_ef_switch_rate.prg')
DEFAULT_VALUES = [100, 200, 500, 1000, 2000, 3500, 5000]
PAL_CYCLES_PER_FRAME = 312 * 63


def parse_w80(text):
    m = re.search(
        r'(\d+) line jobs, .*?(\d+) lines skipped, (\d+) too late, \d+ syncs \((\d+) restarted\)',
        text,
    )
    if not m:
        return None
    return tuple(int(x) for x in m.groups())  # jobs, skipped, late, restarted


def dump_mem(con, start, end):
    con.read(0.1)
    con.send('!mem %04X %04X\n' % (start, end))
    text = con.read(3.0, until='OK mem')
    data = {}
    for line in text.splitlines():
        m = re.match(r'([0-9A-F]{4}):((?: [0-9A-F]{2})+)', line.strip())
        if m:
            base = int(m.group(1), 16)
            for i, b in enumerate(m.group(2).split()):
                data[base + i] = int(b, 16)
    return data


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--values', default=','.join(map(str, DEFAULT_VALUES)),
                    help='comma-separated N values (default %(default)s)')
    args = ap.parse_args()
    values = [int(x.strip()) for x in args.values.split(',') if x.strip()]

    if not values or any(n < 100 or n > 5000 for n in values):
        ap.error('Choose at least one delay in the range 100 to 5000')
    if not os.path.exists(PRG):
        sys.exit('Build first: src/tests/C64/copper/build.sh')
    con = c64term.Console(c64term.find_port())
    screen = c64term.screen(con)
    if 'EASYFLASH + 80 COLUMNS + COPPER TEST' not in screen or 'READY.' not in screen:
        sys.exit('Expected EasyFlash test cart at READY before loading:\n' + screen)
    if not c64term.w80_showing(con):
        sys.exit('80 column screen is not showing (!w80 boot on, save)')

    c64term.load_prg(con, PRG, run=False, exit_wait=0)
    print('| N (target) | actual cyc/sw | switches | jobs | lines skipped | too late | restarted |')
    print('|---:|---:|---:|---:|---:|---:|---:|')

    complete = True
    for n in values:
        lo, hi = n & 0xFF, (n >> 8) & 0xFF
        c64term.option(con, 'exit clear')
        con.read(0.1)
        con.send('!load 4000 %02X%02X\n' % (lo, hi))
        want = '%04X' % ((lo + hi) & 0xFFFF)
        sr = c64term.option(con, 'sum 4000 4001').strip()
        if sr != 'OK sum ' + want:
            print('| %d | ERR (!load %s want %s) |' % (n, sr, want), flush=True)
            complete = False
            continue
        wb = parse_w80(c64term.option(con, 'w80'))
        c64term.type_lines(con, ['SYS 2061'], 0.2)
        res = c64term.wait_result(con, 25.0)
        if res == 'none':
            sys.exit('T10 timed out at N=%d, stopping before another SYS' % n)
        wa = parse_w80(c64term.option(con, 'w80'))
        summary = dump_mem(con, 0x4100, 0x410F)
        frames = summary.get(0x4105, 0) | (summary.get(0x4106, 0) << 8)
        sw = summary.get(0x4107, 0) | (summary.get(0x4108, 0) << 8) | (summary.get(0x4109, 0) << 16)
        actual_cyc = (frames * PAL_CYCLES_PER_FRAME / sw) if sw else 0.0
        if wb and wa and res == '00' and summary.get(0x4100) == 0xA5 and frames == 500 and sw:
            dj, ds, dl, dr = (a - b for a, b in zip(wa, wb))
            print('| %d | %.1f | %d | %d | %d | %d | %d |' % (n, actual_cyc, sw, dj, ds, dl, dr), flush=True)
        else:
            complete = False
            print('| %d | ERR (res=%s wb=%s wa=%s) |' % (n, res, wb, wa), flush=True)

    if not complete:
        sys.exit('Incomplete T10 sweep')


if __name__ == '__main__':
    main()
