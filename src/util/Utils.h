// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef UTILS_H
#define UTILS_H

#include <ctype.h>
#include <stdint.h>
#include "hardware/structs/systick.h"

const float CLK_MHZ = 480.0f;  // 500: now and then the M33 mis-executed (SP 32 bytes off -> PC 0x34), layout dependent. 450: too slow for the 1MHz 6510 core (688 jiffies, not 678).
const float tickNS = (1.0f / CLK_MHZ) * 1000.0f; // Each tick is this many Nano Seconds

inline void sleep_cycles(unsigned int cycles)
{
  // This conditional should drop out with the optimiser if 0.
  cycles >>= 1; // ~4ns per loop.
  if (cycles == 0)
      return;
#if PICO_RISCV
    __asm volatile(
        "1:\n"
        "addi %0, %0, -1\n"
        "bnez %0, 1b\n"
        : "+r" (cycles)
    );
#else
    __asm volatile(
        "1:\n"
        "subs %0, %0, #1\n"
        "bne  1b\n"
        : "+r" (cycles)
    );
#endif
}

extern uint tickStartTime;

const uint32_t MAX_24BIT = (1 << 24) - 1;
const uint32_t MAX_32BIT = ((uint64_t)1 << 32) - 1;

// Each tick is 1/CLK_MHZ (2ns at 500MHz). SysTick is a per-core 24-bit DOWN counter on clk_sys (CLKSOURCE=1).
// One C64 PAL clock is ~507 of these ticks at 500MHz, i.e. (1/985248) / (1/500M).
inline void initSysTick(uint initial24bitValue) {
    systick_hw->csr = 0x5;
    systick_hw->rvr = initial24bitValue;  // Reloaded when countdown (cvr) hits zero.
    systick_hw->cvr = 0x123; // reset to 0 on next cycle after loading any value.
    __asm volatile ("nop":);
    __asm volatile ("nop":);
}

// Get the current countdown value (will be less than or equal to value set with initSysTick(uint initial24bitValue)).
inline uint getSysTick() {
  return systick_hw->cvr;
}

// ---- Deadline-based delays ----
// These measure real elapsed clk_sys ticks with SysTick, so the delay is the same whatever
// the code before it took. Valid for up to MAX_24BIT ticks (~33ms at 500MHz) per wait.
// They need this core's SysTick free-running with a full 24-bit reload (which everything here uses).

// Make sure this core's SysTick is running as a free-running 24-bit counter. Cheap if it already is.
// NOTE: SysTick is per core, so each core starts its own on first use.
inline void ensureSysTickRunning() {
  if (((systick_hw->csr & 0x5) != 0x5) || (systick_hw->rvr != MAX_24BIT)) {
    initSysTick(MAX_24BIT);
  }
}

// Ticks elapsed since a getSysTick() sample (handles the 24-bit down-count wrap).
inline uint32_t sysTicksSince(uint32_t startTick) {
  return (startTick - getSysTick()) & MAX_24BIT;
}

// Busy-wait until `ns` nanoseconds have passed since `startTick` (from getSysTick()).
// Returns immediately if that time has already passed.
inline void sleepUntilNsSince(uint32_t startTick, float ns) {
  const uint32_t ticks = (uint32_t)(ns / tickNS);
  while (sysTicksSince(startTick) < ticks);
}

// Busy-wait for `ns` nanoseconds from the call. Resolution is 1 tick, plus a few ticks of
// call overhead, so very short delays (< ~10ns) come out slightly long.
// NOTE: The old loop-based version ran ~1.25x the requested time at 500MHz.
inline void sleep_ns(float ns) {
#if PICO_RISCV
  sleep_cycles(ns / tickNS * 1.25f); // No SysTick on Hazard3: fall back to the old calibrated loop.
#else
  ensureSysTickRunning();
  sleepUntilNsSince(getSysTick(), ns);
#endif
}

// sysTicksElapsed() will return true if countdown hits zero.
// Note the counter may have restarted from value set in initSysTick(initial24bitValue) since hitting zero.
inline bool sysTicksElapsed() {
  return (systick_hw->csr & (1 << 4)) > 0;
}

inline void startStopWatchTicks() {
  initSysTick(MAX_24BIT);
  tickStartTime = getSysTick();
}

inline uint getStopWatchElapsedTicks() {
  return tickStartTime - getSysTick(); // Counts down not up!
}

#define TicksToNanos(ticks) (uint)(((float)ticks) * tickNS)

#define NanosToTicks(ns) (uint)(((float)ns) / tickNS)

inline void waitTicksElapsedFromStart(uint ticks) {
  while ((tickStartTime - getSysTick()) < ticks);
}

#define BYTES_PER_LINE_DUMP 8
//#define BYTES_PER_LINE_DUMP 16


//extern void busy_wait_ns(uint16_t ns);
extern void printHexByte(uint8_t val);
extern void printHexWord(uint16_t val);
extern uint millis();
extern void delay(uint millis);
// Takes a ptr to function defined like: uint8_t getbyte(uint16_t addr, bool memory) {}
extern uint16_t dumpBytes(uint16_t addr, uint8_t (*getbyte_ptr)(uint16_t, bool), int len = BYTES_PER_LINE_DUMP, bool memory = true, bool ascii = true, bool nl = true);

#endif
