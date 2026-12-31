// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef VICFEED_H_
#define VICFEED_H_

// The Ultimax feed (pio_vic_feed.pio): the board answers the VIC-II's fetches from ROMH ($3000-$3FFF of its bank
// in Ultimax mode) with a byte of its own, from a 4KB table. vicFeed.cpp runs from flash (ld/section_copy_to_ram_rodata.incl), so
// these are long calls from the SRAM code.

// At boot, before the emulator starts (boot.cpp runEmulator()), with the bus owned: if settings.vicFeed is set,
// swap the BA monitor from pio0 to pio1 and load the feed's programs. The feed starts off (!feed turns it on).
// The REU stays on: its DMA writes wait for the BA monitor's PC, and are pointed at its new place on pio1 (reuBaPcReg).
__attribute__((long_call)) void vicFeedBoot();

// The diagnostic (diag.cpp): the feed's programs loaded whatever the settings (the bus owned, nothing queued), without
// the 80 columns' parts. The table the VIC's $3000-$3FFF comes from (4KB), or null if they don't fit; then, once it
// is filled, the feed on.
__attribute__((long_call)) uint8_t* vicFeedDiagTable();
__attribute__((long_call)) void vicFeedDiagStart();
// The feed off and ADDR_DIR the SIO's (so freeBuses() can turn it inward for the real 6510), and back. No-ops when the
// feed isn't loaded.
__attribute__((long_call)) void vicFeedDiagStop();
__attribute__((long_call)) void vicFeedDiagResume();

// Before a reboot (picoReboot()): stops the feed and hands ADDR_DIR back to the SIO (outward, as the bus is owned).
__attribute__((long_call)) void vicFeedStop();

// The console commands (remote.cpp runLine()): true if cmd was one of them.
//   !vicfeed [on|off]   the setting (from the next boot: !save)
//   !feed [XX|ram AAAA|off]  the feed now, from its 4KB table (by the VIC's A0-A11): XX = every byte XX (hex),
//                       ram AAAA = 4KB of C64 RAM from AAAA (as it is now), off = the VIC sees the C64 as before
//   !feed text          text in the top and bottom borders: the table is the character ROM (the screen's
//                       characters at $3000: POKE 53272,28) and the idle fetches ($3FFF) are fed from a stream
//                       (pio2, DMA 11-12); the copper opens the borders and restarts the stream each frame
//   !bordertext R TEXT  the border text's row R (0-3 top, lines 18-49; 4-8 bottom, lines 252-291)
//   !bordertext skew N  N stream bytes more at line 0 (5): lines the top border's text up
//   !feedset OOO XX     the table's byte at OOO = XX, live
//   !feedhold [N]       how long the byte is driven: N + 2 PIO cycles (0-7, 3 by default; not saved)
//   !feedpatch I HHHH|reset  replace vic_feed_table's instruction I (tests)
//   !sprites [on|icons|off|colour N]  text (icons: the built-in icons in band 2) in the top and bottom borders with the 8 sprites (24 columns, 4 bands moved
//                       by the copper; images at $2000-$27FF of C64 RAM); no feed needed
//   !spritetext R TEXT  its row R (0-3 top, 4-7 bottom)
//   !spriteicon B S NAME|TEXT [C]  band B's sprite S an icon (DISK CHIP CLOCK BOLT JOY NOTE HEART WARN) or text
//   !copper [on|off|border|clear|add LLL CC AAAA XX|sync LL]  the copper (below; AAAA 0000: restart the
//                       border text's stream)
__attribute__((long_call)) bool vicFeedCommand(const char* cmd, const char* arg);

// ---- The copper: VIC-II (or any I/O) writes made by the board at a raster line and cycle, no C64 program ----
// Core 1 finds the frame from BA: the first badline after a gap (line 48 + YSCROLL: !copper sync LL) ends at
// cycle 55. Each event's time is counted from there with the system timer; a little before it, core 1 sets
// copperDue (and cart.h's vicRestorePending, the boundary check that is already there). At the next
// instruction boundary core 0 lets SM0 finish what is queued, waits for the time and queues the write: the CPU
// loses those cycles, as it would to VIC-II DMA. Both layouts; the 6510 at 1MHz only (the 65816's boundary
// doesn't call cartBoundary()). Without badlines (screen blanked) it stops.
// The options menu's 80 COLUMNS item (its strings here, in flash: optionsMenu.cpp's would go into .data).
const char* w80MenuLabel();
const char* w80MenuValue(int on);
extern volatile bool copperOn;   // core 1 calls copperCycle() every cycle while it's set
// The 80 column line jobs' trigger: this cycle of every line. At 1MHz 32 (40: from flash, the boundary reached the
// plan's cycle 56 late now and then, a line of the border's colour across the side borders); in turbo 40, as its
// line jobs hold the CPU from the trigger to cycle 57 (32: the 6510's 20MHz bench 39 jiffies, not 36).
#define W80_TRIGGER 32u
#define W80_TRIGGER_TURBO 40u
// Turbo: the side borders' $D016 pair (cycles 56, 57) queued by DMA in cycle 55 of every line while this word (in
// cartSram, only the 80 columns' while they show) isn't 0; core 0 then only keeps off the bus in 54 and 55
// (6502/w80plan.h: w80BusGateBody()), where it was held from the trigger to 57.
#define W80_PAIRN_OFFSET 0xC1E4u
extern volatile bool copperDue;  // an event is ready for core 0
__attribute__((long_call)) void copperCycle();     // core 1, every cycle, in PHI1 (LATE_SAMPLE_NS)
__attribute__((long_call)) void copperBoundary();  // core 0, at an instruction boundary, when copperDue

// !w80 on's VDC (the C128's 80 column chip: $D600 selects a register, $D601 is it) and the KERNAL editor's port
// ($D6F9-$D6FC). While it's on, emulator.cpp's I/O reads of $D6xx come from d6Read (vdcRead()), and writes to $D6xx
// also go to d6Write (after the bus write), which gets all of $D4xx-$D7xx: sidPage() (sidCapture.cpp, SRAM) sends $D6xx to
// d6WriteAll() and the SID's to the SID Analyser's capture. (vicFeed.cpp keeps its size: its flash code's place matters.)
// (Through pointers, null while it's off: the smallest code in emulator.cpp, whose size is fixed.)
extern uint8_t (*d6Read)(uint16_t addr);
extern void (*d6Write)(uint16_t addr, uint8_t v);
__attribute__((long_call)) void d6WriteAll(uint16_t addr, uint8_t v);
__attribute__((long_call)) void sidPage(uint16_t addr, uint8_t v);
// OR'd into emulator.cpp's I/O write addresses by page ($Dx): $D6's is $1F with the VDC on (the write goes to $D61F,
// no SID register there; $D600/$D601 are SID voice 1's frequency, mirrored).
extern uint8_t ioWriteOr[16];

// writeC64ScreenMemory() (scrn_utils.cpp: welcome(), core 0 at $E444): the same text at column X, row Y of the 80
// columns' screen, when the editor is on them (else nothing). Spaces are skipped.
__attribute__((long_call)) void w80WelcomeText(unsigned x, unsigned y, const char* str);

// emulator.cpp quiesceCIAs(): what the RESET line does to the CIAs (interrupts masked, timers stopped, ICRs read).
// Here in flash: emulator.cpp's SRAM code has no room.
__attribute__((long_call)) void ciaQuiesce();

// The console's 'd' and 's' dumps of the RAM cache (emulator.cpp core1_entry()): here, so core 1's SRAM code has
// room for the copper's hook. The strings are the caller's, as its printf()s had them (title and end: puts()), so
// they stay in .data, where they were.
__attribute__((long_call)) void consoleDumpRam(uint32_t from, uint32_t to, const char* title, const char* addrFmt,
                                               const char* byteFmt, const char* end);

#endif
