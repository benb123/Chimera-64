#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Build all Chimera-64 copper / 80-col / EasyFlash PRG tests in this directory.
set -e
cd "$(dirname "$0")"
for src in \
    t2_copper_edit_timing \
    t3_copper_refusals \
    t4_copper_readback \
    t5_copper_w80_skip \
    t6_copper_nosync \
    t9_ef_bank_copies \
    t10_ef_switch_rate
do
    cl65 -t c64 -C ../c64-asm.cfg "$src.s" -o "$src.prg"
    echo "Built $src.prg"
done
