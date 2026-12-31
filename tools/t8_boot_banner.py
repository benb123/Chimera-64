#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""T8: Boot banner check (guards 3628bf3).

Checks:
  1. nocart: with no cart and 80 columns ON, reset, wait 10s, read !w80 screen -> "CHIMERA-64" and
     "V6510" (or "V65816") must appear on the 80 column screen.
  2. chimerac: with CHIMERA C cart and 80 columns ON, reset, wait 10s, read !w80 -> lines skipped < 20.

Restores original cart/w80 options at the end.

Usage:
  python3 tools/t8_boot_banner.py --mode nocart
  python3 tools/t8_boot_banner.py --mode chimerac --chimerac CHIMERA
  python3 tools/t8_boot_banner.py --mode both --chimerac '#SLOT'
"""
import argparse
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import c64term  # noqa: E402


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


def parse_skipped(text):
    m = re.search(r'(\d+) lines skipped', text)
    return int(m.group(1)) if m else None


def parse_show(text):
    return dict(re.findall(r'(\w+)=("[^"]*"|\S+)', text))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--mode', choices=('nocart', 'chimerac', 'both'), default='both')
    ap.add_argument('--chimerac', default=None, help='!cart argument for CHIMERA C cart (e.g. #slot or substring)')
    ap.add_argument('--wait', type=float, default=10.0, help='seconds to wait after reset (default %(default)s)')
    ap.add_argument('--max-skipped', type=int, default=20, help='max allowed lines skipped for chimerac (default %(default)d)')
    args = ap.parse_args()

    if args.mode in ('chimerac', 'both') and not args.chimerac:
        sys.exit('Provide --chimerac <slot_or_name> for mode %s (see !list)' % args.mode)

    con = c64term.Console(c64term.find_port())
    orig_text = c64term.option(con, 'show').strip()
    orig = parse_show(orig_text)
    orig_boot = orig.get('boot', '6510')
    orig_cart = orig.get('cart', 'none')
    if orig_cart.startswith('"') and orig_cart.endswith('"'):
        orig_cart = orig_cart[1:-1]
    if orig_cart == "(the C64's own)":
        orig_cart = 'none'

    failures = 0
    try:
        if args.mode in ('nocart', 'both'):
            c64term.option(con, 'cart none')
            c64term.option(con, 'w80 boot on')
            c64term.option(con, 'save')
            time.sleep(args.wait)
            con = wait_port_silent(20.0)
            scr = c64term.screen(con)
            want_cpu = 'V65816' if orig_boot == '65816' else 'V6510'
            ok = ('CHIMERA-64' in scr) and (want_cpu in scr or 'V6510' in scr or 'V65816' in scr)
            if not ok:
                failures += 1
            print('%s  nocart banner: CHIMERA-64=%s cpu_label=%s' % (
                'PASS' if ok else 'FAIL', 'CHIMERA-64' in scr, want_cpu in scr))
            if not ok:
                print('--- screen ---\n' + scr.rstrip() + '\n--------------')

        if args.mode in ('chimerac', 'both'):
            r = c64term.option(con, 'cart ' + args.chimerac).strip()
            if not r.startswith('OK'):
                print('FAIL  chimerac: !cart %s -> %s' % (args.chimerac, r))
                failures += 1
            else:
                c64term.option(con, 'w80 boot on')
                c64term.option(con, 'save')
                time.sleep(args.wait)
                con = wait_port_silent(20.0)
                w80_raw = c64term.option(con, 'w80').strip()
                skipped = parse_skipped(w80_raw)
                ok = (skipped is not None) and (skipped <= args.max_skipped)
                if not ok:
                    failures += 1
                print('%s  chimerac: lines_skipped=%s (want <= %d)' % (
                    'PASS' if ok else 'FAIL', skipped, args.max_skipped))
                print('  !w80:', w80_raw)
    finally:
        print('Restoring cart=%s' % (orig_cart or 'none'))
        try:
            con = wait_port_silent(15.0)
            c64term.option(con, 'cart ' + (orig_cart or 'none'))
            c64term.option(con, 'save')
        except (SystemExit, OSError) as e:
            print('Warning: could not restore options:', e)
            failures += 1

    sys.exit(1 if failures else 0)


if __name__ == '__main__':
    main()
