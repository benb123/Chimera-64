// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef EMULATOR_H_
#define EMULATOR_H_

// Dependencies outside of emulator.cpp, emulator6510.cpp, emulator65816.cpp

#include <stdio.h>
#include "pico/stdlib.h"
#include "interface/busAccess.h"

extern bool ACCELERATOR_MODE;
extern volatile bool slowToNormal;
extern bool REU_ENABLED;
extern void (*dumpCore)();
extern volatile bool reuIRQ;
extern volatile bool softResetRequest;  // SHIFT+SHIFT+INST/DEL held: menuRebootNow() at the next boundary
// Set by anything the 65816's boundary hook must act on (a reset or reboot request, typed keys, a change of speed),
// so at 1MHz the hook is one load and branch (emulator65816.cpp).
extern volatile bool w65Attention;
bool quiesceCIAs();  // emulator.cpp: before the CPU starts; returns _NMI LOW
// Core 1's heartbeat check (emulator.cpp): call between instruction batches.
extern void core1Watch();
extern void menuRebootNow();

// ---- Typing into the C64 from the USB console ('>' lines, emulator.cpp) ----
// Core 1 queues PETSCII codes; core 0 moves them into the KERNAL's keyboard buffer ($0277, count $C6) at an
// instruction boundary with interrupts enabled (so never inside the IRQ's keyboard scan or GETIN's critical
// section). Only the RAM cache is written: the virtual CPU reads RAM from it.
extern volatile uint8_t kbdInjHead, kbdInjTail;
extern void kbdInjectNow();
static inline void kbdInject(uint8_t p) {
  if (__builtin_expect(kbdInjHead != kbdInjTail, 0) && !(p & 0x04)) kbdInjectNow();
}

// ---- Cycle pacing and interrupt sampling ----
// The PIO (rd_wr_byte_async) does one bus op per C64 cycle, in FIFO order, and holds READs while BA is
// LOW. READs block core 0 and WRITEs are queued, so the FIFO itself keeps core 0 in step with the bus:
// there is no separate cycle counter.
//
// _IRQ/_NMI are sampled by the PIO at the PHI2 HIGH->LOW edge that ends each READ, so they always
// belong to the cycle the READ really happened in (after any BA stall). The CPU cores poll just before
// the last cycle of an instruction, and the 6510 decides on what it latched during PHI2 of the
// penultimate cycle, i.e. the cycle of the last bus op queued:
//  - last op a READ: that READ's sample (already here, as reads are consumed straight away).
//  - last op a WRITE: queue a SAMPLE op behind it. The PIO samples just after that WRITE's cycle ends.
// Each CPU file sets busSampleNeeded in writeData() and clears it in readRequest().
static bool busSampleNeeded = false;

static inline uint32_t busSampleEndOfThisCycle() {
  if (busSampleNeeded) {
    busSampleNeeded = false;
    sampleBusAfterLastOp();
  }
  return lastBusSample;
}

// IRQ is level triggered (the REU's IRQ is ORed in, it's not on our _IRQ pin).
static inline bool sampledIRQ() {
  return !(busSampleEndOfThisCycle() & BUS_SAMPLE_IRQ_HIGH) || reuIRQ;
}

// NMI level. The CPU cores do the HIGH->LOW edge detection.
static inline bool sampledNMI() {
  return !(busSampleEndOfThisCycle() & BUS_SAMPLE_NMI_HIGH);
}

#endif
