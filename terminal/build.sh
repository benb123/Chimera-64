#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds chimera-vt.prg (needs cc65). LOAD"CHIMERA-VT.PRG",8,1 and RUN.
cd "$(dirname "$0")" || exit 1
set -e
python3 gentables.py
objs=
out=chimera-vt${VDCTEST:+-test}                 # VDCTEST="-D VDCTEST": for test.py --vdc
for f in main vars irq vt100 screen history reu serial keyboard ui download vdc; do
    ca65 -g $VDCTEST $f.s -o $f.o
    objs="$objs $f.o"
done
ld65 -C chimera-vt.cfg -m $out.map -Ln $out.lbl $objs -o $out.prg
rm -f $objs
[ -n "$VDCTEST" ] || python3 - <<'E'                # the firmware's copy, for ESC T
d = open("chimera-vt.prg", "rb").read()
rows = "".join("  " + "".join(f"{b}," for b in d[i:i + 32]) + "\n" for i in range(0, len(d), 32))
open("../src/chimeraVtPrg.h", "w").write("// terminal/build.sh's chimera-vt.prg (chimeraVt.cpp)\n" + rows)
E
ls -l $out.prg
