// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef REMOTE_H_
#define REMOTE_H_

// Remote control over the USB console: '!' command lines change the saved options and reset the C64, so a
// test can be set up and run without anyone at the keyboard (tools/c64term.py). Every boot mode has it.
//
//   !show                      the options (as saved, plus any unsaved edits)
//   !list                      the ROM library
//   !boot vanilla|passive|6510|65816
//   !speed 1|2|4|8|20|24|32|40|48|64|max
//   !turbo off|c128|u64reg|u64bit  c128: $D030 bit 0 switches between 1MHz and the speed (as a C128);
//                             u64reg: $D031 speed index; u64bit: $D031 + $D030 bit 0 (as the Ultimate 64)
//   !reu off|256|512|8192
//   !df00 ram|reu              what the chosen EasyFlash cartridge has at $DF00 (after !cart; !df00: shows it)
//   !kernal|!basic|!cart none|#slot|text      text: the first library ROM of that kind whose name has it
//   !key name [name ...] [ms]  hold C64 keys (matrix names: space return f1 runstop a lshift cbm ...) for ms
//                              (default 100): games read the keyboard matrix, not the KERNAL's buffer. Active modes.
//   !load addr hexbytes        write bytes into the RAM cache (what the CPU reads; silent: check with !sum lo hi);
//                              !sync then copies the range. Active modes
//   !sync                      to the C64's RAM (for the VIC-II). For test programs (c64term.py load)
//   !reuload AAAAAA hexbytes   write bytes into the REU's memory (silent: check with !reusum AAAAAA n). Passive
//                              mode's c64term.py load stages a PRG this way, then types the POKEs of an REU fetch
//   !reusum AAAAAA n           a 16 bit sum of n bytes of REU memory (and its size)
//   !exit [clear]              the last value written to $D7FF (VICE's debug cartridge: 00 = test passed)
//   !mem start [end]           hex dump of C64 RAM from the Pico's copy (active modes: all of it; passive: what the
//                              6510 has written since boot)
//   !w80 [on|off|screen|boot on|off|...]  the 80 column mode (vicFeed.cpp, with !feed, !copper and others there)
//   !save                      save the options, then reset (as the Pico's RESET button: a full C64 reset)
//   !reset                     reset without saving
//   !menu                      reboot into the options menu (as SHIFT+SHIFT+INST/DEL)
//   !bootsel                   reboot into the RP2350's USB drive (BOOTSEL) to copy new firmware on
//
// Replies are one line: "OK ..." or "ERR ...".

#include <stdint.h>

enum RemoteReboot : uint8_t {
  REMOTE_REBOOT_NONE = 0, REMOTE_REBOOT_RESET, REMOTE_REBOOT_SAVE, REMOTE_REBOOT_MENU, REMOTE_REBOOT_BOOTSEL
};

// A reboot asked for by a command, for the core that runs the C64 side (it acts at a safe point).
extern volatile uint8_t remoteReboot;

// Console input. Returns true if ch belonged to a '!' line (started by '!' and ended by CR/LF, when the
// command is run). Call remoteInLine() to know if more of the line is expected.
bool remoteConsoleChar(int ch);
bool remoteInLine();

// Reboot the RP2350 the way that comes back reliably, for remoteReboot's kind (RESET/MENU: a normal boot,
// SAVE: save the options first, BOOTSEL: the USB drive). Core 0 only; stops core 1. Boot finds the C64 running
// and resets it.
void picoReboot(uint8_t kind);
// The same from core 1, when core 0 doesn't answer (stuck in a program's JAM).
void picoRebootFromCore1(uint8_t kind);

#endif
