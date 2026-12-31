#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""On-C64 checks of the virtual CPUs, over the USB console (c64term.py). For each CPU and speed:

  bench   the FOR loop benchmark (TI$="000000" / FORX=0TO10000:NEXT / PRINTTI), started on the jiffy interrupt
          so that it repeats. The 6510 at 1MHz must give exactly 678 with JiffyDOS and 679 with the stock KERNAL
          (the output names the KERNAL found and both numbers), as VICE does. It's the one stable check (layout
          sensitive: tools/layoutcheck.py), the 65816 at 1MHz 677-681 (fewer: too fast, more: lost bus cycles); a
          turbo speed about 679/MHz. With the 80 column screen showing they're its own: ~786 at 1MHz, ~848 with
          the colour cells (sprites 1-4's DMA in the side borders: ~11 cycles a line; switched to 40 columns 677),
          and the interpreter, not the JIT, at 40MHz and up (25-26 jiffies). The 65816's are the same (~797 at 1MHz). Check timing with it off (!w80 boot off, save).
  disk    LOAD the REU memtester from the Pi1541 (JiffyDOS or not) and compare its per-page checksums with a
          good load's. Catches lost or wrong bytes in serial bus transfers.
  memtest (--memtest) RUN the memtester, option 2 (1750 / bigger REUs), and look for "BANK 7 OK".
  w80     with the 80 column screen showing (!w80 boot on): the board's line jobs (the side borders, sprites, the
          stream restart) during the bench's run (not the typing before it): none may be skipped or late. The
          6510's turbo runs them at its batch ends, which end by the line's trigger while it shows: before
          2026-12-19 it held the CPU at 1MHz.
  w80ring  !w80 ring: the raced stream's reader (DMA E) at cycle 12 of 16 lines, against the model: all 0.
  w80print the side borders while BASIC prints without end (turbo): !w80 pair, where the two $D016 writes that open them
          really are on the bus, in cycles 56 and 57 of every line. First lines that scroll, then HOME and one line
          over and over with PEEKs of the VDC. (2026-12-25: CHROUT's hook, a read of $D6FD, did the editor's work and
          only then its bus cycle, past the check that keeps the bus clear: 1 line in 500 had its side borders closed,
          a line of the border's colour from the right side on to the left. No job was late: w80 didn't see it.)
  copper80 the copper API (v2) with the 80 columns: a BASIC program puts 50 groups on lines 60-109 (RAM $033C
          in cycle 10: the same work for the board, nothing to see), then 10s: no line jobs lost, at most 1 in 200 groups late; then a clear all edit: no entries.
          (2026-12-20: a group on every display line made each one late, held the CPU a line and took the next
          line's job: the display healed over and over.)
  w80cells then !w80 cells on for 10s (the colour cells: a badline every 8th line, the CPU held from cycle 12 to 54,
          their side border writes planned a line ahead): no line jobs lost either. The setting is put back after.
  copper40 (--copper40; needs !w80 boot on) the same list in 40 columns: the picture switches to 40 columns, and back with a
          reset at the end. !copper pause holds core 1 up as the frame's first badline ends, where it takes the
          frame's time: no group may be late for it. (2026-12-25: that time was when core 1 next looked: 25us busy
          just then, and all 50 writes of that frame came ~25 cycles late. Once in minutes by itself.)

  c64test.py                          6510:1 6510:20 65816:20, bench and disk
  c64test.py 6510:4 65816:max         the given CPU:speed pairs (speed: 1 2 4 8 20 24 32 40 48 64 max)
  c64test.py --no-disk                only the benchmark
  c64test.py --memtest                also run the memtester

The options in use before (boot mode, speed) are put back at the end. It types on the C64: don't use it while
the tests run; it won't start unless the screen shows READY (someone may be using it).

The disk test goes to the memtester's disk image itself before every load, wherever the drive was left: CD// (the
root), then CD: the image's path (--image, default C64/TESTS/17XXREU.D64). The drive is never reset: a Pi1541
reset with an image open can leave it stuck.
"""
import argparse
import re
import sys
import os
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import c64term  # noqa: E402

# TI$= clears the count, not the CIA timer behind it: a start anywhere in a jiffy gives 677 or 678 (in VICE too). So line 5
# waits for the jiffy interrupt (two WAITs miss it now and then: it can come while BASIC reads the second one). Line 6 is a
# delay: it puts the start in the middle of the part of the jiffy that gives 678; without it the result is always 677.
BENCH = ['{CLR}NEW', '5 WAIT162,1:WAIT162,1,1:WAIT162,1', '6 A=PEEK(56325)', '10 TI$="000000"', '20 FORX=0TO10000:NEXT',
         '30 PRINTTI;PEEK(58492)', 'RUN']
# $E47C, in the KERNAL's startup text, tells which one runs: the right result for a 6510 at 1MHz depends on it (both as in VICE).
KERNALS = {ord('J'): ('JiffyDOS', 678), ord('*'): ('stock KERNAL', 679)}
# A good load of the memtester ("X-MEM*"): the byte sums of $0800-$08FF, ..., $0C00-$0CFF, $0D00-$0D21.
DISK_FILE = 'X-MEM*'
DISK_IMAGE = 'C64/TESTS/17XXREU.D64'
DISK_SUMS = [30495, 20174, 25492, 7192, 7730, 966]
DISK_END = 0x0D21


class ConsoleGone(Exception):
    pass


def wait_screen(con, pattern, timeout):
    """Poll the screen until the regex matches (returns the match and the screen) or the timeout."""
    end = time.time() + timeout
    s = ''
    silent = 0
    while time.time() < end:
        s = c64term.screen(con)
        silent = silent + 1 if not s.strip() else 0
        if silent >= 3:
            raise ConsoleGone()
        m = re.search(pattern, s, re.S)
        if m:
            return m, s
        time.sleep(0.5)
    return None, s


def show(con):
    text = c64term.option(con, 'show')
    m = re.search(r'boot=(\S+) speed=(\S+)', text)
    if not m:
        sys.exit('No reply to !show: ' + text)
    return m.group(1), m.group(2)


def configure(con, boot, speed):
    """Set the boot mode and speed, save, reset; returns the console once the C64 is at READY."""
    for cmd in ('boot ' + boot, 'speed ' + speed):
        reply = c64term.option(con, cmd)
        if not reply.startswith('OK'):
            sys.exit('!%s: %s' % (cmd, reply.strip()))
    c64term.option(con, 'save')
    # Over USB the port goes away while the Pico reboots; a debug probe's UART stays, still showing the old
    # screen: give the reboot time to happen first.
    time.sleep(12.0 if con.paced else 3.0)
    return c64term.wait_ready(45.0)[0]


def bench(con, boot, speed, w80=False, before_run=None):
    c64term.type_lines(con, BENCH[:-1], 0.3)
    if before_run:
        time.sleep(0.5)
        before_run()
    c64term.type_lines(con, BENCH[-1:], 0.3)
    m, s = wait_screen(con, r'RUN\s*\n\s*(\d+)\s+(\d+)\s*\nREADY\.', 30)
    if not m:
        return False, 'no result:\n' + s
    j = int(m.group(1))
    kernal, exact = KERNALS.get(int(m.group(2)), ('unknown KERNAL', None))
    if w80 and speed == '1' and 'showing: colour cells' in c64term.option(con, 'w80 cells'):  # (a background not black too)
        ok, want = 835 <= j <= 860, '835-860 (80 columns, colour cells: 1MHz)'
    elif w80 and speed == '1':
        ok, want = 775 <= j <= 800, '775-800 (80 columns: 1MHz)'
    elif w80 and (speed == 'max' or int(speed) >= 40):
        ok, want = j <= 34, 'up to 34 (80 columns: the interpreter)'
    elif speed == '1' and boot == '6510':
        # The one stable check. Always say both numbers: the other one is right with the other KERNAL.
        ok = j == exact if exact else j in (678, 679)
        want = '%s; JiffyDOS 678, stock KERNAL 679' % (exact or '678 or 679')
    elif speed == '1':
        ok = 677 <= j <= 681
        want = '677-681'
    elif boot == '65816' and (speed == 'max' or int(speed) >= 40):  # (64 is set as max: speedFor() in settings.h)
        ok, want = j <= 24, 'up to 24 (the 65816 flat out: no JIT, ~32MHz in BASIC)'
    elif speed == 'max':
        ok, want = j < 679, 'under 679'
    else:
        # The SuperCPU bus model charges each mirrored write a stall (the write buffer, ~2-3us per loop pass
        # for X's 5 bytes): ~2.5 jiffies whatever the speed, so at 48MHz and up more than the 10% margin.
        nominal = 679 / int(speed)
        lo, hi = 0.8 * nominal, max(1.1 * nominal, nominal + 3)
        ok = lo <= j <= hi
        want = '%d-%d' % (lo, hi)
    return ok, '%d jiffies with %s (want %s)' % (j, kernal, want)


def w80_counts(con):
    """The 80 column mode's counters (!w80): line jobs, lines skipped, jobs too late; None if it isn't showing."""
    if not c64term.w80_showing(con):
        return None
    r = c64term.option(con, 'w80')
    m = re.search(r'(\d+) line jobs, .*?(\d+) lines skipped, (\d+) too late', r)
    return tuple(int(x) for x in m.groups()) if m else None


def w80_check(before, after):
    if before is None or after is None:
        return False, 'no counters (before %s, after %s)' % (before, after)
    jobs, skipped, late = (a - b for a, b in zip(after, before))
    # At 1MHz one or two in a run of ~160000 come late (the cycle a read's result shows up in): no more.
    ok = jobs > 0 and skipped + late <= jobs // 50000
    return ok, '%d line jobs, %d lines skipped, %d too late (want jobs, at most 1 in 50000 skipped or late)' % (
        jobs, skipped, late)


def ring_slips(d):
    """[(line, seen - model)] in order -> the ones that are wrong. The reader counts on through the frame, so a byte lost
    stays lost to its end: a -1 with a right one further down the same frame was only read before that cycle's fetch."""
    bad = []
    for i, (line, x) in enumerate(d):
        after = d[i + 1] if i + 1 < len(d) else None   # (1.5 to 12 ms later: a bigger line is in the same frame)
        if x and not (x == -1 and after and after[0] > line and after[1] == 0):
            bad.append((line, x))
    return bad


def w80_ring(con):
    """The raced stream (!w80 ring): DMA E's place at cycle 12 of 16 lines against the model's, as !w80 test checks with
    the CPU held. Each must be 0: -1 was line 260's restart landing after fetch 59 (2026-12-20: every line a byte late,
    a column of the paper at the window's left, the cursor split)."""
    con.read(0.2)
    con.send('!midi\n')
    if re.search(r'\(now: (?!off)', con.read(0.8)):   # the model's table is where the MIDI code is: not filled in
        return None, 'reader not checked: no model with MIDI on (!midi off, !save)'
    for _ in range(3):                                 # (again if one is left that can't be told: the frame's last)
        con.send('!w80 ring\n')
        r = con.read(3.0)
        m = re.search(r'as !w80 test\):((?: \d+:-?\d+)+)', r)
        if not m:
            return False, 'no !w80 ring answer'
        d = [tuple(map(int, x.split(':'))) for x in m.group(1).split()]
        bad = ring_slips(d)
        if not bad or any(x != -1 for _, x in bad) or len(bad) > 1:
            break
    return not bad, 'reader against the model at cycle 12: %s (want all 0, or a lone -1 read early)' % ' '.join(str(x) for _, x in d)


def w80_cells(con, secs=10.0):
    """The colour cells (!w80 cells on: DEN on, a badline every 8th line, the CPU held from cycle 12 to 54; their side
    border writes planned a line ahead) for a while: no line jobs lost either. The setting is put back after."""
    was = 'w80 cells on' in c64term.option(con, 'w80 cells')
    c64term.option(con, 'w80 cells on')
    time.sleep(1.0)                           # (switching on writes the colour RAM: ~16 lines' jobs left out)
    before = w80_counts(con)
    time.sleep(secs)
    after = w80_counts(con)
    rok, rdetail = w80_ring(con)
    c64term.option(con, 'w80 cells ' + ('on' if was else 'off'))
    ok, detail = w80_check(before, after)
    return ok and rok is not False, 'colour cells %.0fs: %s; %s' % (secs, detail, rdetail)


# Each prints until a key. Nothing flashes: the same text in the same place, or scrolled.
PRINTS = [('scroll', ['{CLR}NEW', '10 PRINT"MERRY CHRISTMAS":GETK$:IFK$=""THEN10', '20 PRINT"DONE"', 'RUN']),
          ('in place', ['{CLR}NEW', '10 PRINT"{HOME}MERRY CHRISTMAS":A=PEEK(54784)+PEEK(54785):GETK$:IFK$=""THEN10',
                        '20 PRINT"DONE"', 'RUN'])]


def w80_pair(con, runs):
    """!w80 pair that many times (~2s each): (lines looked at, lines with the pair in 56 and 57, the last wrong ones)."""
    lines = right = 0
    wrong = []
    for _ in range(runs):
        con.read(0.2)
        con.send('!w80 pair\n')
        r = con.read(12.0, until='59: ')
        r = (r + con.read(0.8)).replace('\r', '')   # (the wrong lines' log after it)
        m = re.search(r'OK w80 pair: (\d+) lines, \d+ by DMA: (\d+) right', r)
        if not m:
            return None
        lines += int(m.group(1))
        right += int(m.group(2))
        wrong += re.findall(r'^\s+(\d+: .*)$', r, re.M)
    return lines, right, wrong


def w80_print(con):
    """The side borders' $D016 pair while a BASIC program prints (see the docstring): right in every line."""
    good, out = True, []
    for name, prog in PRINTS:
        c64term.type_lines(con, prog, 0.3)
        time.sleep(3.0)                       # (typing itself costs line jobs)
        b, p, a = w80_counts(con), w80_pair(con, 4), w80_counts(con)
        c64term.type_lines(con, ['X'], 0.3)
        if not wait_screen(con, r'DONE\s*\n(?:.*\n)*?READY\.', 30)[0]:
            return False, '%s: the program didn\'t run or end' % name
        if p is None:
            return False, '%s: no !w80 pair answer' % name
        lines, right, wrong = p
        ok, detail = w80_check(b, a)
        good = good and ok and lines >= 4000 and right == lines
        out.append('%s: the pair right in %d of %d lines (want all, at least 4000)%s; %s' % (
            name, right, lines, ', last wrong %s' % wrong[-1] if wrong else '', detail))
    return good, '; '.join(out)


COPPER = ['{CLR}NEW', '10 A=55004:B=A+2:C=A+3:POKEC,67:POKEC,72:POKEC,0',
          '20 FORL=60TO109:WAITC,16,16:POKEB,L:POKEB,0:GOSUB70:NEXT',
          '30 DATA10,60,3,0,255,0', '40 PRINT"SET":POKE198,0', '50 GETK$:IFK$=""THEN50',
          '60 FORI=1TO7:POKEB,0:NEXT:POKEB,3:FORT=1TO200:NEXT:PRINT"CLEARED":END',
          '70 FORI=1TO6:READD:POKEB,D:NEXT:RESTORE:RETURN', 'RUN']


def copper_api(con):
    r = c64term.option(con, 'copper api')
    m = re.search(r'(\d+) entries live.*?(\d+) written, (\d+) late', r)
    return tuple(int(x) for x in m.groups()) if m else None


def copper80(con, secs=10.0):
    """The copper API's list with the 80 columns showing: 50 groups on display lines (see the docstring)."""
    c64term.type_lines(con, COPPER, 0.3)
    if not wait_screen(con, r'SET\s*$', 30)[0]:
        return False, 'the program didn\'t set its list'
    time.sleep(1.0)
    # (Each console answer stalls core 1 ~40-70ms: the groups then late. The copper's counters read last before the
    # window and first after it: one stall in it.)
    b = w80_counts(con)
    cb = copper_api(con)
    time.sleep(secs)
    ca = copper_api(con)
    a = w80_counts(con)
    c64term.type_lines(con, ['X'], 0.3)      # (GET: on to the clear)
    m = wait_screen(con, r'CLEARED\s*\n(?:.*\n)*?READY\.', 30)[0]
    ce = copper_api(con)
    if None in (b, a, cb, ca, ce) or not m:
        return False, 'no counters or no CLEARED (%s %s %s %s %s)' % (b, a, cb, ca, ce)
    ok, detail = w80_check(b, a)
    written, late = ca[1] - cb[1], ca[2] - cb[2]
    cok = cb[0] == 50 and written >= 20000 and late * 200 <= written and ce[0] == 0
    return ok and cok, '%s; copper: %d entries, %d written, %d late (want 50, at least 20000, at most 1 in 200), ' \
        '%d entries after the clear (want 0)' % (detail, cb[0], written, late, ce[0])


def copper40(con):
    """The copper API's list in 40 columns, core 1 held up at the frame's sync (see the docstring)."""
    c64term.option(con, 'w80 off')
    time.sleep(1.5)
    c64term.type_lines(con, COPPER, 0.3)
    if not wait_screen(con, r'SET\s*$', 30)[0]:
        return False, 'the program didn\'t set its list'
    time.sleep(1.0)
    b = copper_api(con)
    r, pauses = '', 0
    for us in (10, 18, 25, 35, 45, 55) * 3:
        r = c64term.option(con, 'copper pause %d' % us)
        pauses += 'OK copper pause' in r
        time.sleep(0.1)
    a = copper_api(con)
    m = re.search(r'(\d+) syncs put right', r)
    c64term.type_lines(con, ['X'], 0.3)
    wait_screen(con, r'CLEARED\s*\n(?:.*\n)*?READY\.', 30)
    if None in (b, a, m):
        return False, 'no counters (%s %s %s)' % (b, a, r[-80:])
    written, late = a[1] - b[1], a[2] - b[2]
    return pauses == 18 and a[0] == 50 and written >= 5000 and late * 200 <= written and int(m.group(1)) >= 8, \
        '%d entries, %d written, %d late (want 50, at least 5000, at most 1 in 200); %d pauses (want 18), %s syncs put ' \
        'right (want 8 or more)' % (a[0], written, late, pauses, m.group(1))


def mem(con, start, end):
    data = {}
    for a in range(start, end + 1, 0x100):
        con.read(0.1)
        con.send('!mem %04X %04X\n' % (a, min(a + 0xFF, end)))
        text = con.read(3.0, until='OK mem')
        for line in text.splitlines():
            m = re.match(r'([0-9A-F]{4}):((?: [0-9A-F]{2})+)', line.strip())
            if m:
                for i, b in enumerate(m.group(2).split()):
                    data[int(m.group(1), 16) + i] = int(b, 16)
    return data


def disk(con, image):
    lines = ['OPEN15,8,15,"CD//":CLOSE15', 'OPEN15,8,15,"CD:%s":CLOSE15' % image]   # the root, then the image
    lines += ['{CLR}FORI=2049TO%d:POKEI,0:NEXT' % DISK_END]             # no bytes left from an earlier load
    for line in lines:
        c64term.type_lines(con, [line], 0.3)
        if not wait_screen(con, r'READY\.\s*$', 30)[0]:
            return False, 'stuck after: ' + line
        time.sleep(1.5)  # the drive changing directory
    c64term.type_lines(con, ['{CLR}LOAD"%s",8' % DISK_FILE], 0.3)
    m, s = wait_screen(con, r'LOADING\s*\nREADY\.|ERROR', 60)
    if not m or 'ERROR' in m.group(0):
        return False, 'LOAD failed:\n' + s
    data = mem(con, 0x0800, DISK_END)
    if len(data) != DISK_END - 0x0800 + 1:
        return False, '!mem returned %d of %d bytes' % (len(data), DISK_END - 0x0800 + 1)
    sums = [sum(data[a] for a in range(p << 8, min((p << 8) + 0xFF, DISK_END) + 1)) for p in range(8, 14)]
    return sums == DISK_SUMS, 'page sums %s%s' % (' '.join(map(str, sums)),
                                                   '' if sums == DISK_SUMS else ' (want %s)' % ' '.join(map(str, DISK_SUMS)))


def memtest(con):
    c64term.type_lines(con, ['RUN'], 0.3)
    if not wait_screen(con, r'OPTION 2', 30)[0]:
        return False, 'no memtester intro'
    # It reads the keyboard matrix itself ($DC01): held keys (!key), not the keyboard buffer. SPACE leaves the intro.
    con.send('!key space 300\n')
    if not wait_screen(con, r'UNIT \(2\)', 30)[0]:
        return False, 'no memtester menu'
    con.send('!key 2 300\n')
    m, s = wait_screen(con, r'READY\.\s*$', 120)
    ok = bool(m) and re.search(r'.ANK 7 OK', s) is not None    # lower case set: the screen shows its B as #
    return ok, 'BANK 7 OK' if ok else 'screen:\n' + s


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('configs', nargs='*', default=['6510:1', '6510:20', '65816:20'], help='CPU:speed')
    ap.add_argument('--no-disk', action='store_true', help='skip the disk load test')
    ap.add_argument('--memtest', action='store_true', help='also run the REU memtester (needs the disk test)')
    ap.add_argument('--image', default=DISK_IMAGE, help='the memtester image\'s path from the root (default %(default)s)')
    ap.add_argument('--copper40', action='store_true', help='also the copper in 40 columns (switches the picture, then a reset)')
    args = ap.parse_args()

    con = c64term.Console(c64term.find_port())
    s = c64term.screen(con)
    if 'READY.' not in s:
        sys.exit('The C64 is not at READY: not starting (someone may be using it)\n' + s)
    old_boot, old_speed = show(con)
    print('Options now: boot=%s speed=%s (put back at the end)' % (old_boot, old_speed))

    failed = 0
    restore = True
    now = (old_boot, old_speed)                   # the options the board has (no reset to put back the same)
    try:
        for cfg in args.configs:
            boot, _, speed = cfg.partition(':')
            speed = speed or '1'
            try:
                con = configure(con, boot, speed)
                now = (boot, speed)
            except SystemExit as e:  # the Pico didn't come back after the reboot
                print('FAIL  %-12s reboot   %s' % (cfg, e))
                raise ConsoleGone()
            # The w80 counters from just before RUN: typing in 80 columns skips line jobs now and then (the
            # editor's work on core 0, at 1MHz too), the program's run mustn't.
            w80 = [w80_counts(con)]
            mark = (lambda: w80.__setitem__(0, w80_counts(con))) if w80[0] is not None else None
            tests = [('bench', lambda: bench(con, boot, speed, mark is not None, mark))]
            if mark:
                tests.append(('w80', lambda: w80_check(w80[0], w80_counts(con))))
                tests.append(('w80ring', lambda: w80_ring(con)))
                if speed != '1':              # (at 1MHz the 1MHz core queues the pair itself)
                    tests.append(('w80print', lambda: w80_print(con)))
                tests.append(('copper80', lambda: copper80(con)))
                tests.append(('w80cells', lambda: w80_cells(con)))
            if not args.no_disk:
                tests.append(('disk', lambda: disk(con, args.image)))
                if args.memtest:
                    tests.append(('memtest', lambda: memtest(con)))
            if args.copper40 and mark:            # (last: it leaves the 40 columns showing, till the reset)
                tests.append(('copper40', lambda: copper40(con)))
            for name, test in tests:
                if name == 'copper40':
                    now = None
                ok, detail = test()
                failed += ok is not None and not ok
                print('%s  %-12s %-8s %s' % ('SKIP' if ok is None else 'PASS' if ok else 'FAIL', cfg, name, detail), flush=True)
                if not ok and name == 'disk':
                    break  # no memtester to run
    except ConsoleGone:
        print('The USB console stopped answering (the C64 may still be fine). Press the Pico\'s RESET; the options '
              'were left as boot=%s speed=%s, not put back to boot=%s speed=%s.' % (boot, speed, old_boot, old_speed))
        failed += 1
        restore = False
    finally:
        if restore and now == (old_boot, old_speed):
            print('Options as they were: boot=%s speed=%s (no reset)' % now)
        elif restore:
            print('Putting back boot=%s speed=%s' % (old_boot, old_speed))
            try:
                configure(con, old_boot, old_speed)
            except (SystemExit, OSError) as e:
                print('Could not: %s. Press the Pico\'s RESET, then: c64term.py opt boot %s; c64term.py opt speed %s; '
                      'c64term.py save' % (e, old_boot, old_speed))
                failed += 1
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
