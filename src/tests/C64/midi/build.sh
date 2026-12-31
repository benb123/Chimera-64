#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# miditest.prg; slecho.prg (tools/swiftlinktest.py); midibg.prg and irqload.prg at $9000 (tools/midi80.py) (cc65)
cd "$(dirname "$0")" && cl65 -t none -C ../c64-asm.cfg miditest.s -o miditest.prg &&
cl65 -t none -C ../c64-asm.cfg slecho.s -o slecho.prg &&
for f in midibg irqload; do cl65 -t none --start-addr 0x9000 -C ../c64-asm.cfg $f.s -o $f.prg || exit 1; done
rm -f *.o
