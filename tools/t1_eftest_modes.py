#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""T1: Run the EasyFlash test cart (library slot 23) across CPU modes and speeds.

Guards README.md EasyFlash row: "6510 and 65816, 1MHz and turbo, 80 columns, copper".
Runs 3 times each in: 6510:1, 6510:20, 65816:1, 65816:20, 65816:max.
Each measured run starts from plain !reset after an unscored !save boot
with NO console traffic until ~21s later, then reads the 80-column screen and !w80 counters.
COPPER FAIL $xxxx counts failed comparisons and queue timeouts, not a case ID.
Pass criterion: "ALL OK" on the screen in every run.

Usage:
  python3 tools/t1_eftest_modes.py
  python3 tools/t1_eftest_modes.py --cart '#23' --runs 3 --wait 21 6510:1 6510:20
"""
import argparse
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import c64term  # noqa: E402

DEFAULT_MODES = ['6510:1', '6510:20', '65816:1', '65816:20', '65816:max']


def parse_w80(text):
    m = re.search(
        r'(\d+) line jobs, .*?(\d+) lines skipped, (\d+) too late, \d+ syncs \((\d+) restarted\)',
        text,
    )
    if not m:
        return None
    return tuple(int(x) for x in m.groups())  # jobs, skipped, late, restarted


def wait_port_silent(timeout=20.0):
    end = time.time() + timeout
    while time.time() < end:
        ports = c64term.console_ports()
        if ports:
            try:
                return c64term.Console(ports[0])
            except OSError:
                pass
        time.sleep(0.25)
    sys.exit('The Pico did not come back on USB')


def parse_show(text):
    opts = dict(re.findall(r'(\w+)=("[^"]*"|\S+)', text))
    return opts


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('modes', nargs='*', default=DEFAULT_MODES, help='CPU:speed pairs')
    ap.add_argument('--cart', default='#23', help='cartridge argument for !cart (default %(default)s)')
    ap.add_argument('--runs', type=int, default=3, help='runs per mode (default %(default)d)')
    ap.add_argument('--wait', type=float, default=21.0, help='silent wait seconds after reset (default %(default)s)')
    args = ap.parse_args()

    con = c64term.Console(c64term.find_port())
    orig_text = c64term.option(con, 'show').strip()
    orig = parse_show(orig_text)
    print('Original options:', orig_text)
    orig_boot = orig.get('boot', '6510')
    orig_speed = orig.get('speed', '1')
    orig_cart = orig.get('cart', 'none')
    if orig_cart.startswith('"') and orig_cart.endswith('"'):
        orig_cart = orig_cart[1:-1]
    if orig_cart == "(the C64's own)":
        orig_cart = 'none'

    failures = 0
    results = []
    try:
        for mode in args.modes:
            boot, _, speed = mode.partition(':')
            speed = speed or '1'
            for cmd in ('boot ' + boot, 'speed ' + speed, 'cart ' + args.cart, 'w80 boot on'):
                r = c64term.option(con, cmd).strip()
                if not r.startswith('OK'):
                    sys.exit('Setup failed for %s: !%s -> %s' % (mode, cmd, r))
            c64term.option(con, 'save')
            time.sleep(args.wait)
            con = wait_port_silent()
            print('%s unscored save boot:\n%s' % (mode, c64term.screen(con).rstrip()), flush=True)
            for run_idx in range(1, args.runs + 1):
                reply = c64term.option(con, 'reset')
                if not reply.startswith('OK'):
                    sys.exit('Reset failed for %s: %s' % (mode, reply))

                # STRICTLY NO CONSOLE TRAFFIC during the test window
                time.sleep(args.wait)
                con = wait_port_silent(20.0)
                scr = c64term.screen(con)
                w80_raw = c64term.option(con, 'w80').strip()
                w80 = parse_w80(w80_raw)
                ok = 'ALL OK' in scr
                if not ok:
                    failures += 1
                w80_str = (
                    'jobs=%d skipped=%d late=%d restarted=%d' % w80
                    if w80 else 'w80_unparsed=' + w80_raw
                )
                print('%s  %-10s run %d/%d  %s' % ('PASS' if ok else 'FAIL', mode, run_idx, args.runs, w80_str),
                      flush=True)
                if not ok:
                    print('Copper counters:', c64term.option(con, 'copper api').strip())
                    print('--- screen ---\n' + scr.rstrip() + '\n--------------', flush=True)
                results.append((mode, run_idx, ok, w80))
    finally:
        print('Restoring options: boot=%s speed=%s cart=%s' % (orig_boot, orig_speed, orig_cart))
        try:
            con = wait_port_silent(15.0)
            c64term.option(con, 'boot ' + orig_boot)
            c64term.option(con, 'speed ' + orig_speed)
            c64term.option(con, 'cart ' + (orig_cart or 'none'))
            c64term.option(con, 'save')
        except (SystemExit, OSError) as e:
            print('Warning: could not restore options:', e)
            failures += 1

    print('\nSummary: %d/%d passed' % (sum(1 for r in results if r[2]), len(results)))
    sys.exit(1 if failures else 0)


if __name__ == '__main__':
    main()
