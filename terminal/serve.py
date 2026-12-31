#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""A shell for Chimera-VT over TCP, for VICE's RS232 or a WiFi modem (ATDT host:port).

  python3 serve.py                      your shell, on 127.0.0.1:6400
  python3 serve.py --port 6400 -- vttest
  python3 serve.py --baud 9600          send no faster than this (VICE's ACIA has no flow control)

There is no password and nothing is encrypted: whoever connects has your account. So it listens on this computer only;
--listen 0.0.0.0 lets a WiFi modem in, for a network you trust.
"""
import argparse
import fcntl
import os
import pty
import select
import signal
import socket
import struct
import termios
import time


def session(conn, command, rate, term):
    pid, fd = pty.fork()
    if pid == 0:
        os.environ.update(TERM=term, COLUMNS="80", LINES="24")
        os.execvp(command[0], command)
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
    free = time.monotonic()
    try:
        while True:
            wait = free - time.monotonic()
            ready, _, _ = select.select([conn] + ([fd] if wait <= 0 else []), [], [], max(wait, 0) or None)
            if conn in ready:
                data = conn.recv(256)
                if not data:
                    break
                os.write(fd, data)
            if fd in ready:
                data = os.read(fd, 48)
                if not data:
                    break
                conn.sendall(data)
                free = max(free, time.monotonic()) + len(data) * 10 / rate
    except OSError:
        pass
    finally:
        os.close(fd)
        try:
            os.kill(pid, signal.SIGHUP)
        except ProcessLookupError:
            pass
        os.waitpid(pid, 0)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--listen", default="127.0.0.1")
    p.add_argument("--port", type=int, default=6400)
    p.add_argument("--baud", type=int, default=19200)
    p.add_argument("--term", default="vt100", help="TERM: vt100, or xterm-256color for colour")
    p.add_argument("command", nargs="*", default=[os.environ.get("SHELL", "/bin/sh")])
    a = p.parse_args()
    with socket.create_server((a.listen, a.port)) as server:
        print(f"Listening on {a.listen}:{a.port}")
        while True:
            conn, who = server.accept()
            print("Connected:", who[0])
            with conn:
                conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                session(conn, a.command, a.baud * 0.97, a.term)
            print("Closed")


main()
