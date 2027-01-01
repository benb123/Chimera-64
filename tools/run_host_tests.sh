#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build and run the CPU cores' host tests on this computer (not the Pico), in parallel.
#
#   tools/run_host_tests.sh            1,000,000 random cases per differential test (~1 minute)
#   tools/run_host_tests.sh 3000000    more cases
#   VICE_ROMS=.../share/vice/C64 tools/run_host_tests.sh   where VICE's C64 ROM images are, for the two tests that need them
#
# (test_z80exec, test_z80: only where src/z80 is)
#   test_z80exec   instruction decoder against z80_tick at arbitrary T-state boundaries
#   test_z80       Z80 T-states, bus, ALU, interrupts and optional C128 KERNAL handoff
#   test_w65cyc    the 1MHz 65816 interpreter against the full core, bus cycle by bus cycle
#   test_w65fast   the 65816 turbo interpreter against the full core, instruction by instruction
#   test_m65fast   the 6510 turbo interpreter against the cycle exact 6510 core (m6502.h)
#   test_shadow    the passive mode's shadow 6510 following a 6510 booting the C64 from the bus alone (needs
#                  VICE's KERNAL and BASIC ROMs: SKIP without them)
#   test_diagram   the diagnostic's RAM tests against simulated RAM faults
#   test_diagcia   its CIA tests against simulated CIA faults
#   test_diagvicsid  its VIC-II and SID tests against simulated faults
#   test_diagpage  its scrolling page against a simulated VIC-II
#   test_optionsview  the options menu's scrolling view against a simulated VIC-II
#   test_optionspage  its page, as in the firmware: every frame's pixels, and that nothing flashes (needs VICE's
#                  character ROM: SKIP without it)
#   test_midi      the MIDI interfaces (6850, 6840) against a simulated UART, and their two cores against each other
#   test_swiftlink the SwiftLink's 6551: its registers, timing, flow control and interrupts, and the two cores
#   test_siddrums  the SID drums: finding the tune, its drums, their note offs, through the capture's queue
#
#   test_w80font   the 80 columns' characters as programs see them in the VDC's memory
#   test_df00      what each EasyFlash cartridge has at $DF00, RAM or the REU, as saved
#   test_esprom    installing the ESP-01's firmware, against a simulated ESP8266 boot ROM
#
# Exits non-zero if any test fails. (src/65816/test_w65816.c is not run: it was written for the 65816 core's
# earlier per-cycle API and no longer builds.)
ITERS=${1:-1000000}
SRC="$(cd "$(dirname "$0")/../src" && pwd)"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT

build_and_run() {  # name source
  local cc=cc; case $2 in *.cpp) cc='c++ -std=c++17';; esac
  if ! $cc -I"$OUT" -O2 -DITERS="$ITERS" -o "$OUT/$1" "$2" > "$OUT/$1.log" 2>&1; then
    echo "BUILD FAILED" >> "$OUT/$1.log"; return 1
  fi
  "$OUT/$1" >> "$OUT/$1.log" 2>&1
}

TESTS="test_w65cyc:65816/test_w65cyc.c test_w65fast:65816/test_w65fast.c test_m65fast:6502/test_m65fast.c test_shadow:6502/test_shadow.c test_diagram:tests/test_diagram.cpp test_diagcia:tests/test_diagcia.cpp test_diagvicsid:tests/test_diagvicsid.cpp test_diagpage:tests/test_diagpage.cpp test_optionsview:tests/test_optionsview.cpp test_optionspage:tests/test_optionspage.cpp test_midi:tests/test_midi.cpp test_swiftlink:tests/test_swiftlink.cpp test_siddrums:tests/test_siddrums.cpp test_w80font:tests/test_w80font.cpp test_df00:tests/test_df00.cpp test_esprom:tests/test_esprom.cpp"
if [ -d "$SRC/z80" ]; then                 # (the Z80 prototype isn't in the public copy)
  python3 "$SRC/z80/gen_exec.py" "$OUT/z80_exec.inc" || exit 1
  TESTS="test_z80exec:z80/test_exec.c test_z80:z80/test_z80.c $TESTS"
fi
pids=()
for t in $TESTS; do
  build_and_run "${t%%:*}" "$SRC/${t#*:}" &
  pids+=($!)
done

failed=0
i=0
for t in $TESTS; do
  name=${t%%:*}
  wait "${pids[$i]}"; rc=$?
  if [ $rc = 0 ]; then result=PASS; elif [ $rc = 2 ] && { [ $name = test_shadow ] || [ $name = test_optionspage ]; }; then result=SKIP; else result=FAIL; failed=1; fi
  echo "$result  $name: $(grep -m1 '^compared' "$OUT/$name.log")"
  [ $result = FAIL ] && sed 's/^/        /' "$OUT/$name.log" | tail -20
  i=$((i + 1))
done
exit $failed
