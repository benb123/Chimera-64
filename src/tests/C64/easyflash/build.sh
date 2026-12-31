#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Build eftest.crt (the EasyFlash + 80 columns + copper test cartridge): ca65/ld65, then mkcrt.py.
set -e
cd "$(dirname "$0")"
ca65 eftest.s -o eftest.o -l eftest.lst
ld65 -C eftest.cfg eftest.o -o eftest.bin -m eftest.map
python3 mkcrt.py
