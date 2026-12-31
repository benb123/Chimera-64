#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""T5 runner: run t5_copper_w80_skip.prg with 80 columns on and verify !copper api skipped counter.

Checks:
  1. $D7FF == $00 (VIC regs owned by 80-col mode kept their values, shared sprite regs kept bits 1-4,
     RAM targets at free cycles were written, and RAM targets at skipped cycles reported separately).
  2. !copper api shows skipped delta > 0 while the test list runs.
  3. Clears the copper list after reading !copper api.

Board prerequisites: 6510:1 (1MHz), 80 columns ON (!w80 boot on), no cart, at READY.
"""
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import c64term  # noqa: E402

PRG = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src', 'tests', 'C64', 'copper',
                   't5_copper_w80_skip.prg')


def parse_copper_api(text):
    m = re.search(
        r'(\d+) entries live.*?(\d+) written, (\d+) late, (\d+) skipped',
        text,
    )
    if not m:
        return None
    return tuple(int(x) for x in m.groups())  # live, written, late, skipped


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
    if not os.path.exists(PRG):
        sys.exit('Build first: src/tests/C64/copper/build.sh')
    con = c64term.Console(c64term.find_port())
    if not c64term.w80_showing(con):
        sys.exit('80 column screen is not showing (!w80 boot on, save)')

    c64term.option(con, 'exit clear')
    cb = parse_copper_api(c64term.option(con, 'copper api'))
    print('Before:', cb)

    c64term.load_prg(con, PRG, run=True, exit_wait=0)
    res = c64term.wait_result(con, 20.0)
    time.sleep(0.5)
    ca_raw = c64term.option(con, 'copper api').strip()
    ca = parse_copper_api(ca_raw)
    print('After :', ca_raw)

    summary = dump_mem(con, 0x4100, 0x410F)
    if summary:
        print('Summary $4100:', ' '.join('%02X' % summary.get(0x4100 + i, 0) for i in range(10)))
        print('  magic=$%02X fails=%d log=%d ovf=%d status=$%02X vic_fail=%d free_ram_fail=%d skip_ram_fail=%d shr_fail=%d' % (
            summary.get(0x4100, 0),
            summary.get(0x4101, 0) | (summary.get(0x4102, 0) << 8),
            summary.get(0x4103, 0),
            summary.get(0x4104, 0),
            summary.get(0x4105, 0),
            summary.get(0x4106, 0),
            summary.get(0x4107, 0),
            summary.get(0x4108, 0),
            summary.get(0x4109, 0),
        ))

    # Clear live list cleanly via BASIC (under 88-char BASIC input limit)
    c64term.type_lines(con, ['A=55004:B=A+2:C=A+3:POKEC,67:POKEC,72:POKEC,0:FORI=1TO7:POKEB,0:NEXT:POKEB,3'], 0.2)
    time.sleep(0.3)

    d_skipped = (ca[3] - cb[3]) if (cb and ca) else -1
    print('Skipped delta:', d_skipped)
    ok = (res == '00') and (d_skipped > 0)
    if res != '00':
        log = dump_mem(con, 0x4200, 0x42FF)
        print('First failure log bytes ($4200-$42FF):')
        for off in range(0, min(summary.get(0x4103, 0), 32) * 8, 8):
            row = [log.get(0x4200 + off + i, 0) for i in range(8)]
            print('  [%02d] id=%d sub=%d ctx=%d exp=$%02X act=$%02X ex0=$%02X ex1=$%02X det=$%02X' % (
                off // 8, row[0], row[1], row[2], row[3], row[4], row[5], row[6], row[7]))
    print('PASS' if ok else 'FAIL')
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
