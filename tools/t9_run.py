#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""T9 runner: EasyFlash bank copies (banks 1-7) under 80 columns + line 47 copper write (guards d4139d9).

Board prerequisites: 80 columns ON (!w80 boot on), EasyFlash 8-bank cart installed (e.g. slot 23 eftest.crt
after it has finished to READY), 6510:1 (or 65816:1 / turbo).

Checks:
  1. !w80 restarted delta == 0 ("(0 restarted)")
  2. t9_ef_bank_copies.prg $D7FF == $00 (planned line 47 copper RAM write made every frame)
"""
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import c64term  # noqa: E402

PRG = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src', 'tests', 'C64', 'copper',
                   't9_ef_bank_copies.prg')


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
    if not os.path.exists(PRG):
        sys.exit('Build first: src/tests/C64/copper/build.sh')
    con = c64term.Console(c64term.find_port())
    screen = c64term.screen(con)
    if 'EASYFLASH + 80 COLUMNS + COPPER TEST' not in screen or 'READY.' not in screen:
        sys.exit('Expected EasyFlash test cart at READY before loading:\n' + screen)
    if not c64term.w80_showing(con):
        sys.exit('80 column screen is not showing (!w80 boot on, save)')

    c64term.option(con, 'exit clear')
    wb = parse_w80(c64term.option(con, 'w80'))
    c64term.load_prg(con, PRG, run=True, exit_wait=0)
    res = c64term.wait_result(con, 30.0)
    wa_raw = c64term.option(con, 'w80').strip()
    wa = parse_w80(wa_raw)
    print('!w80 after:', wa_raw)

    summary = dump_mem(con, 0x4100, 0x410F)
    if res == 'none' or summary.get(0x4100) != 0xA5 or not all(a in summary for a in range(0x4100, 0x410A)):
        sys.exit('Incomplete T9 result (%s), raw summary: %s' % (res, summary))
    if summary[0x4109] & 0x8F != 0x82:
        sys.exit('Copper unlock failed: $%02X' % summary[0x4109])
    frames = summary.get(0x4105, 0) | (summary.get(0x4106, 0) << 8)
    misses = summary.get(0x4101, 0) | (summary.get(0x4102, 0) << 8)
    switches = summary.get(0x4107, 0) | (summary.get(0x4108, 0) << 8)
    print('C64 test: result=%s frames=%d switches=%d line47_misses=%d' % (res, frames, switches, misses))

    if wb and wa:
        dj, ds, dl, dr = (a - b for a, b in zip(wa, wb))
        print('!w80 delta: jobs=%d skipped=%d too_late=%d restarted=%d' % (dj, ds, dl, dr))
        ok = (res == '00') and dr == 0 and frames == 500 and switches > 0 and misses == 0
    else:
        print('Could not parse !w80 counters')
        ok = False

    print('PASS' if ok else 'FAIL')
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
