#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""T7: Console traffic during 80 columns and the copper (guards 501e6bd).

Runs the copper80 BASIC program (50 groups on lines 60-109) while polling the screen
(c64term.screen) every 0.5s for 10 seconds over the single serial port connection.

Pass criteria (TEST_AGENT_BRIEF.md T7):
  - 0 groups late
  - 0 dropped edits
  - !w80 ring "core 1's longest gap" under 1ms (1000us)
  - 0 entries live after clear

Board prerequisites: 80 columns ON (!w80 boot on), no cart, at READY.
Usage:
  python3 tools/t7_console_copper80.py
  python3 tools/t7_console_copper80.py --secs 10 --interval 0.5
"""
import argparse
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import c64term  # noqa: E402
import c64test  # noqa: E402


def parse_copper_api_full(text):
    m = re.search(
        r'(\d+) entries live.*?(\d+) edits made, (\d+) refused, (\d+) dropped; (\d+) written, (\d+) late, (\d+) skipped',
        text,
    )
    if not m:
        return None
    return tuple(int(x) for x in m.groups())  # live, made, refused, dropped, written, late, skipped


def parse_longest_gap_us(text):
    m = re.search(r"core 1's longest gap (\d+)us, (\d+) over 1ms, (\d+) over 4ms", text)
    if not m:
        return None
    return tuple(int(x) for x in m.groups())  # gap_us, over_1ms, over_4ms


def read_w80(con):
    # option() stops at the first newline. The gap counters are on line two.
    con.read(0.2)
    con.send('!w80\n')
    return con.read(2.0, until='over 4ms').strip()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--secs', type=float, default=10.0, help='measurement window seconds (default %(default)s)')
    ap.add_argument('--interval', type=float, default=0.5, help='screen poll interval seconds (default %(default)s)')
    args = ap.parse_args()

    con = c64term.Console(c64term.find_port())
    if not c64term.w80_showing(con):
        sys.exit('80 column screen is not showing (!w80 boot on, save)')
    s = c64term.screen(con)
    if 'READY.' not in s:
        sys.exit('C64 is not at READY:\n' + s)

    c64term.type_lines(con, c64test.COPPER, 0.3)
    if not c64test.wait_screen(con, r'SET\s*$', 30)[0]:
        sys.exit('COPPER program did not print SET')
    time.sleep(1.0)

    wb_raw = read_w80(con)
    cb_raw = c64term.option(con, 'copper api').strip()
    cb = parse_copper_api_full(cb_raw)

    # Poll screen every 0.5s for the full window
    end = time.time() + args.secs
    polls = 0
    while time.time() < end:
        started = time.monotonic()
        c64term.screen(con)
        polls += 1
        time.sleep(max(0, args.interval - (time.monotonic() - started)))

    ca_raw = c64term.option(con, 'copper api').strip()
    ca = parse_copper_api_full(ca_raw)
    wa_raw = read_w80(con)

    # Clear the list
    c64term.type_lines(con, ['X'], 0.3)
    cleared = c64test.wait_screen(con, r'CLEARED\s*\n(?:.*\n)*?READY\.', 30)[0] is not None
    ce_raw = c64term.option(con, 'copper api').strip()
    ce = parse_copper_api_full(ce_raw)

    gap = parse_longest_gap_us(wa_raw)
    print('Screen polls during window:', polls)
    print('Before copper:', cb_raw)
    print('After  copper:', ca_raw)
    print('After  clear :', ce_raw)
    print('Before w80   :', wb_raw)
    print('After  w80   :', wa_raw)

    if None in (cb, ca, ce) or gap is None or not cleared:
        print('FAIL: copper=%s gap=%s cleared=%s' % ((cb, ca, ce), gap, cleared))
        sys.exit(1)

    dropped = ca[3] - cb[3]
    written = ca[4] - cb[4]
    late = ca[5] - cb[5]
    gap_us, over_1ms, over_4ms = gap
    ok = (
        cb[0] == 50
        and written >= 10000
        and late == 0
        and dropped == 0
        and gap_us < 1000
        and ce[0] == 0
    )
    print('Delta: written=%d late=%d dropped=%d | longest_gap=%dus over1ms=%d over4ms=%d | live_after_clear=%d' % (
        written, late, dropped, gap_us, over_1ms, over_4ms, ce[0]))
    print('PASS' if ok else 'FAIL')
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
