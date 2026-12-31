#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Drive the C64 through the Chimera-64's USB console, in every boot mode (6510, 65816, passive).

  c64term.py type '10 PRINT "HELLO"' 'RUN'    type lines (each ends with RETURN), e.g. a BASIC program
  c64term.py screen                           print the screen as text (the 80 column screen when it's showing)
  c64term.py ready                            wait until the screen shows READY.
  c64term.py run prog.bas                     type a BASIC listing (NEW, one line per line, RUN), print the screen
  c64term.py load test.prg [--run] [--exit S] put a PRG in C64 RAM (no drive); --run: set BASIC's end pointer and
                                              RUN; --exit S: then wait up to S seconds for the program's result at
                                              $D7FF (VICE test programs: 00 = passed) and print it.
  c64term.py opt speed 20                     a '!' command (src/remote.h has the list; e.g. show, boot, speed,
                                              reu, kernal, w80, mem, exit). Option changes need 'save' to apply.
  c64term.py save                             save the options, reset, wait for READY.
  c64term.py reset                            reset (as the Pico's RESET button) and wait for READY.
  c64term.py flash [file.uf2]                 program the firmware and wait for READY: over SWD if OpenOCD is running
                                              (it programs the .elf next to the .uf2), else BOOTSEL over USB and copy
                                              the UF2. --bootsel: always USB.
  c64term.py cmd $'!w80 screen\n' --wait 1.5  send raw console characters, print what comes back. Use $'...' (or a
                                              real newline): '...\n' in plain quotes sends a backslash and an n.

Typed text: either case types the normal (upper case) letter; escapes {CLR} {HOME} {UP} {DOWN} {LEFT} {RIGHT}
{DEL} {INST} {F1}..{F8} {RVSON} {RVSOFF} {RET} {n} (PETSCII code n). Keys go into the KERNAL's 10 key buffer, so
they only arrive while a program reads it (BASIC's prompt, INPUT, GET). Read the screen before typing: someone may
be using the C64.

The modes:
  6510 / 65816   everything above. The board is the CPU: load writes the RAM directly.
  passive        the C64's own 6510 runs. type, screen, ready and load work through the KERNAL the board serves
                 (a library one, or a copy of the C64's own while typing; one key per IRQ, ~60 a second) and its
                 REU: load stages the PRG in the REU's top bank (!reuload) and types the POKEs of an REU fetch, so
                 it needs the REU on (opt reu 512, save) and can't load below $0300. !mem shows only what the
                 6510 has written since boot. The REU's transfers end 1 cycle later than VICE's here (reulat.s).
  80 columns     (!w80 boot on, or the options menu) screen and ready read the 80 column screen (!w80 screen).
                 Test programs drawing their own screen take the VIC over from it: '!w80 off' first gives the 40
                 column screen back; the mode uses $C000-: keep test code away from there.

Single key console commands (not lines): v the screen, l the log since boot, m the turbo speed meter (active);
in passive mode p the shadow 6510's statistics, r the REU's.

openocd(cmd, timeout) runs an OpenOCD telnet command (the SWD debug probe, port 4444), e.g. from Python:
  c64term.openocd('echo "R [read_memory 0x2006c3a8 8 16]"', 5)
One command per call: the reply is read up to the first prompt, so "halt; reg; resume" in one call can leave the
core halted.

Only one program can read the port: close any other serial monitor first, and don't run two of these at once.
No pyserial needed.
"""
import argparse
import fcntl
import glob
import os
import re
import socket
import shutil
import select
import sys
import termios
import time


def probe_ports():
    """The serial ports of SWD debug probes (their UART bridge, not the Chimera's console)."""
    import subprocess
    try:
        out = subprocess.run(['ioreg', '-r', '-c', 'IOUSBHostDevice', '-l'], capture_output=True, text=True).stdout
    except OSError:
        return set()
    found = set()
    for block in re.split(r'\n(?=\+-o )', out):  # one per USB device
        if 'CMSIS' in block or 'Debugprobe' in block:
            found.update(p.replace('/dev/tty.', '/dev/cu.') for p in re.findall(r'"IODialinDevice" = "([^"]+)"', block))
    return found


def console_ports():
    """The Chimera-64's own USB console first; else a debug probe's serial port (wired to its UART, GPIO 0/1)."""
    probes = probe_ports()
    ports = sorted(glob.glob('/dev/cu.usbmodem*'))
    return [p for p in ports if p not in probes] + [p for p in ports if p in probes]


def find_port():
    ports = console_ports()
    if not ports:
        sys.exit('No /dev/cu.usbmodem* port: is the Chimera-64 (or a debug probe on its UART) connected?')
    return ports[0]


class Console:
    current = None                                     # this program's: opened again after a reset, the old one is closed

    def __init__(self, port):
        if Console.current is not None:
            os.close(Console.current)
            Console.current = None
        # A debug probe's UART: the RP2350's UART receive FIFO is 32 bytes; the console empties it every ~1ms, so
        # writes go in small pieces with short pauses.
        self.paced = port in probe_ports()
        self.fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        try:                                           # two at once take each other's replies, and c64midi.py changes the speed
            fcntl.flock(self.fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            os.close(self.fd)
            sys.exit('%s is in use by another of these tools (c64term, c64test, c64midi...): end that first' % port)
        Console.current = self.fd
        attrs = termios.tcgetattr(self.fd)
        attrs[0] = 0                                   # iflag: raw
        attrs[1] = 0                                   # oflag: raw
        attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        attrs[3] = 0                                   # lflag: no echo, no canonical mode
        attrs[4] = attrs[5] = termios.B115200
        termios.tcsetattr(self.fd, termios.TCSANOW, attrs)

    def send(self, data):
        data = data.encode('latin-1')
        step = 16 if self.paced else len(data) or 1
        for i in range(0, len(data), step):
            if i:
                time.sleep(0.002)
            part, end = data[i:i + step], time.time() + 5
            while part:                                # (the port takes what it has room for)
                try:
                    part = part[os.write(self.fd, part):]
                except BlockingIOError:
                    if time.time() > end:
                        raise
                    select.select([], [self.fd], [], 0.1)

    def read(self, seconds, until=None):
        """Everything received for `seconds`, or until the text `until` has arrived."""
        out = b''
        end = time.time() + seconds
        while time.time() < end:
            r, _, _ = select.select([self.fd], [], [], max(0.0, end - time.time()))
            if r:
                try:
                    out += os.read(self.fd, 4096)
                except BlockingIOError:
                    pass
                except OSError:                        # a reset: the USB port is gone
                    break
                if until and until.encode() in out:
                    break
        return out.decode('latin-1', 'replace')


def w80_showing(con):
    """The 80 column screen is what the C64 shows (the mode on, not switched to 40 columns)."""
    r = option(con, 'w80')
    return r.startswith('OK w80 on') and not r.startswith('OK w80 on (')


def screen(con):
    con.read(0.2)  # drop anything already waiting
    if w80_showing(con):
        con.send('!w80 screen\n')
        text = con.read(3.0, until='OK w80 screen').replace('\r', '')
        return ''.join(m + '\n' for m in re.findall(r'^\s*\d+\|(.*)$', text, re.M))
    con.send('v')
    text = con.read(3.0, until='END SCREEN').replace('\r', '')
    start = text.find('SCREEN\n')
    end = text.find('END SCREEN')
    if start < 0 or end < 0:
        return text
    return text[start + len('SCREEN\n'):end]


def wait_port(timeout=30.0):
    """The Pico's USB serial port, once it is back after a reboot."""
    end = time.time() + timeout
    while time.time() < end:
        ports = console_ports()
        if ports:
            time.sleep(0.5)  # let it settle
            try:
                return Console(ports[0])
            except OSError:
                pass
        time.sleep(0.25)
    sys.exit('The Pico did not come back on USB')


def wait_ready(timeout=30.0):
    """Reopen the port and wait until the C64 screen shows READY."""
    end = time.time() + timeout
    con = wait_port(timeout)
    while time.time() < end:
        try:
            s = screen(con)
        except OSError:
            con = wait_port(max(1.0, end - time.time()))
            continue
        if 'READY.' in s:
            return con, s
        time.sleep(0.5)
    sys.exit('No READY. on the screen')


def option(con, line):
    con.read(0.2)
    con.send('!' + line + '\n')
    return con.read(2.0, until='\n' if not line.startswith('list') else 'ROMs\n')


def reboot(con, command):
    print(option(con, command), end='')
    time.sleep(3.0)  # the port goes away while the Pico reboots and boots the C64


def mounted_rp2350():
    """The RP2350's BOOTSEL drive if it is really mounted (not a stale /Volumes directory)."""
    import subprocess
    out = subprocess.run(['mount'], capture_output=True, text=True).stdout
    for line in out.splitlines():
        if ' on /Volumes/RP2350' in line or ' on /Volumes/RPI-RP2' in line:
            return line.split(' on ', 1)[1].split(' (', 1)[0]
    return None


def bootsel_1200_baud():
    """The SDK's USB stdio reboots into BOOTSEL when the host sets 1200 baud. TinyUSB does it, on core 1:
    it works even when core 0 (which runs !bootsel) has stopped."""
    ports = console_ports()
    if not ports:
        return
    fd = os.open(ports[0], os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    attrs = termios.tcgetattr(fd)
    attrs[4] = attrs[5] = termios.B1200
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    time.sleep(0.5)
    os.close(fd)
    print('No drive after !bootsel: tried the 1200 baud reset')


OPENOCD = ('127.0.0.1', 4444)  # OpenOCD's command port, when an SWD debug probe is running


def openocd(command, timeout):
    """Run an OpenOCD command over its telnet port; returns its output, or None if OpenOCD isn't running."""
    try:
        sock = socket.create_connection(OPENOCD, timeout=2)
    except OSError:
        return None
    sock.settimeout(timeout)
    sock.sendall((command + '\n').encode())
    out = b''
    end = time.time() + timeout
    try:
        while time.time() < end:
            data = sock.recv(4096)
            if not data:
                break
            out += data
            text = out.decode('latin-1')
            # done when the prompt comes back after the command's output
            if text.count('> ') >= 2 and text.rstrip().endswith('>'):
                break
    except socket.timeout:
        pass
    sock.close()
    return re.sub(r'[^\x09\x0a\x20-\x7e]', '', out.decode('latin-1')).replace('\r', '')


def flash_swd(uf2):
    """Program the ELF next to the UF2 over SWD (OpenOCD), verify, reset. Returns False if OpenOCD isn't running."""
    elf = os.path.splitext(os.path.abspath(uf2))[0] + '.elf'
    if not os.path.exists(elf):
        sys.exit('No %s to program over SWD' % elf)
    out = openocd('program %s verify reset' % elf, 120)
    if out is None:
        return False
    if 'Verified OK' not in out:
        sys.exit('SWD programming failed:\n' + out)
    print('Programmed %s over SWD (verified), reset' % os.path.basename(elf))
    return True


def flash(con, uf2):
    print(option(con, 'bootsel'), end='')
    end = time.time() + 60
    tried1200 = False
    vol = None
    while time.time() < end and not vol:
        vol = mounted_rp2350()
        if not vol and not tried1200 and time.time() > end - 45:
            tried1200 = True
            try:
                bootsel_1200_baud()
            except (OSError, termios.error):
                pass  # the port went away: the reset worked
        time.sleep(0.25)
    if not vol:
        sys.exit('No RP2350 drive appeared (hold BOOTSEL and press RESET, then copy the UF2 by hand)')
    time.sleep(1.0)
    data = open(uf2, 'rb').read()
    with open(os.path.join(vol, os.path.basename(uf2)), 'wb') as f:  # plain write: no extended attributes
        f.write(data)
    print('Copied %s (%d bytes) to %s' % (uf2, len(data), vol))
    time.sleep(3.0)


def board_options(con):
    """The board's options ('!show') as a dict: boot, speed, reu, ..."""
    reply = option(con, 'show')
    return dict(re.findall(r'(\w+)=("[^"]*"|\S+)', reply))


def wait_result(con, exit_wait):
    end = time.time() + exit_wait
    while time.time() < end:
        r = option(con, 'exit').strip()
        if r.startswith('OK exit ') and r != 'OK exit none':
            print('Result: %s (%s)' % (r.split()[-1], 'passed' if r.endswith(' 00') else 'FAILED'))
            return r.split()[-1]
        time.sleep(1.0)
    print('Result: none within %ds' % exit_wait)
    return 'none'


def load_prg_passive(con, path, reu, run=False, exit_wait=0.0):
    """Passive mode: the real 6510 runs, the board is its REU. The PRG goes into the REU's top bank (!reuload), then
    typed POKEs fetch it into place ($DF02-$DF08, $DF01 = $91: execute now, REU to C64). Keys go in at ~60 a
    second (the board's KERNAL hook), so each line is given time."""
    data = open(path, 'rb').read()
    at, body = data[0] | (data[1] << 8), data[2:]
    if not reu.isdigit():
        sys.exit('Passive mode loads through the REU: turn it on (opt reu 512, save)')
    bank = int(reu) // 64 - 1
    base = bank << 16
    if at <= 0x2FF or not 0 < len(body) <= 0x10000 - at:
        sys.exit('Passive mode can\'t load $%04X-$%04X (it would overwrite the zero page, stack or keyboard buffer)'
                 % (at, at + len(body) - 1))
    con.read(0.1)
    for i in range(0, len(body), 112):
        con.send('!reuload %06X %s\n' % (base + i, body[i:i + 112].hex()))
    want = '%04X' % (sum(body) & 0xFFFF)
    reply = option(con, 'reusum %06X %d' % (base, len(body))).strip()
    if not reply.startswith('OK reusum ' + want):
        sys.exit('!reuload: %s, want sum %s' % (reply, want))
    n = len(body) & 0xFFFF
    lines = ['POKE57090,%d:POKE57091,%d:POKE57092,0:POKE57093,0:POKE57094,%d' % (at & 0xFF, at >> 8, bank),
             'POKE57095,%d:POKE57096,%d:POKE57098,0:POKE57089,145' % (n & 0xFF, n >> 8)]
    if run:
        end = at + len(body)
        lines.append('POKE45,%d:POKE46,%d:RUN' % (end & 0xFF, end >> 8))   # BASIC: end of program (VARTAB)
        option(con, 'exit clear')
    for line in lines:
        type_lines(con, [line], 0.3)
        time.sleep(len(line) / 50.0)
    print('Loaded %s at $%04X-$%04X (passive: through the REU, bank %d)' % (os.path.basename(path), at,
                                                                             at + len(body) - 1, bank))
    if run and exit_wait:
        return wait_result(con, exit_wait)


def load_prg(con, path, run=False, exit_wait=0.0):
    opts = board_options(con)
    if opts.get('boot') == 'passive':
        return load_prg_passive(con, path, opts.get('reu', 'off'), run, exit_wait)
    data = open(path, 'rb').read()
    at, body = data[0] | (data[1] << 8), data[2:]
    # Streamed: the console buffers its input (~1ms) and !load is silent; one checksum at the end.
    con.read(0.1)
    for i in range(0, len(body), 112):
        con.send('!load %04X %s\n' % (at + i, body[i:i + 112].hex()))
    want = '%04X' % (sum(body) & 0xFFFF)
    reply = option(con, 'sum %04X %04X' % (at, at + len(body) - 1)).strip()
    if reply != 'OK sum ' + want:
        sys.exit('!load: checksum %s, want %s' % (reply, want))
    if run:
        end = at + len(body)
        option(con, 'load 002D %02X%02X' % (end & 0xFF, end >> 8))  # BASIC: end of program (VARTAB)
    con.read(0.1)
    con.send('!sync\n')
    reply = con.read(4.0, until='\n')
    if not reply.startswith('OK'):
        sys.exit('!sync: ' + reply.strip())
    print('Loaded %s at $%04X-$%04X' % (os.path.basename(path), at, at + len(body) - 1))
    if not run:
        return
    option(con, 'exit clear')
    type_lines(con, ['RUN'], 0.3)
    if exit_wait:
        return wait_result(con, exit_wait)


def type_lines(con, lines, pace):
    for line in lines:
        con.send('>' + line + '\n')
        # The console reads every ~66ms and the C64 takes at most 10 keys at a time: give each line time.
        time.sleep(pace + len(line) * 0.01)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--port', help='default: the first /dev/cu.usbmodem*')
    ap.add_argument('--pace', type=float, default=0.3, help='seconds per typed line (plus 10ms per char)')
    sub = ap.add_subparsers(dest='what', required=True)
    t = sub.add_parser('type')
    t.add_argument('lines', nargs='+')
    sub.add_parser('screen')
    c = sub.add_parser('cmd')
    c.add_argument('chars')
    c.add_argument('--wait', type=float, default=1.0)
    r = sub.add_parser('run')
    r.add_argument('file')
    r.add_argument('--wait', type=float, default=3.0, help='seconds before reading the screen')
    o = sub.add_parser('opt')
    o.add_argument('words', nargs='+')
    sub.add_parser('reset')
    sub.add_parser('save')
    sub.add_parser('ready')
    ld = sub.add_parser('load')
    ld.add_argument('prg')
    ld.add_argument('--run', action='store_true')
    ld.add_argument('--exit', type=float, default=0.0, help='seconds to wait for the result at $D7FF')
    f = sub.add_parser('flash')
    f.add_argument('--bootsel', action='store_true', help='copy the UF2 over USB even if OpenOCD is running')
    f.add_argument('uf2', nargs='?', default=os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                                          '..', 'src', 'build', 'pico6510.uf2'))
    args = ap.parse_args()

    if args.what == 'flash' and not args.bootsel and flash_swd(args.uf2):
        if console_ports() or args.port:
            print(wait_ready(45.0)[1], end='')
        else:
            print('(no console connected: not waiting for READY)')
        return
    con = Console(args.port or find_port())
    if args.what == 'type':
        type_lines(con, args.lines, args.pace)
    elif args.what == 'screen':
        print(screen(con), end='')
    elif args.what == 'cmd':
        con.send(args.chars)
        print(con.read(args.wait), end='')
    elif args.what == 'run':
        lines = [l.rstrip('\n') for l in open(args.file) if l.strip()]
        type_lines(con, ['NEW'] + lines + ['RUN'], args.pace)
        time.sleep(args.wait)
        print(screen(con), end='')
    elif args.what == 'opt':
        print(option(con, ' '.join(args.words)), end='')
    elif args.what in ('reset', 'save'):
        reboot(con, args.what)
        print(wait_ready()[1], end='')
    elif args.what == 'flash':
        flash(con, args.uf2)
        print(wait_ready(45.0)[1], end='')
    elif args.what == 'load':
        load_prg(con, args.prg, args.run, args.exit)
    elif args.what == 'ready':
        print(wait_ready()[1], end='')


if __name__ == '__main__':
    main()
