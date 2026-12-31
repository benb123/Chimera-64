// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SID_CAPTURE_H_
#define SID_CAPTURE_H_

#include <stdint.h>

// The SID Analyser's capture (SID_ANALYSER.md): every CPU or REU write to a SID register, in order, with its time.
// Core 0 queues it in writeToC64() after the bus write is queued (so the time is that, not the bus cycle's: in turbo the
// CPU runs ahead by up to the PIO's FIFO); core 1 takes it out in its loop. Off (the default), the
// only cost is emulator.cpp's test of the page (and with 80 columns, sidPage()'s).
//
// Active modes only (6510, 65816), and not with the 80 column mode (!sid refuses). The queue and its state are in the CPU overlay's unused end
// (ld/section_copy_to_ram_text.incl), not zeroed at boot: valid only while sidOn is set.

extern volatile uint32_t sidOn;       // 1 = capturing

#define SID_RING 256u                 // events (a power of 2)

struct SidCapture {
  uint32_t ring[SID_RING];            // time in us (19 bits) << 13 | register << 8 | value
  volatile uint32_t head;             // core 0: events ever queued
  volatile uint32_t lost;             // core 0: the queue was full
  volatile uint32_t tail;             // core 1: events ever taken
  uint32_t hash;                      // core 1: FNV-1a of (register, value), in order
  uint32_t maxDepth, maxLateUs;       // core 1: the most waiting; the longest from queued to taken
  uint32_t mark, markHash;            // the hash after MARK events
  uint32_t firstUs, lastUs, markUs;
  uint32_t stream;                    // core 1: each event out of the UART as it's taken (!sid stream)
};
extern SidCapture sidCap;

// Core 1, before its loop: capture from now on, for the SID drums (midi/midi.cpp), which read the queue beside the drain.
__attribute__((long_call)) void sidCaptureStart();

void sidDrainRam();                   // core 1, every cycle while sidOn is set (the booted CPU's overlay's copy)

// !sid scan AAAA: the tune finding hashes (tools/sidtune.py has the same) of the 32 byte windows of C64 RAM that start in
// the 8KB from AAAA: lines "H " + up to 12 of 8 hex digits, then OK. (8KB: ~2000 characters, core 1 printing ~45ms at 460800.)
// !sid stream [BAUD]: on, and each event sent to the console's UART as 4 bytes, top bit set (the console's text never has
// it): 11hhhhhh 10...... 10...... 10......: 24 bits, time (32us units, 11 bits) << 13 | register << 8 | value. For
// tools/c64midi.py. BAUD: the UART's from now to !sid off or a reset (115200: ~2800 events a second).
// !sid on [N] | off | clear [N] | (nothing: the counts) | ring [N]
__attribute__((long_call)) bool sidCommand(const char* cmd, const char* arg);   // false: not !sid

#endif
