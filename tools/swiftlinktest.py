#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""swiftlinktest.py - the SwiftLink with src/tests/C64/midi/slecho.prg running on the C64: every byte comes back, in order.

  swiftlinktest.py [--port /dev/cu.X] [--bytes 20000]     the board (!midi swiftlink; tools/swiftlink.py not running)
  swiftlinktest.py --vice                                 the same program in VICE, to test it and this

First all 256 values, then random bytes with at most 200 on the way (the program's buffer), then a pause and a few more.
"""
import argparse
import os
import random
import select
import socket
import subprocess
import sys
import time
import tty

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import swiftlink  # noqa: E402

PRG = os.path.join(HERE, "../src/tests/C64/midi/slecho.prg")


def echo(fd, data, window=200, patience=5):
    sent = got = 0
    t0 = last = time.monotonic()
    while got < len(data):
        n = min(window - (sent - got), len(data) - sent, 64)
        r, w, _ = select.select([fd], [fd] if n > 0 else [], [], 0.2)
        if w:
            sent += os.write(fd, data[sent:sent + n])
        if r:
            b = os.read(fd, 1024)
            if b != data[got:got + len(b)]:
                i = next(i for i in range(len(b)) if b[i] != data[got + i:got + i + 1][0:1][0])
                sys.exit(f"FAIL byte {got + i}: {b[i]:02x}, not {data[got + i]:02x}")
            got += len(b)
            last = time.monotonic()
        if time.monotonic() - last > patience:
            sys.exit(f"FAIL nothing for {patience}s: {sent} sent, {got} back")
    return len(data) / (time.monotonic() - t0)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--port")
    p.add_argument("--bytes", type=int, default=20000)
    p.add_argument("--vice")
    a = p.parse_args(["--vice=1" if x == "--vice" else x for x in sys.argv[1:]])
    vice = None
    if a.vice:
        srv = socket.create_server(("127.0.0.1", 0))
        vice = subprocess.Popen([os.environ.get("X64SC", "/Applications/vice-arm64-gtk3-3.10/bin/x64sc"), "-default", "+sound",
                                 "-minimized", "-autostartprgmode", "1", "-acia1", "-acia1base", "0xDE00", "-acia1mode", "1",
                                 "-acia1irq", "1", "-myaciadev", "0", "-rsdev1", f"127.0.0.1:{srv.getsockname()[1]}",
                                 "-rsdev1baud", "38400", "-limitcycles", "60000000", "-autostart", PRG],
                                stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        srv.settimeout(30)
        conn, _ = srv.accept()
        srv.settimeout(3)
        try:
            while True:                     # (it connects again as DTR changes)
                conn, _ = srv.accept()
        except OSError:
            pass
        conn.setblocking(True)
        fd = conn.fileno()
    else:
        fd = os.open(a.port or swiftlink.find_port(), os.O_RDWR | os.O_NOCTTY)
        tty.setraw(fd)
        time.sleep(0.2)
    try:
        echo(fd, bytes(range(256)))
        rng = random.Random(1)
        rate = echo(fd, bytes(rng.randrange(256) for _ in range(a.bytes)))
        time.sleep(1)
        echo(fd, b"and again")
        print(f"PASS {a.bytes + 265} bytes, there and back in order, {rate:.0f} a second (38400 baud is 3840)")
    finally:
        if vice:
            vice.kill()


main()
