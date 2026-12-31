#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""swiftlink.py - the computer's end of the Chimera-64's SwiftLink (!midi swiftlink, !save, and a reset): a modem.

  swiftlink.py                    a Hayes modem: the C64 types ATDT host:port (23 without :port), +++ and ATH to hang up
  swiftlink.py --shell            a shell on this computer, straight away (TERM=vt100: --term for another)
  swiftlink.py --shell -- vttest  or another program
  swiftlink.py --modem /dev/cu.Y  a real modem on this computer (an ESP-01 in its USB adapter): joined to the C64's port
  swiftlink.py --port /dev/cu.X   default: the second of the board's two serial ports

The modem also knows AT, ATZ, ATE0/1, ATO (back to the call) and ATDT shell (as --shell). Telnet's negotiation is taken care
of on port 23 and wherever the other end starts it. Nothing on the way is encrypted.
"""
import argparse
import fcntl
import glob
import os
import pty
import re
import select
import signal
import socket
import struct
import sys
import termios
import time
import tty

IAC, DONT, DO, WONT, WILL, SB, SE = 255, 254, 253, 252, 251, 250, 240
BINARY, ECHO, SGA, TTYPE, NAWS = 0, 1, 3, 24, 31


def find_port():
    "The board has two ports whose names differ in the last character: the console, and this one"
    groups = {}
    for p in sorted(glob.glob("/dev/cu.usbmodem*")):
        groups.setdefault(p[:-1], []).append(p)
    pairs = [g for g in groups.values() if len(g) == 2]
    if len(pairs) != 1:
        sys.exit("The Chimera-64's second serial port isn't there (!midi swiftlink, !save, reset; or --port). Ports: " +
                 (", ".join(p for g in groups.values() for p in g) or "none"))
    return pairs[0][1]


class Telnet:
    "Takes the negotiation out of what comes, and answers it"

    def __init__(self, term, active):
        self.term, self.active = term.upper().encode(), active
        self.buf = b""
        self.said = set()

    def answer(self, verb, opt):
        if (verb, opt) in self.said:
            return b""
        self.said.add((verb, opt))
        return bytes([IAC, verb, opt])

    def incoming(self, data):
        "(what's for the C64, what to send back)"
        if not self.active and not self.buf and IAC not in data:
            return data, b""
        self.buf += data
        out, back = bytearray(), bytearray()
        b, i = self.buf, 0
        while i < len(b):
            if b[i] != IAC:
                out.append(b[i])
                i += 1
                continue
            if i + 1 >= len(b):
                break
            c = b[i + 1]
            if c == IAC:
                out.append(IAC)
                i += 2
            elif c in (DO, DONT, WILL, WONT):
                if i + 2 >= len(b):
                    break
                self.active = True
                opt = b[i + 2]
                if c == DO:
                    ok = opt in (BINARY, SGA, TTYPE, NAWS)
                    back += self.answer(WILL if ok else WONT, opt)
                    if opt == NAWS:
                        back += bytes([IAC, SB, NAWS, 0, 80, 0, 24, IAC, SE])
                elif c == WILL:
                    back += self.answer(DO if opt in (BINARY, ECHO, SGA) else DONT, opt)
                i += 3
            elif c == SB:
                e = b.find(bytes([IAC, SE]), i)
                if e < 0:
                    break
                if b[i + 2:i + 4] == bytes([TTYPE, 1]):
                    back += bytes([IAC, SB, TTYPE, 0]) + self.term + bytes([IAC, SE])
                i = e + 2
            else:
                i += 2
        self.buf = b[i:]
        return bytes(out), bytes(back)

    def outgoing(self, data):
        return data.replace(b"\xff", b"\xff\xff") if self.active else data


class Modem:
    def __init__(self, fd, term, shell):
        self.fd, self.term, self.shell = fd, term, shell
        self.line = b""
        self.echo = True
        self.call = None                    # what the call reads from and writes to
        self.sock = self.pid = None
        self.online = False
        self.plus, self.last = 0, 0.0       # +++, with a second of nothing on both sides

    def write(self, data):
        while data:                         # (blocks while the C64 isn't taking any: that is the flow control)
            n = os.write(self.fd, data[:256])
            data = data[n:]

    def say(self, text):
        self.write(f"\r\n{text}\r\n".encode())

    def dial_shell(self, command=None):
        command = command or self.shell
        self.pid, fd = pty.fork()
        if self.pid == 0:
            os.environ.update(TERM=self.term, COLUMNS="80", LINES="24")
            try:
                os.execvp(command[0], command)
            finally:
                os._exit(127)
        fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
        self.call, self.telnet, self.online = fd, Telnet(self.term, False), True

    def dial(self, where):
        if where.lower() == "shell":
            self.dial_shell()
            self.say("CONNECT")
            return
        m = re.fullmatch(r"([\w.-]+)(?::(\d+))?", where)
        if not m:
            self.say("ERROR")
            return
        port = int(m.group(2) or 23)
        print(f"Dialling {m.group(1)} port {port}")
        try:
            self.sock = socket.create_connection((m.group(1), port), 15)
        except OSError as e:
            print(f"  {e}")
            self.say("NO CARRIER")
            return
        self.sock.settimeout(None)
        self.call, self.telnet, self.online = self.sock.fileno(), Telnet(self.term, port == 23), True
        self.say("CONNECT")

    def hang_up(self, tell=True):
        if self.sock:
            self.sock.close()
        elif self.call is not None:
            os.close(self.call)
        if self.pid:
            try:
                os.kill(self.pid, signal.SIGHUP)
            except ProcessLookupError:
                pass
            os.waitpid(self.pid, 0)
        self.sock = self.pid = self.call = None
        self.online = False
        if tell:
            self.say("NO CARRIER")

    def command(self, text):
        t = text.strip()
        u = t.upper()
        if not u:
            return
        if not u.startswith("AT"):
            self.say("ERROR")
            return
        m = re.match(r"ATD[TP]?\s*(.+)", t, re.I)
        if m:
            if self.call is not None:
                self.hang_up(False)
            self.dial(m.group(1).strip())
        elif u in ("ATH", "ATH0", "ATZ", "AT&F"):
            if self.call is not None:
                self.hang_up(False)
            if u != "ATH" and u != "ATH0":
                self.echo = True
            self.say("OK")
        elif u in ("ATO", "ATO0"):
            if self.call is None:
                self.say("NO CARRIER")
            else:
                self.say("CONNECT")
                self.online = True
        else:                               # (the settings of real modems: taken, and nothing to do)
            if "E0" in u:
                self.echo = False
            elif "E1" in u:
                self.echo = True
            self.say("OK")

    def from_c64(self, data):
        if not self.online:
            for c in data:
                if c in (13, 10):
                    line, self.line = self.line, b""
                    if c == 13:
                        self.command(line.decode("latin1"))
                elif c in (8, 127, 20):
                    if self.line and self.echo:
                        self.write(b"\b \b")
                    self.line = self.line[:-1]
                elif len(self.line) < 200:
                    self.line += bytes([c & 127 if c >= 0xC1 else c])     # (shifted PETSCII letters too)
                    if self.echo:
                        self.write(bytes([c]))
            return
        now = time.monotonic()
        if data.strip(b"+") == b"" and (self.plus or now - self.last > 1):
            self.plus += len(data)
        else:
            self.plus = 0
        self.last = now
        data = self.telnet.outgoing(data)
        while data:
            data = data[os.write(self.call, data):]

    def run(self):
        while True:
            wait = None
            if self.plus == 3:
                wait = max(0, self.last + 1 - time.monotonic())
            ready, _, _ = select.select([self.fd] + ([self.call] if self.online else []), [], [], wait)
            if self.plus == 3 and not ready:
                self.plus = 0
                self.online = False
                self.say("OK")
                continue
            if self.fd in ready:
                data = os.read(self.fd, 1024)
                if not data:
                    raise OSError("the port has gone")
                try:
                    self.from_c64(data)
                except OSError:
                    if self.call is None:
                        raise
                    self.hang_up()
                    continue
            if self.online and self.call in ready:
                try:
                    data = os.read(self.call, 256)
                except OSError:             # (a shell's end)
                    data = b""
                if not data:
                    self.hang_up()
                    if self.direct:
                        return
                    continue
                data, back = self.telnet.incoming(data)
                if back:
                    os.write(self.call, back)
                self.write(data)


def join(c64, path, baud):
    "The C64's port and a modem's, as if by a cable: every byte both ways, nothing else"
    speed = getattr(termios, "B%d" % baud, None)
    if speed is None:
        sys.exit(f"No such speed: {baud}")
    modem = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    fcntl.ioctl(modem, termios.TIOCEXCL)            # another program reading it would take some of the bytes
    tty.setraw(modem)
    t = termios.tcgetattr(modem)
    t[2] = (t[2] | termios.CLOCAL | termios.CREAD) & ~termios.HUPCL
    t[4] = t[5] = speed
    termios.tcsetattr(modem, termios.TCSANOW, t)
    fcntl.ioctl(modem, termios.TIOCMBIC, struct.pack("i", termios.TIOCM_DTR | termios.TIOCM_RTS))    # (some adapters: its reset)
    os.set_blocking(c64, False)
    waiting = {c64: b"", modem: b""}                # what each is still to get. (The C64 not taking any: it is kept here)
    while True:
        r, w, _ = select.select([c64, modem], [f for f in waiting if waiting[f]], [])
        for f in r:
            data = os.read(f, 1024)
            if not data:
                raise OSError("the port has gone")
            waiting[modem if f == c64 else c64] += data
        for f in w:
            try:
                waiting[f] = waiting[f][os.write(f, waiting[f][:256]):]
            except BlockingIOError:
                pass


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--port")
    p.add_argument("--modem", metavar="PORT", help="join the C64 to a modem on this serial port")
    p.add_argument("--baud", type=int, default=19200, help="the modem's speed (19200)")
    p.add_argument("--shell", action="store_true")
    p.add_argument("--term", default="vt100", help="vt100, or xterm-256color for colour")
    p.add_argument("command", nargs="*", default=[os.environ.get("SHELL", "/bin/sh")])
    a = p.parse_args()
    port = a.port or find_port()
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY)
    tty.setraw(fd)
    if a.modem:
        print(f"{port} joined to {a.modem}, {a.baud} baud. CTRL + C ends it.")
        try:
            join(fd, a.modem, a.baud)
        except KeyboardInterrupt:
            print()
        except OSError as e:
            print(f"{a.modem} or {port}: {e}")
        return
    m = Modem(fd, a.term, a.command)
    m.direct = a.shell
    print(f"{'A shell' if a.shell else 'A modem'} on {port}. CTRL + C ends it.")
    if a.shell:
        m.dial_shell()
    try:
        m.run()
    except KeyboardInterrupt:
        print()
    except OSError as e:
        print(f"{port}: {e}")
    finally:
        if m.call is not None:
            try:
                m.hang_up(False)
            except OSError:
                pass


if __name__ == "__main__":
    main()
