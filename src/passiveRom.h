// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef PASSIVEROM_H_
#define PASSIVEROM_H_

// Passive mode with the KERNAL and/or BASIC replaced (the ROM library's, chosen in the options menu): the C64's own
// 6510 runs; for its reads of a replaced ROM the board pulls _GAME LOW in the CPU's half (Ultimax: the PLA
// deselects the C64's chip) and drives the byte (pio_sniff_rom in pio_sniff_bus.pio). Which ROMs are banked in
// depends on the 6510's port ($00/$01), whose writes don't show on the bus: a shadow 6510 on core 1 follows the
// real one from the bus (src/6502/test_shadow.c) and keeps the PIO's bank table up to date: core 1 answers the
// reads, core 0 runs the shadow between console polls.
//
// passiveRomBoot.cpp (flash): the set up and the console. passiveRom.cpp (SRAM, the CPU overlay's region: passive
// mode runs no virtual CPU): core 1's bus service and the shadow (core 0).

#include <stdint.h>

// Flash (called from SRAM code: long calls).
// True if the PIOs are free: the PIO programs (pio1 ba_monitor, pio2 pio_sniff_rom) and core 1's code are loaded,
// the sniffer left for freeBuses() to start; the KERNAL / BASIC are replaced if a library one is chosen and no
// cartridge is fitted. Either way core 1 serves the REU and watches the keyboard. False (the VIC feed has the
// PIOs): plain passive mode (monitorBus(), nothing changed).
__attribute__((long_call)) bool passiveRomSetup(bool reuEnabled, bool reuOK);
__attribute__((long_call)) void passiveRomStats();   // console 'p'
__attribute__((long_call)) void passiveRomMenuReboot();   // reboot into the options menu (as '!menu'). No return.
// The console: '>' typing (through the served KERNAL) and 'v' (the screen). True if the character was ours.
__attribute__((long_call)) bool passiveRomConsole(int ch, bool romMode);
__attribute__((long_call)) void passiveRomKeys();
// !reuload / !reusum (any mode): a PRG staged in REU memory. True if cmd was one of them.
__attribute__((long_call)) bool remoteReuCommand(const char* cmd, const char* arg);   // from the console loop: arms typing for waiting keys

// SRAM (the overlay), core 0: the C64's own KERNAL's copy served (typing) or the chip again.
__attribute__((long_call)) void passiveRomServeOwnKernal(bool on);
// SRAM (the overlay). Core 1's loop, the bus service (answers the reads, fills the ring). Never returns.
void passiveRomCore1();
// Core 0, from the console loop: the shadow 6510 on the ring, for about budgetUs (less if the bus stops).
void passiveRomShadow(uint32_t budgetUs);
// Core 0, from the console loop: SHIFT+SHIFT+INST/DEL held for half a second (true once per press).
bool passiveRomMenuKeys();

#endif
