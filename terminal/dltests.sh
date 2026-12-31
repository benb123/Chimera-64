#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# dltest.py: its three sets of downloads in 80 columns, 40, with a REU, NTSC and the Chimera-64's 80 columns, at the same
# time, at the C64's own speed (~1 minute)
cd "$(dirname "$0")" || exit 1
VDCTEST="-D VDCTEST" ./build.sh > /dev/null && ./build.sh > /dev/null || exit 1
pids=
out=$(mktemp -d)
run() { python3 dltest.py "$@" > "$out/$(echo "$*" | tr -d ' ' | tr '/' '-')" 2>&1 & pids="$pids $!"; }
for part in 1/3 2/3 3/3; do
    run --set files --part $part
    run --set odd --part $part --reu 512
    run --set files --part $part --vdc
done
run --set odd --part 1/3 --forty
run --set files --part 3/3 --forty
run --set odd --part 2/3 --ntsc
run --set files --part 1/3 --ntsc
run --set full
bad=0
for p in $pids; do wait $p || bad=1; done
for f in "$out"/*; do echo "== $(basename "$f")"; grep -E "^(ok|FAIL|  |[a-z]+:|Trace|[A-Za-z]*Error|assert|after)" "$f"; done
rm -r "$out"
exit $bad
