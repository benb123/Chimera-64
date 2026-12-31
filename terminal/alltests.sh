#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# test.py without a REU, with one, and NTSC with one; and the Chimera-64's 80 columns (vdc.s) on VICE's C128. All at
# the same time (~30s)
cd "$(dirname "$0")" || exit 1
VDCTEST="-D VDCTEST" ./build.sh > /dev/null && ./build.sh > /dev/null || exit 1
python3 test.py "$@" & a=$!
python3 test.py --reu 512 "$@" & b=$!
python3 test.py --reu 512 --ntsc "$@" & c=$!
python3 test.py --vdc "$@" & d=$!
python3 test.py --vdc --reu 512 "$@" & e=$!
bad=0
for p in $a $b $c $d $e; do wait $p || bad=1; done
exit $bad
